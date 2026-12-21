/*
 * Blue Box's OpenGL: the vertex pipeline (bbgl.h).  Each vertex is
 * transformed into eye and clip space, lit (OpenGL 1.2's lighting, two
 * sides, the separate specular colour), given its texture coordinates
 * (generated, by the texture matrix) and fog distance as it comes; glEnd
 * puts the primitive together and gives the GPU triangles, lines or points
 * in clip space with the draw's state.  What the GPU can't do as OpenGL
 * says is done here on the CPU: selection and feedback, polygons drawn as
 * lines or points (with edge flags and their own facing), wide and
 * stippled lines, each clipped first.
 */
#include <stdlib.h>

#include "bbgl_int.h"
#include "tb_internal.h"

#define NO_BEGIN_R(r)                                                                                                 \
    do {                                                                                                              \
        if (CTX->in_begin) {                                                                                          \
            bbgl_error(GL_INVALID_OPERATION);                                                                         \
            return r;                                                                                                 \
        }                                                                                                             \
    } while (0)

/* ---------------------------------------------------------------------- */
/* The current values */

/* With GL_COLOR_MATERIAL the material's tracked properties are the
 * current colour: set when it changes, and when tracking starts. */
void bbgl_track_color(void);

static void track_color(const float c[4])
{
    bbgl_server *s = &CTX->s;
    if (!s->e.color_material)
        return;
    for (int f = 0; f < 2; f++) {
        if ((f == 0 && s->cm_face == GL_BACK) || (f == 1 && s->cm_face == GL_FRONT))
            continue;
        bbgl_material *m = &s->mat[f];
        switch (s->cm_mode) {
        case GL_EMISSION: memcpy(m->emission, c, 16); break;
        case GL_AMBIENT: memcpy(m->ambient, c, 16); break;
        case GL_DIFFUSE: memcpy(m->diffuse, c, 16); break;
        case GL_SPECULAR: memcpy(m->specular, c, 16); break;
        default:
            memcpy(m->ambient, c, 16);
            memcpy(m->diffuse, c, 16);
            break;
        }
    }
}

void bbgl_track_color(void) { track_color(CTX->s.cur.color); }

void bbgl_Color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    if (LISTED())
        return;
    float *c = CTX->s.cur.color;
    c[0] = r, c[1] = g, c[2] = b, c[3] = a;
    track_color(c);
}

#define UB(x) ((float)(x) / 255.0f)
#define US(x) ((float)(x) / 65535.0f)
#define UI(x) ((float)((double)(x) / 4294967295.0))
#define SB(x) ((2.0f * (float)(x) + 1.0f) / 255.0f)
#define SS(x) ((2.0f * (float)(x) + 1.0f) / 65535.0f)
#define SI(x) ((float)((2.0 * (double)(x) + 1.0) / 4294967295.0))

void bbgl_Color3b(GLbyte r, GLbyte g, GLbyte b) { bbgl_Color4f(SB(r), SB(g), SB(b), 1); }
void bbgl_Color3d(GLdouble r, GLdouble g, GLdouble b) { bbgl_Color4f((float)r, (float)g, (float)b, 1); }
void bbgl_Color3f(GLfloat r, GLfloat g, GLfloat b) { bbgl_Color4f(r, g, b, 1); }
void bbgl_Color3i(GLint r, GLint g, GLint b) { bbgl_Color4f(SI(r), SI(g), SI(b), 1); }
void bbgl_Color3s(GLshort r, GLshort g, GLshort b) { bbgl_Color4f(SS(r), SS(g), SS(b), 1); }
void bbgl_Color3ub(GLubyte r, GLubyte g, GLubyte b) { bbgl_Color4f(UB(r), UB(g), UB(b), 1); }
void bbgl_Color3ui(GLuint r, GLuint g, GLuint b) { bbgl_Color4f(UI(r), UI(g), UI(b), 1); }
void bbgl_Color3us(GLushort r, GLushort g, GLushort b) { bbgl_Color4f(US(r), US(g), US(b), 1); }
void bbgl_Color4b(GLbyte r, GLbyte g, GLbyte b, GLbyte a) { bbgl_Color4f(SB(r), SB(g), SB(b), SB(a)); }
void bbgl_Color4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a) { bbgl_Color4f((float)r, (float)g, (float)b, (float)a); }
void bbgl_Color4i(GLint r, GLint g, GLint b, GLint a) { bbgl_Color4f(SI(r), SI(g), SI(b), SI(a)); }
void bbgl_Color4s(GLshort r, GLshort g, GLshort b, GLshort a) { bbgl_Color4f(SS(r), SS(g), SS(b), SS(a)); }
void bbgl_Color4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) { bbgl_Color4f(UB(r), UB(g), UB(b), UB(a)); }
void bbgl_Color4ui(GLuint r, GLuint g, GLuint b, GLuint a) { bbgl_Color4f(UI(r), UI(g), UI(b), UI(a)); }
void bbgl_Color4us(GLushort r, GLushort g, GLushort b, GLushort a) { bbgl_Color4f(US(r), US(g), US(b), US(a)); }
void bbgl_Color3bv(const GLbyte *v) { bbgl_Color3b(v[0], v[1], v[2]); }
void bbgl_Color3dv(const GLdouble *v) { bbgl_Color3d(v[0], v[1], v[2]); }
void bbgl_Color3fv(const GLfloat *v) { bbgl_Color3f(v[0], v[1], v[2]); }
void bbgl_Color3iv(const GLint *v) { bbgl_Color3i(v[0], v[1], v[2]); }
void bbgl_Color3sv(const GLshort *v) { bbgl_Color3s(v[0], v[1], v[2]); }
void bbgl_Color3ubv(const GLubyte *v) { bbgl_Color3ub(v[0], v[1], v[2]); }
void bbgl_Color3uiv(const GLuint *v) { bbgl_Color3ui(v[0], v[1], v[2]); }
void bbgl_Color3usv(const GLushort *v) { bbgl_Color3us(v[0], v[1], v[2]); }
void bbgl_Color4bv(const GLbyte *v) { bbgl_Color4b(v[0], v[1], v[2], v[3]); }
void bbgl_Color4dv(const GLdouble *v) { bbgl_Color4d(v[0], v[1], v[2], v[3]); }
void bbgl_Color4fv(const GLfloat *v) { bbgl_Color4f(v[0], v[1], v[2], v[3]); }
void bbgl_Color4iv(const GLint *v) { bbgl_Color4i(v[0], v[1], v[2], v[3]); }
void bbgl_Color4sv(const GLshort *v) { bbgl_Color4s(v[0], v[1], v[2], v[3]); }
void bbgl_Color4ubv(const GLubyte *v) { bbgl_Color4ub(v[0], v[1], v[2], v[3]); }
void bbgl_Color4uiv(const GLuint *v) { bbgl_Color4ui(v[0], v[1], v[2], v[3]); }
void bbgl_Color4usv(const GLushort *v) { bbgl_Color4us(v[0], v[1], v[2], v[3]); }

void bbgl_Normal3f(GLfloat x, GLfloat y, GLfloat z)
{
    if (LISTED())
        return;
    float *n = CTX->s.cur.normal;
    n[0] = x, n[1] = y, n[2] = z;
}
void bbgl_Normal3b(GLbyte x, GLbyte y, GLbyte z) { bbgl_Normal3f(SB(x), SB(y), SB(z)); }
void bbgl_Normal3d(GLdouble x, GLdouble y, GLdouble z) { bbgl_Normal3f((float)x, (float)y, (float)z); }
void bbgl_Normal3i(GLint x, GLint y, GLint z) { bbgl_Normal3f(SI(x), SI(y), SI(z)); }
void bbgl_Normal3s(GLshort x, GLshort y, GLshort z) { bbgl_Normal3f(SS(x), SS(y), SS(z)); }
void bbgl_Normal3bv(const GLbyte *v) { bbgl_Normal3b(v[0], v[1], v[2]); }
void bbgl_Normal3dv(const GLdouble *v) { bbgl_Normal3d(v[0], v[1], v[2]); }
void bbgl_Normal3fv(const GLfloat *v) { bbgl_Normal3f(v[0], v[1], v[2]); }
void bbgl_Normal3iv(const GLint *v) { bbgl_Normal3i(v[0], v[1], v[2]); }
void bbgl_Normal3sv(const GLshort *v) { bbgl_Normal3s(v[0], v[1], v[2]); }

static void tex4(int unit, float s, float t, float r, float q)
{
    if (LISTED())
        return;
    if (unit < 0 || unit >= UNITS) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    float *c = CTX->s.cur.tex[unit];
    c[0] = s, c[1] = t, c[2] = r, c[3] = q;
}

void bbgl_TexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q) { tex4(0, s, t, r, q); }
void bbgl_TexCoord1d(GLdouble s) { tex4(0, (float)s, 0, 0, 1); }
void bbgl_TexCoord1f(GLfloat s) { tex4(0, s, 0, 0, 1); }
void bbgl_TexCoord1i(GLint s) { tex4(0, (float)s, 0, 0, 1); }
void bbgl_TexCoord1s(GLshort s) { tex4(0, (float)s, 0, 0, 1); }
void bbgl_TexCoord2d(GLdouble s, GLdouble t) { tex4(0, (float)s, (float)t, 0, 1); }
void bbgl_TexCoord2f(GLfloat s, GLfloat t) { tex4(0, s, t, 0, 1); }
void bbgl_TexCoord2i(GLint s, GLint t) { tex4(0, (float)s, (float)t, 0, 1); }
void bbgl_TexCoord2s(GLshort s, GLshort t) { tex4(0, (float)s, (float)t, 0, 1); }
void bbgl_TexCoord3d(GLdouble s, GLdouble t, GLdouble r) { tex4(0, (float)s, (float)t, (float)r, 1); }
void bbgl_TexCoord3f(GLfloat s, GLfloat t, GLfloat r) { tex4(0, s, t, r, 1); }
void bbgl_TexCoord3i(GLint s, GLint t, GLint r) { tex4(0, (float)s, (float)t, (float)r, 1); }
void bbgl_TexCoord3s(GLshort s, GLshort t, GLshort r) { tex4(0, (float)s, (float)t, (float)r, 1); }
void bbgl_TexCoord4d(GLdouble s, GLdouble t, GLdouble r, GLdouble q) { tex4(0, (float)s, (float)t, (float)r, (float)q); }
void bbgl_TexCoord4i(GLint s, GLint t, GLint r, GLint q) { tex4(0, (float)s, (float)t, (float)r, (float)q); }
void bbgl_TexCoord4s(GLshort s, GLshort t, GLshort r, GLshort q) { tex4(0, (float)s, (float)t, (float)r, (float)q); }
void bbgl_TexCoord1dv(const GLdouble *v) { bbgl_TexCoord1d(v[0]); }
void bbgl_TexCoord1fv(const GLfloat *v) { bbgl_TexCoord1f(v[0]); }
void bbgl_TexCoord1iv(const GLint *v) { bbgl_TexCoord1i(v[0]); }
void bbgl_TexCoord1sv(const GLshort *v) { bbgl_TexCoord1s(v[0]); }
void bbgl_TexCoord2dv(const GLdouble *v) { bbgl_TexCoord2d(v[0], v[1]); }
void bbgl_TexCoord2fv(const GLfloat *v) { bbgl_TexCoord2f(v[0], v[1]); }
void bbgl_TexCoord2iv(const GLint *v) { bbgl_TexCoord2i(v[0], v[1]); }
void bbgl_TexCoord2sv(const GLshort *v) { bbgl_TexCoord2s(v[0], v[1]); }
void bbgl_TexCoord3dv(const GLdouble *v) { bbgl_TexCoord3d(v[0], v[1], v[2]); }
void bbgl_TexCoord3fv(const GLfloat *v) { bbgl_TexCoord3f(v[0], v[1], v[2]); }
void bbgl_TexCoord3iv(const GLint *v) { bbgl_TexCoord3i(v[0], v[1], v[2]); }
void bbgl_TexCoord3sv(const GLshort *v) { bbgl_TexCoord3s(v[0], v[1], v[2]); }
void bbgl_TexCoord4dv(const GLdouble *v) { bbgl_TexCoord4d(v[0], v[1], v[2], v[3]); }
void bbgl_TexCoord4fv(const GLfloat *v) { bbgl_TexCoord4f(v[0], v[1], v[2], v[3]); }
void bbgl_TexCoord4iv(const GLint *v) { bbgl_TexCoord4i(v[0], v[1], v[2], v[3]); }
void bbgl_TexCoord4sv(const GLshort *v) { bbgl_TexCoord4s(v[0], v[1], v[2], v[3]); }

