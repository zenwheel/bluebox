/*
 * GLU's calls that draw or touch OpenGL's state, on Blue Box's OpenGL
 * (bbgl.h): the quadrics (as SGI's GLU, which Mesa keeps, makes them: the
 * same vertices, normals and texture coordinates in the same order), the
 * matrices, projecting, and the mipmaps and image scaling.  The
 * tessellators and NURBS are glu.c's.
 */
#include <stdlib.h>

#include "bbgl_int.h"
#include "glu_internal.h"
#include "tb_internal.h"

/* GLU's quadric settings (GLU 1.3) */
#ifndef GLU_SMOOTH
#define GLU_SMOOTH 100000
#endif
#ifndef GLU_FLAT
#define GLU_FLAT 100001
#endif
#ifndef GLU_NONE
#define GLU_NONE 100002
#endif
#ifndef GLU_POINT
#define GLU_POINT 100010
#endif
#ifndef GLU_LINE
#define GLU_LINE 100011
#endif
#ifndef GLU_FILL
#define GLU_FILL 100012
#endif
#ifndef GLU_SILHOUETTE
#define GLU_SILHOUETTE 100013
#endif
#ifndef GLU_OUTSIDE
#define GLU_OUTSIDE 100020
#endif
#ifndef GLU_INSIDE
#define GLU_INSIDE 100021
#endif

struct GLUquadric {
    GLenum draw, normals, orientation;
    GLboolean texture;
    void (*error)(GLenum);
};

GLUquadric *bbglu_NewQuadric(void)
{
    GLUquadric *q = bb_host_calloc(1, sizeof *q);
    if (q) {
        q->draw = GLU_FILL;
        q->normals = GLU_SMOOTH;
        q->orientation = GLU_OUTSIDE;
    }
    return q;
}

void bbglu_DeleteQuadric(GLUquadric *q) { bb_host_free(q); }

static void quad_error(GLUquadric *q, GLenum e)
{
    if (q->error)
        q->error(e);
}

void bbglu_QuadricCallback(GLUquadric *q, GLenum which, void (*fn)(void))
{
    if (q && which == GLU_ERROR)
        q->error = (void (*)(GLenum))fn;
}

void bbglu_QuadricDrawStyle(GLUquadric *q, GLenum draw)
{
    if (draw != GLU_FILL && draw != GLU_LINE && draw != GLU_SILHOUETTE && draw != GLU_POINT)
        quad_error(q, GLU_INVALID_ENUM);
    else
        q->draw = draw;
}

void bbglu_QuadricNormals(GLUquadric *q, GLenum normals)
{
    if (normals != GLU_SMOOTH && normals != GLU_FLAT && normals != GLU_NONE)
        quad_error(q, GLU_INVALID_ENUM);
    else
        q->normals = normals;
}

void bbglu_QuadricOrientation(GLUquadric *q, GLenum o)
{
    if (o != GLU_OUTSIDE && o != GLU_INSIDE)
        quad_error(q, GLU_INVALID_ENUM);
    else
        q->orientation = o;
}

void bbglu_QuadricTexture(GLUquadric *q, GLboolean t) { q->texture = t; }

/* A normal made unit length first, as SGI's normal3f. */
static void normal3f(GLUquadric *q, float x, float y, float z)
{
    if (q->normals == GLU_NONE)
        return;
    float m = sqrtf(x * x + y * y + z * z);
    if (m > 0.00001f)
        x /= m, y /= m, z /= m;
    bbgl_Normal3f(x, y, z);
}

static void tex2(GLUquadric *q, float s, float t)
{
    if (q->texture)
        bbgl_TexCoord2f(s, t);
}

