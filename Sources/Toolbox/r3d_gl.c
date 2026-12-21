/*
 * r3d.h's host side on OpenGL (Linux), by the slots r3d.c gives its frames
 * and textures: the same renderer as r3d_metal.m, drawn through OpenGL 3.3
 * core (Mesa: a GPU's driver, or llvmpipe where there is none) in a
 * context EGL makes without a window or a display (Mesa's surfaceless
 * platform), so the headless runs and the tests draw as a windowed host
 * would.  A frame is a framebuffer object of its size: a colour texture
 * (RGBA8, read back as BGRA) and a depth one (Depth32F, or
 * Depth32F_Stencil8 with a stencil).  As on Metal, a frame's draws are
 * kept until it is ended or read, then drawn at once.
 *
 * The conventions are Metal's, so that what the two draw is the same:
 *  - The frame's rows are stored top row first (y is turned over in the
 *    vertex shaders, and the winding with it), so glReadPixels gives the
 *    top row first and gl_FragCoord.y counts from the top, as Metal's
 *    position does; the viewport and scissor, given from the bottom left,
 *    are turned over as Metal's are.  Textures' rows are top first too,
 *    v 0 at the top.
 *  - Depth is 0 to 1 (glClipControl's GL_ZERO_TO_ONE where there is
 *    OpenGL 4.5 or ARB_clip_control; else the shaders map it).
 *  - The uniforms are one std140 block laid out as the C structs (the
 *    stipple's 32 words as 8 uvec4s, which std140 packs as C does).
 *  - Logical operations are glLogicOp itself (r3dh_gl_fetch: true); index
 *    masks, and logical operations when the tests turn it off, read a copy
 *    of the colour buffer made before the draws that need it, as Metal's
 *    gfsc does.
 *
 * A context is current on one thread at a time: each call that draws or
 * reads takes it under a lock and lets go of it before returning.
 */
#if defined(__linux__)
#define GL_GLEXT_PROTOTYPES 1
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bbmem.h"
#include "present.h"
#include "r3d.h"

/* Everything this file keeps is the host's (EGL, OpenGL's objects, the
 * frames and textures r3d.c makes again after resuming), never saved, as
 * an Objective-C file's is (bbstate.h). */
#pragma clang section bss = "bbhostz" data = "bbhost"

/* ---- Shaders ---- */

static const char *rave_vs =
    "layout(std140) uniform U { vec2 view; float size; int textured; int op; int fog; float fog_start;\n"
    "  float fog_end; float fog_density; int alpha_test; float alpha_ref; int blend; vec4 fog_color; } u;\n"
    "layout(location = 0) in vec4 p;\n"
    "layout(location = 1) in vec4 c;\n"
    "layout(location = 2) in vec4 t;\n"
    "layout(location = 3) in vec4 s;\n"
    "layout(location = 4) in float f;\n"
    "out vec4 vc; out vec2 vuv; out vec3 vkd; out vec3 vks; out float vfog;\n"
    "void main() {\n"
    "  float w = p.w > 0.0 ? 1.0 / p.w : 1.0;\n"
    "  float x = p.x * 2.0 / u.view.x - 1.0, y = 1.0 - p.y * 2.0 / u.view.y;\n"
    "  gl_Position = vec4(x * w, -y * w, DEPTH(clamp(p.z, 0.0, 1.0) * w, w), w);\n"
    "  vc = c; vuv = t.xy; vkd = vec3(t.z, t.w, s.x); vks = s.yzw; vfog = f; gl_PointSize = u.size;\n"
    "}\n";

static const char *rave_fs =
    "layout(std140) uniform U { vec2 view; float size; int textured; int op; int fog; float fog_start;\n"
    "  float fog_end; float fog_density; int alpha_test; float alpha_ref; int blend; vec4 fog_color; } u;\n"
    "uniform sampler2D tx;\n"
    "in vec4 vc; in vec2 vuv; in vec3 vkd; in vec3 vks; in float vfog;\n"
    "out vec4 frag;\n"
    "void main() {\n"
    "  vec4 c = vc;\n"
    "  if (u.textured != 0) {\n"
    "    vec4 t = texture(tx, vuv);\n"
    "    vec3 rgb;\n"
    "    if ((u.op & 4) != 0) rgb = mix(vc.rgb, t.rgb, t.a);\n"
    "    else rgb = (((u.op & 1) != 0) ? t.rgb * vkd : t.rgb) + (((u.op & 2) != 0) ? vks : vec3(0.0));\n"
    "    c = vec4(clamp(rgb, 0.0, 1.0), ((u.op & 4) != 0) ? vc.a : t.a * vc.a);\n"
    "  }\n"
    "  bool pass = true;\n"
    "  switch (u.alpha_test) {\n"
    "  case 1: pass = c.a < u.alpha_ref; break;\n"
    "  case 2: pass = c.a == u.alpha_ref; break;\n"
    "  case 3: pass = c.a <= u.alpha_ref; break;\n"
    "  case 4: pass = c.a > u.alpha_ref; break;\n"
    "  case 5: pass = c.a != u.alpha_ref; break;\n"
    "  case 6: pass = c.a >= u.alpha_ref; break;\n"
    "  default: break;\n"
    "  }\n"
    "  if (!pass) discard;\n"
    "  if (c.a <= 0.0 && (u.blend == 2 || (u.blend == 1 && all(lessThanEqual(c.rgb, vec3(0.0)))))) discard;\n"
    "  if (u.fog != 0) {\n"
    "    float f = 1.0, d = vfog;\n"
    "    if (u.fog == 1) f = vc.a;\n"
    "    else if (u.fog == 2) f = u.fog_end != u.fog_start ? (u.fog_end - d) / (u.fog_end - u.fog_start) : 1.0;\n"
    "    else if (u.fog == 3) f = exp(-u.fog_density * d);\n"
    "    else if (u.fog == 4) f = exp(-(u.fog_density * d) * (u.fog_density * d));\n"
    "    c.rgb = mix(u.fog_color.rgb, c.rgb, clamp(f, 0.0, 1.0));\n"
    "  }\n"
    "  frag = c;\n"
    "}\n";

#define GU_BLOCK                                                                                               \
    "layout(std140) uniform GU { vec2 frame; float psize; int clips; int mode; int two_side; int color_sum;\n" \
    "  int fog; float fog_start; float fog_end; float fog_density; int alpha_func; float alpha_ref;\n"       \
    "  int stipple; int point_smooth; int logic; vec4 fog_color; ivec4 dims; ivec4 base; ivec4 env;\n"       \
    "  vec4 env0; vec4 env1; uvec4 stipple_bits[8];\n"                                                        \
    "  ivec4 comb_rgb; ivec4 comb_alpha; ivec4 src_rgb[2]; ivec4 src_alpha[2];\n"                             \
    "  ivec4 op_rgb[2]; ivec4 op_alpha[2]; vec4 comb_scale[2]; } u;\n"

static const char *gl_vs =
    GU_BLOCK
    "layout(location = 0) in vec4 pos;\n"
    "layout(location = 1) in vec4 col;\n"
    "layout(location = 2) in vec4 bcol;\n"
    "layout(location = 3) in vec4 spec;\n"
    "layout(location = 4) in vec4 bspec;\n"
    "layout(location = 5) in vec4 t0;\n"
    "layout(location = 6) in vec4 t1;\n"
    "layout(location = 7) in vec4 clipa;\n"
    "layout(location = 8) in vec2 clipb;\n"
    "out vec4 vcol; out vec4 vbcol; out vec4 vspec; out vec4 vbspec; out vec4 vt0; out vec4 vt1;\n"
    "out float gl_ClipDistance[6];\n"
    "void main() {\n"
    "  gl_Position = vec4(pos.x, -pos.y, GLDEPTH(pos.z, pos.w), pos.w);\n"
    "  vcol = col; vbcol = bcol; vspec = spec; vbspec = bspec; vt0 = t0; vt1 = t1;\n"
    "  float cd[6] = float[6](clipa.x, clipa.y, clipa.z, clipa.w, clipb.x, clipb.y);\n"
    "  for (int k = 0; k < 6; k++) gl_ClipDistance[k] = k < u.clips ? cd[k] : 1.0;\n"
    "  gl_PointSize = u.psize;\n"
    "}\n";