#define MU(t) ((int)(t) - GL_TEXTURE0)
void bbgl_MultiTexCoord1d(GLenum t, GLdouble s) { tex4(MU(t), (float)s, 0, 0, 1); }
void bbgl_MultiTexCoord1f(GLenum t, GLfloat s) { tex4(MU(t), s, 0, 0, 1); }
void bbgl_MultiTexCoord1i(GLenum t, GLint s) { tex4(MU(t), (float)s, 0, 0, 1); }
void bbgl_MultiTexCoord1s(GLenum t, GLshort s) { tex4(MU(t), (float)s, 0, 0, 1); }
void bbgl_MultiTexCoord2d(GLenum t, GLdouble s, GLdouble u) { tex4(MU(t), (float)s, (float)u, 0, 1); }
void bbgl_MultiTexCoord2f(GLenum t, GLfloat s, GLfloat u) { tex4(MU(t), s, u, 0, 1); }
void bbgl_MultiTexCoord2i(GLenum t, GLint s, GLint u) { tex4(MU(t), (float)s, (float)u, 0, 1); }
void bbgl_MultiTexCoord2s(GLenum t, GLshort s, GLshort u) { tex4(MU(t), (float)s, (float)u, 0, 1); }
void bbgl_MultiTexCoord3d(GLenum t, GLdouble s, GLdouble u, GLdouble r) { tex4(MU(t), (float)s, (float)u, (float)r, 1); }
void bbgl_MultiTexCoord3f(GLenum t, GLfloat s, GLfloat u, GLfloat r) { tex4(MU(t), s, u, r, 1); }
void bbgl_MultiTexCoord3i(GLenum t, GLint s, GLint u, GLint r) { tex4(MU(t), (float)s, (float)u, (float)r, 1); }
void bbgl_MultiTexCoord3s(GLenum t, GLshort s, GLshort u, GLshort r) { tex4(MU(t), (float)s, (float)u, (float)r, 1); }
void bbgl_MultiTexCoord4d(GLenum t, GLdouble s, GLdouble u, GLdouble r, GLdouble q)
{
    tex4(MU(t), (float)s, (float)u, (float)r, (float)q);
}
void bbgl_MultiTexCoord4f(GLenum t, GLfloat s, GLfloat u, GLfloat r, GLfloat q) { tex4(MU(t), s, u, r, q); }
void bbgl_MultiTexCoord4i(GLenum t, GLint s, GLint u, GLint r, GLint q)
{
    tex4(MU(t), (float)s, (float)u, (float)r, (float)q);
}
void bbgl_MultiTexCoord4s(GLenum t, GLshort s, GLshort u, GLshort r, GLshort q)
{
    tex4(MU(t), (float)s, (float)u, (float)r, (float)q);
}
void bbgl_MultiTexCoord1dv(GLenum t, const GLdouble *v) { bbgl_MultiTexCoord1d(t, v[0]); }
void bbgl_MultiTexCoord1fv(GLenum t, const GLfloat *v) { bbgl_MultiTexCoord1f(t, v[0]); }
void bbgl_MultiTexCoord1iv(GLenum t, const GLint *v) { bbgl_MultiTexCoord1i(t, v[0]); }
void bbgl_MultiTexCoord1sv(GLenum t, const GLshort *v) { bbgl_MultiTexCoord1s(t, v[0]); }
void bbgl_MultiTexCoord2dv(GLenum t, const GLdouble *v) { bbgl_MultiTexCoord2d(t, v[0], v[1]); }
void bbgl_MultiTexCoord2fv(GLenum t, const GLfloat *v) { bbgl_MultiTexCoord2f(t, v[0], v[1]); }
void bbgl_MultiTexCoord2iv(GLenum t, const GLint *v) { bbgl_MultiTexCoord2i(t, v[0], v[1]); }
void bbgl_MultiTexCoord2sv(GLenum t, const GLshort *v) { bbgl_MultiTexCoord2s(t, v[0], v[1]); }
void bbgl_MultiTexCoord3dv(GLenum t, const GLdouble *v) { bbgl_MultiTexCoord3d(t, v[0], v[1], v[2]); }
void bbgl_MultiTexCoord3fv(GLenum t, const GLfloat *v) { bbgl_MultiTexCoord3f(t, v[0], v[1], v[2]); }
void bbgl_MultiTexCoord3iv(GLenum t, const GLint *v) { bbgl_MultiTexCoord3i(t, v[0], v[1], v[2]); }
void bbgl_MultiTexCoord3sv(GLenum t, const GLshort *v) { bbgl_MultiTexCoord3s(t, v[0], v[1], v[2]); }
void bbgl_MultiTexCoord4dv(GLenum t, const GLdouble *v) { bbgl_MultiTexCoord4d(t, v[0], v[1], v[2], v[3]); }
void bbgl_MultiTexCoord4fv(GLenum t, const GLfloat *v) { bbgl_MultiTexCoord4f(t, v[0], v[1], v[2], v[3]); }
void bbgl_MultiTexCoord4iv(GLenum t, const GLint *v) { bbgl_MultiTexCoord4i(t, v[0], v[1], v[2], v[3]); }
void bbgl_MultiTexCoord4sv(GLenum t, const GLshort *v) { bbgl_MultiTexCoord4s(t, v[0], v[1], v[2], v[3]); }

void bbgl_Indexf(GLfloat c)
{
    if (!LISTED())
        CTX->s.cur.index = c;
}
void bbgl_Indexd(GLdouble c) { bbgl_Indexf((float)c); }
void bbgl_Indexi(GLint c) { bbgl_Indexf((float)c); }
void bbgl_Indexs(GLshort c) { bbgl_Indexf((float)c); }
void bbgl_Indexub(GLubyte c) { bbgl_Indexf((float)c); }
void bbgl_Indexdv(const GLdouble *c) { bbgl_Indexf((float)c[0]); }
void bbgl_Indexfv(const GLfloat *c) { bbgl_Indexf(c[0]); }
void bbgl_Indexiv(const GLint *c) { bbgl_Indexf((float)c[0]); }
void bbgl_Indexsv(const GLshort *c) { bbgl_Indexf((float)c[0]); }
void bbgl_Indexubv(const GLubyte *c) { bbgl_Indexf((float)c[0]); }

void bbgl_EdgeFlag(GLboolean flag)
{
    if (!LISTED())
        CTX->s.cur.edge = flag != 0;
}
void bbgl_EdgeFlagv(const GLboolean *flag) { bbgl_EdgeFlag(flag[0]); }

/* ---------------------------------------------------------------------- */
/* Lighting */

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void normalize3(float *v)
{
    float l = sqrtf(dot3(v, v));
    if (l > 0) {
        v[0] /= l, v[1] /= l, v[2] /= l;
    }
}

/* One side's colour: emission, the scene's ambient, each light's ambient,
 * diffuse and specular, attenuated and in its spot; the specular apart
 * when asked (out_spec), else added. */
static void light_side(const float *v, const float *n, const bbgl_material *m, float out[4], float spec[4])
{
    bbgl_server *s = &CTX->s;
    float c[3], sp[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; i++)
        c[i] = m->emission[i] + s->model_ambient[i] * m->ambient[i];
    for (int li = 0; li < LIGHTS; li++) {
        if (!s->e.light[li])
            continue;
        const bbgl_light *l = &s->light[li];
        float L[3], att = 1;
        if (l->position[3] != 0) {
            for (int i = 0; i < 3; i++)
                L[i] = l->position[i] / l->position[3] - v[i];
            float d = sqrtf(dot3(L, L));
            if (d > 0)
                L[0] /= d, L[1] /= d, L[2] /= d;
            float k = l->att[0] + l->att[1] * d + l->att[2] * d * d;
            att = k > 0 ? 1 / k : 1;
        } else {
            memcpy(L, l->position, 12);
            normalize3(L);
        }
        if (l->spot_cutoff != 180) {
            float sd[3] = { l->spot_dir[0], l->spot_dir[1], l->spot_dir[2] };
            normalize3(sd);
            float dd = -dot3(L, sd);
            if (dd < cosf(l->spot_cutoff * (float)M_PI / 180))
                att = 0;
            else
                att *= l->spot_exp != 0 ? powf(dd > 0 ? dd : 0, l->spot_exp) : 1;
        }
        if (att == 0)
            continue;
        float nl = dot3(n, L);
        for (int i = 0; i < 3; i++)
            c[i] += att * l->ambient[i] * m->ambient[i];
        if (nl > 0) {
            for (int i = 0; i < 3; i++)
                c[i] += att * nl * l->diffuse[i] * m->diffuse[i];
            float H[3];
            if (s->local_viewer) {
                float e[3] = { -v[0], -v[1], -v[2] };
                normalize3(e);
                for (int i = 0; i < 3; i++)
                    H[i] = L[i] + e[i];
            } else {
                H[0] = L[0], H[1] = L[1], H[2] = L[2] + 1;
            }
            normalize3(H);
            float nh = dot3(n, H);
            if (nh > 0) {
                float f = m->shininess != 0 ? powf(nh, m->shininess) : 1;
                for (int i = 0; i < 3; i++)
                    sp[i] += att * f * l->specular[i] * m->specular[i];
            }
        }
    }
    if (spec) {
        for (int i = 0; i < 3; i++) {
            out[i] = clampf(c[i], 0, 1);
            spec[i] = clampf(sp[i], 0, 1);
        }
    } else {
        for (int i = 0; i < 3; i++)
            out[i] = clampf(c[i] + sp[i], 0, 1);
    }
    out[3] = clampf(m->diffuse[3], 0, 1);
}

void bbgl_light_vertex(const float eye[4], const float normal[3], const float color[4], float out_f[4], float out_b[4],
                       float spec_f[4], float spec_b[4])
{
    (void)color; /* the materials track it already (glColor) */
    bbgl_server *s = &CTX->s;
    float v[3] = { eye[0], eye[1], eye[2] };
    if (eye[3] != 0 && eye[3] != 1)
        v[0] /= eye[3], v[1] /= eye[3], v[2] /= eye[3];
    bool separate = s->color_control == GL_SEPARATE_SPECULAR_COLOR;
    light_side(v, normal, &s->mat[0], out_f, separate ? spec_f : NULL);
    if (s->two_side) {
        float nb[3] = { -normal[0], -normal[1], -normal[2] };
        light_side(v, nb, &s->mat[1], out_b, separate ? spec_b : NULL);
    }
}

