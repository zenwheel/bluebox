/*
 * Blue Box's OpenGL (bbgl.h): contexts, matrices, the enables and the
 * state calls, the attribute stacks, display lists (opengl.c's records),
 * selection and feedback's buffers.  The vertex pipeline is bbgl_vtx.c,
 * pixels and textures bbgl_pix.c, the gets bbgl_get.c, evaluators
 * bbgl_eval.c, GLU's drawing bbglu.c.
 */
#include <stdio.h>
#include <stdlib.h>

#include "bbgl_int.h"
#include "tb_internal.h"

BB_HOST bbgl_ctx *bbgl_cur;
BB_HOST static int live; /* contexts made and not destroyed (the host's memory) */

int bbgl_live_contexts(void) { return live; }

bool bbgl_available(void) { return r3d_available(); }

void bbgl_error_at(GLenum e, const char *where)
{
    BB_HOST static int say = -1;
    if (say < 0) {
        const char *v = getenv("BLUEBOX_GL_ERRORS");
        say = v && v[0] == '1';
    }
    if (say)
        fprintf(stderr, "OpenGL: error 0x%04X in %s\n", e, where);
    if (CTX && CTX->error == GL_NO_ERROR)
        CTX->error = e;
}

/* ---------------------------------------------------------------------- */
/* Matrices */

void mat_identity(mat4 *m)
{
    memset(m, 0, sizeof *m);
    m->m[0] = m->m[5] = m->m[10] = m->m[15] = 1;
}

void mat_mul(mat4 *r, const mat4 *a, const mat4 *b)
{
    mat4 t;
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            float s = 0;
            for (int k = 0; k < 4; k++)
                s += a->m[k * 4 + row] * b->m[c * 4 + k];
            t.m[c * 4 + row] = s;
        }
    *r = t;
}

void mat_transform(const mat4 *m, const float in[4], float out[4])
{
    float t[4];
    for (int row = 0; row < 4; row++)
        t[row] = m->m[row] * in[0] + m->m[4 + row] * in[1] + m->m[8 + row] * in[2] + m->m[12 + row] * in[3];
    memcpy(out, t, sizeof t);
}

bool mat_invert(mat4 *r, const mat4 *mm)
{
    const float *m = mm->m;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] +
             m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] -
             m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] +
             m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] -
              m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] -
             m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] +
             m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] -
             m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] +
              m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] +
             m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] -
             m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] +
              m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] -
              m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] -
             m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] +
             m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] -
              m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] +
              m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = (double)m[0] * inv[0] + (double)m[1] * inv[4] + (double)m[2] * inv[8] + (double)m[3] * inv[12];
    if (det == 0) {
        mat_identity(r);
        return false;
    }
    for (int i = 0; i < 16; i++)
        r->m[i] = (float)(inv[i] / det);
    return true;
}

bool bbgl_is_identity(const mat4 *m)
{
    static const float id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    return !memcmp(m->m, id, sizeof id);
}

mat4 *bbgl_top(void)
{
    bbgl_ctx *c = CTX;
    switch (c->s.matrix_mode) {
    case GL_PROJECTION: return &c->proj[c->proj_n];
    case GL_TEXTURE: return &c->tex[c->s.active_unit][c->tex_n[c->s.active_unit]];
    case GL_COLOR: return &c->color[c->color_n];
    default: return &c->mv[c->mv_n];
    }
}

/* The current matrix changed. */
static void matrix_changed(void)
{
    bbgl_ctx *c = CTX;
    if (c->s.matrix_mode == GL_MODELVIEW)
        c->mv_inv_ok = false;
    else if (c->s.matrix_mode == GL_TEXTURE)
        c->tex_identity[c->s.active_unit] = bbgl_is_identity(bbgl_top());
}

const mat4 *bbgl_mv_inverse(void)
{
    bbgl_ctx *c = CTX;
    if (!c->mv_inv_ok) {
        mat4 inv;
        mat_invert(&inv, &c->mv[c->mv_n]);
        /* transposed: normals go through the inverse transpose */
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                c->mv_inv.m[i * 4 + j] = inv.m[j * 4 + i];
        c->mv_inv_ok = true;
    }
    return &c->mv_inv;
}

#define NO_BEGIN()                                                                                                    \
    do {                                                                                                              \
        if (CTX->in_begin) {                                                                                          \
            bbgl_error(GL_INVALID_OPERATION);                                                                         \
            return;                                                                                                   \
        }                                                                                                             \
    } while (0)

void bbgl_MatrixMode(GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    /* GL_COLOR, the imaging subset's; its get's name, GL_COLOR_MATRIX,
     * taken for it as well (programs written against it worked) */
    if (mode == GL_COLOR_MATRIX)
        mode = GL_COLOR;
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE && mode != GL_COLOR) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    CTX->s.matrix_mode = mode;
}

static void mult(const mat4 *m)
{
    mat4 *t = bbgl_top();
    mat_mul(t, t, m);
    matrix_changed();
}

void bbgl_LoadIdentity(void)
{
    if (LISTED())
        return;
    NO_BEGIN();
    mat_identity(bbgl_top());
    matrix_changed();
}

void bbgl_LoadMatrixf(const GLfloat *m)
{
    if (LISTED())
        return;
    NO_BEGIN();
    memcpy(bbgl_top()->m, m, 64);
    matrix_changed();
}

void bbgl_LoadMatrixd(const GLdouble *m)
{
    if (LISTED())
        return;
    NO_BEGIN();
    for (int i = 0; i < 16; i++)
        bbgl_top()->m[i] = (float)m[i];
    matrix_changed();
}

void bbgl_MultMatrixf(const GLfloat *m)
{
    if (LISTED())
        return;
    NO_BEGIN();
    mat4 t;
    memcpy(t.m, m, 64);
    mult(&t);
}

void bbgl_MultMatrixd(const GLdouble *m)
{
    if (LISTED())
        return;
    NO_BEGIN();
    mat4 t;
    for (int i = 0; i < 16; i++)
        t.m[i] = (float)m[i];
    mult(&t);
}

void bbgl_LoadTransposeMatrixf(const GLfloat *m)
{
    GLfloat t[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            t[i * 4 + j] = m[j * 4 + i];
    bbgl_LoadMatrixf(t);
}

void bbgl_LoadTransposeMatrixd(const GLdouble *m)
{
    GLdouble t[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            t[i * 4 + j] = m[j * 4 + i];
    bbgl_LoadMatrixd(t);
}

void bbgl_MultTransposeMatrixf(const GLfloat *m)
{
    GLfloat t[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            t[i * 4 + j] = m[j * 4 + i];
    bbgl_MultMatrixf(t);
}

void bbgl_MultTransposeMatrixd(const GLdouble *m)
{
    GLdouble t[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            t[i * 4 + j] = m[j * 4 + i];
    bbgl_MultMatrixd(t);
}

void bbgl_PushMatrix(void)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_ctx *c = CTX;
    int *n, max;
    mat4 *stack;
    switch (c->s.matrix_mode) {
    case GL_PROJECTION: n = &c->proj_n, max = PROJ_DEPTH, stack = c->proj; break;
    case GL_TEXTURE: n = &c->tex_n[c->s.active_unit], max = TEX_DEPTH, stack = c->tex[c->s.active_unit]; break;
    case GL_COLOR: n = &c->color_n, max = 2, stack = c->color; break;
    default: n = &c->mv_n, max = MV_DEPTH, stack = c->mv; break;
    }
    if (*n + 1 >= max) {
        bbgl_error(GL_STACK_OVERFLOW);
        return;
    }
    stack[*n + 1] = stack[*n];
    (*n)++;
}

void bbgl_PopMatrix(void)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_ctx *c = CTX;
    int *n;
    switch (c->s.matrix_mode) {
    case GL_PROJECTION: n = &c->proj_n; break;
    case GL_TEXTURE: n = &c->tex_n[c->s.active_unit]; break;
    case GL_COLOR: n = &c->color_n; break;
    default: n = &c->mv_n; break;
    }
    if (*n == 0) {
        bbgl_error(GL_STACK_UNDERFLOW);
        return;
    }
    (*n)--;
    matrix_changed();
}

void bbgl_Rotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z)
{
    if (LISTED())
        return;
    NO_BEGIN();
    double len = sqrt(x * x + y * y + z * z);
    mat4 r;
    mat_identity(&r);
    if (len > 0) {
        x /= len, y /= len, z /= len;
        double a = angle * M_PI / 180, c = cos(a), s = sin(a), t = 1 - c;
        r.m[0] = (float)(x * x * t + c);
        r.m[1] = (float)(y * x * t + z * s);
        r.m[2] = (float)(x * z * t - y * s);
        r.m[4] = (float)(x * y * t - z * s);
        r.m[5] = (float)(y * y * t + c);
        r.m[6] = (float)(y * z * t + x * s);
        r.m[8] = (float)(x * z * t + y * s);
        r.m[9] = (float)(y * z * t - x * s);
        r.m[10] = (float)(z * z * t + c);
    }
    mult(&r);
}
void bbgl_Rotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) { bbgl_Rotated(angle, x, y, z); }

void bbgl_Scaled(GLdouble x, GLdouble y, GLdouble z)
{
    if (LISTED())
        return;
    NO_BEGIN();
    mat4 r;
    mat_identity(&r);
    r.m[0] = (float)x, r.m[5] = (float)y, r.m[10] = (float)z;
    mult(&r);
}
void bbgl_Scalef(GLfloat x, GLfloat y, GLfloat z) { bbgl_Scaled(x, y, z); }