static const char *gl_fs =
    GU_BLOCK
    "uniform sampler2D t0s; uniform sampler2D t1s; uniform sampler3D v0s; uniform sampler3D v1s;\n"
    "#if COPY\n"
    "uniform sampler2D fb;\n"
    "#endif\n"
    "in vec4 vcol; in vec4 vbcol; in vec4 vspec; in vec4 vbspec; in vec4 vt0; in vec4 vt1;\n"
    "out vec4 frag;\n"
    /* GL 1.3's combiner: one argument's source and operand (sources TEXTURE,
     * CONSTANT, PRIMARY, PREVIOUS; operands the colour or alpha, or one minus
     * it). prim is the primary (vertex) colour, prev the incoming fragment. */
    "vec4 csrc(int s, vec4 t, vec4 cc, vec4 prim, vec4 prev) {\n"
    "  if (s == 0) return t; else if (s == 1) return cc; else if (s == 2) return prim; return prev;\n"
    "}\n"
    "vec3 coprgb(int op, vec4 s) {\n"
    "  if (op == 0) return s.rgb; else if (op == 1) return vec3(1.0) - s.rgb;\n"
    "  else if (op == 2) return vec3(s.a); return vec3(1.0 - s.a);\n"
    "}\n"
    "float copa(int op, vec4 s) { return op == 3 ? 1.0 - s.a : s.a; }\n"
    "vec4 gcombine(vec4 t, vec4 cc, vec4 prim, vec4 prev, int ui) {\n"
    "  ivec4 sr = u.src_rgb[ui], sa = u.src_alpha[ui], orr = u.op_rgb[ui], oa = u.op_alpha[ui];\n"
    "  vec3 r0 = coprgb(orr.x, csrc(sr.x, t, cc, prim, prev));\n"
    "  vec3 r1 = coprgb(orr.y, csrc(sr.y, t, cc, prim, prev));\n"
    "  vec3 r2 = coprgb(orr.z, csrc(sr.z, t, cc, prim, prev));\n"
    "  float a0 = copa(oa.x, csrc(sa.x, t, cc, prim, prev));\n"
    "  float a1 = copa(oa.y, csrc(sa.y, t, cc, prim, prev));\n"
    "  float a2 = copa(oa.z, csrc(sa.z, t, cc, prim, prev));\n"
    "  int fr = ui == 0 ? u.comb_rgb.x : u.comb_rgb.y;\n"
    "  int fa = ui == 0 ? u.comb_alpha.x : u.comb_alpha.y;\n"
    "  vec3 rgb;\n"
    "  if (fr == 0) rgb = r0;\n"
    "  else if (fr == 1) rgb = r0 * r1;\n"
    "  else if (fr == 2) rgb = r0 + r1;\n"
    "  else if (fr == 3) rgb = r0 + r1 - 0.5;\n"
    "  else if (fr == 4) rgb = r0 * r2 + r1 * (vec3(1.0) - r2);\n"
    "  else if (fr == 5) rgb = r0 - r1;\n"
    "  else rgb = vec3(4.0 * dot(r0 - 0.5, r1 - 0.5));\n" /* DOT3_RGB / DOT3_RGBA */
    "  float a;\n"
    "  if (fa == 0) a = a0;\n"
    "  else if (fa == 1) a = a0 * a1;\n"
    "  else if (fa == 2) a = a0 + a1;\n"
    "  else if (fa == 3) a = a0 + a1 - 0.5;\n"
    "  else if (fa == 4) a = a0 * a2 + a1 * (1.0 - a2);\n"
    "  else a = a0 - a1;\n"
    "  rgb *= u.comb_scale[ui].x;\n"
    "  if (fr == 7) a = rgb.r; else a *= u.comb_scale[ui].y;\n" /* DOT3_RGBA: alpha is the dot too */
    "  return clamp(vec4(rgb, a), 0.0, 1.0);\n"
    "}\n"
    "vec4 genv(vec4 c, vec4 t, int base, int env, vec4 cc, vec4 prim, int ui) {\n"
    "  if (env == 5) return gcombine(t, cc, prim, c, ui);\n"
    "  vec3 rgb = c.rgb, tc = t.rgb; float a = c.a, ta = t.a, l = t.r;\n"
    "  if (env == 1) {\n" /* replace */
    "    if (base == 0) a = ta;\n"
    "    else if (base == 1) rgb = vec3(l);\n"
    "    else if (base == 2) { rgb = vec3(l); a = ta; }\n"
    "    else if (base == 3) { rgb = vec3(l); a = l; }\n"
    "    else if (base == 4) rgb = tc;\n"
    "    else { rgb = tc; a = ta; }\n"
    "  } else if (env == 2) {\n" /* decal */
    "    if (base == 4) rgb = tc;\n"
    "    else if (base == 5) rgb = mix(c.rgb, tc, ta);\n"
    "  } else if (env == 3) {\n" /* blend */
    "    if (base == 0) a = c.a * ta;\n"
    "    else if (base == 1 || base == 2) { rgb = mix(c.rgb, cc.rgb, vec3(l)); if (base == 2) a = c.a * ta; }\n"
    "    else if (base == 3) { rgb = mix(c.rgb, cc.rgb, vec3(l)); a = mix(c.a, cc.a, l); }\n"
    "    else { rgb = mix(c.rgb, cc.rgb, tc); if (base == 5) a = c.a * ta; }\n"
    "  } else if (env == 4) {\n" /* add */
    "    if (base == 0) a = c.a * ta;\n"
    "    else if (base == 1 || base == 2) { rgb = c.rgb + l; if (base == 2) a = c.a * ta; }\n"
    "    else if (base == 3) { rgb = c.rgb + l; a = c.a + l; }\n"
    "    else { rgb = c.rgb + tc; if (base == 5) a = c.a * ta; }\n"
    "  } else {\n" /* modulate */
    "    if (base == 0) a = c.a * ta;\n"
    "    else if (base == 1 || base == 2) { rgb = c.rgb * l; if (base == 2) a = c.a * ta; }\n"
    "    else if (base == 3) { rgb = c.rgb * l; a = c.a * l; }\n"
    "    else { rgb = c.rgb * tc; if (base == 5) a = c.a * ta; }\n"
    "  }\n"
    "  return clamp(vec4(rgb, a), 0.0, 1.0);\n"
    "}\n"
    "vec4 gfrag() {\n"
    "  if (u.stipple != 0) {\n"
    "    uint x = uint(gl_FragCoord.x), y = uint(max(u.frame.y - gl_FragCoord.y, 0.0));\n"
    "    uint row = u.stipple_bits[(y & 31u) >> 2][y & 3u];\n"
    "    if (((row >> (31u - (x & 31u))) & 1u) == 0u) discard;\n"
    "  }\n"
    "  if (u.point_smooth != 0 && length(gl_PointCoord - 0.5) > 0.5) discard;\n"
    "  bool back = u.two_side != 0 && !gl_FrontFacing;\n"
    "  vec4 c = back ? vbcol : vcol;\n"
    "  vec4 prim = c;\n" /* the primary colour, a combiner source */
    "  if (u.mode == 3) return c;\n"
    "  if (u.mode == 1) c = texture(t0s, vt0.xy);\n"
    "  else if (u.mode == 2) { if (texture(t0s, vt0.xy).a < 0.5) discard; }\n"
    "  else {\n"
    "    if (u.dims.x != 0) {\n"
    "      vec4 t = u.dims.x == 3 ? texture(v0s, vt0.xyz / vt0.w) : texture(t0s, vt0.xy / vt0.w);\n"
    "      c = genv(c, t, u.base.x, u.env.x, u.env0, prim, 0);\n"
    "    }\n"
    "    if (u.dims.y != 0) {\n"
    "      vec4 t = u.dims.y == 3 ? texture(v1s, vt1.xyz / vt1.w) : texture(t1s, vt1.xy / vt1.w);\n"
    "      c = genv(c, t, u.base.y, u.env.y, u.env1, prim, 1);\n"
    "    }\n"
    "    if (u.color_sum != 0) c.rgb = clamp(c.rgb + (back ? vbspec.rgb : vspec.rgb), 0.0, 1.0);\n"
    "  }\n"
    "  if (u.fog != 0) {\n"
    "    float d = abs(vspec.w), f = 1.0;\n"
    "    if (u.fog == 1) f = u.fog_end != u.fog_start ? (u.fog_end - d) / (u.fog_end - u.fog_start) : 1.0;\n"
    "    else if (u.fog == 2) f = exp(-u.fog_density * d);\n"
    "    else f = exp(-(u.fog_density * d) * (u.fog_density * d));\n"
    "    c.rgb = mix(u.fog_color.rgb, c.rgb, clamp(f, 0.0, 1.0));\n"
    "  }\n"
    "  bool pass = true;\n"
    "  switch (u.alpha_func) {\n"
    "  case 1: pass = false; break;\n"
    "  case 2: pass = c.a < u.alpha_ref; break;\n"
    "  case 3: pass = c.a == u.alpha_ref; break;\n"
    "  case 4: pass = c.a <= u.alpha_ref; break;\n"
    "  case 5: pass = c.a > u.alpha_ref; break;\n"
    "  case 6: pass = c.a != u.alpha_ref; break;\n"
    "  case 7: pass = c.a >= u.alpha_ref; break;\n"
    "  default: break;\n"
    "  }\n"
    "  if (!pass) discard;\n"
    "  return c;\n"
    "}\n"
    "#if COPY\n"
    /* the fragment against the colour buffer's value, as 8-bit integers
     * (r3d_metal.m's glogic) */
    "vec4 glogic(vec4 c, vec4 dst, int logic) {\n"
    "  uvec4 s = uvec4(roundEven(clamp(c, 0.0, 1.0) * 255.0)), d = uvec4(roundEven(clamp(dst, 0.0, 1.0) * 255.0));\n"
    "  uvec4 r = s;\n"
    "  switch ((logic & 31) - 1) {\n"
    "  case 0: r = uvec4(0u); break;\n"
    "  case 1: r = s & d; break;\n"
    "  case 2: r = s & ~d; break;\n"
    "  case 4: r = ~s & d; break;\n"
    "  case 5: r = d; break;\n"
    "  case 6: r = s ^ d; break;\n"
    "  case 7: r = s | d; break;\n"
    "  case 8: r = ~(s | d); break;\n"
    "  case 9: r = ~(s ^ d); break;\n"
    "  case 10: r = ~d; break;\n"
    "  case 11: r = s | ~d; break;\n"
    "  case 12: r = ~s; break;\n"
    "  case 13: r = ~s | d; break;\n"
    "  case 14: r = ~(s & d); break;\n"
    "  case 15: r = uvec4(255u); break;\n"
    "  default: break;\n"
    "  }\n"
    "  if ((logic & 0x10000) != 0) {\n"
    "    uint m = (uint(logic) >> 8) & 255u;\n"
    "    r.rgb = (r.rgb & m) | (d.rgb & (~m & 255u));\n"
    "  }\n"
    "  return vec4(r & 255u) / 255.0;\n"
    "}\n"
    "void main() { frag = glogic(gfrag(), texelFetch(fb, ivec2(gl_FragCoord.xy), 0), u.logic); }\n"
    "#else\n"
    "void main() { frag = gfrag(); }\n"
    "#endif\n";

/* OpenGL's uniforms, as the shaders' GU (std140). */
typedef struct {
    float frame[2], psize;
    int32_t clips, mode, two_side, color_sum, fog;
    float fog_start, fog_end, fog_density;
    int32_t alpha_func;
    float alpha_ref;
    int32_t stipple, point_smooth, logic;
    float fog_color[4];
    int32_t dims[4], base[4], env[4];
    float env_color[2][4];
    uint32_t stipple_bits[32];
    /* The combiner, per unit (x, y): its functions, each argument's source
     * and operand (x, y, z: argument 0, 1, 2), and the RGB and alpha scales. */
    int32_t comb_rgb[4], comb_alpha[4];
    int32_t src_rgb[2][4], src_alpha[2][4];
    int32_t op_rgb[2][4], op_alpha[2][4];
    float comb_scale[2][4];
} gl_uniforms;
_Static_assert(sizeof(gl_uniforms) == 480, "the shader's GU");
_Static_assert(sizeof(r3d_glvertex) == 34 * 4, "the vertex attributes");