/* Colour index lighting (OpenGL 1.2, 2.13.5): the material's ambient,
 * diffuse and specular indexes mixed by the lights' diffuse and specular
 * luminances. */
static float lum(const float *c) { return 0.30f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }

static float light_index_side(const float *v, const float *n, const bbgl_material *m)
{
    bbgl_server *s = &CTX->s;
    float d = 0, sp = 0;
    for (int li = 0; li < LIGHTS; li++) {
        if (!s->e.light[li])
            continue;
        const bbgl_light *l = &s->light[li];
        float L[3], att = 1;
        if (l->position[3] != 0) {
            for (int i = 0; i < 3; i++)
                L[i] = l->position[i] / l->position[3] - v[i];
            float dist = sqrtf(dot3(L, L));
            if (dist > 0)
                L[0] /= dist, L[1] /= dist, L[2] /= dist;
            float k = l->att[0] + l->att[1] * dist + l->att[2] * dist * dist;
            att = k > 0 ? 1 / k : 1;
        } else {
            memcpy(L, l->position, 12);
            normalize3(L);
        }
        if (l->spot_cutoff != 180) {
            float sd[3] = { l->spot_dir[0], l->spot_dir[1], l->spot_dir[2] };
            normalize3(sd);
            float dd = -dot3(L, sd);
            if (dd < cosf(l->spot_cutoff * (float)M_PI / 180))
                att = 0;
            else
                att *= l->spot_exp != 0 ? powf(dd > 0 ? dd : 0, l->spot_exp) : 1;
        }
        float nl = dot3(n, L);
        if (att == 0 || nl <= 0)
            continue;
        d += att * nl * lum(l->diffuse);
        float H[3];
        if (s->local_viewer) {
            float e[3] = { -v[0], -v[1], -v[2] };
            normalize3(e);
            for (int i = 0; i < 3; i++)
                H[i] = L[i] + e[i];
        } else {
            H[0] = L[0], H[1] = L[1], H[2] = L[2] + 1;
        }
        normalize3(H);
        float nh = dot3(n, H);
        if (nh > 0)
            sp += att * (m->shininess != 0 ? powf(nh, m->shininess) : 1) * lum(l->specular);
    }
    float am = m->indexes[0], dm = m->indexes[1], sm = m->indexes[2];
    float s1 = sp < 1 ? sp : 1;
    float idx = am + d * (1 - s1) * (dm - am) + s1 * (sm - am);
    return idx > sm ? sm : idx;
}

/* An index as the frame keeps it in colour index mode: its low 8 bits in
 * each colour channel (what is shown is the colour table's, agl.c). */
void bbgl_index_color(float index, float out[4])
{
    float i = fmodf(floorf(index + 0.5f), 256);
    if (i < 0)
        i += 256;
    out[0] = out[1] = out[2] = i / 255;
    out[3] = 1;
}

/* Fog in colour index mode, at the vertex: the fog index added as the fog
 * factor falls, I + (1 - f) * fog index. */
static float fog_index(float index, float z)
{
    bbgl_server *s = &CTX->s;
    if (!s->e.fog)
        return index;
    float f;
    switch (s->fog_mode) {
    case GL_LINEAR: f = s->fog_end != s->fog_start ? (s->fog_end - z) / (s->fog_end - s->fog_start) : 1; break;
    case GL_EXP: f = expf(-s->fog_density * z); break;
    default: f = expf(-(s->fog_density * z) * (s->fog_density * z)); break;
    }
    f = clampf(f, 0, 1);
    return index + (1 - f) * s->fog_index;
}

/* ---------------------------------------------------------------------- */
/* Vertices */

static void eye_normal(float n[3])
{
    bbgl_server *s = &CTX->s;
    const mat4 *it = bbgl_mv_inverse();
    const float *c = s->cur.normal;
    for (int i = 0; i < 3; i++)
        n[i] = it->m[i] * c[0] + it->m[4 + i] * c[1] + it->m[8 + i] * c[2];
    if (s->e.normalize) {
        normalize3(n);
    } else if (s->e.rescale_normal) {
        /* by the length of the inverse's third row (a uniform scale undone) */
        const float *mi = it->m;
        float len = sqrtf(mi[8] * mi[8] + mi[9] * mi[9] + mi[10] * mi[10]);
        if (len > 0)
            n[0] /= len, n[1] /= len, n[2] /= len;
    }
}

/* Texture coordinates for unit u: generated where asked, by its matrix. */
static void tex_coords(int u, const float obj[4], const float eye[4], const float n[3], float out[4])
{
    bbgl_server *s = &CTX->s;
    memcpy(out, s->cur.tex[u], 16);
    bool sphere_done = false;
    float sm[2] = { 0, 0 };
    for (int k = 0; k < 4; k++) {
        if (!s->e.texgen[u][k])
            continue;
        switch (s->texgen_mode[u][k]) {
        case GL_OBJECT_LINEAR: {
            const double *p = s->obj_plane[u][k];
            out[k] = (float)(p[0] * obj[0] + p[1] * obj[1] + p[2] * obj[2] + p[3] * obj[3]);
            break;
        }
        case GL_EYE_LINEAR: {
            const double *p = s->eye_plane[u][k];
            out[k] = (float)(p[0] * eye[0] + p[1] * eye[1] + p[2] * eye[2] + p[3] * eye[3]);
            break;
        }
        case GL_SPHERE_MAP:
            if (!sphere_done) {
                float e[3] = { eye[0], eye[1], eye[2] };
                normalize3(e);
                float d = dot3(n, e), r[3];
                for (int i = 0; i < 3; i++)
                    r[i] = e[i] - 2 * n[i] * d;
                float m = 2 * sqrtf(r[0] * r[0] + r[1] * r[1] + (r[2] + 1) * (r[2] + 1));
                sm[0] = m > 0 ? r[0] / m + 0.5f : 0.5f;
                sm[1] = m > 0 ? r[1] / m + 0.5f : 0.5f;
                sphere_done = true;
            }
            out[k] = sm[k & 1];
            break;
        }
    }
    if (!CTX->tex_identity[u])
        mat_transform(&CTX->tex[u][CTX->tex_n[u]], out, out);
}

static bool tex_unit_on(int u)
{
    bbgl_enables *e = &CTX->s.e;
    return e->tex1d[u] || e->tex2d[u] || e->tex3d[u];
}

/* A vertex at obj, made a pipeline vertex: clip position, colours, fog
 * distance, texture coordinates and clip distances. */
static void make_vertex(const float obj[4], r3d_glvertex *o)
{
    bbgl_ctx *c = CTX;
    bbgl_server *s = &c->s;
    float eye[4];
    mat_transform(&c->mv[c->mv_n], obj, eye);
    mat_transform(&c->proj[c->proj_n], eye, o->pos);
    float n[3] = { 0, 0, 1 };
    bool need_n = s->e.lighting;
    for (int u = 0; u < UNITS && !need_n; u++)
        for (int k = 0; k < 2; k++)
            need_n = need_n || (s->e.texgen[u][k] && s->texgen_mode[u][k] == GL_SPHERE_MAP);
    if (need_n)
        eye_normal(n);
    if (s->e.lighting) {
        memset(o->spec, 0, sizeof o->spec);
        memset(o->bspec, 0, sizeof o->bspec);
        bbgl_light_vertex(eye, n, s->cur.color, o->col, o->bcol, o->spec, o->bspec);
        if (!s->two_side) {
            memcpy(o->bcol, o->col, 16);
            memcpy(o->bspec, o->spec, 12);
        }
    } else {
        for (int i = 0; i < 4; i++)
            o->col[i] = o->bcol[i] = clampf(s->cur.color[i], 0, 1);
        memset(o->spec, 0, sizeof o->spec);
        memset(o->bspec, 0, sizeof o->bspec);
    }
    o->spec[3] = fabsf(eye[3] != 0 ? eye[2] / eye[3] : eye[2]);
    if (c->index_mode) {
        float fi = s->cur.index, bi;
        if (s->e.lighting) {
            float v[3] = { eye[0], eye[1], eye[2] };
            if (eye[3] != 0 && eye[3] != 1)
                v[0] /= eye[3], v[1] /= eye[3], v[2] /= eye[3];
            fi = light_index_side(v, n, &s->mat[0]);
            float nb[3] = { -n[0], -n[1], -n[2] };
            bi = s->two_side ? light_index_side(v, nb, &s->mat[1]) : fi;
        } else {
            bi = fi;
        }
        bbgl_index_color(fog_index(fi, o->spec[3]), o->col);
        bbgl_index_color(fog_index(bi, o->spec[3]), o->bcol);
        memset(o->spec, 0, 12);
        memset(o->bspec, 0, sizeof o->bspec);
    }
    for (int u = 0; u < UNITS; u++) {
        if (tex_unit_on(u))
            tex_coords(u, obj, eye, n, o->tex[u]);
        else
            memcpy(o->tex[u], s->cur.tex[u], 16);
    }
    int k = 0;
    for (int p = 0; p < CLIPS; p++)
        if (s->e.clip[p]) {
            const double *pl = s->clip_plane[p];
            o->clip[k++] = (float)(pl[0] * eye[0] + pl[1] * eye[1] + pl[2] * eye[2] + pl[3] * eye[3]);
        }
    for (; k < CLIPS; k++)
        o->clip[k] = 1;
}

void bbgl_vertex4(float x, float y, float z, float w)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (!c->in_begin)
        return; /* outside glBegin and glEnd: nothing, as the specification leaves it */
    if (c->nverts == c->capverts) {
        int cap = c->capverts ? c->capverts * 2 : 256;
        bbgl_vert *n = bb_host_realloc(c->verts, (size_t)cap * sizeof *n);
        if (!n)
            return;
        c->verts = n;
        c->capverts = cap;
    }
    bbgl_vert *v = &c->verts[c->nverts++];
    float obj[4] = { x, y, z, w };
    make_vertex(obj, &v->v);
    v->edge = c->s.cur.edge;
}

void bbgl_Vertex2d(GLdouble x, GLdouble y) { bbgl_vertex4((float)x, (float)y, 0, 1); }
void bbgl_Vertex2f(GLfloat x, GLfloat y) { bbgl_vertex4(x, y, 0, 1); }
void bbgl_Vertex2i(GLint x, GLint y) { bbgl_vertex4((float)x, (float)y, 0, 1); }
void bbgl_Vertex2s(GLshort x, GLshort y) { bbgl_vertex4((float)x, (float)y, 0, 1); }
void bbgl_Vertex3d(GLdouble x, GLdouble y, GLdouble z) { bbgl_vertex4((float)x, (float)y, (float)z, 1); }
void bbgl_Vertex3f(GLfloat x, GLfloat y, GLfloat z) { bbgl_vertex4(x, y, z, 1); }
void bbgl_Vertex3i(GLint x, GLint y, GLint z) { bbgl_vertex4((float)x, (float)y, (float)z, 1); }
void bbgl_Vertex3s(GLshort x, GLshort y, GLshort z) { bbgl_vertex4((float)x, (float)y, (float)z, 1); }
void bbgl_Vertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { bbgl_vertex4((float)x, (float)y, (float)z, (float)w); }
void bbgl_Vertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { bbgl_vertex4(x, y, z, w); }
void bbgl_Vertex4i(GLint x, GLint y, GLint z, GLint w) { bbgl_vertex4((float)x, (float)y, (float)z, (float)w); }
void bbgl_Vertex4s(GLshort x, GLshort y, GLshort z, GLshort w) { bbgl_vertex4((float)x, (float)y, (float)z, (float)w); }
void bbgl_Vertex2dv(const GLdouble *v) { bbgl_Vertex2d(v[0], v[1]); }
void bbgl_Vertex2fv(const GLfloat *v) { bbgl_Vertex2f(v[0], v[1]); }
void bbgl_Vertex2iv(const GLint *v) { bbgl_Vertex2i(v[0], v[1]); }
void bbgl_Vertex2sv(const GLshort *v) { bbgl_Vertex2s(v[0], v[1]); }
void bbgl_Vertex3dv(const GLdouble *v) { bbgl_Vertex3d(v[0], v[1], v[2]); }
void bbgl_Vertex3fv(const GLfloat *v) { bbgl_Vertex3f(v[0], v[1], v[2]); }
void bbgl_Vertex3iv(const GLint *v) { bbgl_Vertex3i(v[0], v[1], v[2]); }
void bbgl_Vertex3sv(const GLshort *v) { bbgl_Vertex3s(v[0], v[1], v[2]); }
void bbgl_Vertex4dv(const GLdouble *v) { bbgl_Vertex4d(v[0], v[1], v[2], v[3]); }
void bbgl_Vertex4fv(const GLfloat *v) { bbgl_Vertex4f(v[0], v[1], v[2], v[3]); }
void bbgl_Vertex4iv(const GLint *v) { bbgl_Vertex4i(v[0], v[1], v[2], v[3]); }
void bbgl_Vertex4sv(const GLshort *v) { bbgl_Vertex4s(v[0], v[1], v[2], v[3]); }

