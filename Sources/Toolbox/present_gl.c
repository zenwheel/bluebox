/*
 * present.h on OpenGL (Linux): the classic screen decoded, scaled and
 * shown by the GPU, as present_metal.m does it on macOS.
 *
 * One copy of the screen serves every surface: the rows written since the
 * last refresh (dirty.c) compared with it and copied into it by the
 * processor, and only the rows that changed uploaded, as the screen's own
 * bytes, into a texture of bytes (four a texel where the rows are a whole
 * number of words, else one; normalized, as GSK's own textures, each
 * byte read back exactly: integer textures were the one thing here GSK
 * never uses, and drivers translating for another GPU, as virgl does,
 * are least tried there).  Once a second while the emulator
 * runs everything is compared, the safety net under the tracking.  The
 * fragment shader decodes the bytes at every depth (1, 2, 4 and 8 bits
 * through the video hardware's colours, 16 and 32 bits direct), then the
 * gamma and fades and After Dark's brightness, in whole numbers (two forms
 * of the shader: float arithmetic, or integers), so that at
 * 1x it shows exactly what machine_screen_rgba makes; the window's shape,
 * its kept pixels (rootless, where a window in front covers it: only their
 * changed rect goes up) and the desktop left out are textures too.  Whole
 * scales sample the nearest pixel, others a sharp bilinear (each pixel a
 * flat square but for a band of one output pixel at its edges).
 *
 * A surface draws into a texture of its own, kept between refreshes: only
 * the output rows the changed screen rows cover are drawn again (a
 * scissor), and the host is told that rect, with a fence after the
 * drawing (present_gl_layer).  The GTK host wraps the texture for GSK
 * (GdkGLTextureBuilder), which shows it without copying it.
 *
 * Unlike Metal's there is no thread of the presenter's own: GTK draws on
 * its main thread, in the host's GL context (GdkGLContext, sharing its
 * textures with GSK's), so the refreshes are handled there, at the host's
 * frame clock's ticks (present_vsync), and the copy and the drawing are
 * cheap enough to: the processor's part is the compare and copy of the
 * rows written, the conversion is the GPU's.  Without a host's context
 * (tests, benchmarks) the presenter makes one of its own with EGL and no
 * display (Mesa's surfaceless platform, as r3d_gl.c does), current only
 * while it draws, on whichever thread asks.
 *
 * The copy is the presenter's own memory, never guest pages wrapped, so
 * guest memory mapped again under it (present_memory_changing) wants
 * nothing but a new copy when the screen's page moved.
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
#include "machine.h"
#include "mem.h"
#include "present.h"
#include "present_backend.h"

/* Everything this file keeps is the host's (GL's objects, the copy of the
 * screen), never saved (bbstate.h). */
#pragma clang section bss = "bbhostz" data = "bbhost"

/* ---- The shaders ---- */

static const char *vertex_source =
    "in vec2 pos;\n"
    "void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";

/* Two forms of the same fragment shader, each drawing exactly what
 * machine_screen_rgba makes.  Output row 0 (the texture's first row in
 * memory, gl_FragCoord.y 0.5) is the top: GDK's GL textures and
 * glReadPixels both take the first row as the top.
 *
 * The float form, the default: every value a whole number held in a
 * float (bytes, shifts as divisions by powers of two, masks as remainders,
 * a word's byte picked by comparisons), so nothing but float arithmetic,
 * texelFetch and float uniforms.  Exact: the numbers stay far below 2^24,
 * and each division is floor((a + 0.5) / d), half a step from any whole
 * number, so a GPU's approximate division still lands on the right one.
 * Drivers that pass the shader on to another GPU's compiler (virgl to the
 * host's GL, which may be ANGLE on Metal) have the least to translate. */
static const char *fragment_float_source =
    "uniform sampler2D src;\n"
    "uniform sampler2D clut;\n"
    "uniform sampler2D lut;\n"
    "uniform sampler2D shape;\n"
    "uniform sampler2D desk;\n"
    "uniform sampler2D kept;\n"
    "uniform sampler2D l3d;\n"
    "#define AT(t, p) floor(texelFetch(t, ivec2(p), 0) * 255.0 + 0.5)\n"
    "uniform vec2 origin, size, dst;\n"
    "uniform float width, height, depth, brightness, lut_on, sharp, by_word;\n"
    "uniform float has_shape, shape_x, shape_y, shape_w, shape_h, has_desk, has_kept, has3d;\n"
    "uniform vec4 clip;\n"
    "out vec4 frag;\n"
    "float idiv(float a, float d) { return floor((a + 0.5) / d); }\n"
    "vec3 idiv(vec3 a, float d) { return floor((a + 0.5) / d); }\n"
    "float imod(float a, float d) { return a - d * idiv(a, d); }\n"
    "vec3 imod(vec3 a, float d) { return a - d * idiv(a, d); }\n"
    "float p2(float n) { return floor(exp2(n) + 0.5); }\n"
    "float byte_at(float off, float y) {\n"
    "  if (by_word != 0.0) {\n"
    "    vec4 t = AT(src, vec2(idiv(off, 4.0), y));\n"
    "    float k = imod(off, 4.0);\n"
    "    return k < 0.5 ? t.r : k < 1.5 ? t.g : k < 2.5 ? t.b : t.a;\n"
    "  }\n"
    "  return AT(src, vec2(off, y)).r;\n"
    "}\n"
    "vec3 px(float x, float y) {\n"
    "  vec3 c;\n"
    "  if (x < 0.0 || y < 0.0 || x >= width || y >= height) c = vec3(255.0);\n"
    "  else if (has3d != 0.0 && AT(l3d, vec2(x, y)).a != 0.0) c = AT(l3d, vec2(x, y)).rgb;\n"
    "  else if (depth == 32.0) {\n"
    "    if (by_word != 0.0) c = AT(src, vec2(x, y)).gba;\n"
    "    else c = vec3(byte_at(x * 4.0 + 1.0, y), byte_at(x * 4.0 + 2.0, y), byte_at(x * 4.0 + 3.0, y));\n"
    "  } else if (depth == 16.0) {\n"
    "    float v = byte_at(x * 2.0, y) * 256.0 + byte_at(x * 2.0 + 1.0, y);\n"
    "    vec3 f = imod(vec3(idiv(v, 1024.0), idiv(v, 32.0), v), 32.0);\n"
    "    c = f * 8.0 + idiv(f, 4.0);\n"
    "  } else {\n"
    "    float v;\n"
    "    if (depth == 8.0) v = byte_at(x, y);\n"
    "    else { float bit = x * depth;\n"
    "           v = imod(idiv(byte_at(idiv(bit, 8.0), y), p2(8.0 - depth - imod(bit, 8.0))), p2(depth)); }\n"
    "    if (depth == 1.0) c = v != 0.0 ? vec3(0.0) : vec3(255.0);\n"
    "    else c = AT(clut, vec2(v, 0.0)).rgb;\n"
    "  }\n"
    "  if (lut_on != 0.0) c = vec3(AT(lut, vec2(c.r, 0.0)).r, AT(lut, vec2(c.g, 1.0)).r, AT(lut, vec2(c.b, 2.0)).r);\n"
    "  if (brightness != 255.0) c = idiv(c * brightness, 255.0);\n"
    "  return c;\n"
    "}\n"
    "vec3 pw(vec2 p) {\n"
    "  if (has_shape != 0.0) {\n"
    "    vec2 k = p - vec2(shape_x, shape_y);\n"
    "    if (k.x >= 0.0 && k.y >= 0.0 && k.x < shape_w && k.y < shape_h && AT(shape, k).r == 2.0) {\n"
    "      if (has_kept != 0.0) { vec4 o = AT(kept, k); if (o.a != 0.0) return o.rgb; }\n"
    "      return vec3(255.0);\n"
    "    }\n"
    "  }\n"
    "  return px(p.x, p.y);\n"
    "}\n"
    "vec3 pf(vec2 p) { return pw(clamp(p, clip.xy, clip.zw)); }\n"
    "void main() {\n"
    "  vec2 t = origin + gl_FragCoord.xy * (size / dst);\n"
    "  vec2 fl = floor(t);\n"
    "  vec3 c;\n"
    "  if (sharp == 0.0) c = pw(fl);\n"
    "  else {\n"
    "    vec2 scale = dst / size, f = t - fl - 0.5, r = 0.5 - 0.5 / scale;\n"
    "    vec2 m = fl + (f - clamp(f, -r, r)) * scale;\n"
    "    vec2 b = floor(m), w = m - b;\n"
    "    c = mix(mix(pf(b), pf(b + vec2(1.0, 0.0)), w.x), mix(pf(b + vec2(0.0, 1.0)), pf(b + vec2(1.0, 1.0)), w.x), w.y);\n"
    "  }\n"
    "  float a = 1.0;\n"
    "  if (has_shape != 0.0) {\n"
    "    vec2 k = fl - vec2(shape_x, shape_y);\n"
    "    if (k.x >= 0.0 && k.y >= 0.0 && k.x < shape_w && k.y < shape_h && AT(shape, k).r == 0.0) a = 0.0;\n"
    "  }\n"
    "  if (has_desk != 0.0 && fl.x >= 0.0 && fl.y >= 0.0 && fl.x < width && fl.y < height && AT(desk, fl).r == 0.0) a = 0.0;\n"
    "  frag = vec4(c / 255.0 * a, a);\n"
    "}\n";

/* The integer form (Metal's fs, present_metal.m, the same arithmetic):
 * unsigned ints, shifts and masks, a word's byte by a dynamic index, int
 * uniforms.  Taken when the float form can't be (BLUEBOX_PRESENT_GL_SHADER
 * =int, or the host's self-test finding the float form's drawing black). */
static const char *fragment_int_source =
    "uniform sampler2D src;\n"   /* the screen's rows, its bytes */
    "uniform sampler2D clut;\n"  /* 256 x 1: the video hardware's colours */
    "uniform sampler2D lut;\n"   /* 256 x 3: the gamma and fades, r g b */
    "uniform sampler2D shape;\n" /* the window's shape: 0 out, 1 in, 2 under a window in front */
    "uniform sampler2D desk;\n"  /* 0 where the desktop shows */
    "uniform sampler2D kept;\n"  /* the window's own pixels where its shape is 2 */
    "uniform sampler2D l3d;\n"   /* 3D frames shown on the GPU: their colours, alpha 255 where shown */
    /* A texel's bytes as they went up (each k/255 exactly, so rounding
     * gives k back). */
    "#define AT(t, p) uvec4(texelFetch(t, p, 0) * 255.0 + 0.5)\n"
    "uniform vec2 origin, size, dst;\n"
    "uniform int width, height, depth, brightness, lut_on, sharp, by_word;\n"
    "uniform int has_shape, shape_x, shape_y, shape_w, shape_h, has_desk, has_kept, has3d;\n"
    "uniform ivec4 clip;\n"
    "out vec4 frag;\n"
    "uint byte_at(int off, int y) {\n"
    "  if (by_word != 0) return AT(src, ivec2(off >> 2, y))[off & 3];\n"
    "  return AT(src, ivec2(off, y)).r;\n"
    "}\n"
    /* A pixel as machine_screen_rgba makes it: white off the screen. */
    "uvec3 px(int x, int y) {\n"
    "  uvec3 c;\n"
    "  if (x < 0 || y < 0 || x >= width || y >= height) c = uvec3(255u);\n"
    "  else if (has3d != 0 && AT(l3d, ivec2(x, y)).a != 0u) c = AT(l3d, ivec2(x, y)).rgb;\n"
    "  else if (depth == 32) {\n"
    "    if (by_word != 0) c = AT(src, ivec2(x, y)).gba;\n"
    "    else c = uvec3(byte_at(x * 4 + 1, y), byte_at(x * 4 + 2, y), byte_at(x * 4 + 3, y));\n"
    "  } else if (depth == 16) {\n"
    "    uint v = (byte_at(x * 2, y) << 8) | byte_at(x * 2 + 1, y);\n"
    "    uvec3 f = uvec3((v >> 10) & 31u, (v >> 5) & 31u, v & 31u); c = (f << 3) | (f >> 2);\n"
    "  } else {\n"
    "    uint v;\n"
    "    if (depth == 8) v = byte_at(x, y);\n"
    "    else { int bit = x * depth;\n"
    "           v = (byte_at(bit >> 3, y) >> uint(8 - depth - (bit & 7))) & ((1u << uint(depth)) - 1u); }\n"
    "    if (depth == 1) c = v != 0u ? uvec3(0u) : uvec3(255u);\n"
    "    else c = AT(clut, ivec2(int(v), 0)).rgb;\n"
    "  }\n"
    "  if (lut_on != 0) c = uvec3(AT(lut, ivec2(int(c.r), 0)).r, AT(lut, ivec2(int(c.g), 1)).r,\n"
    "                         AT(lut, ivec2(int(c.b), 2)).r);\n"
    "  if (brightness != 255) c = c * uint(brightness) / 255u;\n"
    "  return c;\n"
    "}\n"
    /* The window's pixel: under a window in front (2), its own kept one,
     * white where it has none (machine_screen_rgba_bands). */
    "uvec3 pw(ivec2 p) {\n"
    "  if (has_shape != 0) {\n"
    "    ivec2 k = p - ivec2(shape_x, shape_y);\n"
    "    if (k.x >= 0 && k.y >= 0 && k.x < shape_w && k.y < shape_h && AT(shape, k).r == 2u) {\n"
    "      if (has_kept != 0) { uvec4 o = AT(kept, k); if (o.a != 0u) return o.rgb; }\n"
    "      return uvec3(255u);\n"
    "    }\n"
    "  }\n"
    "  return px(p.x, p.y);\n"
    "}\n"
    "vec3 pf(ivec2 p) { return vec3(pw(clamp(p, clip.xy, clip.zw))); }\n"
    "void main() {\n"
    "  vec2 t = origin + gl_FragCoord.xy * (size / dst);\n"
    "  vec2 fl = floor(t);\n"
    "  ivec2 p = ivec2(fl);\n"
    "  vec3 c;\n"
    "  if (sharp == 0) c = vec3(pw(p));\n"
    "  else {\n"
    "    vec2 scale = dst / size, f = t - fl - 0.5, r = 0.5 - 0.5 / scale;\n"
    "    vec2 m = fl + (f - clamp(f, -r, r)) * scale;\n"
    "    vec2 b = floor(m), w = m - b; ivec2 q = ivec2(b);\n"
    "    c = mix(mix(pf(q), pf(q + ivec2(1, 0)), w.x), mix(pf(q + ivec2(0, 1)), pf(q + ivec2(1, 1)), w.x), w.y);\n"
    "  }\n"
    "  float a = 1.0;\n"
    "  if (has_shape != 0) {\n"
    "    ivec2 k = p - ivec2(shape_x, shape_y);\n"
    "    if (k.x >= 0 && k.y >= 0 && k.x < shape_w && k.y < shape_h && AT(shape, k).r == 0u) a = 0.0;\n"
    "  }\n"
    "  if (has_desk != 0 && p.x >= 0 && p.y >= 0 && p.x < width && p.y < height && AT(desk, p).r == 0u) a = 0.0;\n"
    "  frag = vec4(c / 255.0 * a, a);\n"
    "}\n";