/* RAVE's and QuickDraw 3D's, as the shaders' U. */
typedef struct {
    float view[2];
    float size;
    int32_t textured, op;
    int32_t fog;
    float fog_start, fog_end, fog_density;
    int32_t alpha_test;
    float alpha_ref;
    int32_t blend;
    float fog_color[4];
} uniforms;
_Static_assert(sizeof(uniforms) == 64, "the shader's U");
_Static_assert(sizeof(r3d_vertex) == 17 * 4, "the vertex attributes");

enum { CMD_DRAW, CMD_CLEAR, CMD_GL };
enum { SRC_CLEAR, SRC_BUFFER, SRC_TEXTURE };

/* A rectangle of the frame, from the top left; empty when x0 >= x1. */
typedef struct {
    int x0, y0, x1, y1;
} irect;

/* Where the colour buffer is copied for the draws after it to read: before
 * command cmd's vertex vert (from the command's first), the rectangle
 * they read. */
struct copy_point {
    int cmd, vert;
    irect r;
};

typedef struct {
    int kind;
    int glstate; /* CMD_GL: its state, in the frame's glstates */
    r3d_state s;
    int primitive, first, count;
    int x0, y0, x1, y1;
    bool color, depth;
    uint32_t argb;
    float z;
} command;

typedef struct {
    int width, height;
    GLuint fbo, color, depth;
    uint32_t clear_argb;
    float clear_z;
    /* Where the next run's colour and depth come from: cleared, the
     * buffers below (r3d_begin's pixels, r3d_write's), or the textures as
     * the last run left them. */
    int color_src, depth_src;
    uint32_t *readback;
    float *depthback;
    r3d_vertex *verts;
    int nverts, capverts;
    command *cmds;
    int ncmds, capcmds;
    /* Frames ended late: their colours, oldest first (read back at once:
     * there is no GPU to wait for that the caller could overlap with on
     * llvmpipe, and a driver's readback is short beside the frame). */
    uint32_t *late[R3D_LATE_FRAMES];
    int late_first, nlate;
    bool gl, stencil;
    r3d_glvertex *glverts;
    int nglverts, capglverts;
    r3d_glstate *glstates;
    int nglstates, capglstates;
    GLuint dstcopy;
    struct copy_point *copies;
    int ncopies, capcopies;
    /* Shown on the GPU (r3dh_end_shown): two copies of the colour taken in
     * turn, each with an EGLImage the presenter's context draws from and
     * a fence after its copy; last, the one taken last (-1: none yet). */
    GLuint shown_tex[2], shown_fbo[2];
    EGLImageKHR image[2];
    EGLSyncKHR ready[2];
    int last;
    int slot;
} frame_t;

typedef struct {
    GLuint name;
    GLenum target;
    int width, height, depth, levels;
} texture_t;

enum { MAX_TEXTURES = R3D_MAX_TEXTURES, MAX_FRAMES = R3D_MAX_FRAMES };

static frame_t *frames[MAX_FRAMES];
static texture_t textures[MAX_TEXTURES];

static EGLDisplay display = EGL_NO_DISPLAY;
static EGLContext context = EGL_NO_CONTEXT;
static int available = -1;
static bool depth01; /* glClipControl's zero to one */
static bool gl_nofetch;
static GLuint rave_prog, gl_prog, gl_copy_prog;
static GLuint rave_vao, gl_vao, rave_vbo, gl_vbo, ubo;
static GLint ubo_align = 256;
static GLuint white, white3d;
/* Samplers, by OpenGL's filters and wraps (gl_sampler) and RAVE's. */
static GLuint gl_samplers[6][2][2][2][2];
static GLuint rave_samplers[2][2][2];
static uint8_t *ubo_data;
static size_t ubo_cap;

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static int held; /* how deep in enter()s this thread is */

/* The context current on this thread, under the lock, until leave(). */
static void enter(void)
{
    pthread_mutex_lock(&lock);
    if (held++ == 0 && context != EGL_NO_CONTEXT)
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context);
}

static void leave(void)
{
    if (--held == 0 && context != EGL_NO_CONTEXT)
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    pthread_mutex_unlock(&lock);
}

static GLuint compile(GLenum kind, const char *defines, const char *src)
{
    GLuint s = glCreateShader(kind);
    const char *parts[3] = { "#version 330 core\n", defines, src };
    glShaderSource(s, 3, parts, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "r3d_gl: shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint program(const char *defines, const char *vs, const char *fs, const char *block)
{
    GLuint v = compile(GL_VERTEX_SHADER, defines, vs), f = compile(GL_FRAGMENT_SHADER, defines, fs);
    if (!v || !f)
        return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        fprintf(stderr, "r3d_gl: program: %s\n", log);
        glDeleteProgram(p);
        return 0;
    }
    GLuint bi = glGetUniformBlockIndex(p, block);
    if (bi != GL_INVALID_INDEX)
        glUniformBlockBinding(p, bi, 0);
    glUseProgram(p);
    static const char *units[] = { "tx", "t0s", "t1s", "v0s", "v1s", "fb" };
    static const int unit_of[] = { 0, 0, 1, 2, 3, 4 };
    for (int i = 0; i < 6; i++) {
        GLint loc = glGetUniformLocation(p, units[i]);
        if (loc >= 0)
            glUniform1i(loc, unit_of[i]);
    }
    return p;
}

static EGLDisplay open_display(void)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC get = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    const char *ext = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    EGLint major, minor;
    /* Mesa's surfaceless platform: no window system wanted, a GPU's
     * render node or llvmpipe. */
    if (get && ext && strstr(ext, "EGL_MESA_platform_surfaceless")) {
        EGLDisplay d = get(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
        if (d != EGL_NO_DISPLAY && eglInitialize(d, &major, &minor))
            return d;
    }
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (d != EGL_NO_DISPLAY && eglInitialize(d, &major, &minor))
        return d;
    return EGL_NO_DISPLAY;
}

static void vertex_layout(GLuint vao, GLuint vbo, const int *sizes, int n, GLsizei stride)
{
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        glEnableVertexAttribArray((GLuint)i);
        glVertexAttribPointer((GLuint)i, sizes[i], GL_FLOAT, GL_FALSE, stride, (const void *)at);
        at += (size_t)sizes[i] * sizeof(float);
    }
}

/* Frames shown on the GPU: EGL's images and fences (looked up at init;
 * NULL where the display hasn't them). */
static PFNEGLCREATEIMAGEKHRPROC create_image;
static PFNEGLDESTROYIMAGEKHRPROC destroy_image;
static PFNEGLCREATESYNCKHRPROC create_sync;
static PFNEGLDESTROYSYNCKHRPROC destroy_sync;
static bool can_show;
/* The display moved to (the presenter's, r3d_follow_host): told once. */
static EGLDisplay followed = EGL_NO_DISPLAY;
static bool follow_told;

static bool init(EGLDisplay d)
{
    display = d;
    if (display == EGL_NO_DISPLAY || !eglBindAPI(EGL_OPENGL_API))
        return false;
    static const EGLint attrs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
                                    EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
    EGLConfig config = EGL_NO_CONFIG_KHR;
    const char *ext = eglQueryString(display, EGL_EXTENSIONS);
    if (!ext || !strstr(ext, "EGL_KHR_surfaceless_context"))
        return false;
    if (!strstr(ext, "EGL_KHR_no_config_context") && !strstr(ext, "EGL_MESA_configless_context")) {
        EGLint n = 0;
        static const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
        if (!eglChooseConfig(display, want, &config, 1, &n) || n < 1)
            return false;
    }
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, attrs);
    if (context == EGL_NO_CONTEXT)
        return false;
    if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
        eglDestroyContext(display, context);
        context = EGL_NO_CONTEXT;
        return false;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    depth01 = major > 4 || (major == 4 && minor >= 5);
    if (!depth01) {
        GLint n = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &n);
        for (GLint i = 0; i < n && !depth01; i++) {
            const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
            depth01 = e && !strcmp(e, "GL_ARB_clip_control");
        }
    }
    if (depth01)
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    /* Depth from 0 to 1 as Metal's: given by glClipControl, else mapped. */
    const char *defs = depth01 ? "#define DEPTH(z, w) (z)\n#define GLDEPTH(z, w) (((z) + (w)) * 0.5)\n"
                               : "#define DEPTH(z, w) ((z) * 2.0 - (w))\n#define GLDEPTH(z, w) (z)\n";
    char plain[256], copy[256];
    snprintf(plain, sizeof plain, "%s#define COPY 0\n", defs);
    snprintf(copy, sizeof copy, "%s#define COPY 1\n", defs);
    rave_prog = program(defs, rave_vs, rave_fs, "U");
    gl_prog = program(plain, gl_vs, gl_fs, "GU");
    gl_copy_prog = program(copy, gl_vs, gl_fs, "GU");
    if (!rave_prog || !gl_prog || !gl_copy_prog)
        return false;
    glGenVertexArrays(1, &rave_vao);
    glGenVertexArrays(1, &gl_vao);
    glGenBuffers(1, &rave_vbo);
    glGenBuffers(1, &gl_vbo);
    glGenBuffers(1, &ubo);
    static const int rave_sizes[] = { 4, 4, 4, 4, 1 };
    vertex_layout(rave_vao, rave_vbo, rave_sizes, 5, (GLsizei)sizeof(r3d_vertex));
    static const int gl_sizes[] = { 4, 4, 4, 4, 4, 4, 4, 4, 2 };
    vertex_layout(gl_vao, gl_vbo, gl_sizes, 9, (GLsizei)sizeof(r3d_glvertex));
    glBindVertexArray(0);
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &ubo_align);
    if (ubo_align < 16)
        ubo_align = 16;
    uint32_t px = 0xFFFFFFFF;
    glGenTextures(1, &white);
    glBindTexture(GL_TEXTURE_2D, white);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, &px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glGenTextures(1, &white3d);
    glBindTexture(GL_TEXTURE_3D, white3d);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 1, 1, 1, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, &px);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, 0);
    for (int lin = 0; lin < 2; lin++)
        for (int cu = 0; cu < 2; cu++)
            for (int cv = 0; cv < 2; cv++) {
                GLuint s;
                glGenSamplers(1, &s);
                glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, lin ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
                glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, lin ? GL_LINEAR : GL_NEAREST);
                glSamplerParameteri(s, GL_TEXTURE_WRAP_S, cu ? GL_CLAMP_TO_EDGE : GL_REPEAT);
                glSamplerParameteri(s, GL_TEXTURE_WRAP_T, cv ? GL_CLAMP_TO_EDGE : GL_REPEAT);
                rave_samplers[lin][cu][cv] = s;
            }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glEnable(GL_PROGRAM_POINT_SIZE);
    const char *nf = getenv("BLUEBOX_GL_NOFETCH");
    gl_nofetch = nf && nf[0] == '1';
    /* A frame's colour as an EGLImage, for another context on this display
     * (the GTK host's, present_gl.c) to draw from, and fences between. */
    create_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    destroy_image = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    create_sync = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    destroy_sync = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    can_show = create_image && destroy_image && create_sync && destroy_sync && strstr(ext, "EGL_KHR_image_base") &&
               strstr(ext, "EGL_KHR_gl_texture_2D_image") && strstr(ext, "EGL_KHR_fence_sync");
    return true;
}