/* ---------------------------------------------------------------------- */
/* The GPU's state */

static int stencil_op(GLenum op)
{
    switch (op) {
    case GL_ZERO: return 1;
    case GL_REPLACE: return 2;
    case GL_INCR: return 3;
    case GL_DECR: return 4;
    case GL_INVERT: return 5;
    default: return 0;
    }
}

static int env_of(GLenum m)
{
    switch (m) {
    case GL_REPLACE: return R3D_GL_REPLACE;
    case GL_DECAL: return R3D_GL_DECAL;
    case GL_BLEND: return R3D_GL_BLEND;
    case GL_ADD: return R3D_GL_ADD;
    case GL_COMBINE: return R3D_GL_COMBINE;
    default: return R3D_GL_MODULATE;
    }
}

/* The combiner's enums, as the renderer's small numbers (r3d.h). */
static int comb_func_of(GLenum e)
{
    switch (e) {
    case GL_REPLACE: return R3D_GL_C_REPLACE;
    case GL_ADD: return R3D_GL_C_ADD;
    case GL_ADD_SIGNED: return R3D_GL_C_ADD_SIGNED;
    case GL_INTERPOLATE: return R3D_GL_C_INTERPOLATE;
    case GL_SUBTRACT: return R3D_GL_C_SUBTRACT;
    case GL_DOT3_RGB: return R3D_GL_C_DOT3_RGB;
    case GL_DOT3_RGBA: return R3D_GL_C_DOT3_RGBA;
    default: return R3D_GL_C_MODULATE;
    }
}

static int comb_src_of(GLenum e)
{
    switch (e) {
    case GL_CONSTANT: return R3D_GL_S_CONSTANT;
    case GL_PRIMARY_COLOR: return R3D_GL_S_PRIMARY;
    case GL_PREVIOUS: return R3D_GL_S_PREVIOUS;
    default: return R3D_GL_S_TEXTURE;
    }
}

static int comb_op_of(GLenum e)
{
    switch (e) {
    case GL_ONE_MINUS_SRC_COLOR: return R3D_GL_O_ONE_MINUS_COLOR;
    case GL_SRC_ALPHA: return R3D_GL_O_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return R3D_GL_O_ONE_MINUS_ALPHA;
    default: return R3D_GL_O_COLOR;
    }
}

static int min_of(GLenum f)
{
    switch (f) {
    case GL_NEAREST: return 0;
    case GL_LINEAR: return 1;
    case GL_NEAREST_MIPMAP_NEAREST: return 2;
    case GL_LINEAR_MIPMAP_NEAREST: return 3;
    case GL_NEAREST_MIPMAP_LINEAR: return 4;
    default: return 5;
    }
}

static int wrap_of(GLenum w) { return w == GL_REPEAT ? 0 : 1; }

static void units_state(r3d_glstate *g)
{
    bbgl_server *s = &CTX->s;
    for (int u = 0; u < UNITS; u++) {
        r3d_glunit *t = &g->unit[u];
        memset(t, 0, sizeof *t);
        if (CTX->index_mode)
            continue; /* (no texturing in colour index mode) */
        int dims = s->e.tex3d[u] ? 3 : s->e.tex2d[u] ? 2 : s->e.tex1d[u] ? 1 : 0;
        if (!dims)
            continue;
        bbgl_tex *x = bbgl_bound(u, dims);
        int hd = 0, base = 0;
        int slot = x ? bbgl_tex_host(x, &hd, &base) : 0;
        if (!slot)
            continue;
        t->texture = slot;
        t->dims = (uint8_t)hd;
        t->base = (uint8_t)base;
        t->env = (uint8_t)env_of(s->env_mode[u]);
        t->combine_rgb = (uint8_t)comb_func_of(s->combine_rgb[u]);
        t->combine_alpha = (uint8_t)comb_func_of(s->combine_alpha[u]);
        for (int i = 0; i < 3; i++) {
            t->src_rgb[i] = (uint8_t)comb_src_of(s->src_rgb[u][i]);
            t->src_alpha[i] = (uint8_t)comb_src_of(s->src_alpha[u][i]);
            t->op_rgb[i] = (uint8_t)comb_op_of(s->operand_rgb[u][i]);
            t->op_alpha[i] = (uint8_t)comb_op_of(s->operand_alpha[u][i]);
        }
        t->rgb_scale = s->rgb_scale[u];
        t->alpha_scale = s->alpha_scale[u];
        t->min = (uint8_t)min_of(x->min);
        t->mag = x->mag == GL_NEAREST ? 0 : 1;
        t->wrap[0] = (uint8_t)wrap_of(x->wrap_s);
        t->wrap[1] = (uint8_t)(dims == 1 ? 1 : wrap_of(x->wrap_t));
        t->wrap[2] = (uint8_t)wrap_of(x->wrap_r);
        memcpy(t->env_color, s->env_color[u], 16);
    }
}

/* Colour index mode's writemask, the bits of the index (the frame's 8)
 * written where they are not all. */
static void index_mask(r3d_glstate *g, GLuint mask)
{
    g->index_mask = (uint8_t)mask;
    g->index_masked = (mask & 0xFF) != 0xFF && (mask & 0xFF) != 0;
}

const r3d_glstate *bbgl_gpu_state(void)
{
    bbgl_ctx *c = CTX;
    r3d_glstate *g = &c->gpu;
    if (c->gpu_dirty) {
        bbgl_server *s = &c->s;
        memset(g, 0, sizeof *g);
        g->vx = s->viewport[0], g->vy = s->viewport[1], g->vw = s->viewport[2], g->vh = s->viewport[3];
        g->near = s->depth_near, g->far = s->depth_far;
        g->scissor = s->e.scissor_test;
        g->sx = s->scissor[0], g->sy = s->scissor[1], g->sw = s->scissor[2], g->sh = s->scissor[3];
        g->mode = R3D_GL_DRAW;
        g->depth_test = s->e.depth_test && c->depth_bits > 0;
        g->depth_func = (uint8_t)(s->depth_func - GL_NEVER);
        g->depth_write = s->depth_mask;
        g->stencil_test = s->e.stencil_test && c->stencil_bits > 0;
        g->stencil_func = (uint8_t)(s->stencil_func - GL_NEVER);
        g->stencil_ref = (uint8_t)(s->stencil_ref < 0 ? 0 : s->stencil_ref > 255 ? 255 : s->stencil_ref);
        g->stencil_mask = (uint8_t)s->stencil_mask;
        g->stencil_write = (uint8_t)s->stencil_writemask;
        g->stencil_ops[0] = (uint8_t)stencil_op(s->stencil_fail);
        g->stencil_ops[1] = (uint8_t)stencil_op(s->stencil_zfail);
        g->stencil_ops[2] = (uint8_t)stencil_op(s->stencil_zpass);
        g->blend = s->e.blend && s->blend_eq != GL_LOGIC_OP;
        g->blend_src = (uint16_t)s->blend_src;
        g->blend_dst = (uint16_t)s->blend_dst;
        g->blend_eq = (uint16_t)s->blend_eq;
        memcpy(g->blend_color, s->blend_color, 16);
        bool draws = s->draw_buffer != GL_NONE;
        g->color_mask = (uint8_t)(draws ? (s->color_mask[0] | s->color_mask[1] << 1 | s->color_mask[2] << 2 |
                                           s->color_mask[3] << 3)
                                        : 0);
        g->alpha_func = s->e.alpha_test ? (uint8_t)(s->alpha_func - GL_NEVER + 1) : 0;
        g->alpha_ref = s->alpha_ref;
        g->cull = !s->e.cull_face ? 0 : s->cull_mode == GL_FRONT ? 1 : s->cull_mode == GL_BACK ? 2 : 3;
        g->front_ccw = s->front_face == GL_CCW;
        g->two_side = s->e.lighting && s->two_side;
        g->color_sum = s->e.lighting && s->color_control == GL_SEPARATE_SPECULAR_COLOR;
        g->fog = !s->e.fog ? 0 : s->fog_mode == GL_LINEAR ? 1 : s->fog_mode == GL_EXP ? 2 : 3;
        memcpy(g->fog_color, s->fog_color, 16);
        g->fog_start = s->fog_start, g->fog_end = s->fog_end, g->fog_density = s->fog_density;
        int clips = 0;
        for (int p = 0; p < CLIPS; p++)
            clips += s->e.clip[p];
        g->clips = (uint8_t)clips;
        g->point_size = s->point_size;
        g->offset_factor = s->offset_factor;
        g->offset_units = s->offset_units;
        memcpy(g->stipple_bits, s->poly_stipple, sizeof g->stipple_bits);
        if (c->index_mode) {
            /* Indexes aren't blended, alpha tested or fogged here (fog is
             * the vertices'); the index mask's low 8 bits are the frame's. */
            g->blend = 0;
            g->alpha_func = 0;
            g->color_sum = 0;
            g->fog = 0;
            g->color_mask = (uint8_t)(draws && (s->index_mask & 0xFF) ? 0xF : 0);
            index_mask(g, s->index_mask);
        }
        /* A logical operation (GL_COLOR_LOGIC_OP, or GL_LOGIC_OP as the
         * blend equation; GL_INDEX_LOGIC_OP in colour index mode) instead
         * of blending; GL_COPY is the fragment as it is. */
        bool logic = c->index_mode ? s->e.index_logic_op
                                   : s->e.color_logic_op || (s->e.blend && s->blend_eq == GL_LOGIC_OP);
        if (logic) {
            g->blend = 0;
            if (s->logic_op != GL_COPY)
                g->logic_op = (uint8_t)(s->logic_op - GL_CLEAR + 1);
        }
        c->gpu_dirty = false;
    }
    units_state(g);
    return g;
}