void bbglu_Cylinder(GLUquadric *q, GLdouble base, GLdouble top, GLdouble height, GLint slices, GLint stacks)
{
    if (slices < 2 || stacks < 1 || base < 0 || top < 0 || height < 0) {
        quad_error(q, GLU_INVALID_VALUE);
        return;
    }
    float nsign = q->orientation == GLU_INSIDE ? -1.0f : 1.0f;
    float da = 2 * (float)M_PI / (float)slices, dr = (float)(top - base) / (float)stacks;
    float dz = (float)height / (float)stacks;
    float nz = height != 0 ? (float)((base - top) / height) : 0;
    if (q->draw == GLU_POINT) {
        bbgl_Begin(GL_POINTS);
        for (int i = 0; i < slices; i++) {
            float x = cosf((float)i * da), y = sinf((float)i * da);
            normal3f(q, x * nsign, y * nsign, nz * nsign);
            float z = 0, r = (float)base;
            for (int j = 0; j <= stacks; j++) {
                bbgl_Vertex3f(x * r, y * r, z);
                z += dz;
                r += dr;
            }
        }
        bbgl_End();
    } else if (q->draw == GLU_LINE || q->draw == GLU_SILHOUETTE) {
        if (q->draw == GLU_LINE) {
            float z = 0, r = (float)base;
            for (int j = 0; j <= stacks; j++) {
                bbgl_Begin(GL_LINE_LOOP);
                for (int i = 0; i < slices; i++) {
                    float x = cosf((float)i * da), y = sinf((float)i * da);
                    normal3f(q, x * nsign, y * nsign, nz * nsign);
                    bbgl_Vertex3f(x * r, y * r, z);
                }
                bbgl_End();
                z += dz;
                r += dr;
            }
        } else {
            if (base != 0) {
                bbgl_Begin(GL_LINE_LOOP);
                for (int i = 0; i < slices; i++) {
                    float x = cosf((float)i * da), y = sinf((float)i * da);
                    normal3f(q, x * nsign, y * nsign, nz * nsign);
                    bbgl_Vertex3f(x * (float)base, y * (float)base, 0);
                }
                bbgl_End();
                bbgl_Begin(GL_LINE_LOOP);
                for (int i = 0; i < slices; i++) {
                    float x = cosf((float)i * da), y = sinf((float)i * da);
                    normal3f(q, x * nsign, y * nsign, nz * nsign);
                    bbgl_Vertex3f(x * (float)top, y * (float)top, (float)height);
                }
                bbgl_End();
            }
        }
        bbgl_Begin(GL_LINES);
        for (int i = 0; i < slices; i++) {
            float x = cosf((float)i * da), y = sinf((float)i * da);
            normal3f(q, x * nsign, y * nsign, nz * nsign);
            bbgl_Vertex3f(x * (float)base, y * (float)base, 0);
            bbgl_Vertex3f(x * (float)top, y * (float)top, (float)height);
        }
        bbgl_End();
    } else {
        float ds = 1.0f / (float)slices, dt = 1.0f / (float)stacks, t = 0, z = 0, r = (float)base;
        for (int j = 0; j < stacks; j++) {
            float s = 0;
            bbgl_Begin(GL_QUAD_STRIP);
            for (int i = 0; i <= slices; i++) {
                float x, y;
                if (i == slices) {
                    x = sinf(0), y = cosf(0);
                } else {
                    x = sinf((float)i * da), y = cosf((float)i * da);
                }
                if (nsign == 1) {
                    normal3f(q, x * nsign, y * nsign, nz * nsign);
                    tex2(q, s, t);
                    bbgl_Vertex3f(x * r, y * r, z);
                    normal3f(q, x * nsign, y * nsign, nz * nsign);
                    tex2(q, s, t + dt);
                    bbgl_Vertex3f(x * (r + dr), y * (r + dr), z + dz);
                } else {
                    normal3f(q, x * nsign, y * nsign, nz * nsign);
                    tex2(q, s, t);
                    bbgl_Vertex3f(x * r, y * r, z);
                    normal3f(q, x * nsign, y * nsign, nz * nsign);
                    tex2(q, s, t + dt);
                    bbgl_Vertex3f(x * (r + dr), y * (r + dr), z + dz);
                }
                s += ds;
            }
            bbgl_End();
            r += dr;
            t += dt;
            z += dz;
        }
    }
}