void bbgl_Translated(GLdouble x, GLdouble y, GLdouble z)
{
    if (LISTED())
        return;
    NO_BEGIN();
    mat4 r;
    mat_identity(&r);
    r.m[12] = (float)x, r.m[13] = (float)y, r.m[14] = (float)z;
    mult(&r);
}
void bbgl_Translatef(GLfloat x, GLfloat y, GLfloat z) { bbgl_Translated(x, y, z); }

void bbgl_Frustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (n <= 0 || f <= 0 || l == r || b == t || n == f) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    mat4 m;
    memset(&m, 0, sizeof m);
    m.m[0] = (float)(2 * n / (r - l));
    m.m[5] = (float)(2 * n / (t - b));
    m.m[8] = (float)((r + l) / (r - l));
    m.m[9] = (float)((t + b) / (t - b));
    m.m[10] = (float)(-(f + n) / (f - n));
    m.m[11] = -1;
    m.m[14] = (float)(-2 * f * n / (f - n));
    mult(&m);
}

void bbgl_Ortho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (l == r || b == t || n == f) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    mat4 m;
    mat_identity(&m);
    m.m[0] = (float)(2 / (r - l));
    m.m[5] = (float)(2 / (t - b));
    m.m[10] = (float)(-2 / (f - n));
    m.m[12] = (float)(-(r + l) / (r - l));
    m.m[13] = (float)(-(t + b) / (t - b));
    m.m[14] = (float)(-(f + n) / (f - n));
    mult(&m);
}

/* ---------------------------------------------------------------------- */
/* Contexts */

static void defaults(bbgl_ctx *c)
{
    bbgl_server *s = &c->s;
    memset(s, 0, sizeof *s);
    float white[4] = { 1, 1, 1, 1 };
    memcpy(s->cur.color, white, 16);
    s->cur.normal[2] = 1;
    for (int u = 0; u < UNITS; u++) {
        s->cur.tex[u][3] = 1;
        s->cur.rtex[u][3] = 1;
        s->env_mode[u] = GL_MODULATE;
        /* The combiner's defaults (GL 1.3): modulate texture by previous. */
        s->combine_rgb[u] = s->combine_alpha[u] = GL_MODULATE;
        s->src_rgb[u][0] = s->src_alpha[u][0] = GL_TEXTURE;
        s->src_rgb[u][1] = s->src_alpha[u][1] = GL_PREVIOUS;
        s->src_rgb[u][2] = s->src_alpha[u][2] = GL_CONSTANT;
        s->operand_rgb[u][0] = s->operand_rgb[u][1] = GL_SRC_COLOR;
        s->operand_rgb[u][2] = GL_SRC_ALPHA;
        s->operand_alpha[u][0] = s->operand_alpha[u][1] = s->operand_alpha[u][2] = GL_SRC_ALPHA;
        s->rgb_scale[u] = s->alpha_scale[u] = 1;
        for (int k = 0; k < 4; k++)
            s->texgen_mode[u][k] = GL_EYE_LINEAR;
        s->obj_plane[u][0][0] = s->eye_plane[u][0][0] = 1;
        s->obj_plane[u][1][1] = s->eye_plane[u][1][1] = 1;
    }
    s->cur.edge = true;
    s->cur.index = 1;
    s->cur.rindex = 1;
    s->cur.rpos[3] = 1;
    memcpy(s->cur.rcolor, white, 16);
    s->cur.rvalid = true;
    s->e.dither = true;
    s->point_size = s->line_width = 1;
    s->stipple_factor = 1;
    s->stipple_pattern = 0xFFFF;
    s->cull_mode = GL_BACK;
    s->front_face = GL_CCW;
    s->poly_mode[0] = s->poly_mode[1] = GL_FILL;
    memset(s->poly_stipple, 0xFF, sizeof s->poly_stipple);
    for (int i = 0; i < 4; i++)
        s->scale[i] = s->pc_scale[i] = s->pcm_scale[i] = 1;
    s->scale[4] = 1;
    s->zoom_x = s->zoom_y = 1;
    s->read_buffer = GL_BACK;
    for (int i = 0; i < PIXEL_MAPS; i++)
        s->pixmap_size[i] = 1;
    for (int i = 0; i < LIGHTS; i++) {
        bbgl_light *l = &s->light[i];
        l->ambient[3] = 1;
        if (i == 0) {
            memcpy(l->diffuse, white, 16);
            memcpy(l->specular, white, 16);
        } else {
            l->diffuse[3] = l->specular[3] = 1;
        }
        l->position[2] = 1;
        l->spot_dir[2] = -1;
        l->spot_cutoff = 180;
        l->att[0] = 1;
    }
    for (int f = 0; f < 2; f++) {
        bbgl_material *m = &s->mat[f];
        m->ambient[0] = m->ambient[1] = m->ambient[2] = 0.2f, m->ambient[3] = 1;
        m->diffuse[0] = m->diffuse[1] = m->diffuse[2] = 0.8f, m->diffuse[3] = 1;
        m->specular[3] = 1;
        m->emission[3] = 1;
        m->indexes[1] = m->indexes[2] = 1;
    }
    s->model_ambient[0] = s->model_ambient[1] = s->model_ambient[2] = 0.2f, s->model_ambient[3] = 1;
    s->color_control = GL_SINGLE_COLOR;
    s->cm_face = GL_FRONT_AND_BACK;
    s->cm_mode = GL_AMBIENT_AND_DIFFUSE;
    s->shade_model = GL_SMOOTH;
    s->fog_mode = GL_EXP;
    s->fog_density = 1;
    s->fog_end = 1;
    s->depth_func = GL_LESS;
    s->clear_depth = 1;
    s->depth_mask = true;
    s->stencil_func = GL_ALWAYS;
    s->stencil_fail = s->stencil_zfail = s->stencil_zpass = GL_KEEP;
    s->stencil_mask = s->stencil_writemask = 0xFFFFFFFF;
    s->depth_far = 1;
    s->matrix_mode = GL_MODELVIEW;
    s->alpha_func = GL_ALWAYS;
    s->blend_src = GL_ONE;
    s->blend_dst = GL_ZERO;
    s->blend_eq = GL_FUNC_ADD;
    s->logic_op = GL_COPY;
    s->draw_buffer = GL_BACK;
    s->color_mask[0] = s->color_mask[1] = s->color_mask[2] = s->color_mask[3] = true;
    s->index_mask = 0xFFFFFFFF;
    s->hint_persp = s->hint_point = s->hint_line = s->hint_poly = s->hint_fog = s->hint_mipmap = GL_DONT_CARE;
    s->grid1_n = s->grid2_n[0] = s->grid2_n[1] = 1;
    s->grid1[1] = 1;
    s->grid2[1] = s->grid2[3] = 1;
    mat_identity(&c->mv[0]);
    mat_identity(&c->proj[0]);
    mat_identity(&c->color[0]);
    for (int u = 0; u < UNITS; u++) {
        mat_identity(&c->tex[u][0]);
        c->tex_identity[u] = true;
    }
    c->mv_n = c->proj_n = c->color_n = 0;
    c->mv_inv_ok = false;
    bbgl_store st = { false, false, 0, 0, 0, 4, 0, 0 };
    c->pack = c->unpack = st;
    c->render_mode = GL_RENDER;
    for (int u = 0; u < UNITS; u++)
        for (int k = 0; k < 3; k++) {
            bbgl_tex *t = &c->def[u][k];
            t->target = k == 0 ? GL_TEXTURE_1D : k == 1 ? GL_TEXTURE_2D : GL_TEXTURE_3D;
            t->min = GL_NEAREST_MIPMAP_LINEAR;
            t->mag = GL_LINEAR;
            t->wrap_s = t->wrap_t = t->wrap_r = GL_REPEAT;
            t->priority = 1;
            t->min_lod = -1000;
            t->max_lod = 1000;
            t->max_level = 1000;
            t->dirty = true;
        }
    static const int map_k[9] = { 4, 1, 3, 1, 2, 3, 4, 3, 4 };
    for (int i = 0; i < 9; i++) {
        c->map1[i].k = c->map2[i].k = map_k[i];
        c->map1[i].u2 = c->map2[i].u2 = c->map2[i].v2 = 1;
    }
    c->gpu_dirty = true;
    bbgl_imaging *im = &c->img;
    for (int i = 0; i < 3; i++) {
        bbgl_filter *f = &im->filter[i];
        f->border_mode = GL_REDUCE;
        for (int k = 0; k < 4; k++) {
            f->scale[k] = 1;
            im->table[i].scale[k] = im->proxy[i].scale[k] = 1;
        }
    }
    for (int k = 0; k < 4; k++) {
        im->min[k] = 3.402823466e38f;
        im->max[k] = -3.402823466e38f;
    }
    im->minmax_format = GL_RGBA;
}