/* The state for a draw of `primitive`: its own offset, stipple, smoothing. */
static void draw(int primitive, const r3d_glvertex *v, int count, bool from_polygon)
{
    bbgl_ctx *c = CTX;
    if (count <= 0 || !c->frame)
        return;
    r3d_glstate g = *bbgl_gpu_state();
    bbgl_enables *e = &c->s.e;
    bool poly = primitive == R3D_TRIANGLES;
    g.offset = poly ? e->offset_fill : primitive == R3D_LINES ? (from_polygon && e->offset_line)
                                                              : (from_polygon && e->offset_point);
    if (!g.offset)
        g.offset_factor = g.offset_units = 0;
    g.stipple = poly && e->polygon_stipple;
    if (!g.stipple)
        memset(g.stipple_bits, 0, sizeof g.stipple_bits);
    g.point_smooth = primitive == R3D_POINTS && e->point_smooth;
    if (!poly) {
        g.cull = 0;
        g.two_side = 0;
    }
    if (primitive != R3D_POINTS)
        g.point_size = 1;
    r3d_gl_draw(c->frame, &g, primitive, v, count);
}

void bbgl_flush_gpu(void) {}

/* ---------------------------------------------------------------------- */
/* Clipping on the CPU (selection, feedback, the lines and points paths) */

enum { CV_FLOATS = sizeof(r3d_glvertex) / sizeof(float) };

static void lerp_vertex(const r3d_glvertex *a, const r3d_glvertex *b, float t, r3d_glvertex *out)
{
    const float *pa = (const float *)a, *pb = (const float *)b;
    float *po = (float *)out;
    for (int i = 0; i < CV_FLOATS; i++)
        po[i] = pa[i] + (pb[i] - pa[i]) * t;
}

/* Distance to plane p (inside >= 0): the six of the view volume, then the
 * user's. */
static float plane_dist(const r3d_glvertex *v, int p)
{
    const float *c = v->pos;
    switch (p) {
    case 0: return c[3] + c[0];
    case 1: return c[3] - c[0];
    case 2: return c[3] + c[1];
    case 3: return c[3] - c[1];
    case 4: return c[3] + c[2];
    case 5: return c[3] - c[2];
    default: return v->clip[p - 6];
    }
}

static int planes(void) { return 6 + CTX->gpu.clips; }

enum { MAX_CLIP_VERTS = 64 };

/* A polygon clipped (in place, n vertices at most MAX_CLIP_VERTS); its
 * edge flags clipped with it (an edge's part keeps its flag; the edges
 * the clipping makes aren't drawn). */
static int clip_polygon(r3d_glvertex *v, bool *edge, int n)
{
    r3d_glvertex tmp[MAX_CLIP_VERTS];
    bool tedge[MAX_CLIP_VERTS];
    bbgl_gpu_state();
    for (int p = 0; p < planes() && n > 0; p++) {
        int m = 0;
        for (int i = 0; i < n && m < MAX_CLIP_VERTS - 1; i++) {
            const r3d_glvertex *a = &v[i], *b = &v[(i + 1) % n];
            float da = plane_dist(a, p), db = plane_dist(b, p);
            if (da >= 0) {
                tmp[m] = *a;
                tedge[m++] = edge[i];
            }
            if ((da >= 0) != (db >= 0)) {
                float t = da / (da - db);
                lerp_vertex(a, b, t, &tmp[m]);
                tedge[m++] = da >= 0 ? false : edge[i];
            }
        }
        memcpy(v, tmp, (size_t)m * sizeof *v);
        memcpy(edge, tedge, (size_t)m * sizeof *edge);
        n = m;
    }
    return n;
}

static bool clip_line(r3d_glvertex *a, r3d_glvertex *b)
{
    bbgl_gpu_state();
    for (int p = 0; p < planes(); p++) {
        float da = plane_dist(a, p), db = plane_dist(b, p);
        if (da < 0 && db < 0)
            return false;
        if (da < 0)
            lerp_vertex(a, b, da / (da - db), a);
        else if (db < 0)
            lerp_vertex(a, b, da / (da - db), b);
    }
    return true;
}

static bool point_inside(const r3d_glvertex *v)
{
    bbgl_gpu_state();
    for (int p = 0; p < planes(); p++)
        if (plane_dist(v, p) < 0)
            return false;
    return true;
}

/* Window coordinates (OpenGL's: from the bottom left, z by the depth range). */
static void window_of(const r3d_glvertex *v, float out[3])
{
    bbgl_server *s = &CTX->s;
    float w = v->pos[3] != 0 ? v->pos[3] : 1;
    float x = v->pos[0] / w, y = v->pos[1] / w, z = v->pos[2] / w;
    out[0] = (x + 1) * (float)s->viewport[2] / 2 + (float)s->viewport[0];
    out[1] = (y + 1) * (float)s->viewport[3] / 2 + (float)s->viewport[1];
    out[2] = (z + 1) / 2 * (s->depth_far - s->depth_near) + s->depth_near;
}

/* A clip-space vertex at window (x, y, z), w = 1, for the draws made in
 * window space (wide lines): its other values as v's. */
static void from_window(const r3d_glvertex *v, float x, float y, float z, r3d_glvertex *out)
{
    bbgl_server *s = &CTX->s;
    *out = *v;
    out->pos[0] = s->viewport[2] ? (x - (float)s->viewport[0]) * 2 / (float)s->viewport[2] - 1 : 0;
    out->pos[1] = s->viewport[3] ? (y - (float)s->viewport[1]) * 2 / (float)s->viewport[3] - 1 : 0;
    float range = s->depth_far - s->depth_near;
    out->pos[2] = range != 0 ? (z - s->depth_near) / range * 2 - 1 : 0;
    out->pos[3] = 1;
    for (int k = 0; k < CLIPS; k++)
        out->clip[k] = 1;
}

/* ---------------------------------------------------------------------- */
/* Selection and feedback */

void bbgl_select_hit(float zmin, float zmax)
{
    bbgl_ctx *c = CTX;
    if (!c->hit) {
        c->hit = true;
        c->hit_min = zmin;
        c->hit_max = zmax;
    } else {
        if (zmin < c->hit_min)
            c->hit_min = zmin;
        if (zmax > c->hit_max)
            c->hit_max = zmax;
    }
}

static void select_put(GLuint v)
{
    bbgl_ctx *c = CTX;
    if (c->select_pos < c->select_size)
        c->select_buf[c->select_pos++] = v;
    else
        c->select_overflow = true;
}

/* The hit so far written: names, the depths (0 to 2^32 - 1), the names. */
void bbgl_write_hit(void)
{
    bbgl_ctx *c = CTX;
    if (c->render_mode != GL_SELECT || !c->hit)
        return;
    select_put((GLuint)c->nnames);
    select_put((GLuint)(clampf(c->hit_min, 0, 1) * 4294967295.0));
    select_put((GLuint)(clampf(c->hit_max, 0, 1) * 4294967295.0));
    for (int i = 0; i < c->nnames; i++)
        select_put(c->names[i]);
    c->hits++;
    c->hit = false;
}

void bbgl_feedback_token(float v)
{
    bbgl_ctx *c = CTX;
    if (c->fb_pos < c->fb_size)
        c->fb_buf[c->fb_pos++] = v;
    else
        c->fb_overflow = true;
}

void bbgl_feedback_vertex(const r3d_glvertex *v, int width, int height)
{
    (void)width, (void)height;
    float w[3];
    window_of(v, w);
    GLenum t = CTX->fb_type;
    bbgl_feedback_token(w[0]);
    bbgl_feedback_token(w[1]);
    if (t != GL_2D)
        bbgl_feedback_token(w[2]);
    if (t == GL_4D_COLOR_TEXTURE)
        bbgl_feedback_token(v->pos[3] != 0 ? 1 / v->pos[3] : 1);
    if (t == GL_3D_COLOR || t == GL_3D_COLOR_TEXTURE || t == GL_4D_COLOR_TEXTURE)
        for (int i = 0; i < 4; i++)
            bbgl_feedback_token(v->col[i]);
    if (t == GL_3D_COLOR_TEXTURE || t == GL_4D_COLOR_TEXTURE)
        for (int i = 0; i < 4; i++)
            bbgl_feedback_token(v->tex[0][i]);
}

/* ---------------------------------------------------------------------- */
/* Primitives on the CPU */

static bool front_facing(const r3d_glvertex *v, int n)
{
    float area = 0, a[3], b[3];
    for (int i = 0; i < n; i++) {
        window_of(&v[i], a);
        window_of(&v[(i + 1) % n], b);
        area += a[0] * b[1] - b[0] * a[1];
    }
    return CTX->s.front_face == GL_CCW ? area > 0 : area < 0;
}

static void set_colors(r3d_glvertex *v, int n, bool back)
{
    if (!back)
        return;
    for (int i = 0; i < n; i++) {
        memcpy(v[i].col, v[i].bcol, 16);
        memcpy(v[i].spec, v[i].bspec, 12);
    }
}

static void line_out(r3d_glvertex a, r3d_glvertex b, bool from_polygon);
static void point_out(r3d_glvertex v, bool from_polygon);

/* A polygon by the CPU: selection, feedback, or drawn as lines or points. */
static void polygon_cpu(const bbgl_vert *src, int n, bool strip_edges)
{
    bbgl_ctx *c = CTX;
    if (n < 3 || n > MAX_CLIP_VERTS / 2)
        return;
    r3d_glvertex v[MAX_CLIP_VERTS];
    bool edge[MAX_CLIP_VERTS];
    for (int i = 0; i < n; i++) {
        v[i] = src[i].v;
        edge[i] = strip_edges || src[i].edge;
    }
    int m = clip_polygon(v, edge, n);
    if (m < 3)
        return;
    bool front = front_facing(v, m);
    bbgl_server *s = &c->s;
    if (s->e.cull_face && (s->cull_mode == GL_FRONT_AND_BACK || (front ? s->cull_mode == GL_FRONT
                                                                       : s->cull_mode == GL_BACK)))
        return;
    set_colors(v, m, !front && s->e.lighting && s->two_side);
    if (c->render_mode == GL_SELECT) {
        float w[3], lo = 1, hi = 0;
        for (int i = 0; i < m; i++) {
            window_of(&v[i], w);
            lo = w[2] < lo ? w[2] : lo;
            hi = w[2] > hi ? w[2] : hi;
        }
        bbgl_select_hit(lo, hi);
        return;
    }
    GLenum mode = s->poly_mode[front ? 0 : 1];
    if (c->render_mode == GL_FEEDBACK) {
        if (mode == GL_FILL) {
            bbgl_feedback_token(GL_POLYGON_TOKEN);
            bbgl_feedback_token((float)m);
            for (int i = 0; i < m; i++)
                bbgl_feedback_vertex(&v[i], c->width, c->height);
        } else {
            for (int i = 0; i < m; i++) {
                if (mode == GL_LINE && edge[i]) {
                    bbgl_feedback_token(GL_LINE_TOKEN);
                    bbgl_feedback_vertex(&v[i], c->width, c->height);
                    bbgl_feedback_vertex(&v[(i + 1) % m], c->width, c->height);
                } else if (mode == GL_POINT && edge[i]) {
                    bbgl_feedback_token(GL_POINT_TOKEN);
                    bbgl_feedback_vertex(&v[i], c->width, c->height);
                }
            }
        }
        return;
    }
    if (mode == GL_FILL) { /* (one face filled, the other not) */
        r3d_glvertex tri[3 * (MAX_CLIP_VERTS - 2)];
        int k = 0;
        for (int i = 1; i + 1 < m; i++) {
            tri[k++] = v[0];
            tri[k++] = v[i];
            tri[k++] = v[i + 1];
        }
        draw(R3D_TRIANGLES, tri, k, true);
    } else if (mode == GL_LINE) {
        for (int i = 0; i < m; i++)
            if (edge[i])
                line_out(v[i], v[(i + 1) % m], true);
    } else {
        for (int i = 0; i < m; i++)
            if (edge[i])
                point_out(v[i], true);
    }
}