void bbglu_Sphere(GLUquadric *q, GLdouble radius, GLint slices, GLint stacks)
{
    if (slices < 2 || stacks < 1 || radius < 0) {
        quad_error(q, GLU_INVALID_VALUE);
        return;
    }
    float rad = (float)radius, nsign = q->orientation == GLU_INSIDE ? -1.0f : 1.0f;
    float drho = (float)M_PI / (float)stacks, dtheta = 2 * (float)M_PI / (float)slices;
    bool normals = q->normals != GLU_NONE;
    if (q->draw == GLU_FILL) {
        if (!q->texture) {
            bbgl_Begin(GL_TRIANGLE_FAN);
            if (normals)
                bbgl_Normal3f(0, 0, 1);
            bbgl_Vertex3f(0, 0, nsign * rad);
            for (int j = 0; j <= slices; j++) {
                float theta = j == slices ? 0 : (float)j * dtheta;
                float x = -sinf(theta) * sinf(drho), y = cosf(theta) * sinf(drho), z = nsign * cosf(drho);
                if (normals)
                    bbgl_Normal3f(x * nsign, y * nsign, z * nsign);
                bbgl_Vertex3f(x * rad, y * rad, z * rad);
            }
            bbgl_End();
        }
        float ds = 1.0f / (float)slices, dt = 1.0f / (float)stacks, t = 1;
        int imin = q->texture ? 0 : 1, imax = q->texture ? stacks : stacks - 1;
        for (int i = imin; i < imax; i++) {
            float rho = (float)i * drho, s = 0;
            bbgl_Begin(GL_QUAD_STRIP);
            for (int j = 0; j <= slices; j++) {
                float theta = j == slices ? 0 : (float)j * dtheta;
                float x = -sinf(theta) * sinf(rho), y = cosf(theta) * sinf(rho), z = nsign * cosf(rho);
                if (normals)
                    bbgl_Normal3f(x * nsign, y * nsign, z * nsign);
                tex2(q, s, t);
                bbgl_Vertex3f(x * rad, y * rad, z * rad);
                x = -sinf(theta) * sinf(rho + drho);
                y = cosf(theta) * sinf(rho + drho);
                z = nsign * cosf(rho + drho);
                if (normals)
                    bbgl_Normal3f(x * nsign, y * nsign, z * nsign);
                tex2(q, s, t - dt);
                s += ds;
                bbgl_Vertex3f(x * rad, y * rad, z * rad);
            }
            bbgl_End();
            t -= dt;
        }
        if (!q->texture) {
            bbgl_Begin(GL_TRIANGLE_FAN);
            if (normals)
                bbgl_Normal3f(0, 0, -1);
            bbgl_Vertex3f(0, 0, -rad * nsign);
            float rho = (float)M_PI - drho;
            for (int j = slices; j >= 0; j--) {
                float theta = j == slices ? 0 : (float)j * dtheta;
                float x = -sinf(theta) * sinf(rho), y = cosf(theta) * sinf(rho), z = nsign * cosf(rho);
                if (normals)
                    bbgl_Normal3f(x * nsign, y * nsign, z * nsign);
                bbgl_Vertex3f(x * rad, y * rad, z * rad);
            }
            bbgl_End();
        }
    } else if (q->draw == GLU_LINE || q->draw == GLU_SILHOUETTE) {
        for (int i = 1; i < stacks; i++) {
            float rho = (float)i * drho;
            bbgl_Begin(GL_LINE_LOOP);
            for (int j = 0; j < slices; j++) {
                float theta = (float)j * dtheta;
                float x = cosf(theta) * sinf(rho), y = sinf(theta) * sinf(rho), z = cosf(rho);
                if (normals)
                    bbgl_Normal3f(x * nsign, y * nsign, z * nsign);
                bbgl_Vertex3f(x * rad, y * rad, z * rad);
            }
            bbgl_End();
        }
        for (int j = 0; j < slices; j++) {
            float theta = (float)j * dtheta;
            bbgl_Begin(GL_LINE_STRIP);
            for (int i = 0; i <= stacks; i++) {
                float rho = (float)i * drho;
                float x = cosf(theta) * sinf(rho), y = sinf(theta) * sinf(rho), z = cosf(rho);
                if (normals)
                    bbgl_Normal3f(x * nsign, y * nsign, z * nsign);
                bbgl_Vertex3f(x * rad, y * rad, z * rad);
            }
            bbgl_End();
        }
    } else {
        bbgl_Begin(GL_POINTS);
        if (normals)
            bbgl_Normal3f(0, 0, nsign);
        bbgl_Vertex3f(0, 0, rad);
        if (normals)
            bbgl_Normal3f(0, 0, -nsign);
        bbgl_Vertex3f(0, 0, -rad);
        for (int i = 1; i < stacks - 1; i++) {
            float rho = (float)i * drho;
            for (int j = 0; j < slices; j++) {
                float theta = (float)j * dtheta;
                float x = cosf(theta) * sinf(rho), y = sinf(theta) * sinf(rho), z = cosf(rho);
                if (normals)
                    bbgl_Normal3f(x * nsign, y * nsign, z * nsign);
                bbgl_Vertex3f(x * rad, y * rad, z * rad);
            }
        }
        bbgl_End();
    }
}