/* The 3D layer drawn (3D frames shown on the GPU): each frame's pixels
 * where its mask says, at the screen's place, its colours as the screen's
 * depth keeps them (16 bits: five bits a channel, widened as the screen
 * shader widens them), alpha 255; the screen shader takes the layer's
 * pixel wherever its alpha isn't 0.  A frame scaled to its place takes
 * CopyBits's pixel: the frame's sorg + p * ssize / dsize, whole numbers
 * (the float division's quotient put right by its products, which are
 * exact).  Float arithmetic only, as the screen's float form. */
static const char *layer_source =
    "uniform sampler2D frame;\n"
    "uniform sampler2D mask;\n"
    "uniform vec2 org, sorg, ssize, dsize;\n"
    "uniform float sixteen;\n"
    "#define AT(t, p) floor(texelFetch(t, ivec2(p), 0) * 255.0 + 0.5)\n"
    "out vec4 frag;\n"
    "vec2 quot(vec2 a, vec2 d) {\n"
    "  vec2 q = floor((a + 0.5) / d);\n"
    "  q -= vec2(greaterThan(q * d, a));\n"
    "  q += vec2(lessThanEqual((q + 1.0) * d, a));\n"
    "  return q;\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = floor(gl_FragCoord.xy) - org;\n"
    "  if (AT(mask, p).r == 0.0) discard;\n"
    "  vec2 f = ssize == dsize ? sorg + p : sorg + quot(p * ssize, dsize);\n"
    "  vec3 c = AT(frame, f).rgb;\n"
    "  if (sixteen != 0.0) { vec3 f = floor((c + 0.5) / 8.0); c = f * 8.0 + floor((f + 0.5) / 4.0); }\n"
    "  frag = vec4(c / 255.0, 1.0);\n"
    "}\n";

enum {
    U_ORIGIN, U_SIZE, U_DST, U_WIDTH, U_HEIGHT, U_DEPTH, U_BRIGHTNESS, U_LUT_ON, U_SHARP, U_PACKED, U_HAS_SHAPE,
    U_SHAPE_X, U_SHAPE_Y, U_SHAPE_W, U_SHAPE_H, U_HAS_DESK, U_HAS_KEPT, U_HAS3D, U_CLIP, U_COUNT
};
static const char *const uniform_names[U_COUNT] = {
    "origin", "size", "dst", "width", "height", "depth", "brightness", "lut_on", "sharp", "by_word", "has_shape",
    "shape_x", "shape_y", "shape_w", "shape_h", "has_desk", "has_kept", "has3d", "clip"
};
/* The texture units: src, clut, lut, shape, desk, kept, l3d. */
enum { UNITS = 7 };
static const char *const sampler_names[UNITS] = { "src", "clut", "lut", "shape", "desk", "kept", "l3d" };

/* Everything looked at once in this many refreshes when anything ran:
 * the safety net under the tracking of writes, or the comparison without
 * it (present_metal.m's). */
enum { MAX_BANDS = 64, FULL_EVERY = 60, SCAN_AT_LEAST = 30, MAX_SYNCS = 256 };

struct present_surface {
    const present_gl_layer *layer; /* NULL: drawn offscreen only (tests) */
    double x, y, w, h;
    int pw, ph;
    uint8_t *shape;
    int sw, sh;
    bool shape_dirty, desktop, visible, needs;
    GLuint shape_tex;
    /* Rootless: the window's kept pixels (kw x kh RGBA), the rect of them
     * not yet on the GPU (left, top, right, bottom), and the last that
     * went up (x, y, w, h: present_surface_offscreen's). */
    uint8_t *kept;
    int kw, kh;
    int32_t kdirty[4], kup[4];
    GLuint kept_tex;
    int ktw, kth; /* kept_tex's size */
    /* What it draws into, kept between refreshes. */
    GLuint out_tex, fbo;
    int out_w, out_h;
    GLuint blank_tex; /* BLUEBOX_PRESENT_GL_TEST=hide: what the host is handed instead */
    struct present_surface *next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int started = -1;
static struct present_surface *surfaces;

/* The context: the host's (made current by its function), or our own. */
static bool (*host_current)(void *);
static void *host_ctx;
static bool gles, host_given, software;
static char renderer[128];
static EGLDisplay own_display = EGL_NO_DISPLAY;
static EGLContext own_context = EGL_NO_CONTEXT;

/* A screen shader linked: its uniforms, and which form (fl: the float one). */
struct screen_prog {
    GLuint id;
    GLint u[U_COUNT];
    bool fl;
};
static struct screen_prog prog;
/* The forms tried in this run (1: the int one, 2: the float one). */
static int forms_tried;
static GLuint vao, vbo, src_tex, clut_tex, lut_tex, desk_tex, hold_tex, dummy, dummy4;
static int src_w, src_h, desk_w, desk_h, hold_w, hold_h;
static bool src_packed;

/* The copy of the screen the surfaces are drawn from: its form, and its
 * rows (the processor's copy; the texture has the same). */
static present_state shown_state;
static bool copy_valid, desk_valid;
static uint8_t *rows;
static size_t rows_cap;
static uint64_t dirty_seen, progress_seen;
static int since_full;
/* A window move shown whole (present_hold.c): the hold drawn last, and
 * whether the moved window's own pixels are in hold_tex. */
static uint64_t hold_seen;
static bool holding, hold_win;
/* Fences the host is done with, deleted at the next refresh (in our
 * context, which the host's thread may not have current when it lets go). */
static pthread_mutex_t sync_lock = PTHREAD_MUTEX_INITIALIZER; /* (a host lets go inside a refresh, its old texture replaced) */
static GLsync dead_syncs[MAX_SYNCS];
static int ndead;
/* Each refresh waited for until the GPU has done it (present_gl_set_finish). */
static bool finish_mode;
/* BLUEBOX_PRESENT_GL_TEST=hide, for trying the host's self-test: the host
 * handed a texture never drawn, as if its renderer couldn't see ours. */
static bool test_hide;
/* BLUEBOX_PRESENT_GL_TEST=drop: the first form's drawing skipped, as a
 * driver that drops a shader it can't translate does (the host's ladder
 * of forms tried). */
static bool test_drop;
/* BLUEBOX_DEBUG_HOST: what draws, and GL's errors after each step. */
static int debug = -1;
static int errors_told;

/* 3D frames shown on the GPU (present_gl_3d_show): each by its frame's
 * slot in r3d_gl.c, its two buffers as that context's EGLImages and as
 * textures of ours, the one shown and the fence after its drawing there,
 * our fence after the last drawing that read each, where it goes and its
 * mask.  Changed by the machine's thread and drawn by the host's, under
 * f3d_lock (the whole of a drawing of the layer, so that r3d_gl waiting
 * for a buffer (present_gl_3d_wait) waits for it). */
enum { MAX_3D = 16 };
struct frame3d {
    int slot; /* -1: a free entry */
    bool on, gone;
    void *image[2];
    GLuint tex[2];
    EGLSyncKHR read[2];
    int ring;
    EGLSyncKHR ready;
    present_3d_place p; /* (x, y, w, h: the screen's rectangle, the mask's size) */
    int depth;
    uint8_t *mask;
    bool mask_new;
    GLuint mask_tex;
};
static pthread_mutex_t f3d_lock = PTHREAD_MUTEX_INITIALIZER;
static struct frame3d f3d[MAX_3D];
static bool f3d_init;
/* Changed since the layer was drawn, and the screen rows that changed. */
static bool f3d_changed;
static int f3d_y0, f3d_y1;
/* What draws them: the display, EGL's and GL's functions, the layer (the
 * screen's size, RGBA8) and its program. */
typedef void (*image_target_fn)(GLenum target, void *image);
static EGLDisplay gl3d_display = EGL_NO_DISPLAY;
static bool gl3d_ok;
static image_target_fn image_target;
static PFNEGLCREATESYNCKHRPROC create_sync;
static PFNEGLDESTROYSYNCKHRPROC destroy_sync;
static PFNEGLCLIENTWAITSYNCKHRPROC client_wait;
static PFNEGLWAITSYNCKHRPROC server_wait;
static GLuint l3d_prog, l3d_tex, l3d_fbo;
static GLint l3d_u_org, l3d_u_sorg, l3d_u_ssize, l3d_u_dsize, l3d_u_sixteen;
static int l3d_w, l3d_h;
static bool l3d_any; /* anything in the layer */

/* With the context current: whether GL has no error, any there was told
 * with the step it followed (a few at most, more with BLUEBOX_DEBUG_HOST). */
static bool gl_ok(const char *step)
{
    bool ok = true;
    for (int i = 0; i < 8; i++) {
        GLenum e = glGetError();
        if (e == GL_NO_ERROR)
            break;
        ok = false;
        if (errors_told < (debug == 1 ? 200 : 8)) {
            errors_told++;
            fprintf(stderr, "present: GL error 0x%04x after %s\n", e, step);
        }
    }
    return ok;
}

/* ... looked at only with BLUEBOX_DEBUG_HOST (glGetError may wait for
 * the GPU on some drivers). */
static void gl_step(const char *step)
{
    if (debug == 1)
        gl_ok(step);
}

/* ---- The context ---- */

static EGLDisplay open_display(void)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC get = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    const char *ext = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    EGLint major, minor;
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

/* Our own context: OpenGL 3.2 core without a surface, or OpenGL ES 3.0
 * with BLUEBOX_PRESENT_GL_ES=1 (tests: the ES path GTK takes on most
 * drivers). */
static bool own_init(void)
{
    const char *es = getenv("BLUEBOX_PRESENT_GL_ES");
    gles = es && es[0] == '1';
    own_display = open_display();
    if (own_display == EGL_NO_DISPLAY || !eglBindAPI(gles ? EGL_OPENGL_ES_API : EGL_OPENGL_API))
        return false;
    const char *ext = eglQueryString(own_display, EGL_EXTENSIONS);
    if (!ext || !strstr(ext, "EGL_KHR_surfaceless_context"))
        return false;
    EGLConfig config = EGL_NO_CONFIG_KHR;
    if (!strstr(ext, "EGL_KHR_no_config_context") && !strstr(ext, "EGL_MESA_configless_context")) {
        EGLint n = 0;
        const EGLint want[] = { EGL_RENDERABLE_TYPE, gles ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_BIT, EGL_NONE };
        if (!eglChooseConfig(own_display, want, &config, 1, &n) || n < 1)
            return false;
    }
    static const EGLint attrs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2,
                                    EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
    static const EGLint es_attrs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE };
    own_context = eglCreateContext(own_display, config, EGL_NO_CONTEXT, gles ? es_attrs : attrs);
    return own_context != EGL_NO_CONTEXT;
}

/* With the lock held: the context current on this thread. */
static bool current(void)
{
    if (host_current)
        return host_current(host_ctx);
    return own_context != EGL_NO_CONTEXT && eglMakeCurrent(own_display, EGL_NO_SURFACE, EGL_NO_SURFACE, own_context);
}

