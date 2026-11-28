/*
 * Blue Box's OpenGL: evaluators (bbgl.h).  glMap1 and glMap2 keep their
 * control points; glEvalCoord evaluates each enabled map (Bernstein
 * polynomials, by de Casteljau) and makes a vertex of the values, the
 * normal of a surface made from its derivatives with GL_AUTO_NORMAL; the
 * grids and meshes go over them as the specification has it.
 */
#include <stdlib.h>

#include "bbgl_int.h"
#include "tb_internal.h"

static const int map_k[9] = { 4, 1, 3, 1, 2, 3, 4, 3, 4 };

int bbgl_map_index(GLenum target, int *dims)
{
    if (target >= GL_MAP1_COLOR_4 && target <= GL_MAP1_VERTEX_4) {
        *dims = 1;
        return (int)(target - GL_MAP1_COLOR_4);
    }
    if (target >= GL_MAP2_COLOR_4 && target <= GL_MAP2_VERTEX_4) {
        *dims = 2;
        return (int)(target - GL_MAP2_COLOR_4);
    }
    return -1;
}

void bbgl_maps_free(bbgl_ctx *c)
{
    for (int i = 0; i < 9; i++) {
        bb_host_free(c->map1[i].pts);
        bb_host_free(c->map2[i].pts);
        c->map1[i].pts = c->map2[i].pts = NULL;
    }
}