/* Under the lock: the context and everything in it let go of (the names
 * made again by init). */
static void teardown(void)
{
    if (context != EGL_NO_CONTEXT) {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(display, context);
    }
    context = EGL_NO_CONTEXT;
    rave_prog = gl_prog = gl_copy_prog = 0;
    rave_vao = gl_vao = rave_vbo = gl_vbo = ubo = 0;
    white = white3d = 0;
    memset(gl_samplers, 0, sizeof gl_samplers);
    memset(rave_samplers, 0, sizeof rave_samplers);
    can_show = false;
}

/* Under the lock: our context moved to the EGL display want, so that the
 * presenter's context there can draw our frames (EGLImages are a
 * display's own), if nothing is made yet on the old one (no frames, no
 * textures).  Once something is made, the display stays (the frames then
 * read back). */
static void move_to(EGLDisplay want)
{
    if (!want || want == display || available <= 0)
        return;
    bool live = false;
    for (int i = 0; i < MAX_FRAMES && !live; i++)
        live = frames[i] != NULL;
    for (int i = 0; i < MAX_TEXTURES && !live; i++)
        live = textures[i].name != 0;
    if (live) {
        if (!follow_told && getenv("BLUEBOX_DEBUG_HOST"))
            fprintf(stderr, "r3d_gl: 3D frames read back: frames or textures were made before the screen went to the "
                            "GPU, in a context of another display\n");
        follow_told = true;
        return;
    }
    EGLDisplay was = display;
    int depth = held;
    held = 1; /* (init makes the context current; enter() keeps it so) */
    teardown();
    bool ok = init(want);
    if (!ok) {
        teardown();
        ok = init(was);
    }
    followed = ok && display == want ? want : EGL_NO_DISPLAY;
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "r3d_gl: 3D drawn on the presenter's EGL display%s\n",
                followed ? ", its frames shown without reading them back" : ": it couldn't be (read back instead)");
    if (!ok)
        available = 0;
    held = depth;
    if (held == 0 && context != EGL_NO_CONTEXT)
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    else if (context != EGL_NO_CONTEXT)
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context);
}

/* Before a frame or texture is made: onto the presenter's display, if it
 * shows frames from there now. */
static void follow_host(void) { move_to(present_gl_3d_display()); }

void r3dh_use_display(void *egl)
{
    /* (On GTK's thread: what GDK has current there is left as it was.) */
    EGLDisplay cur_d = eglGetCurrentDisplay();
    EGLContext cur_c = eglGetCurrentContext();
    EGLSurface cur_draw = eglGetCurrentSurface(EGL_DRAW), cur_read = eglGetCurrentSurface(EGL_READ);
    EGLenum api = eglQueryAPI();
    pthread_mutex_lock(&lock);
    if (available < 0) {
        held++;
        available = init(egl);
        if (!available) {
            teardown();
            available = init(open_display());
        } else {
            followed = display;
            if (getenv("BLUEBOX_DEBUG_HOST"))
                fprintf(stderr, "r3d_gl: 3D drawn on the host's EGL display, its frames shown without reading them back "
                                "when the screen is on the GPU\n");
        }
        held--;
        if (context != EGL_NO_CONTEXT)
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    } else {
        move_to(egl);
    }
    pthread_mutex_unlock(&lock);
    eglBindAPI(api);
    if (cur_c != EGL_NO_CONTEXT)
        eglMakeCurrent(cur_d, cur_draw, cur_read, cur_c);
}

bool r3dh_available(void)
{
    pthread_mutex_lock(&lock);
    if (available < 0) {
        held++;
        available = init(open_display());
        held--;
        if (context != EGL_NO_CONTEXT)
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    bool ok = available > 0;
    pthread_mutex_unlock(&lock);
    return ok;
}

static frame_t *frame(int slot) { return slot >= 0 && slot < MAX_FRAMES ? frames[slot] : NULL; }

static void frame_free(frame_t *f)
{
    if (!f)
        return;
    glDeleteFramebuffers(1, &f->fbo);
    glDeleteTextures(1, &f->color);
    glDeleteTextures(1, &f->depth);
    if (f->dstcopy)
        glDeleteTextures(1, &f->dstcopy);
    if (f->image[0] || f->image[1])
        present_gl_3d_forget(f->slot); /* the presenter's done with them first */
    for (int k = 0; k < 2; k++) {
        if (f->image[k])
            destroy_image(display, f->image[k]);
        if (f->ready[k])
            destroy_sync(display, f->ready[k]);
    }
    glDeleteFramebuffers(2, f->shown_fbo);
    glDeleteTextures(2, f->shown_tex);
    bb_host_free(f->readback);
    bb_host_free(f->depthback);
    bb_host_free(f->verts);
    bb_host_free(f->cmds);
    bb_host_free(f->glverts);
    bb_host_free(f->glstates);
    bb_host_free(f->copies);
    for (int i = 0; i < R3D_LATE_FRAMES; i++)
        bb_host_free(f->late[i]);
    bb_host_free(f);
}

static bool make_frame(int slot, int width, int height, bool gl, bool stencil)
{
    if (slot < 0 || slot >= MAX_FRAMES || width <= 0 || height <= 0 || !r3dh_available())
        return false;
    enter();
    frame_free(frames[slot]);
    frames[slot] = NULL;
    follow_host();
    frame_t *f = bb_host_realloc(NULL, sizeof *f);
    bool ok = f != NULL;
    if (ok) {
        memset(f, 0, sizeof *f);
        f->slot = slot;
        f->last = -1;
        f->width = width;
        f->height = height;
        f->gl = gl;
        f->stencil = stencil;
        size_t n = (size_t)width * (size_t)height;
        f->readback = bb_host_realloc(NULL, n * 4);
        f->depthback = bb_host_realloc(NULL, n * 4);
        glGenTextures(1, &f->color);
        glBindTexture(GL_TEXTURE_2D, f->color);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glGenTextures(1, &f->depth);
        glBindTexture(GL_TEXTURE_2D, f->depth);
        if (stencil)
            glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH32F_STENCIL8, width, height, 0, GL_DEPTH_STENCIL,
                         GL_FLOAT_32_UNSIGNED_INT_24_8_REV, NULL);
        else
            glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0, GL_DEPTH_COMPONENT, GL_FLOAT,
                         NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &f->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, f->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, f->color, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                               GL_TEXTURE_2D, f->depth, 0);
        ok = f->readback && f->depthback &&
             glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (ok)
            frames[slot] = f;
        else
            frame_free(f);
    }
    leave();
    return ok;
}

bool r3dh_frame_make(int slot, int width, int height) { return make_frame(slot, width, height, false, false); }

bool r3dh_frame_make_gl(int slot, int width, int height, bool stencil)
{
    return make_frame(slot, width, height, true, stencil);
}

void r3dh_frame_drop(int slot)
{
    if (slot < 0 || slot >= MAX_FRAMES || !frames[slot])
        return;
    enter();
    frame_free(frames[slot]);
    frames[slot] = NULL;
    leave();
}

bool r3dh_frame_live(int slot) { return frame(slot) != NULL; }

static command *new_command(frame_t *o)
{
    if (o->ncmds == o->capcmds) {
        int cap = o->capcmds ? o->capcmds * 2 : 64;
        command *n = bb_host_realloc(o->cmds, (size_t)cap * sizeof *n);
        if (!n)
            return NULL;
        o->cmds = n;
        o->capcmds = cap;
    }
    command *c = &o->cmds[o->ncmds++];
    memset(c, 0, sizeof *c);
    return c;
}

void r3dh_begin(int slot, const uint32_t *pixels, uint32_t clear_argb, float clear_z)
{
    pthread_mutex_lock(&lock);
    frame_t *o = frame(slot);
    if (o) {
        o->nverts = o->ncmds = o->nglverts = o->nglstates = 0;
        o->clear_argb = clear_argb;
        o->clear_z = clear_z;
        o->color_src = pixels ? SRC_BUFFER : SRC_CLEAR;
        o->depth_src = SRC_CLEAR;
        if (pixels)
            memcpy(o->readback, pixels, (size_t)o->width * (size_t)o->height * 4);
    }
    pthread_mutex_unlock(&lock);
}

void r3dh_clear(int slot, int x0, int y0, int x1, int y1, bool color, uint32_t argb, bool depth, float z)
{
    pthread_mutex_lock(&lock);
    frame_t *o = frame(slot);
    if (o) {
        if (x0 < 0)
            x0 = 0;
        if (y0 < 0)
            y0 = 0;
        if (x1 > o->width)
            x1 = o->width;
        if (y1 > o->height)
            y1 = o->height;
        command *c = x0 < x1 && y0 < y1 && (color || depth) ? new_command(o) : NULL;
        if (c) {
            c->kind = CMD_CLEAR;
            c->x0 = x0, c->y0 = y0, c->x1 = x1, c->y1 = y1;
            c->color = color, c->argb = argb, c->depth = depth, c->z = z;
        }
    }
    pthread_mutex_unlock(&lock);
}