bbgl_ctx *bbgl_create(bbgl_ctx *share, int depth_bits, int stencil_bits, r3d_frame *frame)
{
    if (!bbgl_available())
        return NULL;
    bbgl_ctx *c = bb_host_calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->group = share ? share->group : bb_host_calloc(1, sizeof *c->group);
    if (!c->group) {
        bb_host_free(c);
        return NULL;
    }
    c->group->refs++;
    live++;
    c->depth_bits = depth_bits;
    c->stencil_bits = stencil_bits;
    defaults(c);
    if (frame) {
        c->frame = frame;
        c->width = r3d_frame_width(frame);
        c->height = r3d_frame_height(frame);
    } else {
        c->width = c->height = 1;
        c->frame = r3d_frame_new_gl(1, 1, stencil_bits > 0);
    }
    c->s.viewport[2] = c->s.scissor[2] = c->width;
    c->s.viewport[3] = c->s.scissor[3] = c->height;
    return c;
}

void bbgl_destroy(bbgl_ctx *c)
{
    if (!c)
        return;
    live--;
    bbgl_ctx *was = CTX;
    CTX = c;
    bbgl_free_temps();
    CTX = was == c ? NULL : was;
    for (int u = 0; u < UNITS; u++)
        for (int k = 0; k < 3; k++)
            bbgl_tex_free(&c->def[u][k]);
    if (--c->group->refs <= 0) {
        for (int i = 0; i < c->group->ntex; i++) {
            bbgl_tex_free(c->group->tex[i]);
            bb_host_free(c->group->tex[i]);
        }
        bb_host_free(c->group->tex);
        bb_host_free(c->group);
    }
    bbgl_maps_free(c);
    bbgl_bitmaps_free(c);
    bbgl_img_free(c);
    bb_host_free(c->accum);
    r3d_frame_free(c->frame);
    bb_host_free(c->verts);
    bb_host_free(c->temp_tex);
    bb_host_free(c);
}

void bbgl_set_modes(bbgl_ctx *c, int accum_bits, bool index_mode)
{
    if (!c)
        return;
    c->accum_bits = accum_bits > 0 ? accum_bits : 0;
    if (!c->accum_bits) {
        bb_host_free(c->accum);
        c->accum = NULL;
    }
    c->index_mode = index_mode;
    c->gpu_dirty = true;
}

void bbgl_make_current(bbgl_ctx *c) { CTX = c; }
bbgl_ctx *bbgl_current(void) { return CTX; }
r3d_frame *bbgl_frame(bbgl_ctx *c) { return c ? c->frame : NULL; }

void bbgl_resize(bbgl_ctx *c, int width, int height)
{
    if (!c || (width == c->width && height == c->height && c->frame))
        return;
    bbgl_ctx *was = CTX;
    CTX = c;
    bbgl_flush_gpu();
    bbgl_free_temps();
    CTX = was;
    r3d_frame_free(c->frame);
    c->frame = r3d_frame_new_gl(width, height, c->stencil_bits > 0);
    bb_host_free(c->accum); /* (its contents undefined after, as a new buffer's) */
    c->accum = NULL;
    c->width = width;
    c->height = height;
    c->gpu_dirty = true;
}

int bbgl_end_shown(bbgl_ctx *c, const present_3d_place *p, const uint8_t *mask, int depth, int *ring)
{
    if (!c || !c->frame)
        return -1;
    bbgl_ctx *was = CTX;
    CTX = c;
    bbgl_flush_gpu();
    int r = r3d_end_shown(c->frame, true, p, mask, depth, ring);
    bbgl_free_temps();
    CTX = was;
    return r;
}

bool bbgl_flush_late(bbgl_ctx *c)
{
    if (!c || !c->frame)
        return false;
    bbgl_ctx *was = CTX;
    CTX = c;
    bbgl_flush_gpu();
    bool ok = r3d_flush_late(c->frame);
    bbgl_free_temps();
    CTX = was;
    return ok;
}

/* ---------------------------------------------------------------------- */
/* Enables */

static bool *enable_of(GLenum cap)
{
    bbgl_enables *e = &CTX->s.e;
    int u = CTX->s.active_unit;
    if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + CLIPS)
        return &e->clip[cap - GL_CLIP_PLANE0];
    if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + LIGHTS)
        return &e->light[cap - GL_LIGHT0];
    if (cap >= GL_MAP1_COLOR_4 && cap <= GL_MAP1_VERTEX_4)
        return &e->map1[cap - GL_MAP1_COLOR_4];
    if (cap >= GL_MAP2_COLOR_4 && cap <= GL_MAP2_VERTEX_4)
        return &e->map2[cap - GL_MAP2_COLOR_4];
    switch (cap) {
    case GL_ALPHA_TEST: return &e->alpha_test;
    case GL_AUTO_NORMAL: return &e->auto_normal;
    case GL_BLEND: return &e->blend;
    case GL_COLOR_MATERIAL: return &e->color_material;
    case GL_CULL_FACE: return &e->cull_face;
    case GL_DEPTH_TEST: return &e->depth_test;
    case GL_DITHER: return &e->dither;
    case GL_FOG: return &e->fog;
    case GL_LIGHTING: return &e->lighting;
    case GL_LINE_SMOOTH: return &e->line_smooth;
    case GL_LINE_STIPPLE: return &e->line_stipple;
    case GL_COLOR_LOGIC_OP: return &e->color_logic_op;
    case GL_INDEX_LOGIC_OP: return &e->index_logic_op;
    case GL_NORMALIZE: return &e->normalize;
    case GL_RESCALE_NORMAL: return &e->rescale_normal;
    case GL_POINT_SMOOTH: return &e->point_smooth;
    case GL_POLYGON_OFFSET_FILL: return &e->offset_fill;
    case GL_POLYGON_OFFSET_LINE: return &e->offset_line;
    case GL_POLYGON_OFFSET_POINT: return &e->offset_point;
    case GL_POLYGON_SMOOTH: return &e->polygon_smooth;
    case GL_POLYGON_STIPPLE: return &e->polygon_stipple;
    case GL_SCISSOR_TEST: return &e->scissor_test;
    case GL_STENCIL_TEST: return &e->stencil_test;
    case GL_TEXTURE_1D: return &e->tex1d[u];
    case GL_TEXTURE_2D: return &e->tex2d[u];
    case GL_TEXTURE_3D: return &e->tex3d[u];
    case GL_TEXTURE_GEN_S: return &e->texgen[u][0];
    case GL_TEXTURE_GEN_T: return &e->texgen[u][1];
    case GL_TEXTURE_GEN_R: return &e->texgen[u][2];
    case GL_TEXTURE_GEN_Q: return &e->texgen[u][3];
    case GL_COLOR_TABLE: return &e->color_table;
    case GL_POST_CONVOLUTION_COLOR_TABLE: return &e->post_conv_table;
    case GL_POST_COLOR_MATRIX_COLOR_TABLE: return &e->post_cm_table;
    case GL_CONVOLUTION_1D: return &e->conv1d;
    case GL_CONVOLUTION_2D: return &e->conv2d;
    case GL_SEPARABLE_2D: return &e->separable;
    case GL_HISTOGRAM: return &e->histogram;
    case GL_MINMAX: return &e->minmax;
    default: return NULL;
    }
}

void bbgl_set_enable(GLenum cap, bool on)
{
    bool *e = enable_of(cap);
    if (!e) {
        /* Multisampling, which Blue Box hasn't: accepted, as Apple's
         * software renderer did. */
        if (cap == GL_MULTISAMPLE)
            return;
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (*e != on) {
        *e = on;
        DIRTY();
    }
    if (cap == GL_COLOR_MATERIAL && on)
        bbgl_track_color();
}

bool bbgl_get_enable(GLenum cap, bool *ok)
{
    bool *e = enable_of(cap);
    *ok = e != NULL;
    return e && *e;
}

void bbgl_Enable(GLenum cap)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_set_enable(cap, true);
}

void bbgl_Disable(GLenum cap)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_set_enable(cap, false);
}

GLboolean bbgl_IsEnabled(GLenum cap)
{
    bbgl_array *a = NULL;
    switch (cap) {
    case GL_VERTEX_ARRAY: a = &CTX->a.vertex; break;
    case GL_NORMAL_ARRAY: a = &CTX->a.normal; break;
    case GL_COLOR_ARRAY: a = &CTX->a.color; break;
    case GL_INDEX_ARRAY: a = &CTX->a.index; break;
    case GL_EDGE_FLAG_ARRAY: a = &CTX->a.edge; break;
    case GL_TEXTURE_COORD_ARRAY: a = &CTX->a.tex[CTX->a.client_unit]; break;
    default: break;
    }
    if (a)
        return a->on;
    bool ok;
    bool on = bbgl_get_enable(cap, &ok);
    if (!ok)
        bbgl_error(GL_INVALID_ENUM);
    return on;
}

/* ---------------------------------------------------------------------- */
/* Fragment state and the rest */

#define SET(field, v)                                                                                                 \
    do {                                                                                                              \
        CTX->s.field = (v);                                                                                           \
        DIRTY();                                                                                                      \
    } while (0)

static bool is_func(GLenum f) { return f >= GL_NEVER && f <= GL_ALWAYS; }

void bbgl_AlphaFunc(GLenum func, GLclampf ref)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (!is_func(func)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(alpha_func, func);
    SET(alpha_ref, clampf(ref, 0, 1));
}