void bbglu_PartialDisk(GLUquadric *q, GLdouble inner, GLdouble outer, GLint slices, GLint loops, GLdouble start,
                       GLdouble sweep)
{
    if (slices < 2 || loops < 1 || outer <= 0 || inner < 0 || inner > outer) {
        quad_error(q, GLU_INVALID_VALUE);
        return;
    }
    enum { CACHE = 240 };
    if (slices >= CACHE)
        slices = CACHE - 1;
    if (sweep < -360)
        sweep = 360;
    if (sweep > 360)
        sweep = 360;
    if (sweep < 0) {
        start += sweep;
        sweep = -sweep;
    }
    int slices2 = sweep == 360 ? slices : slices + 1;
    float delta = (float)(outer - inner), sinc[CACHE], cosc[CACHE];
    float offset = (float)(start / 180 * M_PI);
    for (int i = 0; i <= slices; i++) {
        float a = offset + (float)(M_PI * sweep / 180) * (float)i / (float)slices;
        sinc[i] = sinf(a);
        cosc[i] = cosf(a);
    }
    if (sweep == 360) {
        sinc[slices] = sinc[0];
        cosc[slices] = cosc[0];
    }
    if (q->normals != GLU_NONE)
        bbgl_Normal3f(0, 0, q->orientation == GLU_OUTSIDE ? 1.0f : -1.0f);
    float out = (float)outer;
    switch (q->draw) {
    case GLU_FILL: {
        int finish;
        if (inner == 0) {
            finish = loops - 1;
            bbgl_Begin(GL_TRIANGLE_FAN);
            tex2(q, 0.5f, 0.5f);
            bbgl_Vertex3f(0, 0, 0);
            float rlow = out - delta * ((float)(loops - 1) / (float)loops), tlow = rlow / out / 2;
            if (q->orientation == GLU_OUTSIDE) {
                for (int i = slices; i >= 0; i--) {
                    tex2(q, tlow * sinc[i] + 0.5f, tlow * cosc[i] + 0.5f);
                    bbgl_Vertex3f(rlow * sinc[i], rlow * cosc[i], 0);
                }
            } else {
                for (int i = 0; i <= slices; i++) {
                    tex2(q, tlow * sinc[i] + 0.5f, tlow * cosc[i] + 0.5f);
                    bbgl_Vertex3f(rlow * sinc[i], rlow * cosc[i], 0);
                }
            }
            bbgl_End();
        } else {
            finish = loops;
        }
        for (int j = 0; j < finish; j++) {
            float rlow = out - delta * ((float)j / (float)loops), rhigh = out - delta * ((float)(j + 1) / (float)loops);
            float tlow = rlow / out / 2, thigh = rhigh / out / 2;
            bbgl_Begin(GL_QUAD_STRIP);
            for (int i = 0; i <= slices; i++) {
                if (q->orientation == GLU_OUTSIDE) {
                    tex2(q, tlow * sinc[i] + 0.5f, tlow * cosc[i] + 0.5f);
                    bbgl_Vertex3f(rlow * sinc[i], rlow * cosc[i], 0);
                    tex2(q, thigh * sinc[i] + 0.5f, thigh * cosc[i] + 0.5f);
                    bbgl_Vertex3f(rhigh * sinc[i], rhigh * cosc[i], 0);
                } else {
                    tex2(q, thigh * sinc[i] + 0.5f, thigh * cosc[i] + 0.5f);
                    bbgl_Vertex3f(rhigh * sinc[i], rhigh * cosc[i], 0);
                    tex2(q, tlow * sinc[i] + 0.5f, tlow * cosc[i] + 0.5f);
                    bbgl_Vertex3f(rlow * sinc[i], rlow * cosc[i], 0);
                }
            }
            bbgl_End();
        }
        break;
    }
    case GLU_POINT:
        bbgl_Begin(GL_POINTS);
        for (int i = 0; i < slices2; i++)
            for (int j = 0; j <= loops; j++) {
                float r = out - delta * ((float)j / (float)loops), t = r / out / 2;
                tex2(q, t * sinc[i] + 0.5f, t * cosc[i] + 0.5f);
                bbgl_Vertex3f(r * sinc[i], r * cosc[i], 0);
            }
        bbgl_End();
        break;
    case GLU_LINE:
        if (inner == outer) {
            bbgl_Begin(GL_LINE_STRIP);
            for (int i = 0; i <= slices; i++) {
                tex2(q, sinc[i] / 2 + 0.5f, cosc[i] / 2 + 0.5f);
                bbgl_Vertex3f((float)inner * sinc[i], (float)inner * cosc[i], 0);
            }
            bbgl_End();
            break;
        }
        for (int j = 0; j <= loops; j++) {
            float r = out - delta * ((float)j / (float)loops), t = r / out / 2;
            bbgl_Begin(GL_LINE_STRIP);
            for (int i = 0; i <= slices; i++) {
                tex2(q, t * sinc[i] + 0.5f, t * cosc[i] + 0.5f);
                bbgl_Vertex3f(r * sinc[i], r * cosc[i], 0);
            }
            bbgl_End();
        }
        for (int i = 0; i < slices2; i++) {
            bbgl_Begin(GL_LINE_STRIP);
            for (int j = 0; j <= loops; j++) {
                float r = out - delta * ((float)j / (float)loops), t = r / out / 2;
                tex2(q, t * sinc[i] + 0.5f, t * cosc[i] + 0.5f);
                bbgl_Vertex3f(r * sinc[i], r * cosc[i], 0);
            }
            bbgl_End();
        }
        break;
    case GLU_SILHOUETTE:
        if (sweep < 360) {
            for (int i = 0; i <= slices; i += slices) {
                bbgl_Begin(GL_LINE_STRIP);
                for (int j = 0; j <= loops; j++) {
                    float r = out - delta * ((float)j / (float)loops), t = r / out / 2;
                    tex2(q, t * sinc[i] + 0.5f, t * cosc[i] + 0.5f);
                    bbgl_Vertex3f(r * sinc[i], r * cosc[i], 0);
                }
                bbgl_End();
            }
        }
        for (int j = 0; j <= loops; j += loops) {
            float r = out - delta * ((float)j / (float)loops), t = r / out / 2;
            bbgl_Begin(GL_LINE_STRIP);
            for (int i = 0; i <= slices; i++) {
                tex2(q, t * sinc[i] + 0.5f, t * cosc[i] + 0.5f);
                bbgl_Vertex3f(r * sinc[i], r * cosc[i], 0);
            }
            bbgl_End();
            if (inner == outer)
                break;
        }
        break;
    }
}