static void draw(frame_t *o, const r3d_state *s, int primitive, const r3d_vertex *v, int count)
{
    if (o->nverts + count > o->capverts) {
        int cap = o->capverts ? o->capverts : 1024;
        while (cap < o->nverts + count)
            cap *= 2;
        r3d_vertex *n = bb_host_realloc(o->verts, (size_t)cap * sizeof *n);
        if (!n)
            return;
        o->verts = n;
        o->capverts = cap;
    }
    /* Runs of one state are one draw. */
    command *last = o->ncmds ? &o->cmds[o->ncmds - 1] : NULL;
    if (last && last->kind == CMD_DRAW && last->primitive == primitive && !memcmp(&last->s, s, sizeof *s) &&
        last->first + last->count == o->nverts) {
        last->count += count;
    } else {
        command *c = new_command(o);
        if (!c)
            return;
        c->kind = CMD_DRAW;
        c->s = *s;
        c->primitive = primitive;
        c->first = o->nverts;
        c->count = count;
    }
    memcpy(o->verts + o->nverts, v, (size_t)count * sizeof *v);
    o->nverts += count;
}

void r3dh_draw(int slot, const r3d_state *s, int primitive, const r3d_vertex *v, int count)
{
    pthread_mutex_lock(&lock);
    frame_t *o = frame(slot);
    if (o && count > 0)
        draw(o, s, primitive, v, count);
    pthread_mutex_unlock(&lock);
}

static void gl_draw(frame_t *o, const r3d_glstate *s, int primitive, const r3d_glvertex *v, int count)
{
    if (o->nglverts + count > o->capglverts) {
        int cap = o->capglverts ? o->capglverts : 1024;
        while (cap < o->nglverts + count)
            cap *= 2;
        r3d_glvertex *n = bb_host_realloc(o->glverts, (size_t)cap * sizeof *n);
        if (!n)
            return;
        o->glverts = n;
        o->capglverts = cap;
    }
    /* A state like the last draw's is that one's; runs of one state and
     * primitive, one draw. */
    int st = o->nglstates - 1;
    if (st < 0 || memcmp(&o->glstates[st], s, sizeof *s)) {
        if (o->nglstates == o->capglstates) {
            int cap = o->capglstates ? o->capglstates * 2 : 64;
            r3d_glstate *n = bb_host_realloc(o->glstates, (size_t)cap * sizeof *n);
            if (!n)
                return;
            o->glstates = n;
            o->capglstates = cap;
        }
        st = o->nglstates++;
        o->glstates[st] = *s;
    }
    command *last = o->ncmds ? &o->cmds[o->ncmds - 1] : NULL;
    if (last && last->kind == CMD_GL && last->glstate == st && last->primitive == primitive &&
        last->first + last->count == o->nglverts) {
        last->count += count;
    } else {
        command *c = new_command(o);
        if (!c)
            return;
        c->kind = CMD_GL;
        c->glstate = st;
        c->primitive = primitive;
        c->first = o->nglverts;
        c->count = count;
    }
    memcpy(o->glverts + o->nglverts, v, (size_t)count * sizeof *v);
    o->nglverts += count;
}

void r3dh_gl_draw(int slot, const r3d_glstate *s, int primitive, const r3d_glvertex *v, int count)
{
    pthread_mutex_lock(&lock);
    frame_t *o = frame(slot);
    if (o && count > 0)
        gl_draw(o, s, primitive, v, count);
    pthread_mutex_unlock(&lock);
}

/* ---- OpenGL's draws ---- */

bool r3dh_gl_fetch(void) { return r3dh_available() && !gl_nofetch; }
void r3dh_gl_set_fetch(bool fetch) { gl_nofetch = !fetch; }

/* Whether a draw reads the colour buffer from a copy: an index mask
 * always, a logical operation when glLogicOp is not to be used. */
static bool gl_copies(const r3d_glstate *s) { return s->index_masked || (s->logic_op && gl_nofetch); }

/* OpenGL's factors are OpenGL's; anything else is GL_ONE (as Metal's). */
static GLenum gl_factor(int f)
{
    switch (f) {
    case 0:
    case 0x300: case 0x301: case 0x302: case 0x303: case 0x304:
    case 0x305: case 0x306: case 0x307: case 0x308:
    case 0x8001: case 0x8002: case 0x8003: case 0x8004:
        return (GLenum)f;
    default:
        return GL_ONE;
    }
}

static GLenum gl_equation(int e)
{
    switch (e) {
    case 0x8007: case 0x8008: case 0x800A: case 0x800B:
        return (GLenum)e;
    default:
        return GL_FUNC_ADD;
    }
}

static GLenum gl_stencil_op(int o)
{
    static const GLenum ops[6] = { GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT };
    return ops[o >= 0 && o < 6 ? o : 0];
}

