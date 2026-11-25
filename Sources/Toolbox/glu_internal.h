/*
 * GLU as Blue Box has it itself (glu.c, glu_nurbs.c): the tessellators
 * (SGI's, Sources/GLUTess) and NURBS, with no host OpenGL needed; GLU's
 * own numbers for them, whether or not the host's glu.h came first.
 */
#ifndef GLU_INTERNAL_H
#define GLU_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "hostgl.h"

#ifndef GLU_TESS_BEGIN
#define GLU_VERSION 100800
#define GLU_EXTENSIONS 100801
#define GLU_INVALID_ENUM 100900
#define GLU_INVALID_VALUE 100901
#define GLU_OUT_OF_MEMORY 100902
#define GLU_INCOMPATIBLE_GL_VERSION 100903
#define GLU_INVALID_OPERATION 100904
#define GLU_OUTLINE_POLYGON 100240
#define GLU_OUTLINE_PATCH 100241
#define GLU_ERROR 100103
#define GLU_AUTO_LOAD_MATRIX 100200
#define GLU_CULLING 100201
#define GLU_PARAMETRIC_TOLERANCE 100202
#define GLU_SAMPLING_TOLERANCE 100203
#define GLU_DISPLAY_MODE 100204
#define GLU_SAMPLING_METHOD 100205
#define GLU_U_STEP 100206
#define GLU_V_STEP 100207
#define GLU_PATH_LENGTH 100215
#define GLU_PARAMETRIC_ERROR 100216
#define GLU_DOMAIN_DISTANCE 100217
#define GLU_MAP1_TRIM_2 100210
#define GLU_MAP1_TRIM_3 100211
#define GLU_POINT 100010
#define GLU_LINE 100011
#define GLU_FILL 100012
#define GLU_SILHOUETTE 100013
#define GLU_SMOOTH 100000
#define GLU_FLAT 100001
#define GLU_NONE 100002
#define GLU_OUTSIDE 100020
#define GLU_INSIDE 100021
#define GLU_TESS_BEGIN 100100
#define GLU_TESS_VERTEX 100101
#define GLU_TESS_END 100102
#define GLU_TESS_ERROR 100103
#define GLU_TESS_EDGE_FLAG 100104
#define GLU_TESS_COMBINE 100105
#define GLU_TESS_BEGIN_DATA 100106
#define GLU_TESS_VERTEX_DATA 100107
#define GLU_TESS_END_DATA 100108
#define GLU_TESS_ERROR_DATA 100109
#define GLU_TESS_EDGE_FLAG_DATA 100110
#define GLU_TESS_COMBINE_DATA 100111
#define GLU_CW 100120
#define GLU_CCW 100121
#define GLU_INTERIOR 100122
#define GLU_EXTERIOR 100123
#define GLU_UNKNOWN 100124
#define GLU_TESS_WINDING_RULE 100140
#define GLU_TESS_BOUNDARY_ONLY 100141
#define GLU_TESS_TOLERANCE 100142
#define GLU_TESS_ERROR1 100151
#define GLU_TESS_ERROR8 100158
#define GLU_TESS_MISSING_BEGIN_POLYGON 100151
#define GLU_TESS_MISSING_BEGIN_CONTOUR 100152
#define GLU_TESS_MISSING_END_POLYGON 100153
#define GLU_TESS_MISSING_END_CONTOUR 100154
#define GLU_TESS_COORD_TOO_LARGE 100155
#define GLU_TESS_NEED_COMBINE_CALLBACK 100156
#define GLU_TESS_WINDING_ODD 100130
#define GLU_TESS_WINDING_NONZERO 100131
#define GLU_TESS_WINDING_POSITIVE 100132
#define GLU_TESS_WINDING_NEGATIVE 100133
#define GLU_TESS_WINDING_ABS_GEQ_TWO 100134
#define GLU_TESS_MAX_COORD 1.0e150
#define GLU_NURBS_ERROR1 100251
#define GLU_NURBS_ERROR37 100287
#endif
/* GLU 1.3's names (macOS's glu.h has only the _EXT ones for some). */
#ifndef GLU_NURBS_MODE
#define GLU_NURBS_MODE 100160
#define GLU_NURBS_TESSELLATOR 100161
#define GLU_NURBS_RENDERER 100162
#define GLU_NURBS_BEGIN 100164
#define GLU_NURBS_VERTEX 100165
#define GLU_NURBS_NORMAL 100166
#define GLU_NURBS_COLOR 100167
#define GLU_NURBS_TEXTURE_COORD 100168
#define GLU_NURBS_END 100169
#define GLU_NURBS_BEGIN_DATA 100170
#define GLU_NURBS_VERTEX_DATA 100171
#define GLU_NURBS_NORMAL_DATA 100172
#define GLU_NURBS_COLOR_DATA 100173
#define GLU_NURBS_TEXTURE_COORD_DATA 100174
#define GLU_NURBS_END_DATA 100175
#endif
#ifndef GLU_OBJECT_PARAMETRIC_ERROR
#define GLU_OBJECT_PARAMETRIC_ERROR 100208
#define GLU_OBJECT_PATH_LENGTH 100209
#endif