void bbglu_Disk(GLUquadric *q, GLdouble inner, GLdouble outer, GLint slices, GLint loops)
{
    bbglu_PartialDisk(q, inner, outer, slices, loops, 0, 360);
}

/* ---------------------------------------------------------------------- */
/* Matrices and projecting */

void bbglu_Ortho2D(GLdouble l, GLdouble r, GLdouble b, GLdouble t) { bbgl_Ortho(l, r, b, t, -1, 1); }

void bbglu_Perspective(GLdouble fovy, GLdouble aspect, GLdouble n, GLdouble f)
{
    double rad = fovy / 2 * M_PI / 180, dz = f - n, s = sin(rad);
    if (dz == 0 || s == 0 || aspect == 0)
        return;
    double cot = cos(rad) / s;
    GLdouble m[16] = { 0 };
    m[0] = cot / aspect;
    m[5] = cot;
    m[10] = -(f + n) / dz;
    m[11] = -1;
    m[14] = -2 * n * f / dz;
    bbgl_MultMatrixd(m);
}

void bbglu_LookAt(GLdouble ex, GLdouble ey, GLdouble ez, GLdouble cx, GLdouble cy, GLdouble cz, GLdouble ux, GLdouble uy,
                  GLdouble uz)
{
    double f[3] = { cx - ex, cy - ey, cz - ez }, up[3] = { ux, uy, uz };
    double l = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (l > 0)
        f[0] /= l, f[1] /= l, f[2] /= l;
    double s[3] = { f[1] * up[2] - f[2] * up[1], f[2] * up[0] - f[0] * up[2], f[0] * up[1] - f[1] * up[0] };
    l = sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    if (l > 0)
        s[0] /= l, s[1] /= l, s[2] /= l;
    double u[3] = { s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0] };
    GLdouble m[16] = { s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0, 0, 0, 0, 1 };
    bbgl_MultMatrixd(m);
    bbgl_Translated(-ex, -ey, -ez);
}

void bbglu_PickMatrix(GLdouble x, GLdouble y, GLdouble dx, GLdouble dy, GLint *vp)
{
    if (dx <= 0 || dy <= 0)
        return;
    bbgl_Translated((vp[2] - 2 * (x - vp[0])) / dx, (vp[3] - 2 * (y - vp[1])) / dy, 0);
    bbgl_Scaled(vp[2] / dx, vp[3] / dy, 1);
}