static bool is_blend_factor(GLenum f, bool src)
{
    switch (f) {
    case GL_ZERO: case GL_ONE: case GL_SRC_ALPHA: case GL_ONE_MINUS_SRC_ALPHA: case GL_DST_ALPHA:
    case GL_ONE_MINUS_DST_ALPHA: case GL_CONSTANT_COLOR: case GL_ONE_MINUS_CONSTANT_COLOR: case GL_CONSTANT_ALPHA:
    case GL_ONE_MINUS_CONSTANT_ALPHA:
        return true;
    case GL_SRC_COLOR: case GL_ONE_MINUS_SRC_COLOR: return !src;
    case GL_DST_COLOR: case GL_ONE_MINUS_DST_COLOR: case GL_SRC_ALPHA_SATURATE: return src;
    default: return false;
    }
}

void bbgl_BlendFunc(GLenum sfactor, GLenum dfactor)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (!is_blend_factor(sfactor, true) || !is_blend_factor(dfactor, false)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(blend_src, sfactor);
    SET(blend_dst, dfactor);
}

void bbgl_BlendFuncSeparate(GLenum srgb, GLenum drgb, GLenum salpha, GLenum dalpha)
{
    (void)salpha, (void)dalpha;
    bbgl_BlendFunc(srgb, drgb);
}

void bbgl_BlendColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    if (LISTED())
        return;
    NO_BEGIN();
    float c[4] = { clampf(r, 0, 1), clampf(g, 0, 1), clampf(b, 0, 1), clampf(a, 0, 1) };
    memcpy(CTX->s.blend_color, c, sizeof c);
    DIRTY();
}

void bbgl_BlendEquation(GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (mode != GL_FUNC_ADD && mode != GL_FUNC_SUBTRACT && mode != GL_FUNC_REVERSE_SUBTRACT && mode != GL_MIN &&
        mode != GL_MAX && mode != GL_LOGIC_OP) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(blend_eq, mode);
}

void bbgl_BlendEquationSeparate(GLenum rgb, GLenum alpha)
{
    (void)alpha;
    bbgl_BlendEquation(rgb);
}

void bbgl_LogicOp(GLenum op)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (op < GL_CLEAR || op > GL_SET) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(logic_op, op);
}

void bbgl_ClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    if (LISTED())
        return;
    NO_BEGIN();
    float c[4] = { clampf(r, 0, 1), clampf(g, 0, 1), clampf(b, 0, 1), clampf(a, 0, 1) };
    memcpy(CTX->s.clear_color, c, sizeof c);
}

void bbgl_ClearDepth(GLclampd d)
{
    if (LISTED())
        return;
    NO_BEGIN();
    CTX->s.clear_depth = clampf((float)d, 0, 1);
}

void bbgl_ClearStencil(GLint s)
{
    if (LISTED())
        return;
    NO_BEGIN();
    CTX->s.clear_stencil = s;
}

void bbgl_ClearIndex(GLfloat c)
{
    if (LISTED())
        return;
    NO_BEGIN();
    CTX->s.clear_index = c;
}

void bbgl_ClearAccum(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    if (LISTED())
        return;
    NO_BEGIN();
    float c[4] = { clampf(r, -1, 1), clampf(g, -1, 1), clampf(b, -1, 1), clampf(a, -1, 1) };
    memcpy(CTX->s.clear_accum, c, sizeof c);
}

void bbgl_ColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bool m[4] = { r != 0, g != 0, b != 0, a != 0 };
    memcpy(CTX->s.color_mask, m, sizeof m);
    DIRTY();
}

void bbgl_DepthMask(GLboolean flag)
{
    if (LISTED())
        return;
    NO_BEGIN();
    SET(depth_mask, flag != 0);
}

void bbgl_StencilMask(GLuint mask)
{
    if (LISTED())
        return;
    NO_BEGIN();
    SET(stencil_writemask, mask);
}

void bbgl_IndexMask(GLuint mask)
{
    if (LISTED())
        return;
    NO_BEGIN();
    CTX->s.index_mask = mask;
}

void bbgl_DepthFunc(GLenum func)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (!is_func(func)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(depth_func, func);
}

void bbgl_DepthRange(GLclampd n, GLclampd f)
{
    if (LISTED())
        return;
    NO_BEGIN();
    SET(depth_near, clampf((float)n, 0, 1));
    SET(depth_far, clampf((float)f, 0, 1));
}

void bbgl_StencilFunc(GLenum func, GLint ref, GLuint mask)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (!is_func(func)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(stencil_func, func);
    SET(stencil_ref, ref);
    SET(stencil_mask, mask);
}

static bool is_stencil_op(GLenum op)
{
    return op == GL_KEEP || op == GL_ZERO || op == GL_REPLACE || op == GL_INCR || op == GL_DECR || op == GL_INVERT;
}

void bbgl_StencilOp(GLenum fail, GLenum zfail, GLenum zpass)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (!is_stencil_op(fail) || !is_stencil_op(zfail) || !is_stencil_op(zpass)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(stencil_fail, fail);
    SET(stencil_zfail, zfail);
    SET(stencil_zpass, zpass);
}

void bbgl_CullFace(GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (mode != GL_FRONT && mode != GL_BACK && mode != GL_FRONT_AND_BACK) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(cull_mode, mode);
}

void bbgl_FrontFace(GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (mode != GL_CW && mode != GL_CCW) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    SET(front_face, mode);
}

void bbgl_PolygonMode(GLenum face, GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (face != GL_BACK)
        SET(poly_mode[0], mode);
    if (face != GL_FRONT)
        SET(poly_mode[1], mode);
}

void bbgl_PolygonOffset(GLfloat factor, GLfloat units)
{
    if (LISTED())
        return;
    NO_BEGIN();
    SET(offset_factor, factor);
    SET(offset_units, units);
}

void bbgl_LineWidth(GLfloat width)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (width <= 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    SET(line_width, width);
}

void bbgl_LineStipple(GLint factor, GLushort pattern)
{
    if (LISTED())
        return;
    NO_BEGIN();
    SET(stipple_factor, factor < 1 ? 1 : factor > 256 ? 256 : factor);
    SET(stipple_pattern, pattern);
}

void bbgl_PointSize(GLfloat size)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (size <= 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    SET(point_size, size);
}

void bbgl_ShadeModel(GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (mode != GL_FLAT && mode != GL_SMOOTH) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    CTX->s.shade_model = mode;
}

void bbgl_Scissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (w < 0 || h < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    GLint v[4] = { x, y, w, h };
    memcpy(CTX->s.scissor, v, sizeof v);
    DIRTY();
}

void bbgl_Viewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (w < 0 || h < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    GLint v[4] = { x, y, w > 16384 ? 16384 : w, h > 16384 ? 16384 : h };
    memcpy(CTX->s.viewport, v, sizeof v);
    DIRTY();
}

void bbgl_Hint(GLenum target, GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (mode != GL_FASTEST && mode != GL_NICEST && mode != GL_DONT_CARE) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_server *s = &CTX->s;
    switch (target) {
    case GL_PERSPECTIVE_CORRECTION_HINT: s->hint_persp = mode; break;
    case GL_POINT_SMOOTH_HINT: s->hint_point = mode; break;
    case GL_LINE_SMOOTH_HINT: s->hint_line = mode; break;
    case GL_POLYGON_SMOOTH_HINT: s->hint_poly = mode; break;
    case GL_FOG_HINT: s->hint_fog = mode; break;
    case GL_GENERATE_MIPMAP_HINT: s->hint_mipmap = mode; break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_ClipPlane(GLenum plane, const GLdouble *eq)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + CLIPS) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    /* Into eye coordinates by the modelview's inverse. */
    mat4 inv;
    bbgl_ctx *c = CTX;
    mat_invert(&inv, &c->mv[c->mv_n]);
    double *p = c->s.clip_plane[plane - GL_CLIP_PLANE0];
    for (int j = 0; j < 4; j++)
        p[j] = eq[0] * inv.m[j * 4 + 0] + eq[1] * inv.m[j * 4 + 1] + eq[2] * inv.m[j * 4 + 2] + eq[3] * inv.m[j * 4 + 3];
    DIRTY();
}

void bbgl_GetClipPlane(GLenum plane, GLdouble *eq)
{
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + CLIPS) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    memcpy(eq, CTX->s.clip_plane[plane - GL_CLIP_PLANE0], 4 * sizeof(double));
}

void bbgl_DrawBuffer(GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    CTX->s.draw_buffer = mode;
}

void bbgl_ReadBuffer(GLenum mode)
{
    NO_BEGIN();
    CTX->s.read_buffer = mode;
}

void bbgl_PolygonStipple(const GLubyte *mask)
{
    if (LISTED())
        return;
    NO_BEGIN();
    /* 32 rows of 4 bytes, unpacked as a 1-bit image (the unpacking's
     * LSB-first, row length, skips and alignment). */
    bbgl_store *u = &CTX->unpack;
    int rl = u->row_length > 0 ? u->row_length : 32;
    int row_bytes = (rl + 7) / 8;
    int a = u->alignment > 0 ? u->alignment : 1;
    row_bytes = (row_bytes + a - 1) / a * a;
    for (int y = 0; y < 32; y++) {
        uint32_t bits = 0;
        for (int x = 0; x < 32; x++) {
            int px = u->skip_pixels + x;
            uint8_t byte = mask[(size_t)(u->skip_rows + y) * (size_t)row_bytes + (size_t)(px / 8)];
            int bit = u->lsb ? (byte >> (px & 7)) & 1 : (byte >> (7 - (px & 7))) & 1;
            bits |= (uint32_t)bit << (31 - x);
        }
        CTX->s.poly_stipple[y] = bits;
    }
    DIRTY();
}