static GLuint gl_sampler(const r3d_glunit *u)
{
    int m = u->min < 6 ? u->min : 1;
    int mag = u->mag ? 1 : 0, ws = u->wrap[0] ? 1 : 0, wt = u->wrap[1] ? 1 : 0, wr = u->wrap[2] ? 1 : 0;
    GLuint *s = &gl_samplers[m][mag][ws][wt][wr];
    if (*s)
        return *s;
    static const GLenum mins[6] = { GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST,
                                    GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR };
    glGenSamplers(1, s);
    glSamplerParameteri(*s, GL_TEXTURE_MIN_FILTER, (GLint)mins[m]);
    glSamplerParameteri(*s, GL_TEXTURE_MAG_FILTER, mag ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(*s, GL_TEXTURE_WRAP_S, ws ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    glSamplerParameteri(*s, GL_TEXTURE_WRAP_T, wt ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    glSamplerParameteri(*s, GL_TEXTURE_WRAP_R, wr ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    return *s;
}

static GLenum primitive_mode(int primitive)
{
    return primitive == R3D_LINES ? GL_LINES : primitive == R3D_POINTS ? GL_POINTS : GL_TRIANGLES;
}

static void bind_texture(int unit, GLenum target, GLuint name)
{
    glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    glBindTexture(target, name);
}

/* The uniforms of a GL command. */
static void gl_fill_uniforms(const frame_t *o, const command *c, gl_uniforms *u)
{
    const r3d_glstate *s = &o->glstates[c->glstate];
    memset(u, 0, sizeof *u);
    u->frame[0] = (float)o->width;
    u->frame[1] = (float)o->height;
    u->psize = s->point_size > 0 ? s->point_size : 1;
    u->clips = s->clips;
    u->mode = s->mode;
    u->two_side = s->two_side;
    u->color_sum = s->color_sum;
    u->fog = s->fog;
    u->fog_start = s->fog_start;
    u->fog_end = s->fog_end;
    u->fog_density = s->fog_density;
    memcpy(u->fog_color, s->fog_color, sizeof u->fog_color);
    u->alpha_func = s->alpha_func;
    u->alpha_ref = s->alpha_ref;
    u->stipple = s->stipple;
    u->point_smooth = s->point_smooth && c->primitive == R3D_POINTS;
    if (gl_copies(s))
        u->logic = (s->logic_op & 31) | (s->index_masked ? 0x10000 | s->index_mask << 8 : 0);
    if (s->stipple)
        memcpy(u->stipple_bits, s->stipple_bits, sizeof u->stipple_bits);
    for (int k = 0; k < R3D_GL_UNITS; k++) {
        const r3d_glunit *t = &s->unit[k];
        const texture_t *tex = t->texture > 0 && t->texture < MAX_TEXTURES && textures[t->texture].name
                                   ? &textures[t->texture]
                                   : NULL;
        u->dims[k] = tex ? (tex->target == GL_TEXTURE_3D ? 3 : 2) : 0;
        u->base[k] = t->base;
        u->env[k] = t->env;
        memcpy(u->env_color[k], t->env_color, sizeof u->env_color[k]);
        u->comb_rgb[k] = t->combine_rgb;
        u->comb_alpha[k] = t->combine_alpha;
        for (int i = 0; i < 3; i++) {
            u->src_rgb[k][i] = t->src_rgb[i];
            u->src_alpha[k][i] = t->src_alpha[i];
            u->op_rgb[k][i] = t->op_rgb[i];
            u->op_alpha[k][i] = t->op_alpha[i];
        }
        u->comb_scale[k][0] = t->rgb_scale;
        u->comb_scale[k][1] = t->alpha_scale;
    }
}

static void rave_fill_uniforms(const frame_t *o, const command *c, uniforms *u)
{
    const r3d_state *s = &c->s;
    memset(u, 0, sizeof *u);
    u->view[0] = (float)o->width;
    u->view[1] = (float)o->height;
    if (c->kind == CMD_CLEAR)
        return;
    bool t = s->texture > 0 && s->texture < MAX_TEXTURES && textures[s->texture].name;
    u->size = s->size > 0 ? s->size : 1;
    u->textured = t;
    u->op = s->texop;
    u->fog = s->fog >= R3D_FOG_ALPHA && s->fog <= R3D_FOG_EXP2 ? s->fog : 0;
    u->fog_start = s->fog_start;
    u->fog_end = s->fog_end;
    u->fog_density = s->fog_density;
    memcpy(u->fog_color, s->fog_rgb, sizeof s->fog_rgb);
    u->fog_color[3] = 1;
    u->alpha_test = s->alpha_test > R3D_ALPHA_NONE && s->alpha_test < R3D_ALPHA_TRUE ? s->alpha_test : 0;
    u->alpha_ref = s->alpha_ref;
    /* A blended fragment that adds nothing leaves the depth as it was too
     * (Tomb Raider's overlapping glyphs, at one depth). */
    u->blend = s->blend == R3D_BLEND_PREMULTIPLY || s->blend == R3D_BLEND_INTERPOLATE ? s->blend : 0;
}

/* A GL draw (part of a command: first and count). */
static void encode_gl(frame_t *o, const command *c, int first, int count)
{
    const r3d_glstate *s = &o->glstates[c->glstate];
    if (c->primitive == R3D_TRIANGLES && s->cull == 3)
        return;
    int W = o->width, H = o->height;
    if (s->scissor) {
        int x0 = s->sx < 0 ? 0 : s->sx, y0 = s->sy < 0 ? 0 : s->sy;
        int x1 = s->sx + s->sw > W ? W : s->sx + s->sw, y1 = s->sy + s->sh > H ? H : s->sy + s->sh;
        if (x1 <= x0 || y1 <= y0)
            return;
        glEnable(GL_SCISSOR_TEST);
        glScissor(x0, H - y1, x1 - x0, y1 - y0);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    glViewport(s->vx, H - s->vy - s->vh, s->vw, s->vh);
    glDepthRange(s->near, s->far);
    bool copy = gl_copies(s);
    glUseProgram(copy ? gl_copy_prog : gl_prog);
    glBindVertexArray(gl_vao);
    glColorMask((s->color_mask & 1) != 0, (s->color_mask & 2) != 0, (s->color_mask & 4) != 0,
                (s->color_mask & 8) != 0);
    if (s->logic_op && !copy) {
        glDisable(GL_BLEND);
        glEnable(GL_COLOR_LOGIC_OP);
        glLogicOp(GL_CLEAR + (GLenum)((s->logic_op & 31) - 1));
    } else {
        glDisable(GL_COLOR_LOGIC_OP);
        if (s->blend && !copy) {
            glEnable(GL_BLEND);
            glBlendFunc(gl_factor(s->blend_src), gl_factor(s->blend_dst));
            glBlendEquation(gl_equation(s->blend_eq));
            glBlendColor(s->blend_color[0], s->blend_color[1], s->blend_color[2], s->blend_color[3]);
        } else {
            glDisable(GL_BLEND);
        }
    }
    /* No depth test: neither tested nor written, as OpenGL has it. */
    if (s->depth_test) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_NEVER + (GLenum)(s->depth_func & 7));
        glDepthMask(s->depth_write != 0);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    if (o->stencil && s->stencil_test) {
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_NEVER + (GLenum)(s->stencil_func & 7), s->stencil_ref, s->stencil_mask);
        glStencilOp(gl_stencil_op(s->stencil_ops[0]), gl_stencil_op(s->stencil_ops[1]),
                    gl_stencil_op(s->stencil_ops[2]));
        glStencilMask(s->stencil_write);
    } else {
        glDisable(GL_STENCIL_TEST);
    }
    if (s->cull == 1 || s->cull == 2) {
        glEnable(GL_CULL_FACE);
        glCullFace(s->cull == 1 ? GL_FRONT : GL_BACK);
    } else {
        glDisable(GL_CULL_FACE);
    }
    /* y turned over turns the winding over too */
    glFrontFace(s->front_ccw ? GL_CW : GL_CCW);
    if (s->offset) {
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(s->offset_factor, s->offset_units);
    } else {
        glDisable(GL_POLYGON_OFFSET_FILL);
    }
    for (int k = 0; k < R3D_GL_CLIPS; k++)
        glEnable(GL_CLIP_DISTANCE0 + (GLenum)k);
    for (int k = 0; k < R3D_GL_UNITS; k++) {
        const r3d_glunit *t = &s->unit[k];
        const texture_t *tex = t->texture > 0 && t->texture < MAX_TEXTURES && textures[t->texture].name
                                   ? &textures[t->texture]
                                   : NULL;
        bool three = tex && tex->target == GL_TEXTURE_3D;
        bind_texture(k, GL_TEXTURE_2D, tex && !three ? tex->name : white);
        bind_texture(2 + k, GL_TEXTURE_3D, three ? tex->name : white3d);
        GLuint sm = gl_sampler(t);
        glBindSampler((GLuint)k, sm);
        glBindSampler((GLuint)(2 + k), sm);
    }
    if (copy) {
        bind_texture(4, GL_TEXTURE_2D, o->dstcopy ? o->dstcopy : white);
        glBindSampler(4, 0);
    }
    glDrawArrays(primitive_mode(c->primitive), first, count);
}

static void encode_draw(frame_t *o, const command *c)
{
    const r3d_state *s = &c->s;
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, o->width, o->height);
    glDepthRange(0, 1);
    glUseProgram(rave_prog);
    glBindVertexArray(rave_vao);
    glColorMask(1, 1, 1, 1);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_POLYGON_OFFSET_FILL);
    for (int k = 0; k < R3D_GL_CLIPS; k++)
        glDisable(GL_CLIP_DISTANCE0 + (GLenum)k);
    switch (s->blend) {
    case R3D_BLEND_PREMULTIPLY:
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        break;
    case R3D_BLEND_INTERPOLATE:
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        break;
    case R3D_BLEND_GL: {
        /* RAVE's OpenGL factors: GL_ZERO, GL_ONE, 0x300-0x308 */
        int src = s->blend_src, dst = s->blend_dst;
        bool src_ok = src == 0 || src == 1 || (src >= 0x300 && src <= 0x308);
        bool dst_ok = dst == 0 || dst == 1 || (dst >= 0x300 && dst <= 0x308);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(src_ok ? (GLenum)src : GL_ONE, dst_ok ? (GLenum)dst : GL_ZERO);
        break;
    }
    default:
        glDisable(GL_BLEND);
        break;
    }
    static const GLenum fns[9] = { GL_ALWAYS, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER,
                                   GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS, GL_NEVER };
    int zf = s->zfunc >= 0 && s->zfunc < 9 ? s->zfunc : R3D_Z_LT;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(fns[zf]);
    /* kQAZFunction_None neither tests nor writes. */
    glDepthMask(s->zwrite && zf != R3D_Z_NONE);
    glFrontFace(GL_CCW);
    bool t = s->texture > 0 && s->texture < MAX_TEXTURES && textures[s->texture].name;
    bind_texture(0, GL_TEXTURE_2D, t ? textures[s->texture].name : white);
    glBindSampler(0, rave_samplers[s->linear ? 1 : 0][s->clamp_u ? 1 : 0][s->clamp_v ? 1 : 0]);
    glDrawArrays(primitive_mode(c->primitive), c->first, c->count);
}

static void encode_clear(frame_t *o, const command *c)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(c->x0, c->y0, c->x1 - c->x0, c->y1 - c->y0);
    GLbitfield mask = 0;
    if (c->color) {
        glColorMask(1, 1, 1, 1);
        glClearColor(((c->argb >> 16) & 0xFF) / 255.0f, ((c->argb >> 8) & 0xFF) / 255.0f, (c->argb & 0xFF) / 255.0f,
                     (c->argb >> 24) / 255.0f);
        mask |= GL_COLOR_BUFFER_BIT;
    }
    if (c->depth) {
        glDepthMask(GL_TRUE);
        glClearDepth(c->z);
        mask |= GL_DEPTH_BUFFER_BIT;
    }
    (void)o;
    glClear(mask);
}

/* ---- The colour buffer read from a copy ----
 *
 * A draw with an index mask (or, with glLogicOp turned off, a logical
 * operation) reads the colour buffer as a copy made before it.  A
 * primitive reads what the ones before it wrote, its own draw's too, so
 * the copy is made again before a primitive whose pixels were drawn since
 * the last one; draws that read apart from what was drawn since share it.
 * Only the rectangle its draws read is copied.  (r3d_metal.m's, as it is.) */

static bool rect_empty(irect r) { return r.x0 >= r.x1 || r.y0 >= r.y1; }

static irect rect_union(irect a, irect b)
{
    if (rect_empty(a))
        return b;
    if (rect_empty(b))
        return a;
    return (irect){ a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1,
                    a.y1 > b.y1 ? a.y1 : b.y1 };
}

static irect rect_meet(irect a, irect b)
{
    return (irect){ a.x0 > b.x0 ? a.x0 : b.x0, a.y0 > b.y0 ? a.y0 : b.y0, a.x1 < b.x1 ? a.x1 : b.x1,
                    a.y1 < b.y1 ? a.y1 : b.y1 };
}

/* What a GL draw can write: the frame, within the scissor box. */
static irect gl_bounds(const frame_t *o, const r3d_glstate *s)
{
    irect r = { 0, 0, o->width, o->height };
    if (s->scissor)
        r = rect_meet(r, (irect){ s->sx, o->height - (s->sy + s->sh), s->sx + s->sw, o->height - s->sy });
    return r;
}

/* The pixels a primitive (n vertices, in clip space) can touch: its
 * vertices' box in the window and a pixel more, a point's half size
 * more; its viewport if a vertex is behind the eye. */
static irect gl_prim_rect(const frame_t *o, const r3d_glstate *s, int primitive, const r3d_glvertex *v, int n)
{
    float W = (float)o->width, H = (float)o->height;
    float pad = 1;
    if (primitive == R3D_POINTS)
        pad += (s->point_size > 0 ? s->point_size : 1) * 0.5f;
    float x0 = W, y0 = H, x1 = 0, y1 = 0;
    for (int i = 0; i < n; i++) {
        float w = v[i].pos[3];
        float x = s->vx + (v[i].pos[0] / w + 1) * 0.5f * s->vw;
        float y = H - (s->vy + (v[i].pos[1] / w + 1) * 0.5f * s->vh);
        if (!(w > 0) || !isfinite(x) || !isfinite(y)) {
            x0 = (float)s->vx, x1 = (float)(s->vx + s->vw);
            y0 = H - (float)(s->vy + s->vh), y1 = H - (float)s->vy;
            pad = 0;
            break;
        }
        x0 = fminf(x0, x), x1 = fmaxf(x1, x);
        y0 = fminf(y0, y), y1 = fmaxf(y1, y);
    }
    x0 = fmaxf(x0 - pad, 0), y0 = fmaxf(y0 - pad, 0);
    x1 = fminf(x1 + pad, W), y1 = fminf(y1 + pad, H);
    irect r = { (int)floorf(x0), (int)floorf(y0), (int)ceilf(x1), (int)ceilf(y1) };
    return rect_meet(r, gl_bounds(o, s));
}