static void map_set(GLenum target, int want, double u1, double u2, int ustride, int uorder, double v1, double v2,
                    int vstride, int vorder, const float *pf, const double *pd)
{
    if (LISTED())
        return;
    if (CTX->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    int dims, i = bbgl_map_index(target, &dims);
    if (i < 0 || dims != want) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    int k = map_k[i];
    if (u1 == u2 || (dims == 2 && v1 == v2) || uorder < 1 || uorder > MAX_EVAL_ORDER || ustride < k ||
        (dims == 2 && (vorder < 1 || vorder > MAX_EVAL_ORDER || vstride < k))) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (dims == 1) {
        vorder = 1;
        vstride = 0;
    }
    bbgl_map *m = dims == 1 ? &CTX->map1[i] : &CTX->map2[i];
    float *pts = bb_host_malloc((size_t)uorder * (size_t)vorder * (size_t)k * sizeof(float));
    if (!pts) {
        bbgl_error(GL_OUT_OF_MEMORY);
        return;
    }
    for (int a = 0; a < uorder; a++)
        for (int b = 0; b < vorder; b++)
            for (int x = 0; x < k; x++) {
                size_t from = (size_t)a * (size_t)ustride + (size_t)b * (size_t)vstride + (size_t)x;
                pts[((size_t)a * (size_t)vorder + (size_t)b) * (size_t)k + (size_t)x] = pf ? pf[from] : (float)pd[from];
            }
    bb_host_free(m->pts);
    m->pts = pts;
    m->k = k;
    m->uorder = uorder;
    m->vorder = dims == 2 ? vorder : 0;
    m->u1 = (float)u1, m->u2 = (float)u2, m->v1 = (float)v1, m->v2 = (float)v2;
}

void bbgl_Map1f(GLenum target, GLfloat u1, GLfloat u2, GLint stride, GLint order, const GLfloat *points)
{
    map_set(target, 1, u1, u2, stride, order, 0, 1, 0, 1, points, NULL);
}
void bbgl_Map1d(GLenum target, GLdouble u1, GLdouble u2, GLint stride, GLint order, const GLdouble *points)
{
    map_set(target, 1, u1, u2, stride, order, 0, 1, 0, 1, NULL, points);
}
void bbgl_Map2f(GLenum target, GLfloat u1, GLfloat u2, GLint ustride, GLint uorder, GLfloat v1, GLfloat v2,
                GLint vstride, GLint vorder, const GLfloat *points)
{
    map_set(target, 2, u1, u2, ustride, uorder, v1, v2, vstride, vorder, points, NULL);
}
void bbgl_Map2d(GLenum target, GLdouble u1, GLdouble u2, GLint ustride, GLint uorder, GLdouble v1, GLdouble v2,
                GLint vstride, GLint vorder, const GLdouble *points)
{
    map_set(target, 2, u1, u2, ustride, uorder, v1, v2, vstride, vorder, NULL, points);
}

static int get_map(GLenum target, GLenum query, double *v)
{
    int dims, i = bbgl_map_index(target, &dims);
    if (i < 0) {
        bbgl_error(GL_INVALID_ENUM);
        return 0;
    }
    bbgl_map *m = dims == 1 ? &CTX->map1[i] : &CTX->map2[i];
    switch (query) {
    case GL_ORDER:
        v[0] = m->pts ? m->uorder : 1;
        if (dims == 2)
            v[1] = m->pts ? m->vorder : 1;
        return dims;
    case GL_DOMAIN:
        v[0] = m->u1, v[1] = m->u2;
        if (dims == 2)
            v[2] = m->v1, v[3] = m->v2;
        return 2 * dims;
    case GL_COEFF: {
        if (!m->pts) { /* the default: one point, (0, 0, 0, 1) or the like */
            static const double def[4] = { 0, 0, 0, 1 };
            for (int x = 0; x < m->k; x++)
                v[x] = m->k == 4 ? def[x] : m->k == 3 && i == 2 ? (x == 2) : (m->k == 1 ? 1 : 0);
            return m->k;
        }
        int n = m->uorder * (dims == 2 ? m->vorder : 1) * m->k;
        for (int x = 0; x < n; x++)
            v[x] = m->pts[x];
        return n;
    }
    default: bbgl_error(GL_INVALID_ENUM); return 0;
    }
}

void bbgl_GetMapdv(GLenum target, GLenum query, GLdouble *v)
{
    double t[MAX_EVAL_ORDER * MAX_EVAL_ORDER * 4];
    int n = get_map(target, query, t);
    memcpy(v, t, (size_t)n * sizeof(double));
}
void bbgl_GetMapfv(GLenum target, GLenum query, GLfloat *v)
{
    double t[MAX_EVAL_ORDER * MAX_EVAL_ORDER * 4];
    int n = get_map(target, query, t);
    for (int i = 0; i < n; i++)
        v[i] = (float)t[i];
}
void bbgl_GetMapiv(GLenum target, GLenum query, GLint *v)
{
    double t[MAX_EVAL_ORDER * MAX_EVAL_ORDER * 4];
    int n = get_map(target, query, t);
    for (int i = 0; i < n; i++)
        v[i] = (GLint)lrint(t[i]);
}

void bbgl_MapGrid1d(GLint n, GLdouble u1, GLdouble u2)
{
    if (LISTED())
        return;
    if (n <= 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    CTX->s.grid1_n = n;
    CTX->s.grid1[0] = (float)u1, CTX->s.grid1[1] = (float)u2;
}
void bbgl_MapGrid1f(GLint n, GLfloat u1, GLfloat u2) { bbgl_MapGrid1d(n, u1, u2); }

void bbgl_MapGrid2d(GLint un, GLdouble u1, GLdouble u2, GLint vn, GLdouble v1, GLdouble v2)
{
    if (LISTED())
        return;
    if (un <= 0 || vn <= 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    bbgl_server *s = &CTX->s;
    s->grid2_n[0] = un, s->grid2_n[1] = vn;
    s->grid2[0] = (float)u1, s->grid2[1] = (float)u2, s->grid2[2] = (float)v1, s->grid2[3] = (float)v2;
}
void bbgl_MapGrid2f(GLint un, GLfloat u1, GLfloat u2, GLint vn, GLfloat v1, GLfloat v2)
{
    bbgl_MapGrid2d(un, u1, u2, vn, v1, v2);
}

/* A curve's value at t (0 to 1) and, if d, its derivative. */
static void bezier(const float *pts, int order, int k, int stride, float t, float *out, float *d)
{
    float tmp[MAX_EVAL_ORDER][4];
    for (int i = 0; i < order; i++)
        for (int x = 0; x < k; x++)
            tmp[i][x] = pts[i * stride + x];
    for (int r = order - 1; r > 0; r--) {
        if (r == 1 && d)
            for (int x = 0; x < k; x++)
                d[x] = (float)(order - 1) * (tmp[1][x] - tmp[0][x]);
        for (int i = 0; i < r; i++)
            for (int x = 0; x < k; x++)
                tmp[i][x] = tmp[i][x] * (1 - t) + tmp[i + 1][x] * t;
    }
    if (order == 1 && d)
        for (int x = 0; x < k; x++)
            d[x] = 0;
    memcpy(out, tmp[0], (size_t)k * sizeof(float));
}

/* A surface's value at (u, v) and its partial derivatives. */
static void bezier2(const bbgl_map *m, float u, float v, float *out, float *du, float *dv)
{
    float col[MAX_EVAL_ORDER * 4], dcol[MAX_EVAL_ORDER * 4];
    int k = m->k;
    /* each u row along v, then those along u */
    for (int i = 0; i < m->uorder; i++)
        bezier(m->pts + (size_t)i * (size_t)m->vorder * (size_t)k, m->vorder, k, k, v, col + i * k, dv ? dcol + i * k : NULL);
    bezier(col, m->uorder, k, k, u, out, du);
    if (dv)
        bezier(dcol, m->uorder, k, k, u, dv, NULL);
}

static void eval(int dims, float u, float v)
{
    bbgl_ctx *c = CTX;
    bbgl_server *s = &c->s;
    bool *on = dims == 1 ? s->e.map1 : s->e.map2;
    bbgl_map *maps = dims == 1 ? c->map1 : c->map2;
    bbgl_curvals saved = s->cur;
    float val[4], du[4], dv[4];
    int vertex = on[8] && maps[8].pts ? 8 : on[7] && maps[7].pts ? 7 : -1;
    for (int i = 0; i < 7; i++) {
        if (!on[i] || !maps[i].pts)
            continue;
        bbgl_map *m = &maps[i];
        float tu = (u - m->u1) / (m->u2 - m->u1), tv = dims == 2 ? (v - m->v1) / (m->v2 - m->v1) : 0;
        if (dims == 1)
            bezier(m->pts, m->uorder, m->k, m->k, tu, val, NULL);
        else
            bezier2(m, tu, tv, val, NULL, NULL);
        switch (i) {
        case 0: memcpy(s->cur.color, val, 16); break;
        case 1: s->cur.index = val[0]; break;
        case 2: memcpy(s->cur.normal, val, 12); break;
        case 3: s->cur.tex[0][0] = val[0], s->cur.tex[0][1] = 0, s->cur.tex[0][2] = 0, s->cur.tex[0][3] = 1; break;
        case 4: s->cur.tex[0][0] = val[0], s->cur.tex[0][1] = val[1], s->cur.tex[0][2] = 0, s->cur.tex[0][3] = 1; break;
        case 5: memcpy(s->cur.tex[0], val, 12), s->cur.tex[0][3] = 1; break;
        case 6: memcpy(s->cur.tex[0], val, 16); break;
        }
        /* the most texture coordinates of those enabled win: the later */
    }
    if (vertex >= 0) {
        bbgl_map *m = &maps[vertex];
        float tu = (u - m->u1) / (m->u2 - m->u1), tv = dims == 2 ? (v - m->v1) / (m->v2 - m->v1) : 0;
        if (dims == 1) {
            bezier(m->pts, m->uorder, m->k, m->k, tu, val, NULL);
        } else {
            bezier2(m, tu, tv, val, du, dv);
            if (s->e.auto_normal) {
                if (vertex == 8) { /* by the rational surface's projected derivatives */
                    for (int x = 0; x < 3; x++) {
                        du[x] = du[x] * val[3] - val[x] * du[3];
                        dv[x] = dv[x] * val[3] - val[x] * dv[3];
                    }
                }
                float n[3] = { du[1] * dv[2] - du[2] * dv[1], du[2] * dv[0] - du[0] * dv[2], du[0] * dv[1] - du[1] * dv[0] };
                float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (l > 0)
                    n[0] /= l, n[1] /= l, n[2] /= l;
                memcpy(s->cur.normal, n, 12);
            }
        }
        if (on[0] && maps[0].pts)
            bbgl_Color4f(s->cur.color[0], s->cur.color[1], s->cur.color[2], s->cur.color[3]);
        bbgl_vertex4(val[0], val[1], val[2], vertex == 8 ? val[3] : 1);
    }
    /* the evaluated values aren't the current ones after */
    s->cur.color[0] = saved.color[0], s->cur.color[1] = saved.color[1];
    s->cur.color[2] = saved.color[2], s->cur.color[3] = saved.color[3];
    memcpy(s->cur.normal, saved.normal, 12);
    memcpy(s->cur.tex[0], saved.tex[0], 16);
    s->cur.index = saved.index;
}

void bbgl_EvalCoord1f(GLfloat u)
{
    if (!LISTED())
        eval(1, u, 0);
}
void bbgl_EvalCoord1d(GLdouble u) { bbgl_EvalCoord1f((float)u); }
void bbgl_EvalCoord1fv(const GLfloat *u) { bbgl_EvalCoord1f(u[0]); }
void bbgl_EvalCoord1dv(const GLdouble *u) { bbgl_EvalCoord1f((float)u[0]); }
void bbgl_EvalCoord2f(GLfloat u, GLfloat v)
{
    if (!LISTED())
        eval(2, u, v);
}
void bbgl_EvalCoord2d(GLdouble u, GLdouble v) { bbgl_EvalCoord2f((float)u, (float)v); }
void bbgl_EvalCoord2fv(const GLfloat *u) { bbgl_EvalCoord2f(u[0], u[1]); }
void bbgl_EvalCoord2dv(const GLdouble *u) { bbgl_EvalCoord2f((float)u[0], (float)u[1]); }

static float grid_u(int i)
{
    bbgl_server *s = &CTX->s;
    return s->grid1[0] + (float)i * (s->grid1[1] - s->grid1[0]) / (float)s->grid1_n;
}
static float grid2_u(int i)
{
    bbgl_server *s = &CTX->s;
    return s->grid2[0] + (float)i * (s->grid2[1] - s->grid2[0]) / (float)s->grid2_n[0];
}
static float grid2_v(int j)
{
    bbgl_server *s = &CTX->s;
    return s->grid2[2] + (float)j * (s->grid2[3] - s->grid2[2]) / (float)s->grid2_n[1];
}

void bbgl_EvalPoint1(GLint i)
{
    if (!LISTED())
        eval(1, grid_u(i), 0);
}
void bbgl_EvalPoint2(GLint i, GLint j)
{
    if (!LISTED())
        eval(2, grid2_u(i), grid2_v(j));
}

void bbgl_EvalMesh1(GLenum mode, GLint i1, GLint i2)
{
    if (LISTED())
        return;
    if (mode != GL_POINT && mode != GL_LINE) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_Begin(mode == GL_POINT ? GL_POINTS : GL_LINE_STRIP);
    for (GLint i = i1; i <= i2; i++)
        eval(1, grid_u(i), 0);
    bbgl_End();
}

void bbgl_EvalMesh2(GLenum mode, GLint i1, GLint i2, GLint j1, GLint j2)
{
    if (LISTED())
        return;
    switch (mode) {
    case GL_POINT:
        bbgl_Begin(GL_POINTS);
        for (GLint j = j1; j <= j2; j++)
            for (GLint i = i1; i <= i2; i++)
                eval(2, grid2_u(i), grid2_v(j));
        bbgl_End();
        break;
    case GL_LINE:
        for (GLint j = j1; j <= j2; j++) {
            bbgl_Begin(GL_LINE_STRIP);
            for (GLint i = i1; i <= i2; i++)
                eval(2, grid2_u(i), grid2_v(j));
            bbgl_End();
        }
        for (GLint i = i1; i <= i2; i++) {
            bbgl_Begin(GL_LINE_STRIP);
            for (GLint j = j1; j <= j2; j++)
                eval(2, grid2_u(i), grid2_v(j));
            bbgl_End();
        }
        break;
    case GL_FILL:
        for (GLint j = j1; j < j2; j++) {
            bbgl_Begin(GL_QUAD_STRIP);
            for (GLint i = i1; i <= i2; i++) {
                eval(2, grid2_u(i), grid2_v(j));
                eval(2, grid2_u(i), grid2_v(j + 1));
            }
            bbgl_End();
        }
        break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}
