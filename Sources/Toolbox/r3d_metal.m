/*
 * r3d.h's host side on Metal (macOS), by the slots r3d.c gives its frames
 * and textures: a frame is a render target and a depth texture
 * of its size, private to the GPU, with a shared buffer the colours come
 * back through.  A frame's draws are kept until r3d_end, then encoded in
 * one command buffer: a pass per clear, the vertices in one buffer, a
 * pipeline per blend mode and depth and sampler states as the draws ask.
 * Metal renders offscreen without a window or a window server, so the
 * headless runs and the tests draw as the windowed ones do.
 */
#ifdef __APPLE__
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "r3d.h"

#if !__has_feature(objc_arc)
#error "r3d_metal.m needs ARC"
#endif

static const char *shader_source =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct VIn { packed_float4 p; packed_float4 c; packed_float4 t; packed_float4 s; float f; };\n"
    "struct VOut { float4 pos [[position]]; float4 c; float2 uv; float3 kd; float3 ks; float fog;\n"
    "              float size [[point_size]]; };\n"
    "struct U { float2 view; float size; int textured; int op; int fog; float fog_start, fog_end, fog_density;\n"
    "           int alpha_test; float alpha_ref; int blend; float4 fog_color; };\n"
    "vertex VOut vs(uint i [[vertex_id]], const device VIn *v [[buffer(0)]], constant U &u [[buffer(1)]]) {\n"
    "  VIn a = v[i]; VOut o;\n"
    "  float4 p = float4(a.p);\n"
    "  float w = p.w > 0 ? 1.0 / p.w : 1.0;\n"
    "  float x = p.x * 2.0 / u.view.x - 1.0, y = 1.0 - p.y * 2.0 / u.view.y;\n"
    "  o.pos = float4(x * w, y * w, clamp(p.z, 0.0, 1.0) * w, w);\n"
    "  float4 t = float4(a.t), s = float4(a.s);\n"
    "  o.c = float4(a.c); o.uv = t.xy; o.kd = float3(t.z, t.w, s.x); o.ks = s.yzw; o.fog = a.f; o.size = u.size;\n"
    "  return o;\n"
    "}\n"
    "fragment float4 fs(VOut i [[stage_in]], constant U &u [[buffer(1)]], texture2d<float> tx [[texture(0)]],\n"
    "                   sampler sm [[sampler(0)]]) {\n"
    "  float4 c = i.c;\n"
    "  if (u.textured) {\n"
    "    float4 t = tx.sample(sm, i.uv);\n"
    "    float3 rgb;\n"
    "    if (u.op & 4) rgb = mix(i.c.rgb, t.rgb, t.a);\n"
    "    else rgb = ((u.op & 1) ? t.rgb * i.kd : t.rgb) + ((u.op & 2) ? i.ks : float3(0.0));\n"
    "    c = float4(clamp(rgb, 0.0, 1.0), (u.op & 4) ? i.c.a : t.a * i.c.a);\n"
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
    "  if (!pass) discard_fragment();\n"
    "  if (c.a <= 0.0 && (u.blend == 2 || (u.blend == 1 && all(c.rgb <= 0.0)))) discard_fragment();\n"
    "  if (u.fog) {\n"
    "    float f = 1.0, d = i.fog;\n"
    "    if (u.fog == 1) f = i.c.a;\n"
    "    else if (u.fog == 2) f = u.fog_end != u.fog_start ? (u.fog_end - d) / (u.fog_end - u.fog_start) : 1.0;\n"
    "    else if (u.fog == 3) f = exp(-u.fog_density * d);\n"
    "    else if (u.fog == 4) f = exp(-(u.fog_density * d) * (u.fog_density * d));\n"
    "    c.rgb = mix(u.fog_color.rgb, c.rgb, clamp(f, 0.0, 1.0));\n"
    "  }\n"
    "  return c;\n"
    "}\n"
    /* OpenGL's (r3d_gl_draw) */
    "struct GV { float pos[4]; float col[4]; float bcol[4]; float spec[4]; float bspec[4]; float t0[4]; float t1[4];\n"
    "            float clip[6]; };\n"
    "struct GOut { float4 pos [[position]]; float4 col; float4 bcol; float4 spec; float4 bspec; float4 t0; float4 t1;\n"
    "              float clip [[clip_distance]] [6]; float psize [[point_size]]; };\n"
    "struct GIn { float4 pos [[position]]; float4 col; float4 bcol; float4 spec; float4 bspec; float4 t0; float4 t1; };\n"
    "struct GU { float2 frame; float psize; int clips; int mode; int two_side; int color_sum; int fog;\n"
    "            float fog_start; float fog_end; float fog_density; int alpha_func; float alpha_ref; int stipple;\n"
    "            int point_smooth; int logic; float4 fog_color; int4 dims; int4 base; int4 env; float4 env0; float4 env1;\n"
    "            uint stipple_bits[32];\n"
    "            int4 comb_rgb; int4 comb_alpha; int4 src_rgb[2]; int4 src_alpha[2];\n"
    "            int4 op_rgb[2]; int4 op_alpha[2]; float4 comb_scale[2]; };\n"
    "static float4 f4(const device float *a) { return float4(a[0], a[1], a[2], a[3]); }\n"
    "vertex GOut gvs(uint i [[vertex_id]], const device GV *v [[buffer(0)]], constant GU &u [[buffer(1)]]) {\n"
    "  const device GV &a = v[i]; GOut o;\n"
    "  float4 p = f4(a.pos);\n"
    "  o.pos = float4(p.x, p.y, (p.z + p.w) * 0.5, p.w);\n"
    "  o.col = f4(a.col); o.bcol = f4(a.bcol); o.spec = f4(a.spec); o.bspec = f4(a.bspec);\n"
    "  o.t0 = f4(a.t0); o.t1 = f4(a.t1);\n"
    "  for (int k = 0; k < 6; k++) o.clip[k] = k < u.clips ? a.clip[k] : 1.0;\n"
    "  o.psize = u.psize;\n"
    "  return o;\n"
    "}\n"
    /* GL 1.3's combiner (see r3d_gl.c for the same in GLSL). */
    "static float4 csrc(int s, float4 t, float4 cc, float4 prim, float4 prev) {\n"
    "  if (s == 0) return t; else if (s == 1) return cc; else if (s == 2) return prim; return prev;\n"
    "}\n"
    "static float3 coprgb(int op, float4 s) {\n"
    "  if (op == 0) return s.rgb; else if (op == 1) return float3(1.0) - s.rgb;\n"
    "  else if (op == 2) return float3(s.a); return float3(1.0 - s.a);\n"
    "}\n"
    "static float copa(int op, float4 s) { return op == 3 ? 1.0 - s.a : s.a; }\n"
    "static float4 gcombine(float4 t, float4 cc, float4 prim, float4 prev, int ui, constant GU &u) {\n"
    "  int4 sr = u.src_rgb[ui], sa = u.src_alpha[ui], orr = u.op_rgb[ui], oa = u.op_alpha[ui];\n"
    "  float3 r0 = coprgb(orr.x, csrc(sr.x, t, cc, prim, prev));\n"
    "  float3 r1 = coprgb(orr.y, csrc(sr.y, t, cc, prim, prev));\n"
    "  float3 r2 = coprgb(orr.z, csrc(sr.z, t, cc, prim, prev));\n"
    "  float a0 = copa(oa.x, csrc(sa.x, t, cc, prim, prev));\n"
    "  float a1 = copa(oa.y, csrc(sa.y, t, cc, prim, prev));\n"
    "  float a2 = copa(oa.z, csrc(sa.z, t, cc, prim, prev));\n"
    "  int fr = ui == 0 ? u.comb_rgb.x : u.comb_rgb.y;\n"
    "  int fa = ui == 0 ? u.comb_alpha.x : u.comb_alpha.y;\n"
    "  float3 rgb;\n"
    "  if (fr == 0) rgb = r0;\n"
    "  else if (fr == 1) rgb = r0 * r1;\n"
    "  else if (fr == 2) rgb = r0 + r1;\n"
    "  else if (fr == 3) rgb = r0 + r1 - 0.5;\n"
    "  else if (fr == 4) rgb = r0 * r2 + r1 * (float3(1.0) - r2);\n"
    "  else if (fr == 5) rgb = r0 - r1;\n"
    "  else rgb = float3(4.0 * dot(r0 - 0.5, r1 - 0.5));\n" /* DOT3_RGB / DOT3_RGBA */
    "  float a;\n"
    "  if (fa == 0) a = a0;\n"
    "  else if (fa == 1) a = a0 * a1;\n"
    "  else if (fa == 2) a = a0 + a1;\n"
    "  else if (fa == 3) a = a0 + a1 - 0.5;\n"
    "  else if (fa == 4) a = a0 * a2 + a1 * (1.0 - a2);\n"
    "  else a = a0 - a1;\n"
    "  rgb *= u.comb_scale[ui].x;\n"
    "  if (fr == 7) a = rgb.r; else a *= u.comb_scale[ui].y;\n" /* DOT3_RGBA: alpha is the dot too */
    "  return clamp(float4(rgb, a), 0.0, 1.0);\n"
    "}\n"
    "static float4 genv(float4 c, float4 t, int base, int env, float4 cc, float4 prim, int ui, constant GU &u) {\n"
    "  if (env == 5) return gcombine(t, cc, prim, c, ui, u);\n"
    "  float3 rgb = c.rgb, tc = t.rgb; float a = c.a, ta = t.a, l = t.r;\n"
    "  if (env == 1) {\n" /* replace */
    "    if (base == 0) a = ta;\n"
    "    else if (base == 1) rgb = float3(l);\n"
    "    else if (base == 2) { rgb = float3(l); a = ta; }\n"
    "    else if (base == 3) { rgb = float3(l); a = l; }\n"
    "    else if (base == 4) rgb = tc;\n"
    "    else { rgb = tc; a = ta; }\n"
    "  } else if (env == 2) {\n" /* decal */
    "    if (base == 4) rgb = tc;\n"
    "    else if (base == 5) rgb = mix(c.rgb, tc, ta);\n"
    "  } else if (env == 3) {\n" /* blend */
    "    if (base == 0) a = c.a * ta;\n"
    "    else if (base == 1 || base == 2) { rgb = mix(c.rgb, cc.rgb, float3(l)); if (base == 2) a = c.a * ta; }\n"
    "    else if (base == 3) { rgb = mix(c.rgb, cc.rgb, float3(l)); a = mix(c.a, cc.a, l); }\n"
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
    "  return clamp(float4(rgb, a), 0.0, 1.0);\n"
    "}\n"
    "static float4 gfrag(GIn in, bool front, float2 pc, constant GU &u, texture2d<float> t0, texture2d<float> t1,\n"
    "                    texture3d<float> v0, texture3d<float> v1, sampler s0, sampler s1) {\n"
    "  if (u.stipple) {\n"
    "    uint x = uint(in.pos.x), y = uint(max(u.frame.y - in.pos.y, 0.0));\n"
    "    if (!((u.stipple_bits[y & 31] >> (31 - (x & 31))) & 1)) discard_fragment();\n"
    "  }\n"
    "  if (u.point_smooth && length(pc - 0.5) > 0.5) discard_fragment();\n"
    "  bool back = u.two_side && !front;\n"
    "  float4 c = back ? in.bcol : in.col;\n"
    "  float4 prim = c;\n" /* the primary colour, a combiner source */
    "  if (u.mode == 3) return c;\n"
    "  if (u.mode == 1) c = t0.sample(s0, in.t0.xy);\n"
    "  else if (u.mode == 2) { if (t0.sample(s0, in.t0.xy).a < 0.5) discard_fragment(); }\n"
    "  else {\n"
    "    if (u.dims.x) {\n"
    "      float4 t = u.dims.x == 3 ? v0.sample(s0, in.t0.xyz / in.t0.w) : t0.sample(s0, in.t0.xy / in.t0.w);\n"
    "      c = genv(c, t, u.base.x, u.env.x, u.env0, prim, 0, u);\n"
    "    }\n"
    "    if (u.dims.y) {\n"
    "      float4 t = u.dims.y == 3 ? v1.sample(s1, in.t1.xyz / in.t1.w) : t1.sample(s1, in.t1.xy / in.t1.w);\n"
    "      c = genv(c, t, u.base.y, u.env.y, u.env1, prim, 1, u);\n"
    "    }\n"
    "    if (u.color_sum) c.rgb = clamp(c.rgb + (back ? in.bspec.rgb : in.spec.rgb), 0.0, 1.0);\n"
    "  }\n"
    "  if (u.fog) {\n"
    "    float d = abs(in.spec.w), f = 1.0;\n"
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
    "  if (!pass) discard_fragment();\n"
    "  return c;\n"
    "}\n"
    "#define GFS_ARGS GIn in [[stage_in]], bool front [[front_facing]], float2 pc [[point_coord]],\\\n"
    "  constant GU &u [[buffer(1)]], texture2d<float> t0 [[texture(0)]], texture2d<float> t1 [[texture(1)]],\\\n"
    "  texture3d<float> v0 [[texture(2)]], texture3d<float> v1 [[texture(3)]], sampler s0 [[sampler(0)]],\\\n"
    "  sampler s1 [[sampler(1)]]\n"
    "fragment float4 gfs(GFS_ARGS) { return gfrag(in, front, pc, u, t0, t1, v0, v1, s0, s1); }\n";