static void mul_vec(const GLdouble m[16], const double in[4], double out[4])
{
    for (int i = 0; i < 4; i++)
        out[i] = in[0] * m[i] + in[1] * m[4 + i] + in[2] * m[8 + i] + in[3] * m[12 + i];
}

GLint bbglu_Project(GLdouble ox, GLdouble oy, GLdouble oz, const GLdouble *model, const GLdouble *proj, const GLint *vp,
                    GLdouble *wx, GLdouble *wy, GLdouble *wz)
{
    double in[4] = { ox, oy, oz, 1 }, e[4], c[4];
    mul_vec(model, in, e);
    mul_vec(proj, e, c);
    if (c[3] == 0)
        return GL_FALSE;
    for (int i = 0; i < 3; i++)
        c[i] = c[i] / c[3] * 0.5 + 0.5;
    *wx = c[0] * vp[2] + vp[0];
    *wy = c[1] * vp[3] + vp[1];
    *wz = c[2];
    return GL_TRUE;
}

static bool invert_d(const GLdouble m[16], double out[16])
{
    /* in double, by cofactors (the float inverse loses too much for picking) */
    double a[16];
    for (int i = 0; i < 16; i++)
        a[i] = m[i];
    double r[16];
    r[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] -
           a[13] * a[7] * a[10];
    r[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] +
           a[12] * a[7] * a[10];
    r[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] -
           a[12] * a[7] * a[9];
    r[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] +
            a[12] * a[6] * a[9];
    r[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] +
           a[13] * a[3] * a[10];
    r[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] -
           a[12] * a[3] * a[10];
    r[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] +
           a[12] * a[3] * a[9];
    r[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] -
            a[12] * a[2] * a[9];
    r[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] -
           a[13] * a[3] * a[6];
    r[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] +
           a[12] * a[3] * a[6];
    r[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] -
            a[12] * a[3] * a[5];
    r[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] +
            a[12] * a[2] * a[5];
    r[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] +
           a[9] * a[3] * a[6];
    r[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] -
           a[8] * a[3] * a[6];
    r[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] +
            a[8] * a[3] * a[5];
    r[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] -
            a[8] * a[2] * a[5];
    double det = a[0] * r[0] + a[1] * r[4] + a[2] * r[8] + a[3] * r[12];
    if (det == 0)
        return false;
    for (int i = 0; i < 16; i++)
        out[i] = r[i] / det;
    return true;
}

static void mat_mul_d(const GLdouble a[16], const GLdouble b[16], double r[16])
{
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            double s = 0;
            for (int k = 0; k < 4; k++)
                s += a[k * 4 + row] * b[c * 4 + k];
            r[c * 4 + row] = s;
        }
}

GLint bbglu_UnProject4(GLdouble wx, GLdouble wy, GLdouble wz, GLdouble cw, const GLdouble *model, const GLdouble *proj,
                       const GLint *vp, GLdouble n, GLdouble f, GLdouble *ox, GLdouble *oy, GLdouble *oz, GLdouble *ow)
{
    double pm[16], inv[16];
    mat_mul_d(proj, model, pm);
    if (!invert_d(pm, inv) || vp[2] == 0 || vp[3] == 0 || f == n)
        return GL_FALSE;
    double in[4] = { (wx - vp[0]) / vp[2] * 2 - 1, (wy - vp[1]) / vp[3] * 2 - 1, (wz - n) / (f - n) * 2 - 1, cw }, o[4];
    mul_vec(inv, in, o);
    *ox = o[0], *oy = o[1], *oz = o[2], *ow = o[3];
    return GL_TRUE;
}

GLint bbglu_UnProject(GLdouble wx, GLdouble wy, GLdouble wz, const GLdouble *model, const GLdouble *proj, const GLint *vp,
                      GLdouble *ox, GLdouble *oy, GLdouble *oz)
{
    double pm[16], inv[16];
    mat_mul_d(proj, model, pm);
    if (!invert_d(pm, inv) || vp[2] == 0 || vp[3] == 0)
        return GL_FALSE;
    double in[4] = { (wx - vp[0]) / vp[2] * 2 - 1, (wy - vp[1]) / vp[3] * 2 - 1, wz * 2 - 1, 1 }, o[4];
    mul_vec(inv, in, o);
    if (o[3] == 0)
        return GL_FALSE;
    *ox = o[0] / o[3], *oy = o[1] / o[3], *oz = o[2] / o[3];
    return GL_TRUE;
}