/* Where the frame's commands need the colour buffer copied; their count. */
static int plan_copies(frame_t *o)
{
    o->ncopies = 0;
    const irect full = { 0, 0, o->width, o->height }, none = { 0, 0, 0, 0 };
    irect drawn = none; /* since the last copy */
    for (int i = 0; i < o->ncmds; i++) {
        const command *c = &o->cmds[i];
        if (c->kind == CMD_CLEAR) {
            drawn = rect_union(drawn, (irect){ c->x0, c->y0, c->x1, c->y1 });
            continue;
        }
        if (c->kind == CMD_DRAW) {
            drawn = full;
            continue;
        }
        const r3d_glstate *s = &o->glstates[c->glstate];
        if (!gl_copies(s)) {
            if (s->color_mask & 15)
                drawn = rect_union(drawn, gl_bounds(o, s));
            continue;
        }
        int per = c->primitive == R3D_TRIANGLES ? 3 : c->primitive == R3D_LINES ? 2 : 1;
        for (int k = 0; k + per <= c->count; k += per) {
            irect r = gl_prim_rect(o, s, c->primitive, o->glverts + c->first + k, per);
            if (rect_empty(r))
                continue;
            if (!o->ncopies || !rect_empty(rect_meet(r, drawn))) {
                if (o->ncopies == o->capcopies) {
                    int cap = o->capcopies ? o->capcopies * 2 : 16;
                    struct copy_point *n = bb_host_realloc(o->copies, (size_t)cap * sizeof *n);
                    if (!n)
                        return o->ncopies;
                    o->copies = n;
                    o->capcopies = cap;
                }
                o->copies[o->ncopies++] = (struct copy_point){ i, k, r };
                drawn = none;
            } else {
                struct copy_point *p = &o->copies[o->ncopies - 1];
                p->r = rect_union(p->r, r);
            }
            drawn = rect_union(drawn, r);
        }
    }
    return o->ncopies;
}

/* The rectangle of the colour buffer copied for the draws after to read
 * (the rows as stored: top first). */
static void copy_colour(frame_t *o, irect r)
{
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, o->dstcopy);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, r.x0, r.y0, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
}

/* The depth (and stencil) replaced by bytes: with a stencil, the two are
 * one texture, read and written together so that one keeps the other. */
static void write_depth_stencil(frame_t *o, const float *depth, const uint8_t *stencil)
{
    size_t n = (size_t)o->width * (size_t)o->height;
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, o->depth);
    if (!o->stencil) {
        if (depth)
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, o->width, o->height, GL_DEPTH_COMPONENT, GL_FLOAT, depth);
        return;
    }
    uint32_t *packed = bb_host_realloc(NULL, n * 8);
    if (!packed)
        return;
    glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, packed);
    for (size_t i = 0; i < n; i++) {
        if (depth)
            memcpy(&packed[2 * i], &depth[i], 4);
        if (stencil)
            packed[2 * i + 1] = stencil[i];
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, o->width, o->height, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV,
                    packed);
    bb_host_free(packed);
}

/* The frame's commands drawn; the colour (and depth) read back if asked.
 * keep: more of the frame follows.  late: the colour read into a late
 * buffer of its own, for r3dh_collect.  Under enter(). */
static void run(frame_t *o, bool keep, uint32_t *pixels, float *depth_out, bool late)
{
    if (late && o->nlate == R3D_LATE_FRAMES) { /* bounded: the oldest let go of */
        o->late_first = (o->late_first + 1) % R3D_LATE_FRAMES;
        o->nlate--;
    }
    int W = o->width, H = o->height;
    size_t n = (size_t)W * (size_t)H;
    uint32_t *to = pixels;
    if (late) {
        int k = (o->late_first + o->nlate) % R3D_LATE_FRAMES;
        if (!o->late[k])
            o->late[k] = bb_host_realloc(NULL, n * 4);
        to = o->late[k];
        if (!to)
            late = false, to = pixels;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_COLOR_LOGIC_OP);
    if (o->color_src == SRC_BUFFER) {
        glActiveTexture(GL_TEXTURE5);
        glBindTexture(GL_TEXTURE_2D, o->color);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, o->readback);
    }
    if (o->depth_src == SRC_BUFFER)
        write_depth_stencil(o, o->depthback, NULL);
    GLbitfield clear = 0;
    if (o->color_src == SRC_CLEAR) {
        uint32_t a = o->clear_argb;
        glColorMask(1, 1, 1, 1);
        glClearColor(((a >> 16) & 0xFF) / 255.0f, ((a >> 8) & 0xFF) / 255.0f, (a & 0xFF) / 255.0f, (a >> 24) / 255.0f);
        clear |= GL_COLOR_BUFFER_BIT;
    }
    if (o->depth_src == SRC_CLEAR) {
        glDepthMask(GL_TRUE);
        glClearDepth(o->clear_z);
        clear |= GL_DEPTH_BUFFER_BIT;
        if (o->stencil) {
            glStencilMask(0xFF);
            glClearStencil(0);
            clear |= GL_STENCIL_BUFFER_BIT;
        }
    }
    if (clear)
        glClear(clear);
    int ncopies = plan_copies(o);
    if (ncopies && !o->dstcopy) {
        glGenTextures(1, &o->dstcopy);
        glActiveTexture(GL_TEXTURE4);
        glBindTexture(GL_TEXTURE_2D, o->dstcopy);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    }
    /* The vertices and every command's uniforms, sent at once. */
    if (o->nverts) {
        glBindBuffer(GL_ARRAY_BUFFER, rave_vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)o->nverts * sizeof(r3d_vertex)), o->verts, GL_STREAM_DRAW);
    }
    if (o->nglverts) {
        glBindBuffer(GL_ARRAY_BUFFER, gl_vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)o->nglverts * sizeof(r3d_glvertex)), o->glverts,
                     GL_STREAM_DRAW);
    }
    size_t stride = (sizeof(gl_uniforms) + (size_t)ubo_align - 1) / (size_t)ubo_align * (size_t)ubo_align;
    if (o->ncmds) {
        size_t need = stride * (size_t)o->ncmds;
        if (need > ubo_cap) {
            uint8_t *nb = bb_host_realloc(ubo_data, need);
            if (!nb)
                goto read;
            ubo_data = nb;
            ubo_cap = need;
        }
        for (int i = 0; i < o->ncmds; i++) {
            const command *c = &o->cmds[i];
            if (c->kind == CMD_GL)
                gl_fill_uniforms(o, c, (gl_uniforms *)(ubo_data + stride * (size_t)i));
            else
                rave_fill_uniforms(o, c, (uniforms *)(ubo_data + stride * (size_t)i));
        }
        glBindBuffer(GL_UNIFORM_BUFFER, ubo);
        glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)need, ubo_data, GL_STREAM_DRAW);
    }
    int next_copy = 0;
    for (int i = 0; i < o->ncmds; i++) {
        const command *c = &o->cmds[i];
        if (c->kind == CMD_CLEAR) {
            encode_clear(o, c);
            continue;
        }
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, ubo, (GLintptr)(stride * (size_t)i),
                          c->kind == CMD_GL ? (GLsizeiptr)sizeof(gl_uniforms) : (GLsizeiptr)sizeof(uniforms));
        if (c->kind == CMD_GL) {
            /* drawn in parts, the colour buffer copied before each */
            int done = 0;
            for (; next_copy < ncopies && o->copies[next_copy].cmd == i; next_copy++) {
                int at = o->copies[next_copy].vert;
                if (at > done)
                    encode_gl(o, c, c->first + done, at - done);
                copy_colour(o, o->copies[next_copy].r);
                done = at;
            }
            if (c->count - done > 0)
                encode_gl(o, c, c->first + done, c->count - done);
            continue;
        }
        encode_draw(o, c);
    }
read:
    glDisable(GL_SCISSOR_TEST);
    if (to)
        glReadPixels(0, 0, W, H, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, to);
    if (depth_out)
        glReadPixels(0, 0, W, H, GL_DEPTH_COMPONENT, GL_FLOAT, depth_out);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (late)
        o->nlate++;
    o->nverts = o->ncmds = o->nglverts = o->nglstates = 0;
    if (keep)
        o->color_src = o->depth_src = SRC_TEXTURE;
}

void r3dh_end(int slot, uint32_t *pixels)
{
    enter();
    frame_t *o = frame(slot);
    if (o)
        run(o, false, pixels, NULL, false);
    leave();
}

void r3dh_end_late(int slot)
{
    enter();
    frame_t *o = frame(slot);
    if (o)
        run(o, false, NULL, NULL, true);
    leave();
}

void r3dh_flush_late(int slot)
{
    enter();
    frame_t *o = frame(slot);
    if (o)
        run(o, true, NULL, NULL, true);
    leave();
}

/* ---- Frames shown on the GPU ----
 *
 * A frame for the screen, where the GTK host's presenter draws in a context
 * of the same EGL display (present_gl_3d_display; follow_host moves ours
 * there), is not read back: its colour is copied on the GPU into one of
 * two buffers of its own, taken in turn, each an EGLImage the presenter's
 * context draws from (present_gl_3d_show), with a fence after the copy for
 * it to wait on.  Before a buffer is copied into again, the presenter's
 * reads of it are waited for (present_gl_3d_wait).  It is read back only
 * when the guest's memory wants it (r3dh_shown_read). */

bool r3dh_can_show(void)
{
    pthread_mutex_lock(&lock);
    bool ok = available > 0 && can_show && display != EGL_NO_DISPLAY && present_gl_3d_display() == display;
    pthread_mutex_unlock(&lock);
    return ok;
}