/* OpenGL's logical operations and index masks: the fragment against the
 * colour buffer's value, read in the shader.  Both as the buffer's 8-bit
 * integers: a colour index mode frame has the index in each channel.
 * u.logic: bits 0-4 the operation (1 + from GL_CLEAR; 0 none), 8-15 the
 * index mask, bit 16 the mask on.  gfsc reads the value from a copy of
 * the colour buffer (texture 4, made before the draw: any GPU); gfsl
 * reads the buffer itself (framebuffer fetch, which only the Apple GPUs
 * have, so it is compiled only for them). */
static const char *logic_common_source =
    "static float4 glogic(float4 c, float4 dst, int logic) {\n"
    "  uint4 s = uint4(rint(saturate(c) * 255.0)), d = uint4(rint(saturate(dst) * 255.0)), r = s;\n"
    "  switch ((logic & 31) - 1) {\n"
    "  case 0: r = uint4(0); break;\n"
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
    "  case 15: r = uint4(255); break;\n"
    "  default: break;\n" /* none, or GL_COPY */
    "  }\n"
    "  if (logic & 0x10000) {\n"
    "    uint m = (uint(logic) >> 8) & 255u;\n"
    "    r.rgb = (r.rgb & m) | (d.rgb & (~m & 255u));\n"
    "  }\n"
    "  return float4(r & 255u) / 255.0;\n"
    "}\n"
    "fragment float4 gfsc(GFS_ARGS, texture2d<float> fb [[texture(4)]]) {\n"
    "  float4 c = gfrag(in, front, pc, u, t0, t1, v0, v1, s0, s1);\n"
    "  return glogic(c, fb.read(uint2(in.pos.xy)), u.logic);\n"
    "}\n";

static const char *logic_source =
    "fragment float4 gfsl(GFS_ARGS, float4 dst [[color(0)]]) {\n"
    "  return glogic(gfrag(in, front, pc, u, t0, t1, v0, v1, s0, s1), dst, u.logic);\n"
    "}\n";

/* OpenGL's uniforms, as the shader's GU. */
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
    /* The combiner, per unit (x, y): functions, each argument's source and
     * operand (x, y, z: argument 0, 1, 2), and the RGB and alpha scales. */
    int32_t comb_rgb[4], comb_alpha[4];
    int32_t src_rgb[2][4], src_alpha[2][4];
    int32_t op_rgb[2][4], op_alpha[2][4];
    float comb_scale[2][4];
} gl_uniforms;
_Static_assert(sizeof(gl_uniforms) == 480, "the shader's GU");
_Static_assert(sizeof(r3d_glvertex) == 34 * 4, "the shader's GV");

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

enum { CMD_DRAW, CMD_CLEAR, CMD_GL };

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

@interface R3DFrame : NSObject {
@public
    int width, height;
    id<MTLTexture> color, depth;
    id<MTLBuffer> readback;
    uint32_t clear_argb;
    float clear_z;
    /* Where the next pass's colour and depth come from: cleared, the
     * readback buffers (r3d_begin's pixels, r3d_write's), or the textures
     * as the last pass left them (after r3d_read). */
    int color_src, depth_src;
    id<MTLBuffer> depthback;
    r3d_vertex *verts;
    int nverts, capverts;
    command *cmds;
    int ncmds, capcmds;
    /* Frames ended late (r3dh_end_late): their colours on the way back,
     * oldest first, each in a buffer of its own, until collected. */
    id<MTLBuffer> late[R3D_LATE_FRAMES];
    id<MTLCommandBuffer> late_cb[R3D_LATE_FRAMES];
    int late_first, nlate;
    /* The vertices, kept from frame to frame rather than made each time:
     * one buffer for each late slot (free again once its frame is
     * collected) and one for the frames waited for. */
    id<MTLBuffer> vbuf[R3D_LATE_FRAMES + 1];
    /* OpenGL's: a stencil buffer (with the depth's), its draws' vertices
     * and states, their buffers as vbuf's. */
    bool gl, stencil;
    id<MTLBuffer> stencilback;
    r3d_glvertex *glverts;
    int nglverts, capglverts;
    r3d_glstate *glstates;
    int nglstates, capglstates;
    id<MTLBuffer> glvbuf[R3D_LATE_FRAMES + 1];
    /* Without framebuffer fetch: the colour buffer as it was before the
     * draws that read it (made as first needed), and where in the
     * commands it is copied, planned for each run. */
    id<MTLTexture> dstcopy;
    struct copy_point *copies;
    int ncopies, capcopies;
    /* Shown on the GPU (r3dh_end_shown): two copies of the colour taken in
     * turn for the presenter to draw from, the command buffer that made
     * each and the vertices it drew from (not waited for), and last, the
     * one taken last (-1: none yet); a buffer the copies are read back
     * through when the guest's memory wants one. */
    id<MTLTexture> shown[2];
    id<MTLCommandBuffer> shown_cb[2];
    id<MTLBuffer> shown_vbuf[2], shown_glvbuf[2], shownback;
    int last, slot;
}
@end
@implementation R3DFrame
enum { SRC_CLEAR, SRC_BUFFER, SRC_TEXTURE };
- (void)dealloc
{
    bb_host_free(verts);
    bb_host_free(cmds);
    bb_host_free(glverts);
    bb_host_free(glstates);
    bb_host_free(copies);
}
@end

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static id<MTLRenderPipelineState> pipelines[3], depth_only;
static id<MTLLibrary> library;
/* R3D_BLEND_GL's, made as first wanted, by OpenGL's source and destination
 * factors (gl_factor's indices). */