/* ---------------------------------------------------------------------- */
/* Images: scaled, and made into mipmaps */

/* The program's image as RGBA floats, as glTexImage would read it but
 * without the pixel transfer (GLU reads the pixels themselves). */
static float *unpack_raw(int w, int h, int d, GLenum format, GLenum type, const void *data)
{
    float *rgba = bb_host_malloc((size_t)w * (size_t)h * (size_t)d * 16);
    if (!rgba)
        return NULL;
    bbgl_server saved = CTX->s;
    bbgl_server *s = &CTX->s;
    for (int i = 0; i < 5; i++)
        s->scale[i] = 1, s->bias[i] = 0;
    s->map_color = false;
    s->index_shift = s->index_offset = 0;
    bbgl_unpack_rgba(w, h, d, format, type, data, rgba);
    s->map_color = saved.map_color;
    s->index_shift = saved.index_shift;
    s->index_offset = saved.index_offset;
    memcpy(s->scale, saved.scale, sizeof s->scale);
    memcpy(s->bias, saved.bias, sizeof s->bias);
    return rgba;
}

/* A box-filtered (averaged) scaling of an RGBA image. */
static float *scale_rgba(const float *in, int w, int h, int d, int nw, int nh, int nd)
{
    float *out = bb_host_malloc((size_t)nw * (size_t)nh * (size_t)nd * 16);
    if (!out)
        return NULL;
    float sx = (float)w / (float)nw, sy = (float)h / (float)nh, sz = (float)d / (float)nd;
    for (int z = 0; z < nd; z++)
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                int x0 = (int)((float)x * sx), x1 = (int)ceilf((float)(x + 1) * sx);
                int y0 = (int)((float)y * sy), y1 = (int)ceilf((float)(y + 1) * sy);
                int z0 = (int)((float)z * sz), z1 = (int)ceilf((float)(z + 1) * sz);
                x1 = x1 > w ? w : x1 <= x0 ? x0 + 1 : x1;
                y1 = y1 > h ? h : y1 <= y0 ? y0 + 1 : y1;
                z1 = z1 > d ? d : z1 <= z0 ? z0 + 1 : z1;
                float s[4] = { 0, 0, 0, 0 };
                int n = 0;
                for (int k = z0; k < z1; k++)
                    for (int j = y0; j < y1; j++)
                        for (int i = x0; i < x1; i++) {
                            const float *p = in + (((size_t)k * (size_t)h + (size_t)j) * (size_t)w + (size_t)i) * 4;
                            for (int c = 0; c < 4; c++)
                                s[c] += p[c];
                            n++;
                        }
                float *o = out + (((size_t)z * (size_t)nh + (size_t)y) * (size_t)nw + (size_t)x) * 4;
                for (int c = 0; c < 4; c++)
                    o[c] = n ? s[c] / (float)n : 0;
            }
    return out;
}

static bool glu_format_ok(GLenum format, GLenum type)
{
    return bbgl_format_ok(format, type) && format != GL_STENCIL_INDEX && format != GL_DEPTH_COMPONENT;
}

GLint bbglu_ScaleImage(GLenum format, GLint wi, GLint hi, GLenum ti, const void *in, GLint wo, GLint ho, GLenum to,
                       GLvoid *out)
{
    if (wi < 0 || hi < 0 || wo < 0 || ho < 0)
        return GLU_INVALID_VALUE;
    if (!glu_format_ok(format, ti) || !glu_format_ok(format, to))
        return GLU_INVALID_ENUM;
    if (!wi || !hi || !wo || !ho)
        return 0;
    float *rgba = unpack_raw(wi, hi, 1, format, ti, in);
    if (!rgba)
        return GLU_OUT_OF_MEMORY;
    float *scaled = scale_rgba(rgba, wi, hi, 1, wo, ho, 1);
    bb_host_free(rgba);
    if (!scaled)
        return GLU_OUT_OF_MEMORY;
    /* packed as glReadPixels packs (the format's components back) */
    bbgl_pack_image(wo, ho, 1, format, to, scaled, out);
    bb_host_free(scaled);
    return 0;
}

static int floor_pow2(int v)
{
    int p = 1;
    while (p * 2 <= v)
        p *= 2;
    return p;
}

/* Levels base..max of a texture from an image of w x h x d at userLevel,
 * each half the one before. */