/* A line: drawn by the GPU (one pixel wide, unstippled), else here: wide
 * as OpenGL's are (x-major ones width pixels tall), stippled by its
 * pattern along the major axis. */
BB_HOST static int stipple_count; /* the line stipple's position (reset by glBegin) */

static void line_out(r3d_glvertex a, r3d_glvertex b, bool from_polygon)
{
    bbgl_ctx *c = CTX;
    bbgl_server *s = &c->s;
    if (c->render_mode != GL_RENDER) {
        if (!clip_line(&a, &b))
            return;
        if (c->render_mode == GL_SELECT) {
            float wa[3], wb[3];
            window_of(&a, wa);
            window_of(&b, wb);
            bbgl_select_hit(wa[2] < wb[2] ? wa[2] : wb[2], wa[2] > wb[2] ? wa[2] : wb[2]);
        } else {
            bbgl_feedback_token(stipple_count == 0 ? GL_LINE_RESET_TOKEN : GL_LINE_TOKEN);
            bbgl_feedback_vertex(&a, c->width, c->height);
            bbgl_feedback_vertex(&b, c->width, c->height);
            stipple_count = 1;
        }
        return;
    }
    bool wide = s->line_width > 1.5f, stipple = s->e.line_stipple && s->stipple_pattern != 0xFFFF;
    if (!wide && !stipple) {
        r3d_glvertex l[2] = { a, b };
        draw(R3D_LINES, l, 2, from_polygon);
        return;
    }
    if (!clip_line(&a, &b))
        return;
    float wa[3], wb[3];
    window_of(&a, wa);
    window_of(&b, wb);
    float dx = wb[0] - wa[0], dy = wb[1] - wa[1];
    bool xmajor = fabsf(dx) >= fabsf(dy);
    float len = xmajor ? fabsf(dx) : fabsf(dy);
    int steps = (int)ceilf(len);
    if (steps < 1)
        steps = 1;
    float hw = (wide ? s->line_width : 1) / 2;
    r3d_glvertex quads[6 * 64];
    int nq = 0;
    /* runs of the pattern's on pixels, as segments */
    int i = 0;
    while (i < steps) {
        int bit = (stipple_count / s->stipple_factor) & 15;
        bool on = !stipple || (s->stipple_pattern >> bit) & 1;
        int j = i;
        while (j < steps) {
            int bt = (stipple_count / s->stipple_factor) & 15;
            bool o = !stipple || (s->stipple_pattern >> bt) & 1;
            if (o != on)
                break;
            stipple_count++;
            j++;
        }
        if (on) {
            float t0 = (float)i / (float)steps, t1 = (float)j / (float)steps;
            r3d_glvertex va, vb;
            lerp_vertex(&a, &b, t0, &va);
            lerp_vertex(&a, &b, t1, &vb);
            float pa[3] = { wa[0] + dx * t0, wa[1] + dy * t0, wa[2] + (wb[2] - wa[2]) * t0 };
            float pb[3] = { wa[0] + dx * t1, wa[1] + dy * t1, wa[2] + (wb[2] - wa[2]) * t1 };
            float ox = xmajor ? 0 : hw, oy = xmajor ? hw : 0;
            r3d_glvertex q[4];
            from_window(&va, pa[0] - ox, pa[1] - oy, pa[2], &q[0]);
            from_window(&va, pa[0] + ox, pa[1] + oy, pa[2], &q[1]);
            from_window(&vb, pb[0] + ox, pb[1] + oy, pb[2], &q[2]);
            from_window(&vb, pb[0] - ox, pb[1] - oy, pb[2], &q[3]);
            if (nq + 6 > 6 * 64) {
                draw(R3D_TRIANGLES, quads, nq, true);
                nq = 0;
            }
            quads[nq++] = q[0], quads[nq++] = q[1], quads[nq++] = q[2];
            quads[nq++] = q[0], quads[nq++] = q[2], quads[nq++] = q[3];
        }
        i = j;
    }
    if (nq) {
        /* as a line: no culling, stipple or two sides */
        r3d_glstate g = *bbgl_gpu_state();
        g.cull = 0;
        g.two_side = 0;
        g.stipple = 0;
        memset(g.stipple_bits, 0, sizeof g.stipple_bits);
        g.offset = from_polygon && s->e.offset_line;
        if (!g.offset)
            g.offset_factor = g.offset_units = 0;
        g.point_size = 1;
        g.clips = 0;
        r3d_gl_draw(c->frame, &g, R3D_TRIANGLES, quads, nq);
    }
}

static void point_out(r3d_glvertex v, bool from_polygon)
{
    bbgl_ctx *c = CTX;
    if (c->render_mode != GL_RENDER) {
        if (!point_inside(&v))
            return;
        if (c->render_mode == GL_SELECT) {
            float w[3];
            window_of(&v, w);
            bbgl_select_hit(w[2], w[2]);
        } else {
            bbgl_feedback_token(GL_POINT_TOKEN);
            bbgl_feedback_vertex(&v, c->width, c->height);
        }
        return;
    }
    draw(R3D_POINTS, &v, 1, from_polygon);
}

/* ---------------------------------------------------------------------- */
/* glBegin and glEnd */

void bbgl_Begin(GLenum mode)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (mode > GL_POLYGON) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    c->in_begin = true;
    c->prim = mode;
    c->nverts = 0;
    stipple_count = 0;
}

/* Flat shading: each vertex of a primitive gets its provoking vertex's
 * colours. */
static void flat(r3d_glvertex *v, int n, const r3d_glvertex *p)
{
    for (int i = 0; i < n; i++) {
        memcpy(v[i].col, p->col, 16);
        memcpy(v[i].bcol, p->bcol, 16);
        memcpy(v[i].spec, p->spec, 12);
        memcpy(v[i].bspec, p->bspec, 12);
    }
}

/* A buffer of triangles' vertices for the GPU, drawn in batches. */
BB_HOST static r3d_glvertex *out_buf;
BB_HOST static int out_n, out_cap;
BB_HOST static int out_kind;

static void out_flush(void)
{
    if (out_n)
        draw(out_kind, out_buf, out_n, false);
    out_n = 0;
}

static void out_put(int kind, const r3d_glvertex *v)
{
    if (kind != out_kind)
        out_flush();
    out_kind = kind;
    if (out_n == out_cap) {
        int cap = out_cap ? out_cap * 2 : 768;
        r3d_glvertex *n = bb_host_realloc(out_buf, (size_t)cap * sizeof *n);
        if (!n)
            return;
        out_buf = n;
        out_cap = cap;
    }
    out_buf[out_n++] = *v;
}

static void tri_gpu(const bbgl_vert *a, const bbgl_vert *b, const bbgl_vert *c, const bbgl_vert *provoke)
{
    r3d_glvertex t[3] = { a->v, b->v, c->v };
    if (CTX->s.shade_model == GL_FLAT)
        flat(t, 3, &provoke->v);
    for (int i = 0; i < 3; i++)
        out_put(R3D_TRIANGLES, &t[i]);
}

/* Whether polygons go by the CPU: a mode not fill, selection, feedback. */
static bool polygons_cpu(void)
{
    bbgl_ctx *c = CTX;
    return c->render_mode != GL_RENDER || c->s.poly_mode[0] != GL_FILL || c->s.poly_mode[1] != GL_FILL;
}

static void out_flush(void);

static void polygon(const bbgl_vert *v, int n, bool strip_edges, const bbgl_vert *provoke)
{
    if (polygons_cpu()) {
        out_flush();
        bbgl_vert tmp[MAX_CLIP_VERTS / 2];
        if (n > MAX_CLIP_VERTS / 2)
            n = MAX_CLIP_VERTS / 2;
        memcpy(tmp, v, (size_t)n * sizeof *v);
        if (CTX->s.shade_model == GL_FLAT)
            for (int i = 0; i < n; i++)
                flat(&tmp[i].v, 1, &provoke->v);
        polygon_cpu(tmp, n, strip_edges);
        return;
    }
    for (int i = 1; i + 1 < n; i++)
        tri_gpu(&v[0], &v[i], &v[i + 1], provoke);
}

static void line(const bbgl_vert *a, const bbgl_vert *b)
{
    r3d_glvertex x = a->v, y = b->v;
    if (CTX->s.shade_model == GL_FLAT)
        flat(&x, 1, &b->v);
    bbgl_server *s = &CTX->s;
    if (CTX->render_mode == GL_RENDER && s->line_width <= 1.5f && !(s->e.line_stipple && s->stipple_pattern != 0xFFFF)) {
        out_put(R3D_LINES, &x);
        out_put(R3D_LINES, &y);
        return;
    }
    out_flush();
    line_out(x, y, false);
}

void bbgl_End(void)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (!c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    c->in_begin = false;
    const bbgl_vert *v = c->verts;
    int n = c->nverts;
    out_n = 0;
    switch (c->prim) {
    case GL_POINTS:
        for (int i = 0; i < n; i++) {
            if (c->render_mode == GL_RENDER)
                out_put(R3D_POINTS, &v[i].v);
            else
                point_out(v[i].v, false);
        }
        break;
    case GL_LINES:
        for (int i = 0; i + 1 < n; i += 2)
            line(&v[i], &v[i + 1]);
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        for (int i = 0; i + 1 < n; i++)
            line(&v[i], &v[i + 1]);
        if (c->prim == GL_LINE_LOOP && n > 2)
            line(&v[n - 1], &v[0]);
        break;
    case GL_TRIANGLES:
        for (int i = 0; i + 2 < n; i += 3)
            polygon(&v[i], 3, false, &v[i + 2]);
        break;
    case GL_TRIANGLE_STRIP:
        for (int i = 0; i + 2 < n; i++) {
            bbgl_vert t[3] = { v[i], v[i + 1], v[i + 2] };
            if (i & 1) {
                t[0] = v[i + 1];
                t[1] = v[i];
            }
            polygon(t, 3, true, &v[i + 2]);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (int i = 1; i + 1 < n; i++) {
            bbgl_vert t[3] = { v[0], v[i], v[i + 1] };
            polygon(t, 3, true, &v[i + 1]);
        }
        break;
    case GL_QUADS:
        for (int i = 0; i + 3 < n; i += 4)
            polygon(&v[i], 4, false, &v[i + 3]);
        break;
    case GL_QUAD_STRIP:
        for (int i = 0; i + 3 < n; i += 2) {
            bbgl_vert q[4] = { v[i], v[i + 1], v[i + 3], v[i + 2] };
            polygon(q, 4, true, &v[i + 3]);
        }
        break;
    case GL_POLYGON:
        if (n >= 3) {
            if (polygons_cpu() && n > MAX_CLIP_VERTS / 2) {
                for (int i = 1; i + 1 < n; i++) { /* too many to clip whole: as a fan */
                    bbgl_vert t[3] = { v[0], v[i], v[i + 1] };
                    t[0].edge = i == 1 && v[0].edge;
                    t[2].edge = i + 2 == n && v[i + 1].edge;
                    polygon(t, 3, false, &v[0]);
                }
            } else {
                polygon(v, n, false, &v[0]);
            }
        }
        break;
    }
    out_flush();
    c->nverts = 0;
}

void bbgl_Rectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2)
{
    if (LISTED())
        return;
    bbgl_Begin(GL_POLYGON);
    bbgl_vertex4(x1, y1, 0, 1);
    bbgl_vertex4(x2, y1, 0, 1);
    bbgl_vertex4(x2, y2, 0, 1);
    bbgl_vertex4(x1, y2, 0, 1);
    bbgl_End();
}
void bbgl_Rectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2) { bbgl_Rectf((float)x1, (float)y1, (float)x2, (float)y2); }
void bbgl_Recti(GLint x1, GLint y1, GLint x2, GLint y2) { bbgl_Rectf((float)x1, (float)y1, (float)x2, (float)y2); }
void bbgl_Rects(GLshort x1, GLshort y1, GLshort x2, GLshort y2) { bbgl_Rectf((float)x1, (float)y1, (float)x2, (float)y2); }
void bbgl_Rectdv(const GLdouble *a, const GLdouble *b) { bbgl_Rectd(a[0], a[1], b[0], b[1]); }
void bbgl_Rectfv(const GLfloat *a, const GLfloat *b) { bbgl_Rectf(a[0], a[1], b[0], b[1]); }
void bbgl_Rectiv(const GLint *a, const GLint *b) { bbgl_Recti(a[0], a[1], b[0], b[1]); }
void bbgl_Rectsv(const GLshort *a, const GLshort *b) { bbgl_Rects(a[0], a[1], b[0], b[1]); }