/* Under enter(): o's buffer k made, with its image (false if it can't be). */
static bool shown_buffer(frame_t *o, int k)
{
    if (o->image[k])
        return true;
    if (!o->shown_tex[k]) {
        glGenTextures(1, &o->shown_tex[k]);
        glBindTexture(GL_TEXTURE_2D, o->shown_tex[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, o->width, o->height, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, 0);
        glGenFramebuffers(1, &o->shown_fbo[k]);
        glBindFramebuffer(GL_FRAMEBUFFER, o->shown_fbo[k]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, o->shown_tex[k], 0);
        GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (st != GL_FRAMEBUFFER_COMPLETE)
            return false;
    }
    /* (Mesa wants the texture's storage there before an image is made of it.) */
    glFlush();
    static const EGLint attrs[] = { EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_NONE };
    o->image[k] = create_image(display, context, EGL_GL_TEXTURE_2D_KHR, (EGLClientBuffer)(uintptr_t)o->shown_tex[k],
                               attrs);
    if (o->image[k] == EGL_NO_IMAGE_KHR) {
        o->image[k] = NULL;
        if (getenv("BLUEBOX_DEBUG_HOST"))
            fprintf(stderr, "r3d_gl: a frame's colour as an EGLImage: EGL error 0x%x (read back instead)\n",
                    eglGetError());
        return false;
    }
    return true;
}

int r3dh_end_shown(int slot, bool keep, const present_3d_place *p, const uint8_t *mask, int depth, int *ring)
{
    enter();
    frame_t *o = frame(slot);
    bool ok = o && available > 0 && can_show && present_gl_3d_display() == display;
    int k = o && o->last == 0 ? 1 : 0, r = -1;
    if (ok)
        ok = shown_buffer(o, k);
    if (ok) {
        present_gl_3d_wait(slot, k); /* the presenter's reads of what k had, done */
        run(o, keep, NULL, NULL, false);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, o->fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, o->shown_fbo[k]);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, 0, o->width, o->height, 0, 0, o->width, o->height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (o->ready[k])
            destroy_sync(display, o->ready[k]);
        o->ready[k] = create_sync(display, EGL_SYNC_FENCE_KHR, NULL);
        if (o->ready[k] == EGL_NO_SYNC_KHR)
            o->ready[k] = NULL;
        glFlush(); /* (another context waits for the fence only once it is flushed) */
        o->last = k;
        *ring = k;
        r = present_gl_3d_show(slot, k, o->image[k], o->ready[k], p, mask, depth) ? 1 : 0;
    }
    leave();
    return r;
}

void r3dh_shown_hide(int slot) { present_gl_3d_hide(slot); }

void r3dh_shown_read(int slot, int ring, uint32_t *pixels)
{
    enter();
    frame_t *o = frame(slot);
    if (o && ring >= 0 && ring < 2 && o->shown_fbo[ring]) {
        glBindFramebuffer(GL_FRAMEBUFFER, o->shown_fbo[ring]);
        glReadPixels(0, 0, o->width, o->height, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    leave();
}

void r3dh_read_stencil(int slot, uint8_t *stencil)
{
    enter();
    frame_t *o = frame(slot);
    if (o && !o->stencil) {
        memset(stencil, 0, (size_t)o->width * (size_t)o->height);
    } else if (o) {
        run(o, true, NULL, NULL, false);
        glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
        glReadPixels(0, 0, o->width, o->height, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, stencil);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    leave();
}

/* The stencil replaced: what was drawn before drawn first (and the buffers
 * cleared, if nothing had been), then the bytes written. */
void r3dh_write_stencil(int slot, const uint8_t *stencil)
{
    enter();
    frame_t *o = frame(slot);
    if (o && o->stencil) {
        if (o->ncmds || o->depth_src != SRC_TEXTURE || o->color_src != SRC_TEXTURE)
            run(o, true, NULL, NULL, false);
        write_depth_stencil(o, NULL, stencil);
    }
    leave();
}

const uint32_t *r3dh_collect(int slot)
{
    pthread_mutex_lock(&lock);
    frame_t *o = frame(slot);
    const uint32_t *p = NULL;
    if (o && o->nlate) {
        int k = o->late_first;
        o->late_first = (k + 1) % R3D_LATE_FRAMES;
        o->nlate--;
        p = o->late[k];
    }
    pthread_mutex_unlock(&lock);
    return p;
}

void r3dh_read(int slot, uint32_t *pixels, float *depth)
{
    enter();
    frame_t *o = frame(slot);
    if (o)
        run(o, true, pixels, depth, false);
    leave();
}

void r3dh_write(int slot, const uint32_t *pixels, const float *depth)
{
    enter();
    frame_t *o = frame(slot);
    if (o) {
        if (o->ncmds) /* what was drawn before stays before */
            run(o, true, NULL, NULL, false);
        size_t n = (size_t)o->width * (size_t)o->height * 4;
        if (pixels) {
            memcpy(o->readback, pixels, n);
            o->color_src = SRC_BUFFER;
        }
        if (depth) {
            memcpy(o->depthback, depth, n);
            o->depth_src = SRC_BUFFER;
        }
    }
    leave();
}

/* Frames with draws not yet drawn that use texture slot: drawn now, so
 * that what they drew with is what they get (before it changes or goes). */
static void flush_users(int slot)
{
    for (int i = 0; i < MAX_FRAMES; i++) {
        frame_t *o = frames[i];
        if (!o || !o->ncmds)
            continue;
        bool uses = false;
        for (int k = 0; k < o->ncmds && !uses; k++) {
            const command *c = &o->cmds[k];
            if (c->kind == CMD_DRAW)
                uses = c->s.texture == slot;
            else if (c->kind == CMD_GL)
                for (int u = 0; u < R3D_GL_UNITS; u++)
                    uses = uses || o->glstates[c->glstate].unit[u].texture == slot;
        }
        if (uses)
            run(o, true, NULL, NULL, false);
    }
}

static void texture_free(int slot)
{
    if (textures[slot].name) {
        flush_users(slot);
        glDeleteTextures(1, &textures[slot].name);
    }
    memset(&textures[slot], 0, sizeof textures[slot]);
}

bool r3dh_texture_make(int slot, int width, int height, const uint32_t *pixels, bool mipmap)
{
    if (slot <= 0 || slot >= MAX_TEXTURES || width <= 0 || height <= 0 || !r3dh_available())
        return false;
    enter();
    texture_free(slot);
    follow_host();
    texture_t *t = &textures[slot];
    glGenTextures(1, &t->name);
    t->target = GL_TEXTURE_2D;
    t->width = width, t->height = height, t->depth = 1, t->levels = 1;
    bind_texture(5, GL_TEXTURE_2D, t->name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
    if (mipmap) {
        glGenerateMipmap(GL_TEXTURE_2D);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    }
    leave();
    return true;
}

void r3dh_texture_drop(int slot)
{
    if (slot <= 0 || slot >= MAX_TEXTURES || !textures[slot].name)
        return;
    enter();
    texture_free(slot);
    leave();
}

bool r3dh_texture_make_gl(int slot, int dims, int width, int height, int depth, int levels)
{
    if (slot <= 0 || slot >= MAX_TEXTURES || width <= 0 || height <= 0 || !r3dh_available())
        return false;
    if (dims != 3)
        depth = 1;
    if (depth <= 0)
        return false;
    if (levels < 1)
        levels = 1;
    enter();
    texture_free(slot);
    follow_host();
    texture_t *t = &textures[slot];
    glGenTextures(1, &t->name);
    t->target = dims == 3 ? GL_TEXTURE_3D : GL_TEXTURE_2D;
    t->width = width, t->height = height, t->depth = depth, t->levels = levels;
    bind_texture(5, t->target, t->name);
    for (int l = 0; l < levels; l++) {
        int w = width >> l, h = height >> l, d = depth >> l;
        w = w ? w : 1, h = h ? h : 1, d = d ? d : 1;
        if (dims == 3)
            glTexImage3D(GL_TEXTURE_3D, l, GL_RGBA8, w, h, d, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
        else
            glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
    }
    glTexParameteri(t->target, GL_TEXTURE_MAX_LEVEL, levels - 1);
    leave();
    return true;
}

void r3dh_texture_upload(int slot, int level, int x, int y, int z, int width, int height, int depth,
                         const uint32_t *pixels)
{
    if (!r3dh_texture_live(slot))
        return;
    texture_t *t = &textures[slot];
    if (level < 0 || level >= t->levels)
        return;
    int lw = t->width >> level, lh = t->height >> level, ld = t->target == GL_TEXTURE_3D ? t->depth >> level : 1;
    lw = lw ? lw : 1, lh = lh ? lh : 1, ld = ld ? ld : 1;
    if (x < 0 || y < 0 || z < 0 || width <= 0 || height <= 0 || depth <= 0 || x + width > lw || y + height > lh ||
        z + depth > ld)
        return;
    enter();
    flush_users(slot);
    bind_texture(5, t->target, t->name);
    if (t->target == GL_TEXTURE_3D)
        glTexSubImage3D(GL_TEXTURE_3D, level, x, y, z, width, height, depth, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                        pixels);
    else
        glTexSubImage2D(GL_TEXTURE_2D, level, x, y, width, height, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
    leave();
}

bool r3dh_texture_live(int slot) { return slot > 0 && slot < MAX_TEXTURES && textures[slot].name != 0; }

/* Level 0's pixels (a 3D texture's first slice). */
void r3dh_texture_read(int slot, uint32_t *pixels)
{
    if (!r3dh_texture_live(slot))
        return;
    texture_t *t = &textures[slot];
    enter();
    bind_texture(5, t->target, t->name);
    if (t->target == GL_TEXTURE_3D) {
        size_t slice = (size_t)t->width * (size_t)t->height;
        uint32_t *all = bb_host_realloc(NULL, slice * (size_t)t->depth * 4);
        if (all) {
            glGetTexImage(GL_TEXTURE_3D, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, all);
            memcpy(pixels, all, slice * 4);
            bb_host_free(all);
        }
    } else {
        glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
    }
    leave();
}

void r3dh_drop_all(void)
{
    if (available <= 0)
        return;
    enter();
    for (int i = 0; i < MAX_FRAMES; i++) {
        frame_free(frames[i]);
        frames[i] = NULL;
    }
    for (int i = 0; i < MAX_TEXTURES; i++) {
        if (textures[i].name)
            glDeleteTextures(1, &textures[i].name);
        memset(&textures[i], 0, sizeof textures[i]);
    }
    leave();
}
#endif