void bbgl_GetPolygonStipple(GLubyte *mask)
{
    bbgl_store *p = &CTX->pack;
    int rl = p->row_length > 0 ? p->row_length : 32;
    int row_bytes = (rl + 7) / 8;
    int a = p->alignment > 0 ? p->alignment : 1;
    row_bytes = (row_bytes + a - 1) / a * a;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            int px = p->skip_pixels + x;
            uint8_t *b = &mask[(size_t)(p->skip_rows + y) * (size_t)row_bytes + (size_t)(px / 8)];
            int bit = (CTX->s.poly_stipple[y] >> (31 - x)) & 1;
            int sh = p->lsb ? (px & 7) : 7 - (px & 7);
            *b = (uint8_t)((*b & ~(1 << sh)) | bit << sh);
        }
}

/* ---------------------------------------------------------------------- */
/* Lighting */

static bbgl_light *light_of(GLenum light)
{
    if (light < GL_LIGHT0 || light >= GL_LIGHT0 + LIGHTS) {
        bbgl_error(GL_INVALID_ENUM);
        return NULL;
    }
    return &CTX->s.light[light - GL_LIGHT0];
}

void bbgl_Lightfv(GLenum light, GLenum pname, const GLfloat *v)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_light *l = light_of(light);
    if (!l)
        return;
    bbgl_ctx *c = CTX;
    switch (pname) {
    case GL_AMBIENT: memcpy(l->ambient, v, 16); break;
    case GL_DIFFUSE: memcpy(l->diffuse, v, 16); break;
    case GL_SPECULAR: memcpy(l->specular, v, 16); break;
    case GL_POSITION: mat_transform(&c->mv[c->mv_n], v, l->position); break;
    case GL_SPOT_DIRECTION: {
        const float *m = c->mv[c->mv_n].m;
        for (int i = 0; i < 3; i++)
            l->spot_dir[i] = m[i] * v[0] + m[4 + i] * v[1] + m[8 + i] * v[2];
        break;
    }
    case GL_SPOT_EXPONENT:
        if (v[0] < 0 || v[0] > 128) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        l->spot_exp = v[0];
        break;
    case GL_SPOT_CUTOFF:
        if ((v[0] < 0 || v[0] > 90) && v[0] != 180) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        l->spot_cutoff = v[0];
        break;
    case GL_CONSTANT_ATTENUATION: case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
        if (v[0] < 0) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        l->att[pname - GL_CONSTANT_ATTENUATION] = v[0];
        break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_Lightiv(GLenum light, GLenum pname, const GLint *v)
{
    GLfloat f[4] = { 0 };
    int n = pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR || pname == GL_POSITION ? 4
            : pname == GL_SPOT_DIRECTION                                                                ? 3
                                                                                                        : 1;
    bool color = pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR;
    for (int i = 0; i < n; i++)
        f[i] = color ? (float)((2.0 * v[i] + 1) / 4294967295.0) : (float)v[i];
    bbgl_Lightfv(light, pname, f);
}
void bbgl_Lightf(GLenum light, GLenum pname, GLfloat v) { bbgl_Lightfv(light, pname, &v); }
void bbgl_Lighti(GLenum light, GLenum pname, GLint v)
{
    GLfloat f = (float)v;
    bbgl_Lightfv(light, pname, &f);
}

void bbgl_GetLightfv(GLenum light, GLenum pname, GLfloat *v)
{
    bbgl_light *l = light_of(light);
    if (!l)
        return;
    switch (pname) {
    case GL_AMBIENT: memcpy(v, l->ambient, 16); break;
    case GL_DIFFUSE: memcpy(v, l->diffuse, 16); break;
    case GL_SPECULAR: memcpy(v, l->specular, 16); break;
    case GL_POSITION: memcpy(v, l->position, 16); break;
    case GL_SPOT_DIRECTION: memcpy(v, l->spot_dir, 12); break;
    case GL_SPOT_EXPONENT: v[0] = l->spot_exp; break;
    case GL_SPOT_CUTOFF: v[0] = l->spot_cutoff; break;
    case GL_CONSTANT_ATTENUATION: case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
        v[0] = l->att[pname - GL_CONSTANT_ATTENUATION];
        break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_GetLightiv(GLenum light, GLenum pname, GLint *v)
{
    GLfloat f[4] = { 0 };
    bbgl_GetLightfv(light, pname, f);
    bool color = pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR;
    int n = pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR || pname == GL_POSITION ? 4
            : pname == GL_SPOT_DIRECTION                                                                ? 3
                                                                                                        : 1;
    for (int i = 0; i < n; i++)
        v[i] = color ? (GLint)lrint(((double)f[i] * 4294967295.0 - 1) / 2) : (GLint)lrint(f[i]);
}

void bbgl_LightModelfv(GLenum pname, const GLfloat *v)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_server *s = &CTX->s;
    switch (pname) {
    case GL_LIGHT_MODEL_AMBIENT: memcpy(s->model_ambient, v, 16); break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: s->local_viewer = v[0] != 0; break;
    case GL_LIGHT_MODEL_TWO_SIDE: s->two_side = v[0] != 0; DIRTY(); break;
    case GL_LIGHT_MODEL_COLOR_CONTROL:
        if (v[0] != GL_SINGLE_COLOR && v[0] != GL_SEPARATE_SPECULAR_COLOR) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->color_control = (GLenum)v[0];
        DIRTY();
        break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_LightModeliv(GLenum pname, const GLint *v)
{
    GLfloat f[4] = { (float)v[0], 0, 0, 0 };
    if (pname == GL_LIGHT_MODEL_AMBIENT)
        for (int i = 0; i < 4; i++)
            f[i] = (float)((2.0 * v[i] + 1) / 4294967295.0);
    bbgl_LightModelfv(pname, f);
}
void bbgl_LightModelf(GLenum pname, GLfloat v) { bbgl_LightModelfv(pname, &v); }
void bbgl_LightModeli(GLenum pname, GLint v)
{
    GLfloat f = (float)v;
    bbgl_LightModelfv(pname, &f);
}

/* Material calls between glBegin and glEnd are allowed. */
void bbgl_Materialfv(GLenum face, GLenum pname, const GLfloat *v)
{
    if (LISTED())
        return;
    if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    for (int f = 0; f < 2; f++) {
        if ((f == 0 && face == GL_BACK) || (f == 1 && face == GL_FRONT))
            continue;
        bbgl_material *m = &CTX->s.mat[f];
        switch (pname) {
        case GL_AMBIENT: memcpy(m->ambient, v, 16); break;
        case GL_DIFFUSE: memcpy(m->diffuse, v, 16); break;
        case GL_SPECULAR: memcpy(m->specular, v, 16); break;
        case GL_EMISSION: memcpy(m->emission, v, 16); break;
        case GL_AMBIENT_AND_DIFFUSE:
            memcpy(m->ambient, v, 16);
            memcpy(m->diffuse, v, 16);
            break;
        case GL_SHININESS:
            if (v[0] < 0 || v[0] > 128) {
                bbgl_error(GL_INVALID_VALUE);
                return;
            }
            m->shininess = v[0];
            break;
        case GL_COLOR_INDEXES: memcpy(m->indexes, v, 12); break;
        default: bbgl_error(GL_INVALID_ENUM); return;
        }
    }
}

void bbgl_Materialiv(GLenum face, GLenum pname, const GLint *v)
{
    GLfloat f[4] = { 0 };
    bool color = pname != GL_SHININESS && pname != GL_COLOR_INDEXES;
    int n = color ? 4 : pname == GL_COLOR_INDEXES ? 3 : 1;
    for (int i = 0; i < n; i++)
        f[i] = color ? (float)((2.0 * v[i] + 1) / 4294967295.0) : (float)v[i];
    bbgl_Materialfv(face, pname, f);
}
void bbgl_Materialf(GLenum face, GLenum pname, GLfloat v) { bbgl_Materialfv(face, pname, &v); }
void bbgl_Materiali(GLenum face, GLenum pname, GLint v)
{
    GLfloat f = (float)v;
    bbgl_Materialfv(face, pname, &f);
}

void bbgl_GetMaterialfv(GLenum face, GLenum pname, GLfloat *v)
{
    if (face != GL_FRONT && face != GL_BACK) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_material *m = &CTX->s.mat[face == GL_BACK];
    switch (pname) {
    case GL_AMBIENT: memcpy(v, m->ambient, 16); break;
    case GL_DIFFUSE: memcpy(v, m->diffuse, 16); break;
    case GL_SPECULAR: memcpy(v, m->specular, 16); break;
    case GL_EMISSION: memcpy(v, m->emission, 16); break;
    case GL_SHININESS: v[0] = m->shininess; break;
    case GL_COLOR_INDEXES: memcpy(v, m->indexes, 12); break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_GetMaterialiv(GLenum face, GLenum pname, GLint *v)
{
    GLfloat f[4] = { 0 };
    bbgl_GetMaterialfv(face, pname, f);
    bool color = pname != GL_SHININESS && pname != GL_COLOR_INDEXES;
    int n = color ? 4 : pname == GL_COLOR_INDEXES ? 3 : 1;
    for (int i = 0; i < n; i++)
        v[i] = color ? (GLint)lrint(((double)f[i] * 4294967295.0 - 1) / 2) : (GLint)lrint(f[i]);
}

void bbgl_ColorMaterial(GLenum face, GLenum mode)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (mode != GL_EMISSION && mode != GL_AMBIENT && mode != GL_DIFFUSE && mode != GL_SPECULAR &&
         mode != GL_AMBIENT_AND_DIFFUSE)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    CTX->s.cm_face = face;
    CTX->s.cm_mode = mode;
    bbgl_track_color();
}

/* ---------------------------------------------------------------------- */
/* Fog */

void bbgl_Fogfv(GLenum pname, const GLfloat *v)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_server *s = &CTX->s;
    switch (pname) {
    case GL_FOG_MODE:
        if (v[0] != GL_LINEAR && v[0] != GL_EXP && v[0] != GL_EXP2) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->fog_mode = (GLenum)v[0];
        break;
    case GL_FOG_DENSITY:
        if (v[0] < 0) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        s->fog_density = v[0];
        break;
    case GL_FOG_START: s->fog_start = v[0]; break;
    case GL_FOG_END: s->fog_end = v[0]; break;
    case GL_FOG_INDEX: s->fog_index = v[0]; break;
    case GL_FOG_COLOR:
        for (int i = 0; i < 4; i++)
            s->fog_color[i] = clampf(v[i], 0, 1);
        break;
    default: bbgl_error(GL_INVALID_ENUM); return;
    }
    DIRTY();
}

void bbgl_Fogiv(GLenum pname, const GLint *v)
{
    GLfloat f[4] = { (float)v[0], 0, 0, 0 };
    if (pname == GL_FOG_COLOR)
        for (int i = 0; i < 4; i++)
            f[i] = (float)((2.0 * v[i] + 1) / 4294967295.0);
    bbgl_Fogfv(pname, f);
}
void bbgl_Fogf(GLenum pname, GLfloat v) { bbgl_Fogfv(pname, &v); }
void bbgl_Fogi(GLenum pname, GLint v)
{
    GLfloat f = (float)v;
    bbgl_Fogfv(pname, &f);
}

/* ---------------------------------------------------------------------- */
/* Texture environment and coordinate generation */

/* The combiner's settings, accepted and applied (opengl_hib.c saves and
 * sets them through TexEnv too). Each setting's legal values, by GL 1.3. */
static bool combine_func_ok(GLenum e, bool rgb)
{
    switch (e) {
    case GL_REPLACE: case GL_MODULATE: case GL_ADD: case GL_ADD_SIGNED:
    case GL_INTERPOLATE: case GL_SUBTRACT:
        return true;
    case GL_DOT3_RGB: case GL_DOT3_RGBA:
        return rgb; /* DOT3 is for COMBINE_RGB, not COMBINE_ALPHA */
    default:
        return false;
    }
}

static bool combine_src_ok(GLenum e)
{
    return e == GL_TEXTURE || e == GL_CONSTANT || e == GL_PRIMARY_COLOR || e == GL_PREVIOUS;
}

static bool combine_operand_ok(GLenum e, bool rgb)
{
    if (e == GL_SRC_ALPHA || e == GL_ONE_MINUS_SRC_ALPHA)
        return true;
    return rgb && (e == GL_SRC_COLOR || e == GL_ONE_MINUS_SRC_COLOR);
}

void bbgl_TexEnvfv(GLenum target, GLenum pname, const GLfloat *v)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (target != GL_TEXTURE_ENV) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_server *s = &CTX->s;
    int u = s->active_unit;
    GLenum e = (GLenum)v[0];
    switch (pname) {
    case GL_TEXTURE_ENV_MODE:
        if (e != GL_MODULATE && e != GL_DECAL && e != GL_BLEND && e != GL_REPLACE && e != GL_ADD &&
            e != GL_COMBINE) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->env_mode[u] = e;
        break;
    case GL_TEXTURE_ENV_COLOR:
        for (int i = 0; i < 4; i++)
            s->env_color[u][i] = clampf(v[i], 0, 1);
        break;
    case GL_COMBINE_RGB:
        if (!combine_func_ok(e, true)) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->combine_rgb[u] = e;
        break;
    case GL_COMBINE_ALPHA:
        if (!combine_func_ok(e, false)) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->combine_alpha[u] = e;
        break;
    case GL_SRC0_RGB: case GL_SRC1_RGB: case GL_SRC2_RGB:
        if (!combine_src_ok(e)) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->src_rgb[u][pname - GL_SRC0_RGB] = e;
        break;
    case GL_SRC0_ALPHA: case GL_SRC1_ALPHA: case GL_SRC2_ALPHA:
        if (!combine_src_ok(e)) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->src_alpha[u][pname - GL_SRC0_ALPHA] = e;
        break;
    case GL_OPERAND0_RGB: case GL_OPERAND1_RGB: case GL_OPERAND2_RGB:
        if (!combine_operand_ok(e, true)) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->operand_rgb[u][pname - GL_OPERAND0_RGB] = e;
        break;
    case GL_OPERAND0_ALPHA: case GL_OPERAND1_ALPHA: case GL_OPERAND2_ALPHA:
        if (!combine_operand_ok(e, false)) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        s->operand_alpha[u][pname - GL_OPERAND0_ALPHA] = e;
        break;
    case GL_RGB_SCALE:
        if (v[0] != 1 && v[0] != 2 && v[0] != 4) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        s->rgb_scale[u] = v[0];
        break;
    case GL_ALPHA_SCALE:
        if (v[0] != 1 && v[0] != 2 && v[0] != 4) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        s->alpha_scale[u] = v[0];
        break;
    default:
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    DIRTY();
}

void bbgl_TexEnviv(GLenum target, GLenum pname, const GLint *v)
{
    GLfloat f[4] = { (float)v[0], 0, 0, 0 };
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++)
            f[i] = (float)((2.0 * v[i] + 1) / 4294967295.0);
    bbgl_TexEnvfv(target, pname, f);
}
void bbgl_TexEnvf(GLenum target, GLenum pname, GLfloat v) { bbgl_TexEnvfv(target, pname, &v); }
void bbgl_TexEnvi(GLenum target, GLenum pname, GLint v)
{
    GLfloat f = (float)v;
    bbgl_TexEnvfv(target, pname, &f);
}

void bbgl_GetTexEnvfv(GLenum target, GLenum pname, GLfloat *v)
{
    bbgl_server *s = &CTX->s;
    int u = s->active_unit;
    if (target != GL_TEXTURE_ENV) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    switch (pname) {
    case GL_TEXTURE_ENV_MODE: v[0] = (float)s->env_mode[u]; break;
    case GL_TEXTURE_ENV_COLOR: memcpy(v, s->env_color[u], 16); break;
    case GL_COMBINE_RGB: v[0] = (float)s->combine_rgb[u]; break;
    case GL_COMBINE_ALPHA: v[0] = (float)s->combine_alpha[u]; break;
    case GL_SRC0_RGB: case GL_SRC1_RGB: case GL_SRC2_RGB:
        v[0] = (float)s->src_rgb[u][pname - GL_SRC0_RGB];
        break;
    case GL_SRC0_ALPHA: case GL_SRC1_ALPHA: case GL_SRC2_ALPHA:
        v[0] = (float)s->src_alpha[u][pname - GL_SRC0_ALPHA];
        break;
    case GL_OPERAND0_RGB: case GL_OPERAND1_RGB: case GL_OPERAND2_RGB:
        v[0] = (float)s->operand_rgb[u][pname - GL_OPERAND0_RGB];
        break;
    case GL_OPERAND0_ALPHA: case GL_OPERAND1_ALPHA: case GL_OPERAND2_ALPHA:
        v[0] = (float)s->operand_alpha[u][pname - GL_OPERAND0_ALPHA];
        break;
    case GL_RGB_SCALE: v[0] = s->rgb_scale[u]; break;
    case GL_ALPHA_SCALE: v[0] = s->alpha_scale[u]; break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_GetTexEnviv(GLenum target, GLenum pname, GLint *v)
{
    GLfloat f[4] = { 0 };
    bbgl_GetTexEnvfv(target, pname, f);
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++)
            v[i] = (GLint)lrint(((double)f[i] * 4294967295.0 - 1) / 2);
    else
        v[0] = (GLint)f[0];
}

static int coord_of(GLenum coord)
{
    if (coord < GL_S || coord > GL_Q) {
        bbgl_error(GL_INVALID_ENUM);
        return -1;
    }
    return (int)(coord - GL_S);
}

void bbgl_TexGendv(GLenum coord, GLenum pname, const GLdouble *v)
{
    if (LISTED())
        return;
    NO_BEGIN();
    int k = coord_of(coord), u = CTX->s.active_unit;
    if (k < 0)
        return;
    bbgl_ctx *c = CTX;
    switch (pname) {
    case GL_TEXTURE_GEN_MODE: {
        GLenum m = (GLenum)v[0];
        if (m != GL_OBJECT_LINEAR && m != GL_EYE_LINEAR && (m != GL_SPHERE_MAP || k > 1)) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        c->s.texgen_mode[u][k] = m;
        break;
    }
    case GL_OBJECT_PLANE: memcpy(c->s.obj_plane[u][k], v, 32); break;
    case GL_EYE_PLANE: {
        mat4 inv;
        mat_invert(&inv, &c->mv[c->mv_n]);
        double *p = c->s.eye_plane[u][k];
        for (int j = 0; j < 4; j++)
            p[j] = v[0] * inv.m[j * 4 + 0] + v[1] * inv.m[j * 4 + 1] + v[2] * inv.m[j * 4 + 2] + v[3] * inv.m[j * 4 + 3];
        break;
    }
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_TexGenfv(GLenum coord, GLenum pname, const GLfloat *v)
{
    GLdouble d[4] = { v[0], 0, 0, 0 };
    if (pname != GL_TEXTURE_GEN_MODE)
        for (int i = 1; i < 4; i++)
            d[i] = v[i];
    bbgl_TexGendv(coord, pname, d);
}
void bbgl_TexGeniv(GLenum coord, GLenum pname, const GLint *v)
{
    GLdouble d[4] = { v[0], 0, 0, 0 };
    if (pname != GL_TEXTURE_GEN_MODE)
        for (int i = 1; i < 4; i++)
            d[i] = v[i];
    bbgl_TexGendv(coord, pname, d);
}
void bbgl_TexGend(GLenum coord, GLenum pname, GLdouble v) { bbgl_TexGendv(coord, pname, &v); }
void bbgl_TexGenf(GLenum coord, GLenum pname, GLfloat v)
{
    GLdouble d = v;
    bbgl_TexGendv(coord, pname, &d);
}
void bbgl_TexGeni(GLenum coord, GLenum pname, GLint v)
{
    GLdouble d = v;
    bbgl_TexGendv(coord, pname, &d);
}

void bbgl_GetTexGendv(GLenum coord, GLenum pname, GLdouble *v)
{
    int k = coord_of(coord), u = CTX->s.active_unit;
    if (k < 0)
        return;
    switch (pname) {
    case GL_TEXTURE_GEN_MODE: v[0] = CTX->s.texgen_mode[u][k]; break;
    case GL_OBJECT_PLANE: memcpy(v, CTX->s.obj_plane[u][k], 32); break;
    case GL_EYE_PLANE: memcpy(v, CTX->s.eye_plane[u][k], 32); break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}
void bbgl_GetTexGenfv(GLenum coord, GLenum pname, GLfloat *v)
{
    GLdouble d[4] = { 0 };
    bbgl_GetTexGendv(coord, pname, d);
    for (int i = 0; i < (pname == GL_TEXTURE_GEN_MODE ? 1 : 4); i++)
        v[i] = (float)d[i];
}
void bbgl_GetTexGeniv(GLenum coord, GLenum pname, GLint *v)
{
    GLdouble d[4] = { 0 };
    bbgl_GetTexGendv(coord, pname, d);
    for (int i = 0; i < (pname == GL_TEXTURE_GEN_MODE ? 1 : 4); i++)
        v[i] = (GLint)lrint(d[i]);
}

void bbgl_ActiveTexture(GLenum texture)
{
    if (LISTED())
        return;
    if (texture < GL_TEXTURE0 || texture >= GL_TEXTURE0 + UNITS) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    CTX->s.active_unit = (int)(texture - GL_TEXTURE0);
}

void bbgl_ClientActiveTexture(GLenum texture)
{
    if (texture < GL_TEXTURE0 || texture >= GL_TEXTURE0 + CLIENT_UNITS) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    CTX->a.client_unit = (int)(texture - GL_TEXTURE0);
}

/* ---------------------------------------------------------------------- */
/* The attribute stacks */

void bbgl_PushAttrib(GLbitfield mask)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_ctx *c = CTX;
    if (c->attrib_n >= ATTRIB_DEPTH) {
        bbgl_error(GL_STACK_OVERFLOW);
        return;
    }
    bbgl_attrib *a = &c->attrib[c->attrib_n++];
    a->mask = mask;
    a->s = c->s;
    if (mask & GL_TEXTURE_BIT)
        for (int u = 0; u < UNITS; u++)
            for (int k = 0; k < 3; k++)
                bbgl_tex_params(bbgl_bound(u, k + 1), &a->tp[u][k], true);
}

void bbgl_PopAttrib(void)
{
    if (LISTED())
        return;
    NO_BEGIN();
    bbgl_ctx *c = CTX;
    if (c->attrib_n == 0) {
        bbgl_error(GL_STACK_UNDERFLOW);
        return;
    }
    bbgl_attrib *a = &c->attrib[--c->attrib_n];
    bbgl_server *s = &c->s, *o = &a->s;
    GLbitfield m = a->mask;
#define R(f) (s->f = o->f)
#define RA(f) memcpy(s->f, o->f, sizeof s->f)
    if (m & GL_ENABLE_BIT)
        s->e = o->e;
    if (m & GL_CURRENT_BIT)
        s->cur = o->cur;
    if (m & GL_POINT_BIT) {
        R(point_size);
        R(e.point_smooth);
    }
    if (m & GL_LINE_BIT) {
        R(line_width);
        R(stipple_factor);
        R(stipple_pattern);
        R(e.line_smooth);
        R(e.line_stipple);
    }
    if (m & GL_POLYGON_BIT) {
        R(cull_mode);
        R(front_face);
        RA(poly_mode);
        R(offset_factor);
        R(offset_units);
        R(e.cull_face);
        R(e.polygon_smooth);
        R(e.polygon_stipple);
        R(e.offset_fill);
        R(e.offset_line);
        R(e.offset_point);
    }
    if (m & GL_POLYGON_STIPPLE_BIT)
        RA(poly_stipple);
    if (m & GL_PIXEL_MODE_BIT) {
        R(map_color);
        R(map_stencil);
        R(index_shift);
        R(index_offset);
        RA(scale);
        RA(bias);
        R(zoom_x);
        R(zoom_y);
        R(read_buffer);
        RA(pixmap_size);
        RA(pixmap);
    }
    if (m & GL_LIGHTING_BIT) {
        RA(light);
        RA(mat);
        RA(model_ambient);
        R(local_viewer);
        R(two_side);
        R(color_control);
        R(cm_face);
        R(cm_mode);
        R(shade_model);
        R(e.color_material);
        R(e.lighting);
        RA(e.light);
    }
    if (m & GL_FOG_BIT) {
        R(fog_mode);
        RA(fog_color);
        R(fog_density);
        R(fog_start);
        R(fog_end);
        R(fog_index);
        R(e.fog);
    }
    if (m & GL_DEPTH_BUFFER_BIT) {
        R(depth_func);
        R(clear_depth);
        R(depth_mask);
        R(e.depth_test);
    }
    if (m & GL_ACCUM_BUFFER_BIT)
        RA(clear_accum);
    if (m & GL_STENCIL_BUFFER_BIT) {
        R(stencil_func);
        R(stencil_fail);
        R(stencil_zfail);
        R(stencil_zpass);
        R(stencil_ref);
        R(clear_stencil);
        R(stencil_mask);
        R(stencil_writemask);
        R(e.stencil_test);
    }
    if (m & GL_VIEWPORT_BIT) {
        RA(viewport);
        R(depth_near);
        R(depth_far);
    }
    if (m & GL_TRANSFORM_BIT) {
        R(matrix_mode);
        RA(clip_plane);
        RA(e.clip);
        R(e.normalize);
        R(e.rescale_normal);
    }
    if (m & GL_COLOR_BUFFER_BIT) {
        R(alpha_func);
        R(alpha_ref);
        R(blend_src);
        R(blend_dst);
        R(blend_eq);
        RA(blend_color);
        R(logic_op);
        R(draw_buffer);
        RA(clear_color);
        R(clear_index);
        RA(color_mask);
        R(index_mask);
        R(e.alpha_test);
        R(e.blend);
        R(e.dither);
        R(e.color_logic_op);
        R(e.index_logic_op);
    }
    if (m & GL_HINT_BIT) {
        R(hint_persp);
        R(hint_point);
        R(hint_line);
        R(hint_poly);
        R(hint_fog);
        R(hint_mipmap);
    }
    if (m & GL_EVAL_BIT) {
        R(grid1_n);
        RA(grid2_n);
        RA(grid1);
        RA(grid2);
        RA(e.map1);
        RA(e.map2);
        R(e.auto_normal);
    }
    if (m & GL_LIST_BIT)
        R(list_base);
    if (m & GL_TEXTURE_BIT) {
        R(active_unit);
        RA(bound);
        RA(env_mode);
        RA(env_color);
        RA(texgen_mode);
        RA(obj_plane);
        RA(eye_plane);
        RA(e.tex1d);
        RA(e.tex2d);
        RA(e.tex3d);
        RA(e.texgen);
        for (int u = 0; u < UNITS; u++)
            for (int k = 0; k < 3; k++)
                bbgl_tex_params(bbgl_bound(u, k + 1), &a->tp[u][k], false);
    }
    if (m & GL_SCISSOR_BIT) {
        RA(scissor);
        R(e.scissor_test);
    }
#undef R
#undef RA
    DIRTY();
}

void bbgl_PushClientAttrib(GLbitfield mask)
{
    bbgl_ctx *c = CTX;
    if (c->client_n >= CLIENT_DEPTH) {
        bbgl_error(GL_STACK_OVERFLOW);
        return;
    }
    bbgl_client_attrib *a = &c->client[c->client_n++];
    a->mask = mask;
    a->pack = c->pack;
    a->unpack = c->unpack;
    a->a = c->a;
}

void bbgl_PopClientAttrib(void)
{
    bbgl_ctx *c = CTX;
    if (c->client_n == 0) {
        bbgl_error(GL_STACK_UNDERFLOW);
        return;
    }
    bbgl_client_attrib *a = &c->client[--c->client_n];
    if (a->mask & GL_CLIENT_PIXEL_STORE_BIT) {
        c->pack = a->pack;
        c->unpack = a->unpack;
    }
    if (a->mask & GL_CLIENT_VERTEX_ARRAY_BIT)
        c->a = a->a;
}

/* aglCopyContext: the groups in mask copied, as glPopAttrib restores them. */
void bbgl_copy(bbgl_ctx *src, bbgl_ctx *dst, GLbitfield mask)
{
    if (!src || !dst || src == dst)
        return;
    bbgl_ctx *was = CTX;
    CTX = dst;
    if (dst->attrib_n < ATTRIB_DEPTH) {
        bbgl_attrib *a = &dst->attrib[dst->attrib_n++];
        a->mask = mask & ~(GLbitfield)GL_TEXTURE_BIT;
        a->s = src->s;
        bbgl_PopAttrib();
    }
    CTX = was;
}

/* ---------------------------------------------------------------------- */
/* Display lists: opengl.c's records */

void bbgl_NewList(GLuint list, GLenum mode)
{
    NO_BEGIN();
    if (mode != GL_COMPILE && mode != GL_COMPILE_AND_EXECUTE) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (list == 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (CTX->list_mode) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    CTX->list_mode = mode;
    CTX->list_name = list;
}

void bbgl_EndList(void)
{
    if (!CTX->list_mode) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    CTX->list_mode = 0;
}

void bbgl_CallList(GLuint list)
{
    if (LISTED())
        return;
    bbgl_ctx *c = CTX;
    if (c->list_depth >= LIST_NESTING || !glh_list_exists(list))
        return;
    /* A list compiled with execution while it compiles itself runs what
     * it had (the new record replaces it only at glEndList). */
    GLenum mode = c->list_mode;
    c->list_mode = 0;
    c->list_depth++;
    glh_list_run(list);
    c->list_depth--;
    c->list_mode = mode;
}

void bbgl_CallLists(GLsizei n, GLenum type, const GLvoid *lists)
{
    if (LISTED())
        return;
    if (n < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    const uint8_t *p = lists;
    for (GLsizei i = 0; i < n; i++) {
        GLuint name;
        switch (type) {
        case GL_BYTE: name = (GLuint)(int)((const GLbyte *)p)[i]; break;
        case GL_UNSIGNED_BYTE: name = p[i]; break;
        case GL_SHORT: { GLshort v; memcpy(&v, p + 2 * i, 2); name = (GLuint)(int)v; break; }
        case GL_UNSIGNED_SHORT: { GLushort v; memcpy(&v, p + 2 * i, 2); name = v; break; }
        case GL_INT: case GL_UNSIGNED_INT: { GLuint v; memcpy(&v, p + 4 * i, 4); name = v; break; }
        case GL_FLOAT: { GLfloat v; memcpy(&v, p + 4 * i, 4); name = (GLuint)v; break; }
        case GL_2_BYTES: name = (GLuint)p[2 * i] << 8 | p[2 * i + 1]; break;
        case GL_3_BYTES: name = (GLuint)p[3 * i] << 16 | (GLuint)p[3 * i + 1] << 8 | p[3 * i + 2]; break;
        case GL_4_BYTES:
            name = (GLuint)p[4 * i] << 24 | (GLuint)p[4 * i + 1] << 16 | (GLuint)p[4 * i + 2] << 8 | p[4 * i + 3];
            break;
        default: bbgl_error(GL_INVALID_ENUM); return;
        }
        bbgl_CallList(name + CTX->s.list_base);
    }
}

void bbgl_ListBase(GLuint base)
{
    if (LISTED())
        return;
    NO_BEGIN();
    CTX->s.list_base = base;
}

void bbgl_DeleteLists(GLuint list, GLsizei range)
{
    NO_BEGIN();
    if (range < 0)
        bbgl_error(GL_INVALID_VALUE);
    (void)list; /* opengl.c lets go of the records */
}

/* range names in a row none of the group's lists has. */
GLuint bbgl_GenLists(GLsizei range)
{
    if (CTX->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return 0;
    }
    if (range < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return 0;
    }
    if (range == 0)
        return 0;
    GLuint first = 1;
    for (GLsizei run = 0; run < range && first < 0x7FFFFFFF;) {
        if (glh_list_exists(first + (GLuint)run)) {
            first += (GLuint)run + 1;
            run = 0;
        } else {
            run++;
        }
    }
    return first;
}

GLboolean bbgl_IsList(GLuint list) { return glh_list_exists(list); }

/* ---------------------------------------------------------------------- */
/* Selection and feedback */

void bbgl_SelectBuffer(GLsizei size, GLuint *buffer)
{
    NO_BEGIN();
    if (size < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (CTX->render_mode == GL_SELECT) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    CTX->select_buf = buffer;
    CTX->select_size = size;
}

void bbgl_FeedbackBuffer(GLsizei size, GLenum type, GLfloat *buffer)
{
    NO_BEGIN();
    if (size < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (type != GL_2D && type != GL_3D && type != GL_3D_COLOR && type != GL_3D_COLOR_TEXTURE &&
        type != GL_4D_COLOR_TEXTURE) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (CTX->render_mode == GL_FEEDBACK) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    CTX->fb_buf = buffer;
    CTX->fb_size = size;
    CTX->fb_type = type;
}

GLint bbgl_RenderMode(GLenum mode)
{
    bbgl_ctx *c = CTX;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return 0;
    }
    if (mode != GL_RENDER && mode != GL_SELECT && mode != GL_FEEDBACK) {
        bbgl_error(GL_INVALID_ENUM);
        return 0;
    }
    GLint r = 0;
    if (c->render_mode == GL_SELECT) {
        bbgl_write_hit();
        r = c->select_overflow ? -1 : c->hits;
    } else if (c->render_mode == GL_FEEDBACK) {
        r = c->fb_overflow ? -1 : c->fb_pos;
    }
    if ((mode == GL_SELECT && !c->select_buf) || (mode == GL_FEEDBACK && !c->fb_buf)) {
        bbgl_error(GL_INVALID_OPERATION);
        return r;
    }
    bbgl_flush_gpu();
    c->render_mode = mode;
    c->select_pos = c->hits = 0;
    c->select_overflow = c->hit = false;
    c->nnames = 0;
    c->fb_pos = 0;
    c->fb_overflow = false;
    return r;
}

void bbgl_InitNames(void)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (CTX->render_mode != GL_SELECT)
        return;
    bbgl_write_hit();
    CTX->nnames = 0;
}

void bbgl_LoadName(GLuint name)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (CTX->render_mode != GL_SELECT)
        return;
    if (CTX->nnames == 0) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    bbgl_write_hit();
    CTX->names[CTX->nnames - 1] = name;
}

void bbgl_PushName(GLuint name)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (CTX->render_mode != GL_SELECT)
        return;
    bbgl_write_hit();
    if (CTX->nnames >= NAME_DEPTH) {
        bbgl_error(GL_STACK_OVERFLOW);
        return;
    }
    CTX->names[CTX->nnames++] = name;
}

void bbgl_PopName(void)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (CTX->render_mode != GL_SELECT)
        return;
    bbgl_write_hit();
    if (CTX->nnames == 0) {
        bbgl_error(GL_STACK_UNDERFLOW);
        return;
    }
    CTX->nnames--;
}

void bbgl_PassThrough(GLfloat token)
{
    if (LISTED())
        return;
    NO_BEGIN();
    if (CTX->render_mode != GL_FEEDBACK)
        return;
    bbgl_feedback_token(GL_PASS_THROUGH_TOKEN);
    bbgl_feedback_token(token);
}

/* ---------------------------------------------------------------------- */
/* Flushing; errors; strings */

void bbgl_Flush(void)
{
    if (CTX && !CTX->in_begin)
        bbgl_flush_gpu();
}

void bbgl_Finish(void) { bbgl_Flush(); }

GLenum bbgl_GetError(void)
{
    if (!CTX)
        return GL_NO_ERROR;
    GLenum e = CTX->error;
    CTX->error = GL_NO_ERROR;
    return e;
}

const GLubyte *bbgl_GetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR: return (const GLubyte *)"Apple";
    case GL_RENDERER: return (const GLubyte *)"Blue Box OpenGL";
    case GL_VERSION: return (const GLubyte *)"1.2.1";
    case GL_EXTENSIONS:
        return (const GLubyte *)"GL_ARB_multitexture GL_ARB_transpose_matrix GL_ARB_texture_env_add GL_EXT_bgra "
                                "GL_EXT_blend_color GL_EXT_blend_minmax GL_EXT_blend_subtract "
                                "GL_EXT_compiled_vertex_array GL_EXT_packed_pixels GL_APPLE_packed_pixels "
                                "GL_EXT_rescale_normal GL_EXT_texture_env_add GL_SGIS_texture_edge_clamp "
                                "GL_ARB_texture_env_combine GL_EXT_texture_env_combine "
                                "GL_ARB_texture_env_dot3 GL_EXT_texture_env_dot3 "
                                "GL_EXT_texture3D GL_SGIS_generate_mipmap GL_ARB_imaging";
    default: bbgl_error(GL_INVALID_ENUM); return NULL;
    }
}