enum { GL_FACTORS = 11 };
static id<MTLRenderPipelineState> gl_pipelines[GL_FACTORS][GL_FACTORS];
static id<MTLDepthStencilState> depth_states[9][2];
static id<MTLSamplerState> samplers[2][2][2];
static id<MTLTexture> white; /* bound when nothing is textured */
/* OpenGL's: its shaders, and its pipelines, depth and stencil states and
 * samplers as first wanted, by their settings. */
static id<MTLFunction> gl_vs, gl_fs;
static id<MTLFunction> gl_fs_logic; /* nil: no framebuffer fetch */
static id<MTLFunction> gl_fs_copy;  /* from a copy of the colour buffer */
static bool gl_nofetch;             /* the copy even where there is fetch */
static NSMutableDictionary<NSNumber *, id<MTLRenderPipelineState>> *gl_pipes;
static NSMutableDictionary<NSNumber *, id<MTLDepthStencilState>> *gl_depths;
static NSMutableDictionary<NSNumber *, id<MTLSamplerState>> *gl_samplers;
static id<MTLTexture> white3d;
static int available = -1;
/* Frames shown on the GPU: signalled after each copy for the presenter
 * (present_metal_3d_show), the value the last one reached. */
static id<MTLEvent> shown_event;
static uint64_t shown_value;

enum { MAX_TEXTURES = R3D_MAX_TEXTURES, MAX_FRAMES = R3D_MAX_FRAMES };
static id<MTLTexture> textures[MAX_TEXTURES];
static R3DFrame *frames[MAX_FRAMES];

static MTLRenderPipelineDescriptor *pipeline_descriptor(id<MTLLibrary> lib, int blend)
{
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"vs"];
    d.fragmentFunction = [lib newFunctionWithName:@"fs"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    if (blend != R3D_BLEND_NONE) {
        MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[0];
        c.blendingEnabled = YES;
        c.sourceRGBBlendFactor = blend == R3D_BLEND_PREMULTIPLY ? MTLBlendFactorOne : MTLBlendFactorSourceAlpha;
        c.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        c.sourceAlphaBlendFactor = MTLBlendFactorOne;
        c.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    }
    return d;
}

/* An OpenGL blend factor (GL_ZERO, GL_ONE, GL_SRC_COLOR 0x300 to
 * GL_SRC_ALPHA_SATURATE 0x308) as an index 0 to 10; -1 if it isn't one. */
static int gl_factor(int f)
{
    if (f == 0 || f == 1)
        return f;
    return f >= 0x300 && f <= 0x308 ? 2 + (f - 0x300) : -1;
}

static const MTLBlendFactor mtl_factors[GL_FACTORS] = {
    MTLBlendFactorZero,
    MTLBlendFactorOne,
    MTLBlendFactorSourceColor,
    MTLBlendFactorOneMinusSourceColor,
    MTLBlendFactorSourceAlpha,
    MTLBlendFactorOneMinusSourceAlpha,
    MTLBlendFactorDestinationAlpha,
    MTLBlendFactorOneMinusDestinationAlpha,
    MTLBlendFactorDestinationColor,
    MTLBlendFactorOneMinusDestinationColor,
    MTLBlendFactorSourceAlphaSaturated,
};

/* The pipeline for a draw's blending; nil if it can't be made. */
static id<MTLRenderPipelineState> pipeline_for(const r3d_state *s)
{
    if (s->blend != R3D_BLEND_GL)
        return pipelines[s->blend >= 0 && s->blend < 3 ? s->blend : 0];
    int src = gl_factor(s->blend_src), dst = gl_factor(s->blend_dst);
    if (src < 0)
        src = 1; /* GL_ONE, OpenGL's default */
    if (dst < 0)
        dst = 0;
    if (!gl_pipelines[src][dst]) {
        MTLRenderPipelineDescriptor *d = pipeline_descriptor(library, R3D_BLEND_NONE);
        MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[0];
        c.blendingEnabled = YES;
        c.sourceRGBBlendFactor = c.sourceAlphaBlendFactor = mtl_factors[src];
        c.destinationRGBBlendFactor = c.destinationAlphaBlendFactor = mtl_factors[dst];
        NSError *err = nil;
        gl_pipelines[src][dst] = [device newRenderPipelineStateWithDescriptor:d error:&err];
    }
    return gl_pipelines[src][dst];
}

bool r3dh_available(void)
{
    if (available >= 0)
        return available;
    available = 0;
    @autoreleasepool {
        device = MTLCreateSystemDefaultDevice();
        if (!device)
            return false;
        queue = [device newCommandQueue];
        NSError *err = nil;
        /* Framebuffer fetch: the Apple GPUs' (every Apple silicon Mac's). */
        bool fetch = [device supportsFamily:MTLGPUFamilyApple1];
        NSString *src = [[NSString stringWithUTF8String:shader_source]
            stringByAppendingString:[NSString stringWithUTF8String:logic_common_source]];
        if (fetch)
            src = [src stringByAppendingString:[NSString stringWithUTF8String:logic_source]];
        id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:&err];
        if (!lib || !queue)
            return false;
        library = lib;
        for (int b = 0; b < 3; b++) {
            pipelines[b] = [device newRenderPipelineStateWithDescriptor:pipeline_descriptor(lib, b) error:&err];
            if (!pipelines[b])
                return false;
        }
        MTLRenderPipelineDescriptor *dd = pipeline_descriptor(lib, R3D_BLEND_NONE);
        dd.colorAttachments[0].writeMask = MTLColorWriteMaskNone;
        depth_only = [device newRenderPipelineStateWithDescriptor:dd error:&err];
        if (!depth_only)
            return false;
        static const MTLCompareFunction fns[9] = {
            MTLCompareFunctionAlways, MTLCompareFunctionLess,         MTLCompareFunctionEqual,
            MTLCompareFunctionLessEqual, MTLCompareFunctionGreater,   MTLCompareFunctionNotEqual,
            MTLCompareFunctionGreaterEqual, MTLCompareFunctionAlways, MTLCompareFunctionNever,
        };
        for (int f = 0; f < 9; f++)
            for (int w = 0; w < 2; w++) {
                MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
                d.depthCompareFunction = fns[f];
                /* kQAZFunction_None neither tests nor writes. */
                d.depthWriteEnabled = w && f != R3D_Z_NONE;
                depth_states[f][w] = [device newDepthStencilStateWithDescriptor:d];
            }
        for (int lin = 0; lin < 2; lin++)
            for (int cu = 0; cu < 2; cu++)
                for (int cv = 0; cv < 2; cv++) {
                    MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
                    d.minFilter = d.magFilter = lin ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
                    d.mipFilter = lin ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNotMipmapped;
                    d.sAddressMode = cu ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
                    d.tAddressMode = cv ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
                    samplers[lin][cu][cv] = [device newSamplerStateWithDescriptor:d];
                }
        gl_vs = [lib newFunctionWithName:@"gvs"];
        gl_fs = [lib newFunctionWithName:@"gfs"];
        if (!gl_vs || !gl_fs)
            return false;
        gl_fs_logic = fetch ? [lib newFunctionWithName:@"gfsl"] : nil;
        gl_fs_copy = [lib newFunctionWithName:@"gfsc"];
        const char *nf = getenv("BLUEBOX_GL_NOFETCH");
        gl_nofetch = nf && nf[0] == '1';
        gl_pipes = [NSMutableDictionary new];
        gl_depths = [NSMutableDictionary new];
        gl_samplers = [NSMutableDictionary new];
        uint32_t px = 0xFFFFFFFF;
        MTLTextureDescriptor *td3 = [MTLTextureDescriptor new];
        td3.textureType = MTLTextureType3D;
        td3.pixelFormat = MTLPixelFormatBGRA8Unorm;
        td3.width = td3.height = td3.depth = 1;
        white3d = [device newTextureWithDescriptor:td3];
        [white3d replaceRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 1) mipmapLevel:0 slice:0 withBytes:&px bytesPerRow:4
                 bytesPerImage:4];
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:1
                                                                                     height:1
                                                                                  mipmapped:NO];
        white = [device newTextureWithDescriptor:td];
        [white replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&px bytesPerRow:4];
    }
    available = 1;
    return true;
}