/* The OpenGL numbers GLU's NURBS use. */
enum {
    GLU_GL_POINTS = 0, GLU_GL_LINES = 1, GLU_GL_LINE_LOOP = 2, GLU_GL_LINE_STRIP = 3, GLU_GL_TRIANGLES = 4,
    GLU_GL_TRIANGLE_STRIP = 5, GLU_GL_TRIANGLE_FAN = 6,
    GLU_GL_MAP1_COLOR_4 = 0x0D90, GLU_GL_MAP1_INDEX, GLU_GL_MAP1_NORMAL, GLU_GL_MAP1_TEXTURE_COORD_1,
    GLU_GL_MAP1_TEXTURE_COORD_2, GLU_GL_MAP1_TEXTURE_COORD_3, GLU_GL_MAP1_TEXTURE_COORD_4, GLU_GL_MAP1_VERTEX_3,
    GLU_GL_MAP1_VERTEX_4,
    GLU_GL_MAP2_COLOR_4 = 0x0DB0, GLU_GL_MAP2_INDEX, GLU_GL_MAP2_NORMAL, GLU_GL_MAP2_TEXTURE_COORD_1,
    GLU_GL_MAP2_TEXTURE_COORD_2, GLU_GL_MAP2_TEXTURE_COORD_3, GLU_GL_MAP2_TEXTURE_COORD_4, GLU_GL_MAP2_VERTEX_3,
    GLU_GL_MAP2_VERTEX_4,
    GLU_GL_AUTO_NORMAL = 0x0D80,
};

/* ---- NURBS (glu_nurbs.c) ---- */

enum { GLU_NURBS_MAX_ORDER = 24 };

/* A curve or surface as the program gave it, copied: control points u
 * major (point (i, j) at ctl[(i * nv + j) * dim]); a curve has vorder 0
 * and nv 1.  A piecewise linear trim curve (pwl) has no knots: its nu
 * points are its vertices. */
typedef struct glu_nmap {
    uint32_t type;
    int32_t dim, uorder, vorder, nu, nv;
    float *uknots, *vknots, *ctl;
    int32_t pwl;
} glu_nmap;

/* One piece of a trim loop. */
typedef struct glu_ntrim {
    int32_t loop;
    glu_nmap map;
} glu_ntrim;

/* What a NURBS object is set to. */
typedef struct glu_nprops {
    float sampling_tolerance, parametric_tolerance, u_step, v_step;
    uint32_t sampling_method, display_mode, culling;
    /* Whether the matrices below are good (from GL, or loaded). */
    bool have_matrices;
    float model[16], proj[16];
    int32_t viewport[4];
} glu_nprops;

/* Where the primitives go: the host's GL (rendering) or the program's
 * callbacks (tessellating).  normals: whether to give them; colours and
 * texture coordinates go when a map gives them. */
typedef struct glu_nsink {
    void *ctx;
    bool normals;
    void (*begin)(void *ctx, uint32_t mode);
    void (*vertex)(void *ctx, const float v[3]);
    void (*normal)(void *ctx, const float n[3]);
    void (*color)(void *ctx, const float c[4]);
    void (*texcoord)(void *ctx, const float *t, int n);
    void (*end)(void *ctx);
} glu_nsink;

/* The floats per control point a map type has (0: not a type of `kind`:
 * 1 curves, 2 surfaces, 3 trim curves). */
int glu_nurbs_type_dim(uint32_t type, int kind);
/* 0, or the NURBS error number (1 to 37) a knot vector has. */
int glu_nurbs_check_knots(const float *knots, int nknots, int order);
/* Evaluate a curve map at u (homogeneous maps divided): out[dim]. */
void glu_nurbs_eval_curve(const glu_nmap *m, double u, float *out);
/* Draw a curve (its maps, one a vertex map) into sink. */
void glu_nurbs_draw_curve(const glu_nmap *maps, int nmaps, const glu_nprops *p, const glu_nsink *sink);
/* Draw a surface (its maps), trimmed by ntrims pieces in loops (none:
 * the whole domain).  Returns 0, or the NURBS error that stopped it. */
int glu_nurbs_draw_surface(const glu_nmap *maps, int nmaps, const glu_ntrim *trims, int ntrims,
                           const glu_nprops *p, const glu_nsink *sink);

/* ---- The host's GL for NURBS drawn by GLU (opengl.c) ---- */

/* A current context to draw into (made current); false without. */
bool hostgl_emit_ready(void);
void hostgl_emit_begin(uint32_t mode);
void hostgl_emit_end(void);
void hostgl_emit_vertex(const float v[3]);
void hostgl_emit_normal(const float n[3]);
void hostgl_emit_color(const float c[4]);
void hostgl_emit_texcoord(const float *t, int n);
bool hostgl_emit_enabled(uint32_t cap);
/* The current modelview and projection matrices and the viewport. */
bool hostgl_emit_matrices(float model[16], float proj[16], int32_t viewport[4]);

/* ---- GLU's exports (glu.c) ---- */

/* GLU's text for an error, or NULL. */
const char *glu_error_text(uint32_t e);
/* Call a GLU error routine of the program's with err. */
void glu_call_error(gaddr fn, uint32_t err);

#endif
