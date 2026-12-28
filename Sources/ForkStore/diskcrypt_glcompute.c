/* The GPU key search on Linux, through an OpenGL compute shader on a
 * surfaceless EGL context (the same one r3d_gl.c uses to render headless:
 * a real GPU's render node, or Mesa's llvmpipe when there is none).  The
 * shader mirrors the RC4 and master-directory-block check of diskimage.c /
 * diskcrypt.c and the Metal kernel in diskcrypt_metal.m.  macOS uses Metal
 * (diskcrypt_metal.m); when no context or compute support is found the caller
 * falls back to the CPU search, so this is never required. */

#include "diskcrypt_gpu.h"

#ifndef __APPLE__

#define GL_GLEXT_PROTOTYPES 1
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include <stdio.h>
#include <string.h>

static const char *compute_source =
    "#version 430\n"
    "layout(local_size_x = 64) in;\n"
    "layout(std430, binding = 0) readonly buffer Cipher { uint cipher[]; };\n"
    "layout(std430, binding = 1) buffer Found { uint found_count; uint found_keys[]; };\n"
    "uniform uint probe_len;\n"
    "uniform uint skip;\n"
    "uniform uint start_lo;\n"
    "uniform uint start_hi;\n"
    "uniform uint count;\n"
    "uniform uint max_out;\n"
    "uint be16(uint o, uint m[48]) { return (m[o] << 8) | m[o + 1u]; }\n"
    "uint be32(uint o, uint m[48]) { return (m[o] << 24) | (m[o + 1u] << 16) | (m[o + 2u] << 8) | m[o + 3u]; }\n"
    "bool plausible(uint m[48]) {\n"
    "  uint sig = be16(0u, m);\n"
    "  if (sig == 0x4244u) {\n"
    "    uint vbm = be16(0x0Eu, m), alb = be32(0x14u, m), nm = be16(0x12u, m);\n"
    "    return vbm == 3u && alb != 0u && (alb % 512u) == 0u && alb <= 0x01000000u && nm != 0u;\n"
    "  }\n"
    "  if (sig == 0xD2D7u) {\n"
    "    uint dst = be16(0x0Eu, m), alb = be32(0x14u, m), nm = be16(0x12u, m);\n"
    "    return dst >= 1u && dst <= 64u && alb != 0u && (alb % 512u) == 0u && alb <= 0x01000000u && nm != 0u;\n"
    "  }\n"
    "  if (sig == 0x482Bu || sig == 0x4858u) {\n"
    "    uint ver = be16(0x02u, m), bs = be32(0x28u, m);\n"
    "    return (ver == 4u || ver == 5u) && bs >= 512u && bs <= 0x00100000u && (bs & (bs - 1u)) == 0u;\n"
    "  }\n"
    "  return false;\n"
    "}\n"
    "void main() {\n"
    "  uint gid = gl_GlobalInvocationID.x;\n"
    "  if (gid >= count) return;\n"
    "  uint lo = start_lo + gid;\n"
    "  uint hi = start_hi + (lo < start_lo ? 1u : 0u);\n"
    "  uint key[5];\n"
    "  key[0] = lo & 0xffu; key[1] = (lo >> 8) & 0xffu; key[2] = (lo >> 16) & 0xffu;\n"
    "  key[3] = (lo >> 24) & 0xffu; key[4] = hi & 0xffu;\n"
    "  uint S[256];\n"
    "  for (uint i = 0u; i < 256u; i++) S[i] = i;\n"
    "  uint j = 0u;\n"
    "  for (uint i = 0u; i < 256u; i++) { j = (j + S[i] + key[i % 5u]) & 0xffu; uint t = S[i]; S[i] = S[j]; S[j] = t; }\n"
    "  uint a = 0u, b = 0u;\n"
    "  for (uint k = 0u; k < skip; k++) { a = (a + 1u) & 0xffu; b = (b + S[a]) & 0xffu; uint t = S[a]; S[a] = S[b]; S[b] = t; }\n"
    "  uint mdb[48];\n"
    "  for (uint k = 0u; k < probe_len; k++) {\n"
    "    a = (a + 1u) & 0xffu; b = (b + S[a]) & 0xffu; uint t = S[a]; S[a] = S[b]; S[b] = t;\n"
    "    mdb[k] = (cipher[k] ^ S[(S[a] + S[b]) & 0xffu]) & 0xffu;\n"
    "  }\n"
    "  if (plausible(mdb)) {\n"
    "    uint idx = atomicAdd(found_count, 1u);\n"
    "    if (idx < max_out) for (uint i = 0u; i < 5u; i++) found_keys[idx * 5u + i] = key[i];\n"
    "  }\n"
    "}\n";

static EGLDisplay display = EGL_NO_DISPLAY;
static EGLContext context = EGL_NO_CONTEXT;
static GLuint program;
static GLuint cipher_ssbo, found_ssbo;
static int found_cap; /* max_out the found buffer is sized for */
static bool tried_setup;
static bool ok;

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