bool r3dh_frame_make(int slot, int width, int height)
{
    if (slot < 0 || slot >= MAX_FRAMES || !r3dh_available())
        return false;
    R3DFrame *f = [R3DFrame new];
    f->width = width;
    f->height = height;
    MTLTextureDescriptor *cd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:(NSUInteger)width
                                                                                 height:(NSUInteger)height
                                                                              mipmapped:NO];
    cd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    cd.storageMode = MTLStorageModePrivate;
    f->color = [device newTextureWithDescriptor:cd];
    MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                  width:(NSUInteger)width
                                                                                 height:(NSUInteger)height
                                                                              mipmapped:NO];
    dd.usage = MTLTextureUsageRenderTarget;
    dd.storageMode = MTLStorageModePrivate;
    f->depth = [device newTextureWithDescriptor:dd];
    f->readback = [device newBufferWithLength:(NSUInteger)width * (NSUInteger)height * 4
                                      options:MTLResourceStorageModeShared];
    f->depthback = [device newBufferWithLength:(NSUInteger)width * (NSUInteger)height * 4
                                       options:MTLResourceStorageModeShared];
    if (!f->color || !f->depth || !f->readback || !f->depthback)
        return false;
    f->slot = slot;
    f->last = -1;
    r3dh_frame_drop(slot);
    frames[slot] = f;
    return true;
}

void r3dh_frame_drop(int slot)
{
    if (slot < 0 || slot >= MAX_FRAMES)
        return;
    if (frames[slot] && frames[slot]->last >= 0)
        present_metal_3d_forget(slot); /* (its textures live on in any drawing of them in flight) */
    frames[slot] = nil;
}

bool r3dh_frame_make_gl(int slot, int width, int height, bool stencil)
{
    if (!r3dh_frame_make(slot, width, height))
        return false;
    R3DFrame *f = frames[slot];
    f->gl = true;
    f->stencil = stencil;
    if (stencil) {
        MTLTextureDescriptor *dd =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float_Stencil8
                                                               width:(NSUInteger)width
                                                              height:(NSUInteger)height
                                                           mipmapped:NO];
        dd.usage = MTLTextureUsageRenderTarget;
        dd.storageMode = MTLStorageModePrivate;
        f->depth = [device newTextureWithDescriptor:dd];
        f->stencilback = [device newBufferWithLength:(NSUInteger)width * (NSUInteger)height
                                             options:MTLResourceStorageModeShared];
        if (!f->depth || !f->stencilback) {
            frames[slot] = nil;
            return false;
        }
    }
    return true;
}

bool r3dh_frame_live(int slot) { return slot >= 0 && slot < MAX_FRAMES && frames[slot] != nil; }

static R3DFrame *frame(int slot) { return slot >= 0 && slot < MAX_FRAMES ? frames[slot] : nil; }

static command *new_command(R3DFrame *o)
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

/* The frame's copies for the presenter made (their command buffers done),
 * before the processor writes into the buffers they read. */
static void shown_settle(R3DFrame *o)
{
    for (int k = 0; k < 2; k++) {
        if (o->shown_cb[k])
            [o->shown_cb[k] waitUntilCompleted];
        o->shown_cb[k] = nil;
    }
}

void r3dh_begin(int slot, const uint32_t *pixels, uint32_t clear_argb, float clear_z)
{
    R3DFrame *o = frame(slot);
    if (!o)
        return;
    if (pixels)
        shown_settle(o);
    o->nverts = o->ncmds = 0;
    o->clear_argb = clear_argb;
    o->clear_z = clear_z;
    o->color_src = pixels ? SRC_BUFFER : SRC_CLEAR;
    o->depth_src = SRC_CLEAR;
    if (pixels)
        memcpy([o->readback contents], pixels, (size_t)o->width * (size_t)o->height * 4);
}

void r3dh_clear(int slot, int x0, int y0, int x1, int y1, bool color, uint32_t argb, bool depth, float z)
{
    R3DFrame *o = frame(slot);
    if (!o)
        return;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > o->width)
        x1 = o->width;
    if (y1 > o->height)
        y1 = o->height;
    if (x0 >= x1 || y0 >= y1 || (!color && !depth))
        return;
    command *c = new_command(o);
    if (!c)
        return;
    c->kind = CMD_CLEAR;
    c->x0 = x0, c->y0 = y0, c->x1 = x1, c->y1 = y1;
    c->color = color, c->argb = argb, c->depth = depth, c->z = z;
}