/* ---------------------------------------------------------------------- */
/* Clearing */

void bbgl_Clear(GLbitfield mask)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (mask & ~(GLbitfield)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | GL_ACCUM_BUFFER_BIT)) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (c->render_mode != GL_RENDER || !c->frame)
        return;
    bbgl_server *s = &c->s;
    r3d_glstate g;
    memset(&g, 0, sizeof g);
    g.mode = R3D_GL_CLEAR;
    g.vx = 0, g.vy = 0, g.vw = c->width, g.vh = c->height;
    g.near = 0, g.far = 1;
    g.scissor = s->e.scissor_test;
    g.sx = s->scissor[0], g.sy = s->scissor[1], g.sw = s->scissor[2], g.sh = s->scissor[3];
    bool color = (mask & GL_COLOR_BUFFER_BIT) && s->draw_buffer != GL_NONE;
    g.color_mask = (uint8_t)(!color ? 0
                             : c->index_mode ? ((s->index_mask & 0xFF) ? 0xF : 0)
                                             : (s->color_mask[0] | s->color_mask[1] << 1 | s->color_mask[2] << 2 |
                                                s->color_mask[3] << 3));
    bool depth = (mask & GL_DEPTH_BUFFER_BIT) && c->depth_bits > 0 && s->depth_mask;
    g.depth_test = depth;
    g.depth_func = GL_ALWAYS - GL_NEVER;
    g.depth_write = depth;
    bool stencil = (mask & GL_STENCIL_BUFFER_BIT) && c->stencil_bits > 0 && (s->stencil_writemask & 0xFF);
    g.stencil_test = stencil;
    g.stencil_func = GL_ALWAYS - GL_NEVER;
    g.stencil_ops[0] = g.stencil_ops[1] = g.stencil_ops[2] = 2;
    g.stencil_ref = (uint8_t)s->clear_stencil;
    g.stencil_mask = 0xFF;
    g.stencil_write = (uint8_t)s->stencil_writemask;
    g.point_size = 1;
    if (c->index_mode && color)
        index_mask(&g, s->index_mask);
    if (mask & GL_ACCUM_BUFFER_BIT)
        bbgl_accum_clear();
    if (!g.color_mask && !depth && !stencil)
        return;
    float z = s->clear_depth * 2 - 1;
    r3d_glvertex q[6];
    static const float xs[6] = { -1, 1, 1, -1, 1, -1 }, ys[6] = { -1, -1, 1, -1, 1, 1 };
    for (int i = 0; i < 6; i++) {
        memset(&q[i], 0, sizeof q[i]);
        q[i].pos[0] = xs[i], q[i].pos[1] = ys[i], q[i].pos[2] = z, q[i].pos[3] = 1;
        if (c->index_mode) {
            bbgl_index_color(s->clear_index, q[i].col);
            memcpy(q[i].bcol, q[i].col, 16);
        } else {
            memcpy(q[i].col, s->clear_color, 16);
            memcpy(q[i].bcol, s->clear_color, 16);
        }
        for (int k = 0; k < CLIPS; k++)
            q[i].clip[k] = 1;
    }
    r3d_gl_draw(c->frame, &g, R3D_TRIANGLES, q, 6);
}

/* ---------------------------------------------------------------------- */
/* The raster position */

void bbgl_raster_pos4(float x, float y, float z, float w)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    bbgl_curvals *cur = &c->s.cur;
    float obj[4] = { x, y, z, w };
    r3d_glvertex v;
    make_vertex(obj, &v);
    if (!point_inside(&v)) {
        cur->rvalid = false;
        return;
    }
    cur->rvalid = true;
    float win[3];
    window_of(&v, win);
    cur->rpos[0] = win[0], cur->rpos[1] = win[1], cur->rpos[2] = win[2];
    cur->rpos[3] = v.pos[3] != 0 ? v.pos[3] : 1;
    cur->rdist = v.spec[3];
    memcpy(cur->rcolor, v.col, 16);
    for (int u = 0; u < UNITS; u++)
        memcpy(cur->rtex[u], v.tex[u], 16);
    cur->rindex = cur->index;
    if (c->render_mode == GL_SELECT)
        bbgl_select_hit(win[2], win[2]);
}

void bbgl_RasterPos2d(GLdouble x, GLdouble y) { bbgl_raster_pos4((float)x, (float)y, 0, 1); }
void bbgl_RasterPos2f(GLfloat x, GLfloat y) { bbgl_raster_pos4(x, y, 0, 1); }
void bbgl_RasterPos2i(GLint x, GLint y) { bbgl_raster_pos4((float)x, (float)y, 0, 1); }
void bbgl_RasterPos2s(GLshort x, GLshort y) { bbgl_raster_pos4((float)x, (float)y, 0, 1); }
void bbgl_RasterPos3d(GLdouble x, GLdouble y, GLdouble z) { bbgl_raster_pos4((float)x, (float)y, (float)z, 1); }
void bbgl_RasterPos3f(GLfloat x, GLfloat y, GLfloat z) { bbgl_raster_pos4(x, y, z, 1); }
void bbgl_RasterPos3i(GLint x, GLint y, GLint z) { bbgl_raster_pos4((float)x, (float)y, (float)z, 1); }
void bbgl_RasterPos3s(GLshort x, GLshort y, GLshort z) { bbgl_raster_pos4((float)x, (float)y, (float)z, 1); }
void bbgl_RasterPos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w)
{
    bbgl_raster_pos4((float)x, (float)y, (float)z, (float)w);
}
void bbgl_RasterPos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { bbgl_raster_pos4(x, y, z, w); }
void bbgl_RasterPos4i(GLint x, GLint y, GLint z, GLint w) { bbgl_raster_pos4((float)x, (float)y, (float)z, (float)w); }
void bbgl_RasterPos4s(GLshort x, GLshort y, GLshort z, GLshort w)
{
    bbgl_raster_pos4((float)x, (float)y, (float)z, (float)w);
}
void bbgl_RasterPos2dv(const GLdouble *v) { bbgl_RasterPos2d(v[0], v[1]); }
void bbgl_RasterPos2fv(const GLfloat *v) { bbgl_RasterPos2f(v[0], v[1]); }
void bbgl_RasterPos2iv(const GLint *v) { bbgl_RasterPos2i(v[0], v[1]); }
void bbgl_RasterPos2sv(const GLshort *v) { bbgl_RasterPos2s(v[0], v[1]); }
void bbgl_RasterPos3dv(const GLdouble *v) { bbgl_RasterPos3d(v[0], v[1], v[2]); }
void bbgl_RasterPos3fv(const GLfloat *v) { bbgl_RasterPos3f(v[0], v[1], v[2]); }
void bbgl_RasterPos3iv(const GLint *v) { bbgl_RasterPos3i(v[0], v[1], v[2]); }
void bbgl_RasterPos3sv(const GLshort *v) { bbgl_RasterPos3s(v[0], v[1], v[2]); }
void bbgl_RasterPos4dv(const GLdouble *v) { bbgl_RasterPos4d(v[0], v[1], v[2], v[3]); }
void bbgl_RasterPos4fv(const GLfloat *v) { bbgl_RasterPos4f(v[0], v[1], v[2], v[3]); }
void bbgl_RasterPos4iv(const GLint *v) { bbgl_RasterPos4i(v[0], v[1], v[2], v[3]); }
void bbgl_RasterPos4sv(const GLshort *v) { bbgl_RasterPos4s(v[0], v[1], v[2], v[3]); }

/* ARB_window_pos: the raster position in window coordinates, valid, the
 * current colour and texture coordinates, distance 0. */
static void window_pos(float x, float y, float z)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    bbgl_curvals *cur = &c->s.cur;
    cur->rvalid = true;
    cur->rpos[0] = x, cur->rpos[1] = y;
    cur->rpos[2] = c->s.depth_near + clampf(z, 0, 1) * (c->s.depth_far - c->s.depth_near);
    cur->rpos[3] = 1;
    cur->rdist = 0;
    memcpy(cur->rcolor, cur->color, 16);
    for (int u = 0; u < UNITS; u++)
        memcpy(cur->rtex[u], cur->tex[u], 16);
    cur->rindex = cur->index;
}
void bbgl_WindowPos2i(GLint x, GLint y) { window_pos((float)x, (float)y, 0); }
void bbgl_WindowPos3d(GLdouble x, GLdouble y, GLdouble z) { window_pos((float)x, (float)y, (float)z); }

/* ---------------------------------------------------------------------- */
/* Window-space rectangles: pixels and bitmaps */

void bbgl_draw_window_rect(int mode, int texture, float x0, float y0, float x1, float y1, float z, const float color[4],
                           float s0, float t0, float s1, float t1)
{
    bbgl_ctx *c = CTX;
    if (!c->frame)
        return;
    r3d_glstate g = *bbgl_gpu_state();
    g.mode = (uint8_t)mode;
    g.vx = 0, g.vy = 0, g.vw = c->width, g.vh = c->height;
    g.near = 0, g.far = 1;
    g.cull = 0;
    g.two_side = 0;
    g.color_sum = 0;
    g.stipple = 0;
    memset(g.stipple_bits, 0, sizeof g.stipple_bits);
    g.offset = 0;
    g.offset_factor = g.offset_units = 0;
    g.point_size = 1;
    g.clips = 0;
    memset(g.unit, 0, sizeof g.unit);
    g.unit[0].texture = texture;
    g.unit[0].dims = 2;
    g.unit[0].base = R3D_GL_RGBA;
    g.unit[0].wrap[0] = g.unit[0].wrap[1] = g.unit[0].wrap[2] = 1;
    float W = (float)c->width, H = (float)c->height;
    float zn = z * 2 - 1;
    float xs[4] = { x0, x1, x1, x0 }, ys[4] = { y0, y0, y1, y1 };
    float ss[4] = { s0, s1, s1, s0 }, ts[4] = { t0, t0, t1, t1 };
    r3d_glvertex q[4];
    for (int i = 0; i < 4; i++) {
        memset(&q[i], 0, sizeof q[i]);
        q[i].pos[0] = xs[i] * 2 / W - 1;
        q[i].pos[1] = ys[i] * 2 / H - 1;
        q[i].pos[2] = zn;
        q[i].pos[3] = 1;
        memcpy(q[i].col, color, 16);
        memcpy(q[i].bcol, color, 16);
        q[i].spec[3] = c->s.cur.rdist;
        q[i].tex[0][0] = ss[i];
        q[i].tex[0][1] = ts[i];
        q[i].tex[0][3] = 1;
        q[i].tex[1][3] = 1;
        for (int k = 0; k < CLIPS; k++)
            q[i].clip[k] = 1;
    }
    r3d_glvertex t[6] = { q[0], q[1], q[2], q[0], q[2], q[3] };
    r3d_gl_draw(c->frame, &g, R3D_TRIANGLES, t, 6);
}

