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
 * gamma and fades and After Dark's brightness, with integers, so that at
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

/* Metal's fs (present_metal.m), the same arithmetic.  Output row 0 (the
 * texture's first row in memory, gl_FragCoord.y 0.5) is the top: GDK's GL
 * textures and glReadPixels both take the first row as the top. */
static const char *fragment_source =
    "uniform sampler2D src;\n"   /* the screen's rows, its bytes */
    "uniform sampler2D clut;\n"  /* 256 x 1: the video hardware's colours */
    "uniform sampler2D lut;\n"   /* 256 x 3: the gamma and fades, r g b */
    "uniform sampler2D shape;\n" /* the window's shape: 0 out, 1 in, 2 under a window in front */
    "uniform sampler2D desk;\n"  /* 0 where the desktop shows */
    "uniform sampler2D kept;\n"  /* the window's own pixels where its shape is 2 */
    /* A texel's bytes as they went up (each k/255 exactly, so rounding
     * gives k back). */
    "#define AT(t, p) uvec4(texelFetch(t, p, 0) * 255.0 + 0.5)\n"
    "uniform vec2 origin, size, dst;\n"
    "uniform int width, height, depth, brightness, lut_on, sharp, by_word;\n"
    "uniform int has_shape, shape_x, shape_y, shape_w, shape_h, has_desk, has_kept;\n"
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

enum {
    U_ORIGIN, U_SIZE, U_DST, U_WIDTH, U_HEIGHT, U_DEPTH, U_BRIGHTNESS, U_LUT_ON, U_SHARP, U_PACKED, U_HAS_SHAPE,
    U_SHAPE_X, U_SHAPE_Y, U_SHAPE_W, U_SHAPE_H, U_HAS_DESK, U_HAS_KEPT, U_CLIP, U_COUNT
};
static const char *const uniform_names[U_COUNT] = {
    "origin", "size", "dst", "width", "height", "depth", "brightness", "lut_on", "sharp", "by_word", "has_shape",
    "shape_x", "shape_y", "shape_w", "shape_h", "has_desk", "has_kept", "clip"
};
/* The texture units: src, clut, lut, shape, desk, kept. */
static const char *const sampler_names[6] = { "src", "clut", "lut", "shape", "desk", "kept" };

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

static GLuint program, vao, vbo, src_tex, clut_tex, lut_tex, desk_tex, hold_tex, dummy, dummy4;
static GLint uniforms[U_COUNT];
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
/* BLUEBOX_DEBUG_HOST: what draws, and GL's errors after each step. */
static int debug = -1;
static int errors_told;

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
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

const char *present_gl_renderer(void) { return renderer; }
bool present_gl_software(void) { return software; }

static GLuint shader(GLenum kind, const char *body)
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
    if (!ok) {
        char log[1024] = "";
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "bluebox: the screen's shader didn't compile: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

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
    GLuint vs = shader(GL_VERTEX_SHADER, vertex_source), fs = shader(GL_FRAGMENT_SHADER, fragment_source);
    if (!vs || !fs)
        return false;
    program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "pos");
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024] = "";
        glGetProgramInfoLog(program, sizeof log, NULL, log);
        fprintf(stderr, "bluebox: the screen's shader didn't link: %s\n", log);
        return false;
    }
    glUseProgram(program);
    for (int i = 0; i < U_COUNT; i++)
        uniforms[i] = glGetUniformLocation(program, uniform_names[i]);
    for (int i = 0; i < 6; i++)
        glUniform1i(glGetUniformLocation(program, sampler_names[i]), i);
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
    glUseProgram(program);
    glUniform2f(uniforms[U_ORIGIN], ox, oy);
    glUniform2f(uniforms[U_SIZE], (float)s->w, (float)s->h);
    glUniform2f(uniforms[U_DST], (float)out_w, (float)out_h);
    glUniform1i(uniforms[U_WIDTH], st->width);
    glUniform1i(uniforms[U_HEIGHT], st->height);
    glUniform1i(uniforms[U_DEPTH], st->depth);
    glUniform1i(uniforms[U_BRIGHTNESS], st->brightness);
    glUniform1i(uniforms[U_LUT_ON], st->lut_on);
    glUniform1i(uniforms[U_SHARP], sharp);
    glUniform1i(uniforms[U_PACKED], src_packed);
    glUniform1i(uniforms[U_HAS_SHAPE], has_shape);
    glUniform1i(uniforms[U_SHAPE_X], sx);
    glUniform1i(uniforms[U_SHAPE_Y], sy);
    glUniform1i(uniforms[U_SHAPE_W], s->sw);
    glUniform1i(uniforms[U_SHAPE_H], s->sh);
    glUniform1i(uniforms[U_HAS_DESK], has_desk);
    glUniform1i(uniforms[U_HAS_KEPT], has_kept);
    glUniform4i(uniforms[U_CLIP], cx0, cy0, cx1, cy1);
    GLuint units[6] = { src, clut_tex, lut_tex, has_shape ? s->shape_tex : dummy, has_desk ? desk_tex : dummy,
                        has_kept ? s->kept_tex : dummy4 };
    for (int i = 0; i < 6; i++) {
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
    if (!nrects) {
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
        n = update_copy(bands, false, &all, &scanned);
        gl_step("the screen's rows uploaded");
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
        GLuint t[8] = { src_tex, clut_tex, lut_tex, desk_tex, hold_tex, dummy, dummy4, 0 };
        glDeleteTextures(7, t);
        glDeleteBuffers(1, &vbo);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
        program = vao = vbo = src_tex = clut_tex = lut_tex = desk_tex = hold_tex = dummy = dummy4 = 0;
        src_w = src_h = desk_w = desk_h = hold_w = hold_h = 0;
        done_current();
    }
    started = 0;
    copy_valid = desk_valid = false;
    pthread_mutex_unlock(&lock);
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