void r3dh_draw(int slot, const r3d_state *s, int primitive, const r3d_vertex *v, int count)
{
    R3DFrame *o = frame(slot);
    if (!o || count <= 0)
        return;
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

void r3dh_gl_draw(int slot, const r3d_glstate *s, int primitive, const r3d_glvertex *v, int count)
{
    R3DFrame *o = frame(slot);
    if (!o || count <= 0)
        return;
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

static MTLClearColor clear_color(uint32_t argb)
{
    return MTLClearColorMake(((argb >> 16) & 0xFF) / 255.0, ((argb >> 8) & 0xFF) / 255.0, (argb & 0xFF) / 255.0,
                             (argb >> 24) / 255.0);
}

static void encode_clear(R3DFrame *o, id<MTLRenderCommandEncoder> e, const command *c)
{
    /* A quad over the rectangle, at the depth asked, writing what's asked. */
    float z = c->depth ? c->z : 0;
    float r = ((c->argb >> 16) & 0xFF) / 255.0f, g = ((c->argb >> 8) & 0xFF) / 255.0f, b = (c->argb & 0xFF) / 255.0f,
          a = (c->argb >> 24) / 255.0f;
    r3d_vertex q[6];
    float xs[6] = { (float)c->x0, (float)c->x1, (float)c->x0, (float)c->x1, (float)c->x1, (float)c->x0 };
    float ys[6] = { (float)c->y0, (float)c->y0, (float)c->y1, (float)c->y0, (float)c->y1, (float)c->y1 };
    for (int i = 0; i < 6; i++)
        q[i] = (r3d_vertex){ xs[i], ys[i], z, 1, r, g, b, a, 0, 0, 1, 1, 1, 0, 0, 0 };
    uniforms u = { { (float)o->width, (float)o->height }, 1, 0, 0 };
    [e setRenderPipelineState:pipelines[R3D_BLEND_NONE]];
    [e setDepthStencilState:depth_states[R3D_Z_TRUE][c->depth]];
    [e setVertexBytes:q length:sizeof q atIndex:0];
    [e setVertexBytes:&u length:sizeof u atIndex:1];
    [e setFragmentBytes:&u length:sizeof u atIndex:1];
    [e setFragmentTexture:white atIndex:0];
    [e setFragmentSamplerState:samplers[0][1][1] atIndex:0];
    if (!c->color) /* depth alone */
        [e setRenderPipelineState:depth_only];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
}

/* ---- OpenGL's draws ---- */


/* OpenGL's blend factors: GL_ZERO, GL_ONE, 0x300-0x308, the constant
 * colour's 0x8001-0x8004. */
static MTLBlendFactor gl_blend_factor(int f)
{
    switch (f) {
    case 0: return MTLBlendFactorZero;
    case 0x300: return MTLBlendFactorSourceColor;
    case 0x301: return MTLBlendFactorOneMinusSourceColor;
    case 0x302: return MTLBlendFactorSourceAlpha;
    case 0x303: return MTLBlendFactorOneMinusSourceAlpha;
    case 0x304: return MTLBlendFactorDestinationAlpha;
    case 0x305: return MTLBlendFactorOneMinusDestinationAlpha;
    case 0x306: return MTLBlendFactorDestinationColor;
    case 0x307: return MTLBlendFactorOneMinusDestinationColor;
    case 0x308: return MTLBlendFactorSourceAlphaSaturated;
    case 0x8001: return MTLBlendFactorBlendColor;
    case 0x8002: return MTLBlendFactorOneMinusBlendColor;
    case 0x8003: return MTLBlendFactorBlendAlpha;
    case 0x8004: return MTLBlendFactorOneMinusBlendAlpha;
    default: return MTLBlendFactorOne;
    }
}

static MTLBlendOperation gl_blend_op(int e)
{
    switch (e) {
    case 0x8007: return MTLBlendOperationMin;
    case 0x8008: return MTLBlendOperationMax;
    case 0x800A: return MTLBlendOperationSubtract;
    case 0x800B: return MTLBlendOperationReverseSubtract;
    default: return MTLBlendOperationAdd;
    }
}

bool r3dh_gl_fetch(void) { return r3dh_available() && gl_fs_logic && !gl_nofetch; }
void r3dh_gl_set_fetch(bool fetch) { gl_nofetch = !fetch; }

void r3dh_use_display(void *egl) {}

/* Whether the draws read the colour buffer by a copy of it rather than by
 * framebuffer fetch. */
static bool gl_copies(void) { return !gl_fs_logic || gl_nofetch; }

/* Whether a draw reads the colour buffer (a logical operation, an index
 * mask) and can. */
static bool gl_fetches(const r3d_glstate *s)
{
    return (gl_copies() ? gl_fs_copy : gl_fs_logic) && (s->logic_op || s->index_masked);
}

static id<MTLRenderPipelineState> gl_pipeline(const r3d_glstate *s, bool stencil)
{
    bool fetch = gl_fetches(s), copy = fetch && gl_copies();
    uint64_t key = (uint64_t)(s->color_mask & 15) | (uint64_t)stencil << 4 | (uint64_t)fetch << 6 |
                   (uint64_t)copy << 7;
    if (s->blend && !fetch)
        key |= 1u << 5 | (uint64_t)s->blend_src << 8 | (uint64_t)s->blend_dst << 24 | (uint64_t)s->blend_eq << 40;
    NSNumber *k = @(key);
    id<MTLRenderPipelineState> p = gl_pipes[k];
    if (p)
        return p;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = gl_vs;
    d.fragmentFunction = copy ? gl_fs_copy : fetch ? gl_fs_logic : gl_fs;
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    d.depthAttachmentPixelFormat = stencil ? MTLPixelFormatDepth32Float_Stencil8 : MTLPixelFormatDepth32Float;
    if (stencil)
        d.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
    MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[0];
    c.writeMask = ((s->color_mask & 1) ? MTLColorWriteMaskRed : 0) | ((s->color_mask & 2) ? MTLColorWriteMaskGreen : 0) |
                  ((s->color_mask & 4) ? MTLColorWriteMaskBlue : 0) | ((s->color_mask & 8) ? MTLColorWriteMaskAlpha : 0);
    if (s->blend && !fetch) {
        c.blendingEnabled = YES;
        c.sourceRGBBlendFactor = c.sourceAlphaBlendFactor = gl_blend_factor(s->blend_src);
        c.destinationRGBBlendFactor = c.destinationAlphaBlendFactor = gl_blend_factor(s->blend_dst);
        c.rgbBlendOperation = c.alphaBlendOperation = gl_blend_op(s->blend_eq);
    }
    NSError *err = nil;
    p = [device newRenderPipelineStateWithDescriptor:d error:&err];
    if (p)
        gl_pipes[k] = p;
    return p;
}

static MTLCompareFunction gl_compare(int f)
{
    static const MTLCompareFunction fns[8] = {
        MTLCompareFunctionNever,   MTLCompareFunctionLess,     MTLCompareFunctionEqual,
        MTLCompareFunctionLessEqual, MTLCompareFunctionGreater, MTLCompareFunctionNotEqual,
        MTLCompareFunctionGreaterEqual, MTLCompareFunctionAlways,
    };
    return fns[f & 7];
}

static MTLStencilOperation gl_stencil_op(int o)
{
    static const MTLStencilOperation ops[6] = {
        MTLStencilOperationKeep, MTLStencilOperationZero, MTLStencilOperationReplace,
        MTLStencilOperationIncrementClamp, MTLStencilOperationDecrementClamp, MTLStencilOperationInvert,
    };
    return ops[o < 6 ? o : 0];
}

static id<MTLDepthStencilState> gl_depth(const r3d_glstate *s, bool stencil)
{
    uint64_t key = 0;
    if (s->depth_test)
        key = 1 | (uint64_t)(s->depth_func & 7) << 1 | (uint64_t)(s->depth_write != 0) << 4;
    if (stencil && s->stencil_test)
        key |= 1u << 5 | (uint64_t)(s->stencil_func & 7) << 6 | (uint64_t)s->stencil_ops[0] << 9 |
               (uint64_t)s->stencil_ops[1] << 12 | (uint64_t)s->stencil_ops[2] << 15 | (uint64_t)s->stencil_mask << 18 |
               (uint64_t)s->stencil_write << 26;
    NSNumber *k = @(key);
    id<MTLDepthStencilState> d = gl_depths[k];
    if (d)
        return d;
    MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
    /* No depth test: neither tested nor written, as OpenGL has it. */
    dd.depthCompareFunction = s->depth_test ? gl_compare(s->depth_func) : MTLCompareFunctionAlways;
    dd.depthWriteEnabled = s->depth_test && s->depth_write;
    if (stencil && s->stencil_test) {
        MTLStencilDescriptor *st = [MTLStencilDescriptor new];
        st.stencilCompareFunction = gl_compare(s->stencil_func);
        st.stencilFailureOperation = gl_stencil_op(s->stencil_ops[0]);
        st.depthFailureOperation = gl_stencil_op(s->stencil_ops[1]);
        st.depthStencilPassOperation = gl_stencil_op(s->stencil_ops[2]);
        st.readMask = s->stencil_mask;
        st.writeMask = s->stencil_write;
        dd.frontFaceStencil = st;
        dd.backFaceStencil = st;
    }
    d = [device newDepthStencilStateWithDescriptor:dd];
    if (d)
        gl_depths[k] = d;
    return d;
}

static id<MTLSamplerState> gl_sampler(const r3d_glunit *u)
{
    uint64_t key = (uint64_t)u->min | (uint64_t)u->mag << 4 | (uint64_t)u->wrap[0] << 8 | (uint64_t)u->wrap[1] << 10 |
                   (uint64_t)u->wrap[2] << 12;
    NSNumber *k = @(key);
    id<MTLSamplerState> sm = gl_samplers[k];
    if (sm)
        return sm;
    MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
    d.magFilter = u->mag ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    /* nearest, linear, then nearest/linear by mipmap nearest/linear */
    static const int minf[6] = { 0, 1, 0, 1, 0, 1 }, mipf[6] = { -1, -1, 0, 0, 1, 1 };
    int m = u->min < 6 ? u->min : 1;
    d.minFilter = minf[m] ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    d.mipFilter = mipf[m] < 0 ? MTLSamplerMipFilterNotMipmapped : mipf[m] ? MTLSamplerMipFilterLinear
                                                                         : MTLSamplerMipFilterNearest;
    MTLSamplerAddressMode modes[3];
    for (int i = 0; i < 3; i++)
        modes[i] = u->wrap[i] ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
    d.sAddressMode = modes[0];
    d.tAddressMode = modes[1];
    d.rAddressMode = modes[2];
    sm = [device newSamplerStateWithDescriptor:d];
    if (sm)
        gl_samplers[k] = sm;
    return sm;
}

/* A GL draw encoded; false if it draws nothing (an empty scissor box,
 * both faces culled). */
static void encode_gl(R3DFrame *o, id<MTLRenderCommandEncoder> e, id<MTLBuffer> vb, const command *c)
{
    const r3d_glstate *s = &o->glstates[c->glstate];
    if (c->primitive == R3D_TRIANGLES && s->cull == 3)
        return;
    id<MTLRenderPipelineState> p = gl_pipeline(s, o->stencil);
    id<MTLDepthStencilState> ds = gl_depth(s, o->stencil);
    if (!p || !ds || !vb)
        return;
    int W = o->width, H = o->height;
    if (s->scissor) {
        int x0 = s->sx < 0 ? 0 : s->sx, y0 = s->sy < 0 ? 0 : s->sy;
        int x1 = s->sx + s->sw > W ? W : s->sx + s->sw, y1 = s->sy + s->sh > H ? H : s->sy + s->sh;
        if (x1 <= x0 || y1 <= y0)
            return;
        [e setScissorRect:(MTLScissorRect){ (NSUInteger)x0, (NSUInteger)(H - y1), (NSUInteger)(x1 - x0),
                                            (NSUInteger)(y1 - y0) }];
    } else {
        [e setScissorRect:(MTLScissorRect){ 0, 0, (NSUInteger)W, (NSUInteger)H }];
    }
    [e setViewport:(MTLViewport){ s->vx, (double)H - s->vy - s->vh, s->vw, s->vh, s->near, s->far }];
    [e setRenderPipelineState:p];
    [e setDepthStencilState:ds];
    if (o->stencil)
        [e setStencilReferenceValue:s->stencil_ref];
    [e setCullMode:s->cull == 1 ? MTLCullModeFront : s->cull == 2 ? MTLCullModeBack : MTLCullModeNone];
    [e setFrontFacingWinding:s->front_ccw ? MTLWindingCounterClockwise : MTLWindingClockwise];
    [e setDepthBias:s->offset ? s->offset_units : 0 slopeScale:s->offset ? s->offset_factor : 0 clamp:0];
    [e setBlendColorRed:s->blend_color[0] green:s->blend_color[1] blue:s->blend_color[2] alpha:s->blend_color[3]];
    gl_uniforms u;
    memset(&u, 0, sizeof u);
    u.frame[0] = (float)W;
    u.frame[1] = (float)H;
    u.psize = s->point_size > 0 ? s->point_size : 1;
    u.clips = s->clips;
    u.mode = s->mode;
    u.two_side = s->two_side;
    u.color_sum = s->color_sum;
    u.fog = s->fog;
    u.fog_start = s->fog_start;
    u.fog_end = s->fog_end;
    u.fog_density = s->fog_density;
    memcpy(u.fog_color, s->fog_color, sizeof u.fog_color);
    u.alpha_func = s->alpha_func;
    u.alpha_ref = s->alpha_ref;
    u.stipple = s->stipple;
    u.point_smooth = s->point_smooth && c->primitive == R3D_POINTS;
    if (gl_fetches(s)) {
        u.logic = (s->logic_op & 31) | (s->index_masked ? 0x10000 | s->index_mask << 8 : 0);
        if (gl_copies())
            [e setFragmentTexture:o->dstcopy ? o->dstcopy : white atIndex:4];
    }
    if (s->stipple)
        memcpy(u.stipple_bits, s->stipple_bits, sizeof u.stipple_bits);
    for (int k = 0; k < R3D_GL_UNITS; k++) {
        const r3d_glunit *t = &s->unit[k];
        id<MTLTexture> tex = t->texture > 0 && t->texture < MAX_TEXTURES ? textures[t->texture] : nil;
        bool three = tex && tex.textureType == MTLTextureType3D;
        u.dims[k] = tex ? (three ? 3 : 2) : 0;
        u.base[k] = t->base;
        u.env[k] = t->env;
        memcpy(u.env_color[k], t->env_color, sizeof u.env_color[k]);
        u.comb_rgb[k] = t->combine_rgb;
        u.comb_alpha[k] = t->combine_alpha;
        for (int i = 0; i < 3; i++) {
            u.src_rgb[k][i] = t->src_rgb[i];
            u.src_alpha[k][i] = t->src_alpha[i];
            u.op_rgb[k][i] = t->op_rgb[i];
            u.op_alpha[k][i] = t->op_alpha[i];
        }
        u.comb_scale[k][0] = t->rgb_scale;
        u.comb_scale[k][1] = t->alpha_scale;
        [e setFragmentTexture:tex && !three ? tex : white atIndex:(NSUInteger)k];
        [e setFragmentTexture:three ? tex : white3d atIndex:(NSUInteger)(2 + k)];
        id<MTLSamplerState> sm = gl_sampler(t);
        if (sm)
            [e setFragmentSamplerState:sm atIndex:(NSUInteger)k];
    }
    [e setVertexBuffer:vb offset:(NSUInteger)c->first * sizeof(r3d_glvertex) atIndex:0];
    [e setVertexBytes:&u length:sizeof u atIndex:1];
    [e setFragmentBytes:&u length:sizeof u atIndex:1];
    MTLPrimitiveType pt = c->primitive == R3D_LINES    ? MTLPrimitiveTypeLine
                          : c->primitive == R3D_POINTS ? MTLPrimitiveTypePoint
                                                       : MTLPrimitiveTypeTriangle;
    [e drawPrimitives:pt vertexStart:0 vertexCount:(NSUInteger)c->count];
}

/* ---- The colour buffer read from a copy (no framebuffer fetch) ----
 *
 * A draw with a logical operation or an index mask reads the colour buffer
 * as a copy made before it.  A primitive reads what the ones before it
 * wrote, its own draw's too, so the copy is made again before a primitive
 * whose pixels were drawn since the last one; draws that read apart from
 * what was drawn since share it.  Each copy ends the render pass and
 * begins another, and only the rectangle its draws read is copied. */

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
static irect gl_bounds(const R3DFrame *o, const r3d_glstate *s)
{
    irect r = { 0, 0, o->width, o->height };
    if (s->scissor)
        r = rect_meet(r, (irect){ s->sx, o->height - (s->sy + s->sh), s->sx + s->sw, o->height - s->sy });
    return r;
}

/* The pixels a primitive (n vertices, in clip space) can touch: its
 * vertices' box in the window and a pixel more, a point's half size
 * more; its viewport if a vertex is behind the eye (clipped, it stays in
 * the viewport). */
static irect gl_prim_rect(const R3DFrame *o, const r3d_glstate *s, int primitive, const r3d_glvertex *v, int n)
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
    /* kept in the frame before they are made integers */
    x0 = fmaxf(x0 - pad, 0), y0 = fmaxf(y0 - pad, 0);
    x1 = fminf(x1 + pad, W), y1 = fminf(y1 + pad, H);
    irect r = { (int)floorf(x0), (int)floorf(y0), (int)ceilf(x1), (int)ceilf(y1) };
    return rect_meet(r, gl_bounds(o, s));
}

/* Where the frame's commands need the colour buffer copied; their count. */
static int plan_copies(R3DFrame *o)
{
    o->ncopies = 0;
    if (!gl_copies() || !gl_fs_copy)
        return 0;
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
        if (!gl_fetches(s)) {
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

/* The render pass ended, the rectangle copied, and the pass begun again
 * (rp loads what the last one stored). */
static id<MTLRenderCommandEncoder> copy_colour(R3DFrame *o, id<MTLCommandBuffer> cb, id<MTLRenderCommandEncoder> e,
                                               MTLRenderPassDescriptor *rp, irect r)
{
    [e endEncoding];
    id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
    [b copyFromTexture:o->color
               sourceSlice:0
               sourceLevel:0
              sourceOrigin:MTLOriginMake((NSUInteger)r.x0, (NSUInteger)r.y0, 0)
                sourceSize:MTLSizeMake((NSUInteger)(r.x1 - r.x0), (NSUInteger)(r.y1 - r.y0), 1)
                 toTexture:o->dstcopy
          destinationSlice:0
          destinationLevel:0
         destinationOrigin:MTLOriginMake((NSUInteger)r.x0, (NSUInteger)r.y0, 0)];
    [b endEncoding];
    e = [cb renderCommandEncoderWithDescriptor:rp];
    [e setCullMode:MTLCullModeNone];
    return e;
}

static const uint32_t *collect(R3DFrame *o);

/* The frame's commands drawn; the colour (and depth) read back if asked.
 * keep: more of the frame follows, so its buffers are kept.  late: the
 * colour read back into a late buffer of its own, not waited for. */
static void run_to(R3DFrame *o, bool keep, uint32_t *pixels, float *depth_out, bool late, int ring)
{
    if (late && o->nlate == R3D_LATE_FRAMES) /* bounded: the oldest waited for and let go of */
        collect(o);
    id<MTLBuffer> to = o->readback;
    int vslot = R3D_LATE_FRAMES;
    if (late) {
        int k = (o->late_first + o->nlate) % R3D_LATE_FRAMES;
        vslot = k;
        if (!o->late[k])
            o->late[k] = [device newBufferWithLength:(NSUInteger)o->width * (NSUInteger)o->height * 4
                                             options:MTLResourceStorageModeShared];
        to = o->late[k];
        if (!to)
            late = false, to = o->readback, vslot = R3D_LATE_FRAMES;
    }
    @autoreleasepool {
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        NSUInteger w = (NSUInteger)o->width, h = (NSUInteger)o->height;
        if (o->depth_src == SRC_BUFFER) {
            id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
            [b copyFromBuffer:o->depthback
                       sourceOffset:0
                  sourceBytesPerRow:w * 4
                sourceBytesPerImage:w * h * 4
                         sourceSize:MTLSizeMake(w, h, 1)
                          toTexture:o->depth
                   destinationSlice:0
                   destinationLevel:0
                  destinationOrigin:MTLOriginMake(0, 0, 0)
                            options:o->stencil ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone];
            [b endEncoding];
        }
        if (o->color_src == SRC_BUFFER) {
            id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
            [b copyFromBuffer:o->readback
                       sourceOffset:0
                  sourceBytesPerRow:w * 4
                sourceBytesPerImage:w * h * 4
                         sourceSize:MTLSizeMake(w, h, 1)
                          toTexture:o->color
                   destinationSlice:0
                   destinationLevel:0
                  destinationOrigin:MTLOriginMake(0, 0, 0)];
            [b endEncoding];
        }
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = o->color;
        rp.colorAttachments[0].loadAction = o->color_src == SRC_CLEAR ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.colorAttachments[0].clearColor = clear_color(o->clear_argb);
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        rp.depthAttachment.texture = o->depth;
        rp.depthAttachment.loadAction = o->depth_src == SRC_CLEAR ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.depthAttachment.clearDepth = o->clear_z;
        rp.depthAttachment.storeAction = keep ? MTLStoreActionStore : MTLStoreActionDontCare;
        if (o->stencil) {
            rp.stencilAttachment.texture = o->depth;
            rp.stencilAttachment.loadAction = o->depth_src == SRC_TEXTURE ? MTLLoadActionLoad : MTLLoadActionClear;
            rp.stencilAttachment.clearStencil = 0;
            rp.stencilAttachment.storeAction = keep ? MTLStoreActionStore : MTLStoreActionDontCare;
        }
        int ncopies = plan_copies(o);
        if (ncopies && !o->dstcopy) {
            MTLTextureDescriptor *cd =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                   width:w
                                                                  height:h
                                                               mipmapped:NO];
            cd.usage = MTLTextureUsageShaderRead;
            cd.storageMode = MTLStorageModePrivate;
            o->dstcopy = [device newTextureWithDescriptor:cd];
            if (!o->dstcopy)
                ncopies = 0;
        }
        if (ncopies) /* the passes after a copy go on with the depth and stencil */
            rp.depthAttachment.storeAction = rp.stencilAttachment.storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
        if (ncopies) {
            rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
            rp.depthAttachment.loadAction = MTLLoadActionLoad;
            if (o->stencil)
                rp.stencilAttachment.loadAction = MTLLoadActionLoad;
        }
        int next_copy = 0;
        /* The vertices' buffers: a shown frame's of its copy's own, free
         * once the copy two frames back was made. */
        id<MTLBuffer> __strong *glvbp = ring >= 0 ? &o->shown_glvbuf[ring] : &o->glvbuf[vslot];
        id<MTLBuffer> __strong *vbp = ring >= 0 ? &o->shown_vbuf[ring] : &o->vbuf[vslot];
        if (ring >= 0 && o->shown_cb[ring] && (o->nglverts || o->nverts))
            [o->shown_cb[ring] waitUntilCompleted];
        id<MTLBuffer> glvb = nil;
        if (o->nglverts) {
            NSUInteger len = (NSUInteger)o->nglverts * sizeof(r3d_glvertex);
            if (glvbp[0].length < len) {
                NSUInteger cap = 64 * sizeof(r3d_glvertex);
                while (cap < len)
                    cap *= 2;
                *glvbp = [device newBufferWithLength:cap options:MTLResourceStorageModeShared];
            }
            glvb = *glvbp;
            if (glvb)
                memcpy([glvb contents], o->glverts, len);
        }
        id<MTLBuffer> vb = nil;
        if (o->nverts) {
            NSUInteger len = (NSUInteger)o->nverts * sizeof(r3d_vertex);
            if (vbp[0].length < len) {
                NSUInteger cap = 64 * sizeof(r3d_vertex);
                while (cap < len)
                    cap *= 2;
                *vbp = [device newBufferWithLength:cap options:MTLResourceStorageModeShared];
            }
            vb = *vbp;
            if (vb)
                memcpy([vb contents], o->verts, len);
        }
        [e setCullMode:MTLCullModeNone];
        for (int i = 0; i < o->ncmds; i++) {
            const command *c = &o->cmds[i];
            if (c->kind == CMD_CLEAR) {
                encode_clear(o, e, c);
                continue;
            }
            if (c->kind == CMD_GL) {
                /* drawn in parts, the colour buffer copied before each */
                command part = *c;
                int done = 0;
                for (; next_copy < ncopies && o->copies[next_copy].cmd == i; next_copy++) {
                    int at = o->copies[next_copy].vert;
                    if (at > done) {
                        part.first = c->first + done;
                        part.count = at - done;
                        encode_gl(o, e, glvb, &part);
                    }
                    e = copy_colour(o, cb, e, rp, o->copies[next_copy].r);
                    done = at;
                }
                part.first = c->first + done;
                part.count = c->count - done;
                if (part.count > 0)
                    encode_gl(o, e, glvb, &part);
                continue;
            }
            const r3d_state *s = &c->s;
            id<MTLRenderPipelineState> pipeline = pipeline_for(s);
            if (!pipeline)
                continue;
            int zf = s->zfunc >= 0 && s->zfunc < 9 ? s->zfunc : R3D_Z_LT;
            id<MTLTexture> t = s->texture > 0 && s->texture < MAX_TEXTURES ? textures[s->texture] : nil;
            uniforms u = { { (float)o->width, (float)o->height }, s->size > 0 ? s->size : 1, t != nil, s->texop };
            u.fog = s->fog >= R3D_FOG_ALPHA && s->fog <= R3D_FOG_EXP2 ? s->fog : 0;
            u.fog_start = s->fog_start;
            u.fog_end = s->fog_end;
            u.fog_density = s->fog_density;
            memcpy(u.fog_color, s->fog_rgb, sizeof s->fog_rgb);
            u.fog_color[3] = 1;
            u.alpha_test = s->alpha_test > R3D_ALPHA_NONE && s->alpha_test < R3D_ALPHA_TRUE ? s->alpha_test : 0;
            u.alpha_ref = s->alpha_ref;
            /* A blended fragment that adds nothing leaves the depth as it
             * was too (Tomb Raider's overlapping glyphs, at one depth). */
            u.blend = s->blend == R3D_BLEND_PREMULTIPLY || s->blend == R3D_BLEND_INTERPOLATE ? s->blend : 0;
            [e setRenderPipelineState:pipeline];
            [e setDepthStencilState:depth_states[zf][s->zwrite ? 1 : 0]];
            [e setVertexBuffer:vb offset:(NSUInteger)c->first * sizeof(r3d_vertex) atIndex:0];
            [e setVertexBytes:&u length:sizeof u atIndex:1];
            [e setFragmentBytes:&u length:sizeof u atIndex:1];
            [e setFragmentTexture:t ? t : white atIndex:0];
            [e setFragmentSamplerState:samplers[s->linear][s->clamp_u][s->clamp_v] atIndex:0];
            MTLPrimitiveType p = c->primitive == R3D_LINES    ? MTLPrimitiveTypeLine
                                 : c->primitive == R3D_POINTS ? MTLPrimitiveTypePoint
                                                              : MTLPrimitiveTypeTriangle;
            [e drawPrimitives:p vertexStart:0 vertexCount:(NSUInteger)c->count];
        }
        [e endEncoding];
        if (ring >= 0) {
            /* For the presenter: the colour copied into its buffer once
             * the presenter's drawings from what it had are done, the
             * event signalled after; not waited for. */
            uint64_t v = 0;
            id<MTLEvent> read = (__bridge id<MTLEvent>)present_metal_3d_wait(o->slot, ring, &v);
            if (read)
                [cb encodeWaitForEvent:read value:v];
            id<MTLBlitCommandEncoder> c = [cb blitCommandEncoder];
            [c copyFromTexture:o->color
                   sourceSlice:0
                   sourceLevel:0
                  sourceOrigin:MTLOriginMake(0, 0, 0)
                    sourceSize:MTLSizeMake(w, h, 1)
                     toTexture:o->shown[ring]
              destinationSlice:0
              destinationLevel:0
             destinationOrigin:MTLOriginMake(0, 0, 0)];
            [c endEncoding];
            [cb encodeSignalEvent:shown_event value:++shown_value];
            [cb commit];
            o->shown_cb[ring] = cb;
            o->nverts = o->ncmds = o->nglverts = o->nglstates = 0;
            if (keep)
                o->color_src = o->depth_src = SRC_TEXTURE;
            return;
        }
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        [b copyFromTexture:o->color
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(w, h, 1)
                        toBuffer:to
               destinationOffset:0
          destinationBytesPerRow:w * 4
        destinationBytesPerImage:w * h * 4];
        if (depth_out)
            [b copyFromTexture:o->depth
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(w, h, 1)
                            toBuffer:o->depthback
                   destinationOffset:0
              destinationBytesPerRow:w * 4
            destinationBytesPerImage:w * h * 4
                             options:o->stencil ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone];
        [b endEncoding];
        [cb commit];
        if (late) {
            int k = (o->late_first + o->nlate) % R3D_LATE_FRAMES;
            o->late_cb[k] = cb;
            o->nlate++;
            o->nverts = o->ncmds = o->nglverts = o->nglstates = 0;
            if (keep)
                o->color_src = o->depth_src = SRC_TEXTURE;
            return;
        }
        [cb waitUntilCompleted];
        if (pixels)
            memcpy(pixels, [o->readback contents], w * h * 4);
        if (depth_out)
            memcpy(depth_out, [o->depthback contents], w * h * 4);
        o->nverts = o->ncmds = o->nglverts = o->nglstates = 0;
        if (keep)
            o->color_src = o->depth_src = SRC_TEXTURE;
    }
}

static void run(R3DFrame *o, bool keep, uint32_t *pixels, float *depth_out, bool late)
{
    run_to(o, keep, pixels, depth_out, late, -1);
}

void r3dh_end(int slot, uint32_t *pixels)
{
    R3DFrame *o = frame(slot);
    if (o)
        run(o, false, pixels, NULL, false);
}

void r3dh_end_late(int slot)
{
    R3DFrame *o = frame(slot);
    if (o)
        run(o, false, NULL, NULL, true);
}

void r3dh_flush_late(int slot)
{
    R3DFrame *o = frame(slot);
    if (o)
        run(o, true, NULL, NULL, true);
}

/* ---- Frames shown on the GPU ----
 *
 * A frame for the screen, where the presenter draws on this device
 * (present_metal_3d_device: a surface shows the screen on the GPU), is not
 * read back: its colour is copied on the GPU into one of two textures of
 * its own, taken in turn, which the presenter draws from
 * (present_metal_3d_show), waiting on the GPU for shown_event's value.
 * Before a texture is copied into again, the command buffer waits, on the
 * GPU too, for the presenter's drawings from it (present_metal_3d_wait).
 * It is read back only when the guest's memory wants it (r3dh_shown_read). */

bool r3dh_can_show(void)
{
    return available > 0 && device && present_metal_3d_device() == (__bridge void *)device;
}

int r3dh_end_shown(int slot, bool keep, const present_3d_place *p, const uint8_t *mask, int depth, int *ring)
{
    R3DFrame *o = frame(slot);
    if (!o || !r3dh_can_show())
        return -1;
    int k = o->last == 0 ? 1 : 0;
    @autoreleasepool {
        if (!shown_event)
            shown_event = [device newEvent];
        if (!o->shown[k]) {
            MTLTextureDescriptor *td =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                   width:(NSUInteger)o->width
                                                                  height:(NSUInteger)o->height
                                                               mipmapped:NO];
            td.usage = MTLTextureUsageShaderRead;
            td.storageMode = MTLStorageModePrivate;
            o->shown[k] = [device newTextureWithDescriptor:td];
        }
        if (!shown_event || !o->shown[k])
            return -1;
        run_to(o, keep, NULL, NULL, false, k);
        o->last = k;
        *ring = k;
        return present_metal_3d_show(slot, k, (__bridge void *)o->shown[k], (__bridge void *)shown_event, shown_value,
                                     p, mask, depth)
                   ? 1
                   : 0;
    }
}

void r3dh_shown_hide(int slot) { present_metal_3d_hide(slot); }

void r3dh_shown_read(int slot, int ring, uint32_t *pixels)
{
    R3DFrame *o = frame(slot);
    if (!o || ring < 0 || ring > 1 || !o->shown[ring])
        return;
    @autoreleasepool {
        NSUInteger w = (NSUInteger)o->width, h = (NSUInteger)o->height;
        if (!o->shownback)
            o->shownback = [device newBufferWithLength:w * h * 4 options:MTLResourceStorageModeShared];
        if (!o->shownback)
            return;
        /* (After the copy into it: one queue, its command buffers in turn.) */
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        [b copyFromTexture:o->shown[ring]
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(w, h, 1)
                            toBuffer:o->shownback
                   destinationOffset:0
              destinationBytesPerRow:w * 4
            destinationBytesPerImage:w * h * 4];
        [b endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        memcpy(pixels, [o->shownback contents], w * h * 4);
    }
}

void r3dh_read_stencil(int slot, uint8_t *stencil)
{
    R3DFrame *o = frame(slot);
    if (!o)
        return;
    size_t n = (size_t)o->width * (size_t)o->height;
    if (!o->stencil) {
        memset(stencil, 0, n);
        return;
    }
    run(o, true, NULL, NULL, false);
    @autoreleasepool {
        NSUInteger w = (NSUInteger)o->width, h = (NSUInteger)o->height;
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        [b copyFromTexture:o->depth
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(w, h, 1)
                        toBuffer:o->stencilback
               destinationOffset:0
          destinationBytesPerRow:w
        destinationBytesPerImage:w * h
                         options:MTLBlitOptionStencilFromDepthStencil];
        [b endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        memcpy(stencil, [o->stencilback contents], n);
    }
}

/* The stencil replaced: what was drawn before sent first (and the buffers
 * cleared, if nothing had been), then the bytes copied in. */
void r3dh_write_stencil(int slot, const uint8_t *stencil)
{
    R3DFrame *o = frame(slot);
    if (!o || !o->stencil)
        return;
    if (o->ncmds || o->depth_src != SRC_TEXTURE || o->color_src != SRC_TEXTURE)
        run(o, true, NULL, NULL, false);
    shown_settle(o);
    @autoreleasepool {
        NSUInteger w = (NSUInteger)o->width, h = (NSUInteger)o->height;
        memcpy([o->stencilback contents], stencil, w * h);
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        [b copyFromBuffer:o->stencilback
                   sourceOffset:0
              sourceBytesPerRow:w
            sourceBytesPerImage:w * h
                     sourceSize:MTLSizeMake(w, h, 1)
                      toTexture:o->depth
               destinationSlice:0
               destinationLevel:0
              destinationOrigin:MTLOriginMake(0, 0, 0)
                        options:MTLBlitOptionStencilFromDepthStencil];
        [b endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
}

/* The oldest frame ended late, waited for (by now the GPU has usually
 * finished it): its colours, in its buffer (until two more end late). */
static const uint32_t *collect(R3DFrame *o)
{
    if (!o->nlate)
        return NULL;
    int k = o->late_first;
    [o->late_cb[k] waitUntilCompleted];
    o->late_cb[k] = nil;
    o->late_first = (k + 1) % R3D_LATE_FRAMES;
    o->nlate--;
    return [o->late[k] contents];
}

const uint32_t *r3dh_collect(int slot)
{
    R3DFrame *o = frame(slot);
    return o ? collect(o) : NULL;
}

void r3dh_read(int slot, uint32_t *pixels, float *depth)
{
    R3DFrame *o = frame(slot);
    if (o)
        run(o, true, pixels, depth, false);
}

void r3dh_write(int slot, const uint32_t *pixels, const float *depth)
{
    R3DFrame *o = frame(slot);
    if (!o)
        return;
    if (o->ncmds) /* what was drawn before stays before */
        run(o, true, NULL, NULL, false);
    shown_settle(o);
    size_t n = (size_t)o->width * (size_t)o->height * 4;
    if (pixels) {
        memcpy([o->readback contents], pixels, n);
        o->color_src = SRC_BUFFER;
    }
    if (depth) {
        memcpy([o->depthback contents], depth, n);
        o->depth_src = SRC_BUFFER;
    }
}

bool r3dh_texture_make(int slot, int width, int height, const uint32_t *pixels, bool mipmap)
{
    if (slot <= 0 || slot >= MAX_TEXTURES || !r3dh_available())
        return false;
    @autoreleasepool {
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:(NSUInteger)width
                                                                                     height:(NSUInteger)height
                                                                                  mipmapped:mipmap];
        td.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> t = [device newTextureWithDescriptor:td];
        if (!t)
            return false;
        [t replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)width, (NSUInteger)height)
             mipmapLevel:0
               withBytes:pixels
             bytesPerRow:(NSUInteger)width * 4];
        if (mipmap && t.mipmapLevelCount > 1) {
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
            [b generateMipmapsForTexture:t];
            [b endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
        }
        textures[slot] = t;
    }
    return true;
}

/* Frames with draws not yet sent that use texture slot: sent now, so
 * that what they drew with is what they get (before it changes or goes). */
static void flush_users(int slot)
{
    for (int i = 0; i < MAX_FRAMES; i++) {
        R3DFrame *o = frames[i];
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

void r3dh_texture_drop(int slot)
{
    if (slot > 0 && slot < MAX_TEXTURES && textures[slot]) {
        flush_users(slot);
        textures[slot] = nil;
    }
}

bool r3dh_texture_make_gl(int slot, int dims, int width, int height, int depth, int levels)
{
    if (slot <= 0 || slot >= MAX_TEXTURES || !r3dh_available())
        return false;
    @autoreleasepool {
        MTLTextureDescriptor *td = [MTLTextureDescriptor new];
        td.textureType = dims == 3 ? MTLTextureType3D : MTLTextureType2D;
        td.pixelFormat = MTLPixelFormatBGRA8Unorm;
        td.width = (NSUInteger)width;
        td.height = (NSUInteger)height;
        td.depth = dims == 3 ? (NSUInteger)depth : 1;
        td.mipmapLevelCount = (NSUInteger)(levels < 1 ? 1 : levels);
        td.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> t = [device newTextureWithDescriptor:td];
        if (!t)
            return false;
        textures[slot] = t;
    }
    return true;
}

void r3dh_texture_upload(int slot, int level, int x, int y, int z, int width, int height, int depth,
                         const uint32_t *pixels)
{
    id<MTLTexture> t = r3dh_texture_live(slot) ? textures[slot] : nil;
    if (!t || level < 0 || (NSUInteger)level >= t.mipmapLevelCount)
        return;
    flush_users(slot);
    NSUInteger lw = t.width >> level, lh = t.height >> level, ld = t.textureType == MTLTextureType3D ? t.depth >> level : 1;
    lw = lw ? lw : 1, lh = lh ? lh : 1, ld = ld ? ld : 1;
    if (x < 0 || y < 0 || z < 0 || (NSUInteger)(x + width) > lw || (NSUInteger)(y + height) > lh ||
        (NSUInteger)(z + depth) > ld)
        return;
    [t replaceRegion:MTLRegionMake3D((NSUInteger)x, (NSUInteger)y, (NSUInteger)z, (NSUInteger)width,
                                     (NSUInteger)height, (NSUInteger)depth)
         mipmapLevel:(NSUInteger)level
               slice:0
           withBytes:pixels
         bytesPerRow:(NSUInteger)width * 4
       bytesPerImage:(NSUInteger)width * (NSUInteger)height * 4];
}

bool r3dh_texture_live(int slot) { return slot > 0 && slot < MAX_TEXTURES && textures[slot] != nil; }

/* Through a shared buffer, whatever the texture's storage. */
void r3dh_texture_read(int slot, uint32_t *pixels)
{
    id<MTLTexture> t = r3dh_texture_live(slot) ? textures[slot] : nil;
    if (!t)
        return;
    @autoreleasepool {
        NSUInteger w = t.width, h = t.height;
        id<MTLBuffer> buf = [device newBufferWithLength:w * h * 4 options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        [b copyFromTexture:t
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(w, h, 1)
                        toBuffer:buf
               destinationOffset:0
          destinationBytesPerRow:w * 4
        destinationBytesPerImage:w * h * 4];
        [b endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        memcpy(pixels, [buf contents], w * h * 4);
    }
}

void r3dh_drop_all(void)
{
    for (int i = 0; i < MAX_FRAMES; i++)
        r3dh_frame_drop(i);
    for (int i = 0; i < MAX_TEXTURES; i++)
        textures[i] = nil;
}
#endif