static GLint build(GLenum target, int dims, GLint internal, int w, int h, int d, GLenum format, GLenum type, int user,
                   int base, int max, const void *data, bool fit)
{
    if (w < 1 || h < 1 || d < 1)
        return GLU_INVALID_VALUE;
    if (!glu_format_ok(format, type))
        return GLU_INVALID_ENUM;
    if (bbgl_base_of(internal) < 0)
        return GLU_INVALID_VALUE;
    float *rgba = unpack_raw(w, h, d, format, type, data);
    if (!rgba)
        return GLU_OUT_OF_MEMORY;
    int nw = w, nh = h, nd = d;
    if (fit) { /* a power of two no larger than the image or the maximum */
        int max_size = dims == 3 ? MAX_3D_TEXTURE : MAX_TEXTURE;
        nw = floor_pow2(w), nh = floor_pow2(h), nd = floor_pow2(d);
        nw = nw > max_size ? max_size : nw;
        nh = nh > max_size ? max_size : nh;
        nd = nd > max_size ? max_size : nd;
        if (nw != w || nh != h || nd != d) {
            float *s = scale_rgba(rgba, w, h, d, nw, nh, nd);
            bb_host_free(rgba);
            if (!s)
                return GLU_OUT_OF_MEMORY;
            rgba = s;
        }
    }
    bbgl_store saved = CTX->unpack;
    CTX->unpack = (bbgl_store){ false, false, 0, 0, 0, 4, 0, 0 };
    int level = user;
    while (level <= max) {
        if (level >= base) {
            if (dims == 1)
                bbgl_TexImage1D(target, level, internal, nw, 0, GL_RGBA, GL_FLOAT, rgba);
            else if (dims == 2)
                bbgl_TexImage2D(target, level, internal, nw, nh, 0, GL_RGBA, GL_FLOAT, rgba);
            else
                bbgl_TexImage3D(target, level, internal, nw, nh, nd, 0, GL_RGBA, GL_FLOAT, rgba);
        }
        if (nw == 1 && nh == 1 && nd == 1)
            break;
        int hw = nw > 1 ? nw / 2 : 1, hh = nh > 1 ? nh / 2 : 1, hd = nd > 1 ? nd / 2 : 1;
        float *s = scale_rgba(rgba, nw, nh, nd, hw, hh, hd);
        bb_host_free(rgba);
        rgba = s;
        if (!rgba)
            break;
        nw = hw, nh = hh, nd = hd;
        level++;
    }
    CTX->unpack = saved;
    bb_host_free(rgba);
    return 0;
}

GLint bbglu_Build1DMipmaps(GLenum target, GLint internal, GLsizei w, GLenum format, GLenum type, const void *data)
{
    return build(target, 1, internal, w, 1, 1, format, type, 0, 0, 1000, data, true);
}
GLint bbglu_Build2DMipmaps(GLenum target, GLint internal, GLsizei w, GLsizei h, GLenum format, GLenum type,
                           const void *data)
{
    return build(target, 2, internal, w, h, 1, format, type, 0, 0, 1000, data, true);
}
GLint bbglu_Build3DMipmaps(GLenum target, GLint internal, GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type,
                           const void *data)
{
    return build(target, 3, internal, w, h, d, format, type, 0, 0, 1000, data, true);
}
GLint bbglu_Build1DMipmapLevels(GLenum target, GLint internal, GLsizei w, GLenum format, GLenum type, GLint level,
                                GLint base, GLint max, const void *data)
{
    if (level > base || base > max)
        return GLU_INVALID_VALUE;
    return build(target, 1, internal, w, 1, 1, format, type, level, base, max, data, false);
}
GLint bbglu_Build2DMipmapLevels(GLenum target, GLint internal, GLsizei w, GLsizei h, GLenum format, GLenum type,
                                GLint level, GLint base, GLint max, const void *data)
{
    if (level > base || base > max)
        return GLU_INVALID_VALUE;
    return build(target, 2, internal, w, h, 1, format, type, level, base, max, data, false);
}
GLint bbglu_Build3DMipmapLevels(GLenum target, GLint internal, GLsizei w, GLsizei h, GLsizei d, GLenum format,
                                GLenum type, GLint level, GLint base, GLint max, const void *data)
{
    if (level > base || base > max)
        return GLU_INVALID_VALUE;
    return build(target, 3, internal, w, h, d, format, type, level, base, max, data, false);
}