static GLuint build_program(void)
{
    GLuint sh = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(sh, 1, &compute_source, NULL);
    glCompileShader(sh);
    GLint status = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &status);
    if (!status) {
        glDeleteShader(sh);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, sh);
    glLinkProgram(p);
    glDeleteShader(sh);
    glGetProgramiv(p, GL_LINK_STATUS, &status);
    if (!status) {
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

static void setup(void)
{
    if (tried_setup)
        return;
    tried_setup = true;
    display = open_display();
    if (display == EGL_NO_DISPLAY || !eglBindAPI(EGL_OPENGL_API))
        return;
    const char *ext = eglQueryString(display, EGL_EXTENSIONS);
    if (!ext || !strstr(ext, "EGL_KHR_surfaceless_context"))
        return;
    /* A core context new enough for compute shaders (OpenGL 4.3). */
    static const EGLint attrs[] = { EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 3,
                                    EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
    EGLConfig config = EGL_NO_CONFIG_KHR;
    if (!strstr(ext, "EGL_KHR_no_config_context") && !strstr(ext, "EGL_MESA_configless_context")) {
        EGLint n = 0;
        static const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
        if (!eglChooseConfig(display, want, &config, 1, &n) || n < 1)
            return;
    }
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, attrs);
    if (context == EGL_NO_CONTEXT || !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
        return;
    /* A software rasterizer (Mesa's llvmpipe and kin) advertises compute
     * shaders but runs on the CPU, so it is no faster than the CPU key
     * search, and has given wrong results here (llvmpipe on arm64): leave
     * such a "GPU" to the CPU path, which is correct and already tested. */
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    if (renderer && (strstr(renderer, "llvmpipe") || strstr(renderer, "softpipe") || strstr(renderer, "swrast") ||
                     strstr(renderer, "SWR") || strstr(renderer, "Software Rasterizer")))
        return;
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (major < 4 || (major == 4 && minor < 3))
        return; /* no compute shaders */
    program = build_program();
    if (!program)
        return;
    glGenBuffers(1, &cipher_ssbo);
    glGenBuffers(1, &found_ssbo);
    ok = cipher_ssbo != 0 && found_ssbo != 0;
}

bool diskcrypt_gpu_available(void)
{
    setup();
    return ok;
}

int diskcrypt_gpu_search(const uint8_t *probe, uint32_t probe_len, uint32_t skip, uint64_t start, uint64_t count,
                         uint8_t *out_keys, int max_out)
{
    if (!diskcrypt_gpu_available() || probe_len > DISKCRYPT_GPU_PROBE_LEN || count == 0 || max_out <= 0)
        return -1;
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context);

    /* The cipher, one byte to a uint (std430). */
    GLuint cbytes[DISKCRYPT_GPU_PROBE_LEN];
    for (uint32_t i = 0; i < probe_len; i++)
        cbytes[i] = probe[i];
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, cipher_ssbo);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)probe_len * 4, cbytes, GL_STATIC_DRAW);

    /* found_count, then max_out * 5 key bytes. */
    size_t found_bytes = 4 + (size_t)max_out * 5 * 4;
    if (max_out != found_cap) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, found_ssbo);
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)found_bytes, NULL, GL_DYNAMIC_READ);
        found_cap = max_out;
    }
    GLuint zero = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, found_ssbo);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 4, &zero);

    glUseProgram(program);
    glUniform1ui(glGetUniformLocation(program, "probe_len"), probe_len);
    glUniform1ui(glGetUniformLocation(program, "skip"), skip);
    glUniform1ui(glGetUniformLocation(program, "start_lo"), (GLuint)(start & 0xFFFFFFFFu));
    glUniform1ui(glGetUniformLocation(program, "start_hi"), (GLuint)(start >> 32));
    glUniform1ui(glGetUniformLocation(program, "count"), (GLuint)count);
    glUniform1ui(glGetUniformLocation(program, "max_out"), (GLuint)max_out);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, cipher_ssbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, found_ssbo);

    GLuint groups = (GLuint)((count + 63) / 64);
    glDispatchCompute(groups, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    glFinish();

    uint32_t buf[1 + 16 * 5];
    size_t read = found_bytes < sizeof buf ? found_bytes : sizeof buf;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, found_ssbo);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)read, buf);
    if (glGetError() != GL_NO_ERROR)
        return -1;
    uint32_t found = buf[0];
    if (found > (uint32_t)max_out)
        found = (uint32_t)max_out;
    if (found > 16) /* the read-back buffer holds at most 16 keys */
        found = 16;
    for (uint32_t c = 0; c < found; c++)
        for (int i = 0; i < 5; i++)
            out_keys[c * 5 + i] = (uint8_t)buf[1 + c * 5 + i];
    return (int)found;
}

#endif /* !__APPLE__ */