/* ... and let go of (our own, so another thread may take it). */
static void done_current(void)
{
    if (!host_current && own_context != EGL_NO_CONTEXT)
        eglMakeCurrent(own_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

/* With the context current: what draws, and whether it is the processor. */
static void read_renderer(void)
{
    const char *r = (const char *)glGetString(GL_RENDERER);
    snprintf(renderer, sizeof renderer, "%s", r ? r : "?");
    software = strstr(renderer, "llvmpipe") || strstr(renderer, "softpipe") || strstr(renderer, "swrast") ||
               strstr(renderer, "Software") || strstr(renderer, "lavapipe");
}

static void probe_run(void);
static void setup_3d(void);
static void stop_3d(void);

bool present_gl_use_context(bool (*make_current)(void *), void *ctx, bool es)
{
    pthread_mutex_lock(&lock);
    bool ok = started < 0 && make_current && make_current(ctx);
    if (ok) {
        host_current = make_current;
        host_ctx = ctx;
        gles = es;
        host_given = true;
        read_renderer();
        const char *pr = getenv("BLUEBOX_PRESENT_GL_PROBE");
        if (pr && pr[0] == '1')
            probe_run();
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

const char *present_gl_renderer(void) { return renderer; }
bool present_gl_software(void) { return software; }

/* A shader compiled (0 if it didn't), the compiler's log (warnings too)
 * appended to log. */
static GLuint shader(GLenum kind, const char *body, char *log, size_t len)
{
    const char *head = gles ? "#version 300 es\nprecision highp float;\nprecision highp int;\n"
                              "precision highp sampler2D;\n"
                            : "#version 150\n";
    const char *parts[2] = { head, body };
    GLuint s = glCreateShader(kind);
    glShaderSource(s, 2, parts, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    size_t at = strlen(log);
    if (at + 1 < len)
        glGetShaderInfoLog(s, (GLsizei)(len - at), NULL, log + at);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

/* A program of the vertex shader and fragment shader fs (0 if it doesn't
 * compile or link), the logs in log. */
static GLuint link_program(const char *fs_body, char *log, size_t len)
{
    log[0] = 0;
    GLuint vs = shader(GL_VERTEX_SHADER, vertex_source, log, len), fs = shader(GL_FRAGMENT_SHADER, fs_body, log, len);
    if (!vs || !fs) {
        if (vs)
            glDeleteShader(vs);
        if (fs)
            glDeleteShader(fs);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    size_t at = strlen(log);
    if (at + 1 < len)
        glGetProgramInfoLog(p, (GLsizei)(len - at), NULL, log + at);
    if (!ok) {
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

/* The screen shader in form fl (the float one, else the int one) linked
 * into *p, its samplers given their units; false (and why in log) if it
 * can't be. */
static bool build_screen(struct screen_prog *p, bool fl, char *log, size_t len)
{
    memset(p, 0, sizeof *p);
    p->fl = fl;
    p->id = link_program(fl ? fragment_float_source : fragment_int_source, log, len);
    if (!p->id)
        return false;
    glUseProgram(p->id);
    for (int i = 0; i < U_COUNT; i++)
        p->u[i] = glGetUniformLocation(p->id, uniform_names[i]);
    for (int i = 0; i < UNITS; i++)
        glUniform1i(glGetUniformLocation(p->id, sampler_names[i]), i);
    return true;
}

/* The screen shader's uniforms: f origin, size and dst (pairs), iv the
 * rest by their U_ numbers (clip's four from U_CLIP), as floats to the
 * float form. */
static void screen_uniforms(const struct screen_prog *p, const float f[6], const int iv[U_COUNT + 3])
{
    glUseProgram(p->id);
    glUniform2f(p->u[U_ORIGIN], f[0], f[1]);
    glUniform2f(p->u[U_SIZE], f[2], f[3]);
    glUniform2f(p->u[U_DST], f[4], f[5]);
    for (int i = U_WIDTH; i < U_CLIP; i++) {
        if (p->fl)
            glUniform1f(p->u[i], (float)iv[i]);
        else
            glUniform1i(p->u[i], iv[i]);
    }
    const int *c = iv + U_CLIP;
    if (p->fl)
        glUniform4f(p->u[U_CLIP], (float)c[0], (float)c[1], (float)c[2], (float)c[3]);
    else
        glUniform4i(p->u[U_CLIP], c[0], c[1], c[2], c[3]);
}

const char *present_gl_shader_name(void) { return started == 1 ? (prog.fl ? "float" : "int") : "none"; }

/* A texture of bytes: one a texel (GL_RED) or four (GL_RGBA). */
static GLuint byte_texture(GLenum format, int w, int h, const void *px)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, format == GL_RED ? GL_R8 : GL_RGBA8, w, h, 0, format, GL_UNSIGNED_BYTE, px);
    return t;
}

/* With the context current: the program and the small textures. */
static bool setup(void)
{
    /* The float form unless BLUEBOX_PRESENT_GL_SHADER=int; the other if
     * the one asked for won't build. */
    const char *form = getenv("BLUEBOX_PRESENT_GL_SHADER");
    bool fl = !(form && !strcmp(form, "int"));
    char log[2048];
    forms_tried = 0;
    for (int i = 0; i < 2; i++, fl = !fl) {
        forms_tried |= fl ? 2 : 1;
        if (build_screen(&prog, fl, log, sizeof log))
            break;
        fprintf(stderr, "present: the screen's %s shader didn't build: %s\n", fl ? "float" : "int", log);
        if (i == 1)
            return false;
    }
    /* One triangle over the whole target, from a buffer as GSK draws
     * (not made up from gl_VertexID). */
    static const float corners[6] = { -1, -1, 3, -1, -1, 3 };
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof corners, corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    uint8_t one = 1, white[4] = { 255, 255, 255, 255 };
    dummy = byte_texture(GL_RED, 1, 1, &one);
    dummy4 = byte_texture(GL_RGBA, 1, 1, white);
    clut_tex = byte_texture(GL_RGBA, 256, 1, NULL);
    lut_tex = byte_texture(GL_RED, 256, 3, NULL);
    return gl_ok("setup");
}

bool present_start(void)
{
    if (started >= 0)
        return started;
    pthread_mutex_lock(&lock);
    started = 0;
    debug = getenv("BLUEBOX_DEBUG_HOST") != NULL;
    const char *test = getenv("BLUEBOX_PRESENT_GL_TEST");
    test_hide = test && !strcmp(test, "hide");
    test_drop = test && !strcmp(test, "drop");
    const char *e = getenv("BLUEBOX_PRESENT_GL");
    if (!(e && e[0] == '0') && (host_given || own_init()) && current()) {
        if (!host_given)
            read_renderer();
        if (debug) {
            const char *v = (const char *)glGetString(GL_VENDOR), *r = (const char *)glGetString(GL_RENDERER),
                       *ver = (const char *)glGetString(GL_VERSION),
                       *sl = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
            fprintf(stderr, "present: GL vendor %s, renderer %s, version %s, GLSL %s, %s context (%s); textures of bytes, "
                            "drawn into RGBA8\n", v ? v : "?", r ? r : "?", ver ? ver : "?", sl ? sl : "?",
                    gles ? "OpenGL ES" : "OpenGL", host_given ? "the host's" : "our own");
        }
        started = setup();
        if (started && debug)
            fprintf(stderr, "present: the screen's shader in its %s form\n", prog.fl ? "float" : "int");
        if (started)
            setup_3d();
        if (!started)
            fprintf(stderr, "present: the GPU presenter couldn't start on %s: the screen is drawn by the CPU\n", renderer);
        done_current();
    }
    pthread_mutex_unlock(&lock);
    return started == 1;
}

const char *present_path(void) { return started == 1 ? "gl" : "cpu"; }

bool present_force_path(const char *name) { return !strcmp(name, "gl") && present_start(); }

void present_memory_changing(void *lo, size_t len)
{
    (void)len;
    if (started != 1 || lo)
        return; /* the copy is ours: pages mapped again under it change nothing */
    pthread_mutex_lock(&lock);
    copy_valid = false; /* the screen's page moved */
    pthread_mutex_unlock(&lock);
}

void present_gl_release_sync(void *sync)
{
    if (!sync)
        return;
    pthread_mutex_lock(&sync_lock);
    if (ndead < MAX_SYNCS)
        dead_syncs[ndead++] = sync;
    pthread_mutex_unlock(&sync_lock);
}

/* ---- Surfaces ---- */

present_surface *present_surface_new(void *layer)
{
    if (!present_start())
        return NULL;
    struct present_surface *s = bb_host_calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->layer = layer;
    s->visible = true;
    s->needs = true;
    pthread_mutex_lock(&lock);
    s->next = surfaces;
    surfaces = s;
    pthread_mutex_unlock(&lock);
    return s;
}

/* With the lock held and the context current: s's GL objects gone. */
static void drop_objects(struct present_surface *s)
{
    GLuint t[4] = { s->shape_tex, s->kept_tex, s->out_tex, s->blank_tex };
    glDeleteTextures(4, t);
    if (s->fbo)
        glDeleteFramebuffers(1, &s->fbo);
    s->shape_tex = s->kept_tex = s->out_tex = s->blank_tex = s->fbo = 0;
}

void present_surface_free(present_surface *s)
{
    if (!s)
        return;
    pthread_mutex_lock(&lock);
    for (struct present_surface **p = &surfaces; *p; p = &(*p)->next)
        if (*p == s) {
            *p = s->next;
            break;
        }
    if ((s->shape_tex || s->kept_tex || s->out_tex) && current()) {
        drop_objects(s);
        done_current();
    }
    pthread_mutex_unlock(&lock);
    bb_host_free(s->shape);
    bb_host_free(s->kept);
    bb_host_free(s);
}

void present_surface_set(present_surface *s, double x, double y, double w, double h, int pixels_w, int pixels_h)
{
    if (!s)
        return;
    if (pixels_w < 1)
        pixels_w = 1;
    if (pixels_h < 1)
        pixels_h = 1;
    pthread_mutex_lock(&lock);
    if (s->x != x || s->y != y || s->w != w || s->h != h || s->pw != pixels_w || s->ph != pixels_h) {
        s->x = x, s->y = y, s->w = w, s->h = h;
        s->pw = pixels_w, s->ph = pixels_h;
        s->needs = true;
    }
    pthread_mutex_unlock(&lock);
}

void present_surface_set_shape(present_surface *s, const uint8_t *mask, int w, int h)
{
    if (!s)
        return;
    pthread_mutex_lock(&lock);
    if (!mask || w <= 0 || h <= 0) {
        if (s->shape) {
            bb_host_free(s->shape);
            s->shape = NULL;
            s->needs = true;
        }
    } else if (!s->shape || s->sw != w || s->sh != h || memcmp(s->shape, mask, (size_t)w * (size_t)h)) {
        bb_host_free(s->shape);
        s->shape = bb_host_malloc((size_t)w * (size_t)h);
        if (s->shape)
            memcpy(s->shape, mask, (size_t)w * (size_t)h);
        s->sw = w, s->sh = h;
        s->shape_dirty = s->needs = true;
    }
    pthread_mutex_unlock(&lock);
}

void present_surface_set_kept(present_surface *s, const uint8_t *rgba, int w, int h)
{
    if (!s)
        return;
    pthread_mutex_lock(&lock);
    if (!rgba || w <= 0 || h <= 0) {
        if (s->kept) {
            bb_host_free(s->kept);
            s->kept = NULL;
            s->needs = true;
        }
    } else if (!s->kept || s->kw != w || s->kh != h) {
        bb_host_free(s->kept);
        s->kept = bb_host_malloc((size_t)w * (size_t)h * 4);
        if (s->kept)
            memcpy(s->kept, rgba, (size_t)w * (size_t)h * 4);
        s->kw = w, s->kh = h;
        s->kdirty[0] = 0, s->kdirty[1] = 0, s->kdirty[2] = w, s->kdirty[3] = h;
        s->needs = true;
    } else if (present_rect_update(s->kept, rgba, w, h, 4, s->kdirty)) {
        s->needs = true;
    }
    pthread_mutex_unlock(&lock);
}

void present_surface_set_desktop(present_surface *s, bool leave_out)
{
    if (!s)
        return;
    pthread_mutex_lock(&lock);
    if (s->desktop != leave_out) {
        s->desktop = leave_out;
        s->needs = true;
        if (leave_out)
            desk_valid = false; /* not kept up to date meanwhile */
    }
    pthread_mutex_unlock(&lock);
}

void present_surface_set_visible(present_surface *s, bool visible)
{
    if (!s)
        return;
    pthread_mutex_lock(&lock);
    if (s->visible != visible) {
        s->visible = visible;
        if (visible)
            s->needs = true;
    }
    pthread_mutex_unlock(&lock);
}

/* ---- The copy of the screen ---- */

static bool in_bands(const int32_t *bands, int n, int y)
{
    for (int i = 0; i < n; i++)
        if (y >= bands[i * 2] && y < bands[i * 2 + 1])
            return true;
    return false;
}

/* With the context current: rows [y0, y1) of a page of the screen's form
 * (row_bytes a row) put in texture t (made again when the form changed:
 * *w, *h, the texture's; true then). */
static bool upload_rows(GLuint *t, int *w, int *h, const present_state *st, const uint8_t *page, int y0, int y1)
{
    bool packed = st->row_bytes % 4 == 0;
    int tw = packed ? (int)st->row_bytes / 4 : (int)st->row_bytes;
    bool made = false;
    if (!*t || *w != tw || *h != st->height || (t == &src_tex && packed != src_packed)) {
        if (*t)
            glDeleteTextures(1, t);
        *t = byte_texture(packed ? GL_RGBA : GL_RED, tw, st->height, NULL);
        *w = tw, *h = st->height;
        if (t == &src_tex)
            src_packed = packed;
        y0 = 0, y1 = st->height;
        made = true;
    }
    if (y1 > st->height)
        y1 = st->height;
    if (y1 <= y0)
        return made;
    glBindTexture(GL_TEXTURE_2D, *t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, packed ? 4 : 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y0, tw, y1 - y0, packed ? GL_RGBA : GL_RED, GL_UNSIGNED_BYTE,
                    page + (size_t)y0 * st->row_bytes);
    return made;
}

/* With the lock held and the context current: the copy brought up to date
 * with the screen and its changed rows uploaded.  The changed rows as
 * bands; *all when everything is to be drawn again. */
static int update_copy(int32_t *bands, bool force, bool *all, bool *scanned)
{
    present_state st;
    present_screen_state(&st);
    *all = force || !copy_valid || memcmp(&st, &shown_state, sizeof st) != 0;
    *scanned = false;
    uint64_t hg = present_hold_gen();
    if (hg != hold_seen) {
        *all = true;
        hold_seen = hg;
        holding = present_hold_on();
    }
    /* Held: the copy changes only when the hold does (the rows written
     * meanwhile are taken when it ends). */
    if (holding && !*all)
        return 0;
    int32_t marked[MAX_BANDS * 2];
    int nm = present_dirty_rows(&dirty_seen, 0, st.height, marked, MAX_BANDS);
    bool tracked = nm != PRESENT_DIRTY_UNKNOWN;
    if (nm == PRESENT_DIRTY_ALL)
        *all = true;
    if (nm < 0)
        nm = 0;
    uint64_t progress = present_machine_progress();
    bool full = ++since_full >= (tracked ? FULL_EVERY : SCAN_AT_LEAST) || (!tracked && progress != progress_seen);
    if (full && tracked && progress == progress_seen)
        full = false, since_full = 0; /* nothing ran: nothing to look for */
    if (!*all && !nm && !full)
        return 0;
    if (full) {
        since_full = 0;
        progress_seen = progress;
    }
    size_t len = (size_t)st.row_bytes * (size_t)st.height;
    if (len == 0)
        return 0;
    if (rows_cap < len) {
        bb_host_free(rows);
        rows = bb_host_malloc(len);
        rows_cap = rows ? len : 0;
        *all = true;
        if (!rows)
            return 0;
    }
    if (holding) {
        hold_win = false;
        if (present_hold_copy(&st, rows, len)) {
            upload_rows(&src_tex, &src_w, &src_h, &st, rows, 0, st.height);
            uint8_t *win = bb_host_malloc(len);
            if (win && present_hold_window_copy(&st, win, len)) {
                upload_rows(&hold_tex, &hold_w, &hold_h, &st, win, 0, st.height);
                hold_win = true;
            }
            bb_host_free(win);
            bands[0] = 0;
            bands[1] = st.height;
            shown_state = st;
            copy_valid = true; /* (the screen's own rows are taken again when it ends: a new hold number) */
            present_hold_taken(hg);
            return 1;
        }
        holding = false; /* the screen changed form: shown as it is */
    }
    present_hold_taken(hg);
    int n;
    if (*all) {
        memcpy(rows, gptr(st.base), len);
        bands[0] = 0;
        bands[1] = st.height;
        n = 1;
    } else if (full) {
        /* Compared everywhere: a row changed outside the marked ones is a
         * writer the tracking missed (counted, and shown). */
        n = present_scan_rows(&st, rows, bands, MAX_BANDS);
        *scanned = true;
        uint64_t missed = 0;
        for (int i = 0; tracked && n < MAX_BANDS && i < n; i++)
            for (int y = bands[i * 2]; y < bands[i * 2 + 1]; y++)
                missed += !in_bands(marked, nm, y);
        present_stats_missed(missed);
    } else {
        /* Only the rows written, compared and copied: those rewritten the
         * same draw nothing. */
        n = present_scan_bands(&st, rows, marked, nm, bands, MAX_BANDS);
    }
    if (n < 0) { /* the screen changed form under us */
        memcpy(rows, gptr(st.base), len);
        bands[0] = 0;
        bands[1] = st.height;
        n = 1;
        *all = true;
    }
    if (upload_rows(&src_tex, &src_w, &src_h, &st, rows, *all ? 0 : st.height, *all ? st.height : 0)) {
        *all = true; /* a new texture: all of it went up */
        bands[0] = 0;
        bands[1] = st.height;
        n = 1;
    } else if (!*all) {
        for (int i = 0; i < n; i++)
            upload_rows(&src_tex, &src_w, &src_h, &st, rows, bands[i * 2], bands[i * 2 + 1]);
    } else {
        upload_rows(&src_tex, &src_w, &src_h, &st, rows, 0, st.height);
    }
    shown_state = st;
    copy_valid = true;
    return n;
}

/* With the context current: the colours (small; sent with every drawing
 * that changed). */
static void upload_colours(void)
{
    const present_state *st = &shown_state;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    uint8_t clut[256 * 4];
    for (int i = 0; i < 256; i++) {
        clut[i * 4] = st->clut[i][0];
        clut[i * 4 + 1] = st->clut[i][1];
        clut[i * 4 + 2] = st->clut[i][2];
        clut[i * 4 + 3] = 255;
    }
    glBindTexture(GL_TEXTURE_2D, clut_tex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, clut);
    glBindTexture(GL_TEXTURE_2D, lut_tex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 3, GL_RED, GL_UNSIGNED_BYTE, st->lut);
}

/* With the context current: the desktop's mask over the changed rows. */
static void update_desk(const int32_t *bands, int n, bool all)
{
    int w = shown_state.width, h = shown_state.height;
    if (!desk_tex || desk_w != w || desk_h != h) {
        if (desk_tex)
            glDeleteTextures(1, &desk_tex);
        desk_tex = byte_texture(GL_RED, w, h, NULL);
        desk_w = w, desk_h = h;
        desk_valid = false;
    }
    int32_t whole[2] = { 0, h };
    if (!desk_valid || all) {
        bands = whole;
        n = 1;
    }
    glBindTexture(GL_TEXTURE_2D, desk_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    for (int i = 0; i < n; i++) {
        int y0 = bands[i * 2], y1 = bands[i * 2 + 1] < h ? bands[i * 2 + 1] : h;
        if (y1 <= y0)
            continue;
        uint8_t *m = bb_host_malloc((size_t)w * (size_t)(y1 - y0));
        if (!m)
            continue;
        if (!machine_desktop_mask(0, y0, w, y1 - y0, m))
            memset(m, 1, (size_t)w * (size_t)(y1 - y0));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y0, w, y1 - y0, GL_RED, GL_UNSIGNED_BYTE, m);
        bb_host_free(m);
    }
    desk_valid = true;
}

/* ---- 3D frames shown on the GPU ---- */

/* With the context current: whether GL names ext. */
static bool gl_extension(const char *ext)
{
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && !strcmp(e, ext))
            return true;
    }
    return false;
}

/* With the context current, the presenter started: whether its context
 * can draw r3d_gl's frames, and its program for them made; why not told. */
static void setup_3d(void)
{
    gl3d_ok = false;
    if (!f3d_init) {
        for (int i = 0; i < MAX_3D; i++)
            f3d[i].slot = -1;
        f3d_init = true;
    }
    const char *e = getenv("BLUEBOX_PRESENT_GL_3D"), *why = NULL;
    EGLDisplay d = eglGetCurrentDisplay();
    const char *ext = d != EGL_NO_DISPLAY ? eglQueryString(d, EGL_EXTENSIONS) : NULL;
    image_target = (image_target_fn)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    create_sync = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    destroy_sync = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    client_wait = (PFNEGLCLIENTWAITSYNCKHRPROC)eglGetProcAddress("eglClientWaitSyncKHR");
    server_wait = ext && strstr(ext, "EGL_KHR_wait_sync") ? (PFNEGLWAITSYNCKHRPROC)eglGetProcAddress("eglWaitSyncKHR")
                                                          : NULL;
    const char *gd = getenv("GALLIUM_DRIVER");
    if (e && e[0] == '0')
        why = "BLUEBOX_PRESENT_GL_3D=0";
    else if (host_given && gd && !strcmp(gd, "virpipe"))
        /* virgl's vtest (a test's stand-in for a VM's virtio-gpu): one
         * socket for all of a display's contexts, which a host's thread
         * and the machine's drawing at once garble. */
        why = "virgl through vtest (GALLIUM_DRIVER=virpipe) takes one thread's drawing at a time";
    else if (!ext)
        why = "the context isn't EGL's";
    else if (!strstr(ext, "EGL_KHR_image_base") || !strstr(ext, "EGL_KHR_fence_sync"))
        why = "EGL has no images or fences";
    else if (!image_target || !create_sync || !destroy_sync || !client_wait || !gl_extension("GL_OES_EGL_image"))
        why = "GL takes no EGLImages";
    if (!why) {
        char log[2048];
        l3d_prog = link_program(layer_source, log, sizeof log);
        if (!l3d_prog) {
            fprintf(stderr, "present: the 3D layer's shader didn't build: %s\n", log);
            why = "its shader didn't build";
        } else {
            glUseProgram(l3d_prog);
            glUniform1i(glGetUniformLocation(l3d_prog, "frame"), 0);
            glUniform1i(glGetUniformLocation(l3d_prog, "mask"), 1);
            l3d_u_org = glGetUniformLocation(l3d_prog, "org");
            l3d_u_sorg = glGetUniformLocation(l3d_prog, "sorg");
            l3d_u_ssize = glGetUniformLocation(l3d_prog, "ssize");
            l3d_u_dsize = glGetUniformLocation(l3d_prog, "dsize");
            l3d_u_sixteen = glGetUniformLocation(l3d_prog, "sixteen");
            glUseProgram(0);
        }
    }
    gl_ok("the 3D layer's setup");
    if (why) {
        if (debug)
            fprintf(stderr, "present: 3D frames read back to the screen's memory (%s)\n", why);
        return;
    }
    gl3d_display = d;
    gl3d_ok = true;
    if (debug)
        fprintf(stderr, "present: 3D frames shown from their own buffers through EGLImages, no read back; "
                        "fences %s\n", server_wait ? "waited for on the GPU" : "waited for here");
}

static bool test_3d;
void present_3d_test(bool on) { test_3d = on; }
void *present_gl_3d_display(void) { return started == 1 && gl3d_ok && (host_given || test_3d) ? gl3d_display : NULL; }

/* Under f3d_lock: slot's entry (one made if make), or NULL. */
static struct frame3d *f3d_find(int slot, bool make)
{
    struct frame3d *free_one = NULL;
    for (int i = 0; i < MAX_3D; i++) {
        if (f3d[i].slot == slot && !f3d[i].gone)
            return &f3d[i];
        if (f3d[i].slot < 0 && !free_one)
            free_one = &f3d[i];
    }
    if (!make || !free_one)
        return NULL;
    memset(free_one, 0, sizeof *free_one);
    free_one->slot = slot;
    return free_one;
}

/* Under f3d_lock: the rows of f's place to be drawn again. */
static void f3d_rows(const struct frame3d *f)
{
    if (!f3d_changed || f->p.y < f3d_y0)
        f3d_y0 = f->p.y;
    if (!f3d_changed || f->p.y + f->p.h > f3d_y1)
        f3d_y1 = f->p.y + f->p.h;
    f3d_changed = true;
}

bool present_gl_3d_show(int slot, int ring, void *image, void *ready, const present_3d_place *p, const uint8_t *mask,
                        int depth)
{
    int w = p->w, h = p->h;
    if (ring < 0 || ring > 1 || !image || w <= 0 || h <= 0 || p->sw <= 0 || p->sh <= 0 || !present_gl_3d_display())
        return false;
    pthread_mutex_lock(&f3d_lock);
    struct frame3d *f = f3d_find(slot, true);
    if (f) {
        if (f->on)
            f3d_rows(f);
        f->image[ring] = image; /* (the same each time: the frame's buffers live as long as it does) */
        f->ring = ring;
        f->ready = ready;
        f->depth = depth;
        size_t n = (size_t)w * (size_t)h;
        if (!f->mask || f->p.w != w || f->p.h != h || memcmp(f->mask, mask, n)) {
            uint8_t *m = f->p.w == w && f->p.h == h && f->mask ? f->mask : bb_host_realloc(f->mask, n);
            if (m) {
                memcpy(m, mask, n);
                f->mask = m;
                f->mask_new = true;
            }
        }
        f->p = *p;
        f->on = f->mask != NULL;
        f3d_rows(f);
    }
    bool ok = f && f->on;
    pthread_mutex_unlock(&f3d_lock);
    return ok;
}

void present_gl_3d_hide(int slot)
{
    pthread_mutex_lock(&f3d_lock);
    struct frame3d *f = f3d_find(slot, false);
    if (f && f->on) {
        f->on = false;
        f3d_rows(f);
    }
    pthread_mutex_unlock(&f3d_lock);
}

void present_gl_3d_forget(int slot)
{
    pthread_mutex_lock(&f3d_lock);
    struct frame3d *f = f3d_find(slot, false);
    if (f) {
        if (f->on)
            f3d_rows(f);
        f->on = false;
        f->gone = true; /* our textures of its images deleted at the next drawing */
        f->image[0] = f->image[1] = NULL;
        f->ready = NULL;
        f3d_changed = true;
    }
    pthread_mutex_unlock(&f3d_lock);
}

void present_gl_3d_wait(int slot, int ring)
{
    if (ring < 0 || ring > 1)
        return;
    pthread_mutex_lock(&f3d_lock);
    struct frame3d *f = f3d_find(slot, false);
    EGLSyncKHR s = f ? f->read[ring] : NULL;
    if (f)
        f->read[ring] = NULL;
    pthread_mutex_unlock(&f3d_lock);
    if (s) {
        client_wait(gl3d_display, s, 0, 100000000); /* (flushed when it was made) */
        destroy_sync(gl3d_display, s);
    }
}

/* Under f3d_lock, the context current: f's GL objects let go of. */
static void f3d_drop(struct frame3d *f)
{
    glDeleteTextures(2, f->tex);
    if (f->mask_tex)
        glDeleteTextures(1, &f->mask_tex);
    for (int k = 0; k < 2; k++)
        if (f->read[k])
            destroy_sync(gl3d_display, f->read[k]);
    bb_host_free(f->mask);
    memset(f, 0, sizeof *f);
    f->slot = -1;
}

/* With the lock held and the context current: the 3D layer drawn again if
 * a frame shown changed (or the screen's size did), the screen rows it
 * changed in [*y0, *y1) (empty: none).  Before the screen's rows are
 * copied: a frame is put into the guest's memory before it is hidden, so
 * a frame hidden here is in the rows copied after. */
static void compose_3d(int *ry0, int *ry1)
{
    *ry0 = *ry1 = 0;
    if (!gl3d_ok)
        return;
    pthread_mutex_lock(&f3d_lock);
    for (int i = 0; i < MAX_3D; i++)
        if (f3d[i].gone)
            f3d_drop(&f3d[i]);
    present_state st;
    present_screen_state(&st);
    int W = st.width, H = st.height;
    bool remake = W > 0 && H > 0 && (!l3d_tex || l3d_w != W || l3d_h != H);
    if (!remake && !f3d_changed) {
        pthread_mutex_unlock(&f3d_lock);
        return;
    }
    if (W <= 0 || H <= 0) {
        pthread_mutex_unlock(&f3d_lock);
        return;
    }
    int y0 = f3d_y0, y1 = f3d_y1;
    f3d_changed = false;
    if (remake) {
        if (l3d_tex)
            glDeleteTextures(1, &l3d_tex);
        glGenTextures(1, &l3d_tex);
        glBindTexture(GL_TEXTURE_2D, l3d_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        if (!l3d_fbo)
            glGenFramebuffers(1, &l3d_fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, l3d_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, l3d_tex, 0);
        l3d_w = W, l3d_h = H;
        y0 = 0, y1 = H;
    }
    /* The rows that changed (a frame's place before and now) again, each
     * frame there shown over what was before it; the rest kept. */
    y0 = y0 < 0 ? 0 : y0;
    y1 = y1 > H ? H : y1;
    glBindFramebuffer(GL_FRAMEBUFFER, l3d_fbo);
    glViewport(0, 0, W, H);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, y0, W, y1 > y0 ? y1 - y0 : 0);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    l3d_any = false;
    glUseProgram(l3d_prog);
    glBindVertexArray(vao);
    for (int i = 0; i < MAX_3D; i++) {
        struct frame3d *f = &f3d[i];
        if (f->slot < 0 || !f->on)
            continue;
        int k = f->ring;
        if (!f->tex[k] && f->image[k]) {
            glActiveTexture(GL_TEXTURE0);
            glGenTextures(1, &f->tex[k]);
            glBindTexture(GL_TEXTURE_2D, f->tex[k]);
            image_target(GL_TEXTURE_2D, f->image[k]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            if (!gl_ok("a 3D frame's EGLImage taken")) {
                glDeleteTextures(1, &f->tex[k]);
                f->tex[k] = 0;
            }
        }
        if (!f->tex[k])
            continue;
        l3d_any = true;
        int fy0 = f->p.y > y0 ? f->p.y : y0, fy1 = f->p.y + f->p.h < y1 ? f->p.y + f->p.h : y1;
        if (fy0 >= fy1)
            continue; /* (as it was) */
        if (f->mask_new || !f->mask_tex) {
            if (f->mask_tex)
                glDeleteTextures(1, &f->mask_tex);
            glActiveTexture(GL_TEXTURE1);
            f->mask_tex = byte_texture(GL_RED, f->p.w, f->p.h, f->mask);
            f->mask_new = false;
        }
        if (f->ready) { /* its drawing done (on the GPU where EGL can wait there) */
            if (server_wait)
                server_wait(gl3d_display, f->ready, 0);
            else
                client_wait(gl3d_display, f->ready, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, 100000000);
        }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, f->tex[k]);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, f->mask_tex);
        glUniform2f(l3d_u_org, (float)f->p.x, (float)f->p.y);
        glUniform2f(l3d_u_sorg, (float)f->p.sx, (float)f->p.sy);
        glUniform2f(l3d_u_ssize, (float)f->p.sw, (float)f->p.sh);
        glUniform2f(l3d_u_dsize, (float)f->p.w, (float)f->p.h);
        glUniform1f(l3d_u_sixteen, f->depth == 16 ? 1.0f : 0.0f);
        glScissor(f->p.x, fy0, f->p.w, fy1 - fy0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (f->read[k])
            destroy_sync(gl3d_display, f->read[k]);
        f->read[k] = create_sync(gl3d_display, EGL_SYNC_FENCE_KHR, NULL);
        if (f->read[k] == EGL_NO_SYNC_KHR)
            f->read[k] = NULL;
    }
    glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glFlush(); /* (the fences flushed before r3d_gl waits for them) */
    gl_step("the 3D layer drawn");
    pthread_mutex_unlock(&f3d_lock);
    *ry0 = y0;
    *ry1 = y1;
}

/* Rows [y0, y1) added to bands (n of them, ascending; the number now). */
static int bands_merge(int32_t *bands, int n, int y0, int y1)
{
    if (y1 <= y0)
        return n;
    /* Merged into the bands in order (they are kept ascending): those it
     * meets taken into it. */
    int32_t out[MAX_BANDS * 2];
    int m = 0;
    bool put = false;
    for (int i = 0; i <= n; i++) {
        int a, b;
        if (i < n && bands[i * 2 + 1] < y0) {
            a = bands[i * 2], b = bands[i * 2 + 1];
        } else if (!put) {
            a = y0, b = y1;
            for (; i < n && bands[i * 2] <= y1; i++) {
                a = bands[i * 2] < a ? bands[i * 2] : a;
                b = bands[i * 2 + 1] > b ? bands[i * 2 + 1] : b;
            }
            i--;
            put = true;
        } else if (i < n) {
            a = bands[i * 2], b = bands[i * 2 + 1];
        } else {
            break;
        }
        if (m == MAX_BANDS) { /* the last widened over the rest */
            out[m * 2 - 1] = b > out[m * 2 - 1] ? b : out[m * 2 - 1];
            continue;
        }
        out[m * 2] = a, out[m * 2 + 1] = b;
        m++;
    }
    memcpy(bands, out, (size_t)m * 2 * sizeof *out);
    return m;
}

/* With the lock held and the context current: everything of the 3D
 * layer's let go of. */
static void stop_3d(void)
{
    pthread_mutex_lock(&f3d_lock);
    for (int i = 0; i < MAX_3D && f3d_init; i++)
        if (f3d[i].slot >= 0)
            f3d_drop(&f3d[i]);
    if (l3d_tex)
        glDeleteTextures(1, &l3d_tex);
    if (l3d_fbo)
        glDeleteFramebuffers(1, &l3d_fbo);
    if (l3d_prog)
        glDeleteProgram(l3d_prog);
    l3d_tex = l3d_fbo = l3d_prog = 0;
    l3d_w = l3d_h = 0;
    l3d_any = gl3d_ok = false;
    f3d_changed = false;
    pthread_mutex_unlock(&f3d_lock);
}

/* ---- Drawing ---- */

/* With the context current: s's kept pixels that changed put on the GPU. */
static void upload_kept(struct present_surface *s)
{
    memset(s->kup, 0, sizeof s->kup);
    if (!s->kept) {
        if (s->kept_tex)
            glDeleteTextures(1, &s->kept_tex);
        s->kept_tex = 0;
        return;
    }
    if (!s->kept_tex || s->ktw != s->kw || s->kth != s->kh) {
        if (s->kept_tex)
            glDeleteTextures(1, &s->kept_tex);
        s->kept_tex = byte_texture(GL_RGBA, s->kw, s->kh, NULL);
        s->ktw = s->kw, s->kth = s->kh;
        s->kdirty[0] = 0, s->kdirty[1] = 0, s->kdirty[2] = s->kw, s->kdirty[3] = s->kh;
    }
    int x = s->kdirty[0], y = s->kdirty[1], w = s->kdirty[2] - x, h = s->kdirty[3] - y;
    if (w <= 0 || h <= 0)
        return;
    glBindTexture(GL_TEXTURE_2D, s->kept_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, s->kw);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, x);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, y);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, s->kept);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    s->kup[0] = x, s->kup[1] = y, s->kup[2] = w, s->kup[3] = h;
    memset(s->kdirty, 0, sizeof s->kdirty);
}

/* With the context current: s drawn into the framebuffer bound (out_w x
 * out_h), only its rows in the nrects ranges [y0, y1) given (scissors;
 * all of it when there are none). */
static void encode(struct present_surface *s, int out_w, int out_h, const int32_t *rects, int nrects)
{
    const present_state *st = &shown_state;
    upload_kept(s);
    if (s->shape && s->shape_dirty) {
        if (s->shape_tex)
            glDeleteTextures(1, &s->shape_tex);
        s->shape_tex = byte_texture(GL_RED, s->sw, s->sh, s->shape);
        s->shape_dirty = false;
    }
    bool has_shape = s->shape && s->shape_tex;
    bool has_desk = s->desktop && desk_tex;
    bool has_kept = has_shape && s->kept_tex && s->kw == s->sw && s->kh == s->sh;
    double rx = out_w / s->w, ry = out_h / s->h;
    bool sharp = fabs(rx - round(rx)) > 1e-3 || fabs(ry - round(ry)) > 1e-3 || rx < 1 || ry < 1;
    float ox = (float)s->x, oy = (float)s->y;
    int sx = (int)floor(s->x), sy = (int)floor(s->y);
    int cx0 = (int)floor(s->x), cy0 = (int)floor(s->y), cx1 = (int)ceil(s->x + s->w) - 1, cy1 = (int)ceil(s->y + s->h) - 1;
    GLuint src = src_tex;
    /* The window a held move moved: its own pixels, wherever the host
     * has it. */
    int hx, hy;
    if (holding && hold_win && present_hold_source(s->x, s->y, s->w, s->h, &hx, &hy)) {
        src = hold_tex;
        ox -= (float)hx, oy -= (float)hy;
        sx -= hx, sy -= hy;
        cx0 -= hx, cy0 -= hy, cx1 -= hx, cy1 -= hy;
    }
    const float f[6] = { ox, oy, (float)s->w, (float)s->h, (float)out_w, (float)out_h };
    int iv[U_COUNT + 3] = { 0 };
    iv[U_WIDTH] = st->width, iv[U_HEIGHT] = st->height, iv[U_DEPTH] = st->depth;
    iv[U_BRIGHTNESS] = st->brightness, iv[U_LUT_ON] = st->lut_on, iv[U_SHARP] = sharp, iv[U_PACKED] = src_packed;
    iv[U_HAS_SHAPE] = has_shape, iv[U_SHAPE_X] = sx, iv[U_SHAPE_Y] = sy, iv[U_SHAPE_W] = s->sw, iv[U_SHAPE_H] = s->sh;
    /* The 3D layer, but not while a held move shows a window's own pixels
     * at another place (a move puts the frames into memory first). */
    bool has3d = l3d_any && l3d_tex && l3d_w == st->width && l3d_h == st->height && src == src_tex;
    iv[U_HAS_DESK] = has_desk, iv[U_HAS_KEPT] = has_kept, iv[U_HAS3D] = has3d;
    iv[U_CLIP] = cx0, iv[U_CLIP + 1] = cy0, iv[U_CLIP + 2] = cx1, iv[U_CLIP + 3] = cy1;
    screen_uniforms(&prog, f, iv);
    GLuint units[UNITS] = { src, clut_tex, lut_tex, has_shape ? s->shape_tex : dummy, has_desk ? desk_tex : dummy,
                            has_kept ? s->kept_tex : dummy4, has3d ? l3d_tex : dummy4 };
    for (int i = 0; i < UNITS; i++) {
        glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        glBindTexture(GL_TEXTURE_2D, units[i]);
    }
    glActiveTexture(GL_TEXTURE0);
    glViewport(0, 0, out_w, out_h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(vao);
    if (test_drop && forms_tried != 3) {
        /* (nothing drawn) */
    } else if (!nrects) {
        glDisable(GL_SCISSOR_TEST);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    } else {
        glEnable(GL_SCISSOR_TEST);
        for (int i = 0; i < nrects; i++) {
            glScissor(0, rects[i * 2], out_w, rects[i * 2 + 1] - rects[i * 2]);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glDisable(GL_SCISSOR_TEST);
    }
    glBindVertexArray(0);
}

/* The output rows of s (out_h of them) that the screen's rows in bands
 * show, as merged ranges in out (pairs); their number. */
static int output_rows(const struct present_surface *s, int out_h, const int32_t *bands, int n, int32_t *out)
{
    double k = out_h / s->h;
    int margin = fabs(k - round(k)) > 1e-3 || k < 1 ? 1 : 0; /* the sharp filter's neighbour */
    int m = 0;
    for (int i = 0; i < n; i++) {
        int a = (int)floor((bands[i * 2] - margin - s->y) * k), b = (int)ceil((bands[i * 2 + 1] + margin - s->y) * k);
        if (a < 0)
            a = 0;
        if (b > out_h)
            b = out_h;
        if (b <= a)
            continue;
        if (m && a <= out[m * 2 - 1]) {
            if (b > out[m * 2 - 1])
                out[m * 2 - 1] = b;
        } else {
            out[m * 2] = a, out[m * 2 + 1] = b;
            m++;
        }
    }
    return m;
}

/* With the context current: s's own texture made (again) at its size. */
static bool target(struct present_surface *s)
{
    if (s->out_tex && s->out_w == s->pw && s->out_h == s->ph)
        return false;
    if (s->out_tex)
        glDeleteTextures(1, &s->out_tex);
    glGenTextures(1, &s->out_tex);
    glBindTexture(GL_TEXTURE_2D, s->out_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, s->pw, s->ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    if (!s->fbo)
        glGenFramebuffers(1, &s->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, s->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->out_tex, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
        fprintf(stderr, "present: a view's framebuffer (%dx%d) is incomplete (0x%04x)\n", s->pw, s->ph, status);
    else if (debug == 1)
        fprintf(stderr, "present: a view's texture %u, %dx%d RGBA8, its framebuffer complete\n", s->out_tex, s->pw, s->ph);
    if (test_hide) {
        uint8_t *zero = bb_host_calloc((size_t)s->pw * (size_t)s->ph, 4);
        if (s->blank_tex)
            glDeleteTextures(1, &s->blank_tex);
        glGenTextures(1, &s->blank_tex);
        glBindTexture(GL_TEXTURE_2D, s->blank_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, s->pw, s->ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
        bb_host_free(zero);
    }
    gl_step("the view's texture made");
    s->out_w = s->pw, s->out_h = s->ph;
    return true;
}

static bool touches(const struct present_surface *s, const int32_t *bands, int n)
{
    double y0 = floor(s->y), y1 = ceil(s->y + s->h) + 1; /* (the sharp filter's neighbour) */
    for (int i = 0; i < n; i++)
        if (bands[i * 2] < y1 && bands[i * 2 + 1] > y0)
            return true;
    return false;
}

/* A refresh: the copy brought up to date and the surfaces it changed
 * drawn, each told to its layer.  only: just that surface, now, all of it,
 * as the copy is.  Called with the lock held. */
static void refresh(struct present_surface *only)
{
    uint64_t t0 = present_now_ns();
    uint64_t seq = only ? 0 : present_vsync_begin();
    bool any = false, desk = false;
    for (struct present_surface *s = surfaces; s; s = s->next)
        if (s->visible && s->pw > 0 && s->w > 0 && s->layer) {
            any = true;
            desk |= s->desktop;
        }
    if (!only)
        present_set_shown(any);
    if (!any || (only && !copy_valid) || !current()) {
        if (seq)
            present_vsync_read(seq);
        return;
    }
    pthread_mutex_lock(&sync_lock);
    for (int i = 0; i < ndead; i++)
        glDeleteSync(dead_syncs[i]);
    ndead = 0;
    pthread_mutex_unlock(&sync_lock);
    int32_t bands[MAX_BANDS * 2];
    bool all = false, scanned = false;
    int n = 0;
    if (!only) {
        present_stats_look();
        int y0, y1;
        compose_3d(&y0, &y1);
        n = update_copy(bands, false, &all, &scanned);
        gl_step("the screen's rows uploaded");
        n = bands_merge(bands, n, y0, y1);
    }
    /* The copy is taken (or nothing to read): the program may go on. */
    if (seq) {
        present_vsync_read(seq);
        present_stats_read(present_now_ns() - t0);
    }
    if (!src_tex || (!copy_valid && !holding)) {
        done_current();
        return;
    }
    if (desk && (n || all || !desk_valid)) {
        update_desk(bands, n, all);
        gl_step("the desktop's mask uploaded");
    }
    int rows = 0;
    for (int i = 0; i < n; i++)
        rows += bands[i * 2 + 1] - bands[i * 2];
    uint64_t bytes = (uint64_t)rows * shown_state.row_bytes;
    bool colours = false;
    int drawn = 0;
    for (struct present_surface *s = surfaces; s; s = s->next) {
        if (!s->visible || s->pw <= 0 || s->w <= 0 || !s->layer)
            continue;
        if (only ? s != only : !(s->needs || all || touches(s, bands, n)))
            continue;
        if (!colours) {
            upload_colours();
            gl_step("the colours uploaded");
            colours = true;
        }
        bool whole = target(s) || only || s->needs || all;
        glBindFramebuffer(GL_FRAMEBUFFER, s->fbo);
        int32_t out[MAX_BANDS * 2];
        int m = whole ? 0 : output_rows(s, s->out_h, bands, n, out);
        if (!whole && !m)
            continue;
        encode(s, s->out_w, s->out_h, out, m);
        gl_step("a view drawn");
        int32_t rect[4] = { 0, 0, s->out_w, s->out_h };
        if (m) {
            rect[1] = out[0];
            rect[3] = out[m * 2 - 1] - out[0];
        }
        GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        gl_step("its fence");
        if (finish_mode) {
            /* A pixel read back: the drawing done before GSK's context
             * looks (a driver forwarding to another GPU, as virgl does,
             * may not pass our drawing on to the toolkit's context
             * otherwise). */
            uint8_t px[4];
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        s->needs = false;
        drawn++;
        s->layer->drawn(s->layer->ctx, s->blank_tex ? s->blank_tex : s->out_tex, s->out_w, s->out_h, rect, sync);
    }
    /* Flushed before the host's renderer waits on the fences: another
     * context may only wait for a fence that was flushed. */
    glFlush();
    if (finish_mode && drawn)
        glFinish();
    gl_step("the refresh flushed");
    done_current();
    present_stats_gpu(scanned, !scanned && !only, drawn, rows, bytes, present_now_ns() - t0);
}

void present_surface_draw_now(present_surface *s)
{
    if (!s)
        return;
    pthread_mutex_lock(&lock);
    refresh(s);
    pthread_mutex_unlock(&lock);
}

/* ---- Refreshes ---- */

/* On the host's thread, at its frame clock's tick: handled there and then
 * (GL's drawing is the host's thread's, in its context). */
void present_vsync(double hz)
{
    (void)hz;
    if (started != 1)
        return;
    pthread_mutex_lock(&lock);
    refresh(NULL);
    pthread_mutex_unlock(&lock);
}

/* The host's frame clock ticks every frame anyway: nothing to wake. */
void present_wake(void) {}
bool present_own_display_link(uint32_t display_id)
{
    (void)display_id;
    return false;
}
void present_stop_display_link(void) {}
uint64_t present_own_link_vsyncs(void) { return 0; }

/* ---- The host's checks ---- */

void present_gl_set_finish(bool on)
{
    pthread_mutex_lock(&lock);
    finish_mode = on;
    pthread_mutex_unlock(&lock);
}

bool present_surface_read(present_surface *s, int w, int h, uint8_t *rgba)
{
    if (!s)
        return false;
    pthread_mutex_lock(&lock);
    bool ok = started == 1 && s->fbo && s->out_tex && s->out_w == w && s->out_h == h && current();
    if (ok) {
        glBindFramebuffer(GL_FRAMEBUFFER, s->fbo);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        ok = gl_ok("a view read back");
        done_current();
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

bool present_gl_other_shader(void)
{
    pthread_mutex_lock(&lock);
    bool ok = false;
    if (started == 1 && forms_tried != 3 && current()) {
        bool fl = !(forms_tried & 2);
        forms_tried = 3;
        char log[2048];
        struct screen_prog p;
        if (build_screen(&p, fl, log, sizeof log)) {
            glDeleteProgram(prog.id);
            prog = p;
            for (struct present_surface *s = surfaces; s; s = s->next)
                s->needs = true;
            ok = true;
        } else {
            fprintf(stderr, "present: the screen's %s shader didn't build: %s\n", fl ? "float" : "int", log);
        }
        gl_ok("the other shader built");
        done_current();
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

void present_gl_stop(void)
{
    pthread_mutex_lock(&lock);
    if (started == 1 && current()) {
        for (struct present_surface *s = surfaces; s; s = s->next)
            drop_objects(s);
        pthread_mutex_lock(&sync_lock);
        for (int i = 0; i < ndead; i++)
            glDeleteSync(dead_syncs[i]);
        ndead = 0;
        pthread_mutex_unlock(&sync_lock);
        stop_3d();
        GLuint t[8] = { src_tex, clut_tex, lut_tex, desk_tex, hold_tex, dummy, dummy4, 0 };
        glDeleteTextures(7, t);
        glDeleteBuffers(1, &vbo);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(prog.id);
        prog.id = vao = vbo = src_tex = clut_tex = lut_tex = desk_tex = hold_tex = dummy = dummy4 = 0;
        src_w = src_h = desk_w = desk_h = hold_w = hold_h = 0;
        done_current();
    }
    started = 0;
    copy_valid = desk_valid = false;
    pthread_mutex_unlock(&lock);
}

/* ---- The probe (BLUEBOX_PRESENT_GL_PROBE=1) ----
 *
 * A ladder of small drawings in the context the presenter draws in (the
 * GTK host's, when it hands one over), each read back and compared with
 * what it must give, a line each: from a plain clear up to the screen
 * shader itself in both forms at every depth, so a driver that leaves the
 * picture black shows at which step.  The compiler's logs and GL's errors
 * are told with each step. */

enum { PRB_W = 8, PRB_H = 4, PRB_RB = 36 };

static struct {
    int n, failed;
    char first[96];
    GLuint vao, vbo, fbo, tex;
    int w, h;
} probe;

/* GL's errors since the last look, as text ("none"). */
static void probe_errors(char *out, size_t len)
{
    size_t at = 0;
    out[0] = 0;
    for (int i = 0; i < 8 && at + 8 < len; i++) {
        GLenum e = glGetError();
        if (e == GL_NO_ERROR)
            break;
        at += (size_t)snprintf(out + at, len - at, "%s0x%04x", at ? "," : "", e);
    }
    if (!out[0])
        snprintf(out, len, "none");
}

static void probe_line(const char *name, bool ok, const char *what, const char *errors)
{
    probe.n++;
    if (!ok) {
        probe.failed++;
        if (!probe.first[0])
            snprintf(probe.first, sizeof probe.first, "%d (%s)", probe.n, name);
    }
    fprintf(stderr, "probe %2d %-50s %s  %s; GL errors %s\n", probe.n, name, ok ? "ok    " : "FAILED", what, errors);
}

/* The probe's target made w x h (RGBA8) and bound, drawn over whole: its
 * completeness. */
static GLenum probe_target(int w, int h)
{
    if (probe.tex)
        glDeleteTextures(1, &probe.tex);
    /* (on a unit of its own: the stages' textures stay bound) */
    GLint unit = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    glActiveTexture(GL_TEXTURE7);
    glGenTextures(1, &probe.tex);
    glBindTexture(GL_TEXTURE_2D, probe.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture((GLenum)unit);
    glBindFramebuffer(GL_FRAMEBUFFER, probe.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, probe.tex, 0);
    probe.w = w, probe.h = h;
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER);
}

/* The target read back against want (each byte within tol): the number
 * wrong, the first described in what. */
static long probe_compare(const uint8_t *want, int tol, char *what, size_t len)
{
    int w = probe.w, h = probe.h;
    uint8_t *got = bb_host_malloc((size_t)w * (size_t)h * 4);
    if (!got) {
        snprintf(what, len, "no memory");
        return 1;
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, got);
    long bad = 0, zero = 0, first = -1;
    for (long i = 0; i < (long)w * h; i++) {
        const uint8_t *g = got + i * 4, *x = want + i * 4;
        bool same = true;
        for (int k = 0; k < 4; k++)
            same &= abs(g[k] - x[k]) <= tol;
        if (!same && first < 0)
            first = i;
        bad += !same;
        zero += !(g[0] | g[1] | g[2] | g[3]);
    }
    long at = first < 0 ? 0 : first;
    const uint8_t *g = got + at * 4, *x = want + at * 4;
    if (!bad)
        snprintf(what, len, "%dx%d right (%d %d %d %d at %ld,%ld)", w, h, g[0], g[1], g[2], g[3], at % w, at / w);
    else
        snprintf(what, len, "%ld of %d pixels wrong, first at %ld,%ld: got %d %d %d %d, want %d %d %d %d%s", bad, w * h,
                 at % w, at / w, g[0], g[1], g[2], g[3], x[0], x[1], x[2], x[3],
                 zero == (long)w * h ? " (all zero: nothing drawn)" : "");
    bb_host_free(got);
    return bad;
}

/* A stage's line from the target read back against want. */
static void probe_check(const char *name, const uint8_t *want, int tol)
{
    char what[200], errors[64];
    long bad = probe_compare(want, tol, what, sizeof what);
    probe_errors(errors, sizeof errors);
    probe_line(name, !bad && !strcmp(errors, "none"), what, errors);
}

/* A probe's shader linked (0, its stage's line told, if it isn't), its
 * compiler's log told if it has one. */
static GLuint probe_program(const char *name, const char *fs)
{
    char log[2048];
    GLuint p = link_program(fs, log, sizeof log);
    size_t n = strlen(log);
    while (n && (log[n - 1] == '\n' || log[n - 1] == ' ' || log[n - 1] == '\r'))
        log[--n] = 0;
    char errors[64];
    probe_errors(errors, sizeof errors);
    if (!p) {
        char what[2100];
        snprintf(what, sizeof what, "didn't compile or link: %s", log[0] ? log : "(no log)");
        probe_line(name, false, what, errors);
        return 0;
    }
    if (log[0])
        fprintf(stderr, "probe    %s: the compiler's log: %s\n", name, log);
    glUseProgram(p);
    return p;
}

static void probe_draw(GLuint p)
{
    glUseProgram(p);
    glBindVertexArray(probe.vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

/* want filled with one colour (w x h). */
static void probe_fill(uint8_t *want, int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    for (long i = 0; i < (long)w * h; i++)
        want[i * 4] = r, want[i * 4 + 1] = g, want[i * 4 + 2] = b, want[i * 4 + 3] = a;
}

/* A stage drawing one shader over a PRB_W x PRB_H target, its textures
 * and uniforms set by the caller after probe_program. */
static void probe_simple(const char *name, GLuint p, const uint8_t *want, int tol)
{
    if (!p)
        return;
    probe_draw(p);
    probe_check(name, want, tol);
    glDeleteProgram(p);
}

/* The probe's screen (PRB_W x PRB_H, PRB_RB bytes a row), its colours and
 * gamma table, and what machine_screen_rgba makes of them (white right of
 * the screen, through the gamma table and brightness too). */
static void probe_ref(const uint8_t *scr, const uint8_t *clut, const uint8_t *lut, int depth, bool lut_on, int bright,
                      int x, int y, uint8_t *out)
{
    out[3] = 255;
    const uint8_t *row = scr + y * PRB_RB;
    int c[3];
    if (x >= PRB_W) {
        c[0] = c[1] = c[2] = 255;
    } else if (depth == 32) {
        c[0] = row[x * 4 + 1], c[1] = row[x * 4 + 2], c[2] = row[x * 4 + 3];
    } else if (depth == 16) {
        int v = row[x * 2] << 8 | row[x * 2 + 1];
        int f[3] = { (v >> 10) & 31, (v >> 5) & 31, v & 31 };
        for (int k = 0; k < 3; k++)
            c[k] = f[k] << 3 | f[k] >> 2;
    } else {
        int v = row[x];
        if (depth < 8) {
            int bit = x * depth;
            v = (row[bit >> 3] >> (8 - depth - (bit & 7))) & ((1 << depth) - 1);
        }
        for (int k = 0; k < 3; k++)
            c[k] = depth == 1 ? (v ? 0 : 255) : clut[v * 4 + k];
    }
    for (int k = 0; k < 3; k++) {
        if (lut_on)
            c[k] = lut[k * 256 + c[k]];
        if (bright != 255)
            c[k] = c[k] * bright / 255;
        out[k] = (uint8_t)c[k];
    }
}

/* The screen shader in form fl at depth (lut_on, bright: the gamma table
 * and brightness on): drawn sharp and not, from words and from bytes,
 * against probe_ref; one line. */
static void probe_screen(bool fl, int depth, bool lut_on, int bright, const uint8_t *scr, const uint8_t *clut,
                         const uint8_t *lut, GLuint clut_t, GLuint lut_t, GLuint one, GLuint one4)
{
    char name[64], log[2048], what[200] = "", errors[64];
    if (lut_on)
        snprintf(name, sizeof name, "screen shader, %s form, gamma, brightness %d", fl ? "float" : "int", bright);
    else
        snprintf(name, sizeof name, "screen shader, %s form, depth %d", fl ? "float" : "int", depth);
    struct screen_prog p;
    if (!build_screen(&p, fl, log, sizeof log)) {
        probe_errors(errors, sizeof errors);
        char why[2100];
        snprintf(why, sizeof why, "didn't compile or link: %s", log[0] ? log : "(no log)");
        probe_line(name, false, why, errors);
        return;
    }
    if (log[0] && depth == 1)
        fprintf(stderr, "probe    the screen's %s shader: the compiler's log: %s\n", fl ? "float" : "int", log);
    const int ow = PRB_W + 2;
    uint8_t want[(PRB_W + 2) * PRB_H * 4];
    for (int y = 0; y < PRB_H; y++)
        for (int x = 0; x < ow; x++)
            probe_ref(scr, clut, lut, depth, lut_on, bright, x, y, want + (y * ow + x) * 4);
    long bad = 0;
    for (int packed = 1; packed >= 0 && !bad; packed--)
        for (int sharp = 0; sharp <= 1 && !bad; sharp++) {
            probe_target(ow, PRB_H);
            glActiveTexture(GL_TEXTURE0);
            GLuint src = byte_texture(packed ? GL_RGBA : GL_RED, packed ? PRB_RB / 4 : PRB_RB, PRB_H, scr);
            GLuint units[UNITS] = { src, clut_t, lut_t, one, one, one4, one4 };
            for (int i = UNITS - 1; i >= 0; i--) {
                glActiveTexture(GL_TEXTURE0 + (GLenum)i);
                glBindTexture(GL_TEXTURE_2D, units[i]);
            }
            const float f[6] = { 0, 0, ow, PRB_H, ow, PRB_H };
            int iv[U_COUNT + 3] = { 0 };
            iv[U_WIDTH] = PRB_W, iv[U_HEIGHT] = PRB_H, iv[U_DEPTH] = depth, iv[U_BRIGHTNESS] = bright;
            iv[U_LUT_ON] = lut_on, iv[U_SHARP] = sharp, iv[U_PACKED] = packed;
            iv[U_CLIP + 2] = ow - 1, iv[U_CLIP + 3] = PRB_H - 1;
            screen_uniforms(&p, f, iv);
            probe_draw(p.id);
            char one_what[200];
            bad = probe_compare(want, 0, one_what, sizeof one_what);
            snprintf(what, sizeof what, "%s%s, %s: %s", bad ? "" : "4 drawings; last ", sharp ? "sharp" : "nearest",
                     packed ? "from words" : "from bytes", one_what);
            glDeleteTextures(1, &src);
        }
    probe_errors(errors, sizeof errors);
    probe_line(name, !bad && !strcmp(errors, "none"), what, errors);
    glDeleteProgram(p.id);
}

/* The 3D path (r3d_gl's frames shown here without reading them back): a
 * texture made in another context on this EGL display (OpenGL 3.3 core,
 * as r3d_gl's), taken here through an EGLImage after a fence; the 3D
 * layer's shader drawing it through a mask at 32 and 16 bits; and the
 * screen shader, both forms, taking the layer's pixels where it has them.
 * The host's context is made current again as it was (GDK keeps note of
 * which is current). */
static void probe_3d(const uint8_t *scr, GLuint clut_t, GLuint lut_t, GLuint one, GLuint one4)
{
    enum { N = PRB_W * PRB_H };
    char what[200], errors[64];
    EGLDisplay d = eglGetCurrentDisplay();
    const char *ext = d != EGL_NO_DISPLAY ? eglQueryString(d, EGL_EXTENSIONS) : NULL;
    PFNEGLCREATEIMAGEKHRPROC mk_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC rm_image = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    PFNEGLCREATESYNCKHRPROC mk_sync = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    PFNEGLDESTROYSYNCKHRPROC rm_sync = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    PFNEGLCLIENTWAITSYNCKHRPROC wait = (PFNEGLCLIENTWAITSYNCKHRPROC)eglGetProcAddress("eglClientWaitSyncKHR");
    image_target_fn target_fn = (image_target_fn)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    bool have = ext && strstr(ext, "EGL_KHR_image_base") && strstr(ext, "EGL_KHR_gl_texture_2D_image") &&
                strstr(ext, "EGL_KHR_fence_sync") && strstr(ext, "EGL_KHR_surfaceless_context") && mk_image &&
                rm_image && mk_sync && rm_sync && wait && target_fn && gl_extension("GL_OES_EGL_image");
    snprintf(what, sizeof what, "%s", d == EGL_NO_DISPLAY ? "not an EGL context (GLX?)"
                                      : have          ? "EGLImages of GL textures, fences, GL_OES_EGL_image"
                                                      : "an extension missing");
    probe_line("3D: EGL images and fences", have, what, "none");
    if (!have)
        return;
    /* Another context on this display, as r3d_gl's, a texture of it. */
    EGLContext was = eglGetCurrentContext();
    EGLSurface wd = eglGetCurrentSurface(EGL_DRAW), wr = eglGetCurrentSurface(EGL_READ);
    EGLenum api = eglQueryAPI();
    EGLConfig cfg = EGL_NO_CONFIG_KHR;
    if (!strstr(ext, "EGL_KHR_no_config_context") && !strstr(ext, "EGL_MESA_configless_context")) {
        EGLint n = 0;
        static const EGLint want_cfg[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
        eglChooseConfig(d, want_cfg, &cfg, 1, &n);
    }
    static const EGLint attrs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
                                    EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
    eglBindAPI(EGL_OPENGL_API);
    EGLContext other = eglCreateContext(d, cfg, EGL_NO_CONTEXT, attrs);
    eglBindAPI(api);
    uint32_t argb[N];
    uint8_t rgba[N * 4];
    for (int i = 0; i < N; i++) {
        argb[i] = 0xFF000000u | (uint32_t)(i * 29 + 3) << 16 | (uint32_t)(i * 71 + 100) << 8 | (uint32_t)(255 - i * 13);
        argb[i] = 0xFF000000u | (argb[i] & 0xFFFFFF);
        rgba[i * 4] = (uint8_t)(argb[i] >> 16), rgba[i * 4 + 1] = (uint8_t)(argb[i] >> 8);
        rgba[i * 4 + 2] = (uint8_t)argb[i], rgba[i * 4 + 3] = 255;
    }
    EGLImageKHR img = EGL_NO_IMAGE_KHR;
    EGLSyncKHR fence = EGL_NO_SYNC_KHR;
    EGLint err = EGL_SUCCESS;
    if (other != EGL_NO_CONTEXT && eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, other)) {
        GLuint t;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, PRB_W, PRB_H, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glFlush();
        static const EGLint img_attrs[] = { EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_NONE };
        img = mk_image(d, other, EGL_GL_TEXTURE_2D_KHR, (EGLClientBuffer)(uintptr_t)t, img_attrs);
        if (img == EGL_NO_IMAGE_KHR)
            err = eglGetError();
        fence = mk_sync(d, EGL_SYNC_FENCE_KHR, NULL);
        glFlush();
    } else {
        err = eglGetError();
    }
    eglMakeCurrent(d, wd, wr, was); /* the host's, as it was */
    snprintf(what, sizeof what, "a context %s, its texture's image %s (EGL 0x%04x)",
             other != EGL_NO_CONTEXT ? "made" : "not made", img != EGL_NO_IMAGE_KHR ? "made" : "not made", err);
    probe_errors(errors, sizeof errors);
    probe_line("3D: an EGLImage of an OpenGL 3.3 context's texture", img != EGL_NO_IMAGE_KHR, what, errors);
    GLuint t = 0, mask_t = 0, layer_t = 0;
    if (img != EGL_NO_IMAGE_KHR) {
        if (fence != EGL_NO_SYNC_KHR)
            wait(d, fence, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, 1000000000);
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        target_fn(GL_TEXTURE_2D, img);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        probe_target(PRB_W, PRB_H);
        probe_simple("3D: that texture taken here, texelFetch()", probe_program("3D image",
                     "uniform sampler2D t;\nout vec4 frag;\n"
                     "void main() { frag = texelFetch(t, ivec2(gl_FragCoord.xy), 0); }\n"), rgba, 0);
        /* The layer's shader through a mask, at 32 and 16 bits. */
        uint8_t m[N], want[N * 4], layer[N * 4];
        for (int i = 0; i < N; i++)
            m[i] = (uint8_t)((i % PRB_W + i / PRB_W) % 3 != 0);
        mask_t = byte_texture(GL_RED, PRB_W, PRB_H, m);
        for (int sixteen = 0; sixteen <= 1; sixteen++) {
            for (int i = 0; i < N; i++)
                for (int k = 0; k < 4; k++) {
                    int c = rgba[i * 4 + k];
                    if (sixteen && k < 3)
                        c = (c >> 3) << 3 | (c >> 3) >> 2;
                    want[i * 4 + k] = m[i] ? (uint8_t)c : 0;
                }
            if (!sixteen)
                memcpy(layer, want, sizeof layer);
            probe_target(PRB_W, PRB_H);
            GLuint p = probe_program("3D layer", layer_source);
            if (p) {
                glUniform1i(glGetUniformLocation(p, "frame"), 0);
                glUniform1i(glGetUniformLocation(p, "mask"), 1);
                glUniform2f(glGetUniformLocation(p, "org"), 0, 0);
                glUniform2f(glGetUniformLocation(p, "sorg"), 0, 0);
                glUniform2f(glGetUniformLocation(p, "ssize"), PRB_W, PRB_H);
                glUniform2f(glGetUniformLocation(p, "dsize"), PRB_W, PRB_H);
                glUniform1f(glGetUniformLocation(p, "sixteen"), (float)sixteen);
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, mask_t);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, t);
            }
            probe_simple(sixteen ? "3D: the layer's shader, masked, at 16 bits" : "3D: the layer's shader, masked, at 32 bits",
                         p, want, 0);
        }
        /* Scaled as CopyBits scales (an AGL full screen keeping the
         * screen's size): the frame's 5 x 3 from (2, 1) onto the whole
         * 8 x 4, each pixel the frame's (2 + i * 5 / 8, 1 + j * 3 / 4). */
        {
            uint8_t scaled[N * 4];
            for (int i = 0; i < N; i++) {
                int x = i % PRB_W, y = i / PRB_W, from = (1 + y * 3 / PRB_H) * PRB_W + 2 + x * 5 / PRB_W;
                for (int k = 0; k < 4; k++)
                    scaled[i * 4 + k] = m[i] ? rgba[from * 4 + k] : 0;
            }
            probe_target(PRB_W, PRB_H);
            GLuint p = probe_program("3D layer", layer_source);
            if (p) {
                glUniform1i(glGetUniformLocation(p, "frame"), 0);
                glUniform1i(glGetUniformLocation(p, "mask"), 1);
                glUniform2f(glGetUniformLocation(p, "org"), 0, 0);
                glUniform2f(glGetUniformLocation(p, "sorg"), 2, 1);
                glUniform2f(glGetUniformLocation(p, "ssize"), 5, 3);
                glUniform2f(glGetUniformLocation(p, "dsize"), PRB_W, PRB_H);
                glUniform1f(glGetUniformLocation(p, "sixteen"), 0);
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, mask_t);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, t);
            }
            probe_simple("3D: the layer's shader, masked, a frame scaled", p, scaled, 0);
        }
        /* The screen shader taking the layer's pixels (at 32 bits). */
        glActiveTexture(GL_TEXTURE0);
        layer_t = byte_texture(GL_RGBA, PRB_W, PRB_H, layer);
        for (int fl = 1; fl >= 0; fl--) {
            char log[2048], name[64];
            snprintf(name, sizeof name, "3D: the screen shader's %s form over the layer", fl ? "float" : "int");
            struct screen_prog sp;
            if (!build_screen(&sp, fl, log, sizeof log)) {
                probe_errors(errors, sizeof errors);
                probe_line(name, false, "didn't compile or link", errors);
                continue;
            }
            for (int i = 0; i < N; i++) {
                if (layer[i * 4 + 3])
                    memcpy(want + i * 4, layer + i * 4, 4);
                else
                    probe_ref(scr, NULL, NULL, 32, false, 255, i % PRB_W, i / PRB_W, want + i * 4);
            }
            probe_target(PRB_W, PRB_H);
            GLuint src = byte_texture(GL_RGBA, PRB_RB / 4, PRB_H, scr);
            GLuint units[UNITS] = { src, clut_t, lut_t, one, one, one4, layer_t };
            for (int i = UNITS - 1; i >= 0; i--) {
                glActiveTexture(GL_TEXTURE0 + (GLenum)i);
                glBindTexture(GL_TEXTURE_2D, units[i]);
            }
            const float f[6] = { 0, 0, PRB_W, PRB_H, PRB_W, PRB_H };
            int iv[U_COUNT + 3] = { 0 };
            iv[U_WIDTH] = PRB_W, iv[U_HEIGHT] = PRB_H, iv[U_DEPTH] = 32, iv[U_BRIGHTNESS] = 255, iv[U_PACKED] = 1;
            iv[U_HAS3D] = 1;
            iv[U_CLIP + 2] = PRB_W - 1, iv[U_CLIP + 3] = PRB_H - 1;
            screen_uniforms(&sp, f, iv);
            probe_draw(sp.id);
            probe_check(name, want, 0);
            glDeleteTextures(1, &src);
            glDeleteProgram(sp.id);
        }
    }
    GLuint left[3] = { t, mask_t, layer_t };
    glDeleteTextures(3, left);
    if (img != EGL_NO_IMAGE_KHR)
        rm_image(d, img);
    if (fence != EGL_NO_SYNC_KHR)
        rm_sync(d, fence);
    if (other != EGL_NO_CONTEXT)
        eglDestroyContext(d, other);
    glActiveTexture(GL_TEXTURE0);
}

/* With the context current: the ladder run, its lines on stderr. */
static void probe_run(void)
{
    memset(&probe, 0, sizeof probe);
    while (glGetError() != GL_NO_ERROR) {
    }
    const char *v = (const char *)glGetString(GL_VENDOR), *r = (const char *)glGetString(GL_RENDERER),
               *ver = (const char *)glGetString(GL_VERSION), *sl = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
    fprintf(stderr, "probe: GL vendor %s, renderer %s, version %s, GLSL %s, %s context (%s)\n", v ? v : "?", r ? r : "?",
            ver ? ver : "?", sl ? sl : "?", gles ? "OpenGL ES" : "OpenGL", host_given ? "the host's" : "our own");
    static const float corners[6] = { -1, -1, 3, -1, -1, 3 };
    glGenVertexArrays(1, &probe.vao);
    glBindVertexArray(probe.vao);
    glGenBuffers(1, &probe.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, probe.vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof corners, corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glGenFramebuffers(1, &probe.fbo);

    enum { N = PRB_W * PRB_H };
    uint8_t want[N * 4], in4[N * 4], in1[N];
    for (int i = 0; i < N * 4; i++)
        in4[i] = (uint8_t)(i * 37 + 11);
    for (int i = 0; i < N; i++)
        in1[i] = (uint8_t)(i * 53 + 7);
    char what[200], errors[64];

    /* 1: a clear, nothing of ours compiled. */
    GLenum status = probe_target(PRB_W, PRB_H);
    probe_errors(errors, sizeof errors);
    snprintf(what, sizeof what, "status 0x%04x", status);
    probe_line("an RGBA8 texture's framebuffer complete", status == GL_FRAMEBUFFER_COMPLETE && !strcmp(errors, "none"),
               what, errors);
    glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    probe_fill(want, PRB_W, PRB_H, 51, 102, 153, 255);
    probe_check("glClear of it to a colour", want, 1);

    /* The simplest shaders. */
    static const char *constant = "out vec4 frag;\nvoid main() { frag = vec4(0.25, 0.5, 0.75, 1.0); }\n";
    probe_target(PRB_W, PRB_H);
    probe_fill(want, PRB_W, PRB_H, 64, 128, 191, 255);
    probe_simple("a shader writing a constant colour", probe_program("constant colour", constant), want, 1);
    probe_target(PRB_W, PRB_H);
    for (int y = 0; y < PRB_H; y++)
        for (int x = 0; x < PRB_W; x++) {
            uint8_t *w = want + (y * PRB_W + x) * 4;
            w[0] = (uint8_t)(x * 16), w[1] = (uint8_t)(y * 16), w[2] = 0, w[3] = 255;
        }
    probe_simple("gl_FragCoord", probe_program("gl_FragCoord",
                 "out vec4 frag;\nvoid main() { frag = vec4((gl_FragCoord.xy - 0.5) * 16.0 / 255.0, 0.0, 1.0); }\n"),
                 want, 1);
    probe_target(PRB_W, PRB_H);
    probe_fill(want, PRB_W, PRB_H, 0, 0, 0, 0);
    for (int y = 1; y < 3; y++)
        probe_fill(want + y * PRB_W * 4, PRB_W, 1, 64, 128, 191, 255);
    GLuint p = probe_program("scissored", constant);
    if (p) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 1, PRB_W, 2);
        probe_draw(p);
        glDisable(GL_SCISSOR_TEST);
        probe_check("a constant colour, scissored to rows 1-2", want, 1);
        glDeleteProgram(p);
    }
    probe_target(1024, 768);
    uint8_t *big = bb_host_malloc(1024 * 768 * 4);
    p = probe_program("1024x768", constant);
    if (big && p) {
        probe_fill(big, 1024, 768, 64, 128, 191, 255);
        probe_draw(p);
        probe_check("a constant colour over 1024x768", big, 1);
    }
    if (p)
        glDeleteProgram(p);
    bb_host_free(big);

    /* Textures sampled. */
    glActiveTexture(GL_TEXTURE0);
    GLuint t4 = byte_texture(GL_RGBA, PRB_W, PRB_H, in4), t1 = byte_texture(GL_RED, PRB_W, PRB_H, in1);
    glBindTexture(GL_TEXTURE_2D, t4);
    probe_target(PRB_W, PRB_H);
    probe_simple("texture() of an RGBA8 texture", probe_program("texture() RGBA8",
                 "uniform sampler2D t;\nout vec4 frag;\n"
                 "void main() { frag = texture(t, gl_FragCoord.xy / vec2(8.0, 4.0)); }\n"), in4, 0);
    probe_target(PRB_W, PRB_H);
    probe_simple("texelFetch() of an RGBA8 texture", probe_program("texelFetch() RGBA8",
                 "uniform sampler2D t;\nout vec4 frag;\n"
                 "void main() { frag = texelFetch(t, ivec2(gl_FragCoord.xy), 0); }\n"), in4, 0);
    for (int i = 0; i < N; i++)
        want[i * 4] = in1[i], want[i * 4 + 1] = 0, want[i * 4 + 2] = 0, want[i * 4 + 3] = 255;
    glBindTexture(GL_TEXTURE_2D, t1);
    probe_target(PRB_W, PRB_H);
    probe_simple("texture() of an R8 texture", probe_program("texture() R8",
                 "uniform sampler2D t;\nout vec4 frag;\n"
                 "void main() { frag = vec4(texture(t, gl_FragCoord.xy / vec2(8.0, 4.0)).r, 0.0, 0.0, 1.0); }\n"),
                 want, 0);
    probe_target(PRB_W, PRB_H);
    probe_simple("texelFetch() of an R8 texture", probe_program("texelFetch() R8",
                 "uniform sampler2D t;\nout vec4 frag;\n"
                 "void main() { frag = vec4(texelFetch(t, ivec2(gl_FragCoord.xy), 0).r, 0.0, 0.0, 1.0); }\n"),
                 want, 0);

    /* Integers, as the int form uses them. */
    glBindTexture(GL_TEXTURE_2D, t4);
#define PRB_U "uniform sampler2D t;\nout vec4 frag;\nvoid main() {\n" \
              "  uvec4 u = uvec4(texelFetch(t, ivec2(gl_FragCoord.xy), 0) * 255.0 + 0.5);\n"
    probe_target(PRB_W, PRB_H);
    probe_simple("float to uint and back", probe_program("float to uint", PRB_U "  frag = vec4(u) / 255.0;\n}\n"), in4,
                 0);
    for (int i = 0; i < N; i++) {
        const uint8_t *u = in4 + i * 4;
        uint8_t *w = want + i * 4;
        w[0] = (uint8_t)(u[0] << 3), w[1] = u[1] >> 2, w[2] = (uint8_t)((u[2] & 15) | (u[3] & 3) << 6), w[3] = 255;
    }
    probe_target(PRB_W, PRB_H);
    probe_simple("uint shifts and masks", probe_program("uint shifts",
                 PRB_U "  uvec4 o = uvec4((u.r << 3u) & 255u, u.g >> 2u, (u.b & 15u) | ((u.a & 3u) << 6u), 255u);\n"
                 "  frag = vec4(o) / 255.0;\n}\n"), want, 0);
    for (int i = 0; i < N; i++) {
        uint8_t *w = want + i * 4;
        w[0] = in4[i * 4 + (i % PRB_W & 3)], w[1] = 0, w[2] = 0, w[3] = 255;
    }
    probe_target(PRB_W, PRB_H);
    probe_simple("a uvec4's component by a dynamic index", probe_program("dynamic index",
                 PRB_U "  int k = int(gl_FragCoord.x) & 3;\n  frag = vec4(float(u[k]), 0.0, 0.0, 255.0) / 255.0;\n}\n"),
                 want, 0);
#undef PRB_U
    for (int y = 0; y < PRB_H; y++)
        for (int x = 0; x < PRB_W; x++) {
            uint8_t *w = want + (y * PRB_W + x) * 4;
            w[0] = (uint8_t)(((x * 37 + y * 11) >> 1) & 255), w[1] = (uint8_t)(x << 4), w[2] = (uint8_t)(10 - y), w[3] = 255;
        }
    probe_target(PRB_W, PRB_H);
    probe_simple("int arithmetic, shifts and masks", probe_program("int arithmetic",
                 "out vec4 frag;\nvoid main() {\n  ivec2 p = ivec2(gl_FragCoord.xy);\n"
                 "  int v = ((p.x * 37 + p.y * 11) >> 1) & 255;\n"
                 "  frag = vec4(float(v), float(p.x << 4), float(10 - p.y), 255.0) / 255.0;\n}\n"), want, 0);

    /* Uniforms of each type the screen shader uses. */
    probe_target(PRB_W, PRB_H);
    p = probe_program("uniforms", "uniform int ui;\nuniform ivec4 uv;\nuniform float uf;\nuniform vec2 u2;\n"
                                  "uniform vec4 u4;\nout vec4 frag;\n"
                                  "void main() { frag = vec4(float(ui), float(uv.y + uv.w), uf + u2.y, u4.z) / 255.0; }\n");
    if (p) {
        glUniform1i(glGetUniformLocation(p, "ui"), 17);
        glUniform4i(glGetUniformLocation(p, "uv"), 1, 40, 3, 2);
        glUniform1f(glGetUniformLocation(p, "uf"), 100);
        glUniform2f(glGetUniformLocation(p, "u2"), 0, 23);
        glUniform4f(glGetUniformLocation(p, "u4"), 0, 0, 255, 0);
    }
    probe_fill(want, PRB_W, PRB_H, 17, 42, 123, 255);
    probe_simple("int, ivec4, float, vec2 and vec4 uniforms", p, want, 1);

    /* Six samplers at once, R8 and RGBA8, as the screen shader has. */
    GLuint six[6];
    for (int i = 0; i < 6; i++) {
        uint8_t b[4] = { (uint8_t)(10 * (i + 1)), 0, 0, 255 };
        glActiveTexture(GL_TEXTURE0);
        six[i] = byte_texture(i & 1 ? GL_RGBA : GL_RED, 1, 1, b);
    }
    probe_target(PRB_W, PRB_H);
    p = probe_program("six samplers",
                      "uniform sampler2D a;\nuniform sampler2D b;\nuniform sampler2D c;\nuniform sampler2D d;\n"
                      "uniform sampler2D e;\nuniform sampler2D f;\nout vec4 frag;\n"
                      "#define R(s) texelFetch(s, ivec2(0), 0).r\n"
                      "void main() { frag = vec4(R(a), R(b), R(c), R(d)) + vec4(R(e), R(f), 0.0, 0.0); }\n");
    if (p) {
        static const char *names[6] = { "a", "b", "c", "d", "e", "f" };
        for (int i = 0; i < 6; i++) {
            glUniform1i(glGetUniformLocation(p, names[i]), i);
            glActiveTexture(GL_TEXTURE0 + (GLenum)i);
            glBindTexture(GL_TEXTURE_2D, six[i]);
        }
        glActiveTexture(GL_TEXTURE0);
    }
    probe_fill(want, PRB_W, PRB_H, 60, 80, 30, 40);
    probe_simple("six samplers at once", p, want, 1);
    glDeleteTextures(6, six);
    glDeleteTextures(1, &t4);
    glDeleteTextures(1, &t1);

    /* The screen shader itself, both forms, at every depth. */
    uint8_t scr[PRB_RB * PRB_H], clut[256 * 4], lut[256 * 3];
    for (int i = 0; i < (int)sizeof scr; i++)
        scr[i] = (uint8_t)(i * 73 + 5);
    for (int i = 0; i < 256; i++) {
        clut[i * 4] = (uint8_t)i, clut[i * 4 + 1] = (uint8_t)(255 - i), clut[i * 4 + 2] = (uint8_t)(i * 7), clut[i * 4 + 3] = 255;
        lut[i] = (uint8_t)(255 - i), lut[256 + i] = (uint8_t)(i / 2), lut[512 + i] = (uint8_t)(i ^ 0x55);
    }
    glActiveTexture(GL_TEXTURE0);
    uint8_t onev = 1, white[4] = { 255, 255, 255, 255 };
    GLuint clut_t = byte_texture(GL_RGBA, 256, 1, clut), lut_t = byte_texture(GL_RED, 256, 3, lut);
    GLuint one = byte_texture(GL_RED, 1, 1, &onev), one4 = byte_texture(GL_RGBA, 1, 1, white);
    static const int depths[6] = { 1, 2, 4, 8, 16, 32 };
    for (int fl = 1; fl >= 0; fl--) {
        for (int i = 0; i < 6; i++)
            probe_screen(fl, depths[i], false, 255, scr, clut, lut, clut_t, lut_t, one, one4);
        probe_screen(fl, 8, true, 200, scr, clut, lut, clut_t, lut_t, one, one4);
    }
    probe_3d(scr, clut_t, lut_t, one, one4);
    GLuint left[4] = { clut_t, lut_t, one, one4 };
    glDeleteTextures(4, left);

    /* Left as found. */
    for (int i = UNITS - 1; i >= 0; i--) {
        glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glUseProgram(0);
    glDeleteTextures(1, &probe.tex);
    glDeleteFramebuffers(1, &probe.fbo);
    glDeleteBuffers(1, &probe.vbo);
    glDeleteVertexArrays(1, &probe.vao);
    while (glGetError() != GL_NO_ERROR) {
    }
    if (probe.failed)
        fprintf(stderr, "probe: %d of %d steps failed; the first: %s\n", probe.failed, probe.n, probe.first);
    else
        fprintf(stderr, "probe: all %d steps passed\n", probe.n);
}

int present_gl_probe(void)
{
    pthread_mutex_lock(&lock);
    int failed = -1;
    if ((host_given || own_context != EGL_NO_CONTEXT || own_init()) && current()) {
        probe_run();
        failed = probe.failed;
        done_current();
    } else {
        fprintf(stderr, "probe: no GL context\n");
    }
    pthread_mutex_unlock(&lock);
    return failed;
}

/* ---- Offscreen (tests, benchmarks) ---- */

/* With the lock held: the copy brought up to date and s drawn into a
 * target of out_w x out_h, read back as RGBA; false if there is no copy. */
static bool offscreen(struct present_surface *s, int out_w, int out_h, uint8_t *rgba)
{
    if (!current())
        return false;
    int32_t bands[MAX_BANDS * 2];
    bool all, scanned;
    int y0, y1;
    compose_3d(&y0, &y1);
    update_copy(bands, true, &all, &scanned);
    if (!copy_valid && !holding) {
        done_current();
        return false;
    }
    if (s->desktop)
        update_desk(bands, 1, true);
    upload_colours();
    GLuint tex, fbo;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, out_w, out_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    encode(s, out_w, out_h, NULL, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glReadPixels(0, 0, out_w, out_h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    bool ok = glGetError() == GL_NO_ERROR;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    done_current();
    return ok;
}

bool present_offscreen(double x, double y, double w, double h, int out_w, int out_h, const uint8_t *shape, bool desktop,
                       uint8_t *rgba)
{
    if (!present_start() || out_w <= 0 || out_h <= 0 || w <= 0 || h <= 0)
        return false;
    struct present_surface s;
    memset(&s, 0, sizeof s);
    s.x = x, s.y = y, s.w = w, s.h = h, s.pw = out_w, s.ph = out_h;
    s.desktop = desktop;
    if (shape) {
        s.sw = (int)ceil(w), s.sh = (int)ceil(h);
        s.shape = bb_host_malloc((size_t)s.sw * (size_t)s.sh);
        if (s.shape)
            memcpy(s.shape, shape, (size_t)s.sw * (size_t)s.sh);
        s.shape_dirty = true;
    }
    pthread_mutex_lock(&lock);
    bool ok = offscreen(&s, out_w, out_h, rgba);
    if (s.shape_tex && current()) {
        drop_objects(&s);
        done_current();
    }
    pthread_mutex_unlock(&lock);
    bb_host_free(s.shape);
    return ok;
}

bool present_surface_offscreen(present_surface *s, int out_w, int out_h, uint8_t *rgba, int32_t uploaded[4])
{
    if (!s || !present_start() || out_w <= 0 || out_h <= 0)
        return false;
    pthread_mutex_lock(&lock);
    bool ok = s->w > 0 && s->h > 0 && offscreen(s, out_w, out_h, rgba);
    if (uploaded)
        memcpy(uploaded, s->kup, sizeof s->kup);
    pthread_mutex_unlock(&lock);
    return ok;
}
#endif