void bbgl_temp_texture(int texture)
{
    bbgl_ctx *c = CTX;
    if (c->ntemp == c->captemp) {
        int cap = c->captemp ? c->captemp * 2 : 16;
        int *n = bb_host_realloc(c->temp_tex, (size_t)cap * sizeof *n);
        if (!n) {
            return;
        }
        c->temp_tex = n;
        c->captemp = cap;
    }
    c->temp_tex[c->ntemp++] = texture;
    /* Many in one frame: sent now, so they can go. */
    if (c->ntemp > 256 && c->frame) {
        r3d_read(c->frame, NULL, NULL);
        bbgl_free_temps();
    }
}

void bbgl_free_temps(void)
{
    bbgl_ctx *c = CTX;
    for (int i = 0; i < c->ntemp; i++)
        r3d_texture_free(c->temp_tex[i]);
    c->ntemp = 0;
}

/* ---------------------------------------------------------------------- */
/* Vertex arrays */

static bbgl_array *array_of(GLenum which)
{
    bbgl_arrays *a = &CTX->a;
    switch (which) {
    case GL_VERTEX_ARRAY: return &a->vertex;
    case GL_NORMAL_ARRAY: return &a->normal;
    case GL_COLOR_ARRAY: return &a->color;
    case GL_INDEX_ARRAY: return &a->index;
    case GL_EDGE_FLAG_ARRAY: return &a->edge;
    case GL_TEXTURE_COORD_ARRAY: return &a->tex[a->client_unit];
    default: return NULL;
    }
}

void bbgl_EnableClientState(GLenum cap)
{
    bbgl_array *a = array_of(cap);
    if (!a)
        bbgl_error(GL_INVALID_ENUM);
    else
        a->on = true;
}

void bbgl_DisableClientState(GLenum cap)
{
    bbgl_array *a = array_of(cap);
    if (!a)
        bbgl_error(GL_INVALID_ENUM);
    else
        a->on = false;
}

static void set_array(GLenum which, GLint size, GLenum type, GLsizei stride, const void *ptr)
{
    if (stride < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    bbgl_array *a = array_of(which);
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->ptr = ptr;
}

void bbgl_VertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    set_array(GL_VERTEX_ARRAY, size, type, stride, p);
}
void bbgl_NormalPointer(GLenum type, GLsizei stride, const GLvoid *p) { set_array(GL_NORMAL_ARRAY, 3, type, stride, p); }
void bbgl_ColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    set_array(GL_COLOR_ARRAY, size, type, stride, p);
}
void bbgl_IndexPointer(GLenum type, GLsizei stride, const GLvoid *p) { set_array(GL_INDEX_ARRAY, 1, type, stride, p); }
void bbgl_TexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    set_array(GL_TEXTURE_COORD_ARRAY, size, type, stride, p);
}
void bbgl_EdgeFlagPointer(GLsizei stride, const GLvoid *p) { set_array(GL_EDGE_FLAG_ARRAY, 1, GL_UNSIGNED_BYTE, stride, p); }

void bbgl_GetPointerv(GLenum pname, GLvoid **params)
{
    bbgl_arrays *a = &CTX->a;
    switch (pname) {
    case GL_VERTEX_ARRAY_POINTER: *params = (void *)a->vertex.ptr; break;
    case GL_NORMAL_ARRAY_POINTER: *params = (void *)a->normal.ptr; break;
    case GL_COLOR_ARRAY_POINTER: *params = (void *)a->color.ptr; break;
    case GL_INDEX_ARRAY_POINTER: *params = (void *)a->index.ptr; break;
    case GL_EDGE_FLAG_ARRAY_POINTER: *params = (void *)a->edge.ptr; break;
    case GL_TEXTURE_COORD_ARRAY_POINTER: *params = (void *)a->tex[a->client_unit].ptr; break;
    case GL_SELECTION_BUFFER_POINTER: *params = CTX->select_buf; break;
    case GL_FEEDBACK_BUFFER_POINTER: *params = CTX->fb_buf; break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

static size_t type_size(GLenum t)
{
    switch (t) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
    case GL_DOUBLE: return 8;
    default: return 0;
    }
}

/* Element i of array a, as floats (normalized for colours when norm). */
static int fetch(const bbgl_array *a, int i, float *out, bool norm)
{
    size_t ts = type_size(a->type);
    if (!ts || !a->ptr)
        return 0;
    size_t stride = a->stride ? (size_t)a->stride : ts * (size_t)a->size;
    const uint8_t *p = (const uint8_t *)a->ptr + stride * (size_t)i;
    for (int k = 0; k < a->size && k < 4; k++, p += ts) {
        switch (a->type) {
        case GL_BYTE: { GLbyte v = (GLbyte)*p; out[k] = norm ? SB(v) : v; break; }
        case GL_UNSIGNED_BYTE: out[k] = norm ? UB(*p) : *p; break;
        case GL_SHORT: { GLshort v; memcpy(&v, p, 2); out[k] = norm ? SS(v) : v; break; }
        case GL_UNSIGNED_SHORT: { GLushort v; memcpy(&v, p, 2); out[k] = norm ? US(v) : v; break; }
        case GL_INT: { GLint v; memcpy(&v, p, 4); out[k] = norm ? SI(v) : (float)v; break; }
        case GL_UNSIGNED_INT: { GLuint v; memcpy(&v, p, 4); out[k] = norm ? UI(v) : (float)v; break; }
        case GL_FLOAT: memcpy(&out[k], p, 4); break;
        case GL_DOUBLE: { double v; memcpy(&v, p, 8); out[k] = (float)v; break; }
        }
    }
    return a->size;
}

void bbgl_ArrayElement(GLint i)
{
    if (LISTED())
        return;
    bbgl_ctx *c = CTX;
    bbgl_arrays *a = &c->a;
    float v[4];
    if (a->edge.on && a->edge.ptr) {
        size_t stride = a->edge.stride ? (size_t)a->edge.stride : 1;
        c->s.cur.edge = ((const uint8_t *)a->edge.ptr)[stride * (size_t)i] != 0;
    }
    for (int u = 0; u < UNITS; u++)
        if (a->tex[u].on) {
            float t[4] = { 0, 0, 0, 1 };
            if (fetch(&a->tex[u], i, t, false))
                memcpy(c->s.cur.tex[u], t, 16);
        }
    if (a->color.on) {
        float col[4] = { 0, 0, 0, 1 };
        if (fetch(&a->color, i, col, true))
            bbgl_Color4f(col[0], col[1], col[2], col[3]);
    }
    if (a->index.on && fetch(&a->index, i, v, false))
        c->s.cur.index = v[0];
    if (a->normal.on && fetch(&a->normal, i, v, true))
        memcpy(c->s.cur.normal, v, 12);
    if (a->vertex.on) {
        float p[4] = { 0, 0, 0, 1 };
        if (fetch(&a->vertex, i, p, false))
            bbgl_vertex4(p[0], p[1], p[2], p[3]);
    }
}

void bbgl_DrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (LISTED())
        return;
    NO_BEGIN_R();
    if (count < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (mode > GL_POLYGON) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_Begin(mode);
    for (GLsizei i = 0; i < count; i++)
        bbgl_ArrayElement(first + i);
    bbgl_End();
}

void bbgl_DrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    if (LISTED())
        return;
    NO_BEGIN_R();
    if (count < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (mode > GL_POLYGON || (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_Begin(mode);
    for (GLsizei i = 0; i < count; i++) {
        GLuint ix;
        if (type == GL_UNSIGNED_BYTE)
            ix = ((const GLubyte *)indices)[i];
        else if (type == GL_UNSIGNED_SHORT) {
            GLushort s;
            memcpy(&s, (const uint8_t *)indices + 2 * i, 2);
            ix = s;
        } else {
            memcpy(&ix, (const uint8_t *)indices + 4 * i, 4);
        }
        bbgl_ArrayElement((GLint)ix);
    }
    bbgl_End();
}

void bbgl_DrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices)
{
    if (end < start) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    bbgl_DrawElements(mode, count, type, indices);
}

void bbgl_InterleavedArrays(GLenum format, GLsizei stride, const GLvoid *pointer)
{
    static const struct { GLenum f; int tc, cc, n, vc, pc, pn, pv, s; GLenum ct; } fmts[] = {
        { GL_V2F, 0, 0, 0, 2, 0, 0, 0, 8, 0 },
        { GL_V3F, 0, 0, 0, 3, 0, 0, 0, 12, 0 },
        { GL_C4UB_V2F, 0, 4, 0, 2, 0, 0, 4, 12, GL_UNSIGNED_BYTE },
        { GL_C4UB_V3F, 0, 4, 0, 3, 0, 0, 4, 16, GL_UNSIGNED_BYTE },
        { GL_C3F_V3F, 0, 3, 0, 3, 0, 0, 12, 24, GL_FLOAT },
        { GL_N3F_V3F, 0, 0, 1, 3, 0, 0, 12, 24, 0 },
        { GL_C4F_N3F_V3F, 0, 4, 1, 3, 0, 16, 28, 40, GL_FLOAT },
        { GL_T2F_V3F, 2, 0, 0, 3, 0, 0, 8, 20, 0 },
        { GL_T4F_V4F, 4, 0, 0, 4, 0, 0, 16, 32, 0 },
        { GL_T2F_C4UB_V3F, 2, 4, 0, 3, 8, 0, 12, 24, GL_UNSIGNED_BYTE },
        { GL_T2F_C3F_V3F, 2, 3, 0, 3, 8, 0, 20, 32, GL_FLOAT },
        { GL_T2F_N3F_V3F, 2, 0, 1, 3, 0, 8, 20, 32, 0 },
        { GL_T2F_C4F_N3F_V3F, 2, 4, 1, 3, 8, 24, 36, 48, GL_FLOAT },
        { GL_T4F_C4F_N3F_V4F, 4, 4, 1, 4, 16, 32, 44, 60, GL_FLOAT },
    };
    const uint8_t *p = pointer;
    for (unsigned i = 0; i < sizeof fmts / sizeof fmts[0]; i++) {
        if (fmts[i].f != format)
            continue;
        GLsizei s = stride ? stride : fmts[i].s;
        bbgl_arrays *a = &CTX->a;
        a->edge.on = a->index.on = false;
        a->tex[a->client_unit].on = fmts[i].tc != 0;
        if (fmts[i].tc)
            set_array(GL_TEXTURE_COORD_ARRAY, fmts[i].tc, GL_FLOAT, s, p);
        a->color.on = fmts[i].cc != 0;
        if (fmts[i].cc)
            set_array(GL_COLOR_ARRAY, fmts[i].cc, fmts[i].ct, s, p + fmts[i].pc);
        a->normal.on = fmts[i].n != 0;
        if (fmts[i].n)
            set_array(GL_NORMAL_ARRAY, 3, GL_FLOAT, s, p + fmts[i].pn);
        a->vertex.on = true;
        set_array(GL_VERTEX_ARRAY, fmts[i].vc, GL_FLOAT, s, p + fmts[i].pv);
        return;
    }
    bbgl_error(GL_INVALID_ENUM);
}
