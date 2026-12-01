/*
 * Blue Box's OpenGL: glGet (bbgl.h), every value of OpenGL 1.2's state
 * tables and the implementation's limits, as doubles first and converted
 * as the specification converts them (colours and normals to the integer
 * range for glGetIntegerv).
 */
#include "bbgl_int.h"

/* The values of pname into v; their count, 0 if unknown.  *norm: values
 * mapped from [-1, 1] to the integer range by glGetIntegerv. */
static int get(GLenum pname, double *v, bool *norm)
{
    bbgl_ctx *c = CTX;
    bbgl_server *s = &c->s;
    int u = s->active_unit;
    *norm = false;
    bool ok;
    bool on = bbgl_get_enable(pname, &ok);
    if (ok) {
        v[0] = on;
        return 1;
    }
#define ONE(x) return (v[0] = (double)(x), 1)
#define COPY(a, n)                                                                                                    \
    do {                                                                                                              \
        for (int i_ = 0; i_ < (n); i_++)                                                                              \
            v[i_] = (double)(a)[i_];                                                                                  \
        return (n);                                                                                                   \
    } while (0)
#define MAT(x)                                                                                                        \
    do {                                                                                                              \
        for (int i_ = 0; i_ < 16; i_++)                                                                               \
            v[i_] = (x).m[i_];                                                                                        \
        return 16;                                                                                                    \
    } while (0)
#define TMAT(x)                                                                                                       \
    do {                                                                                                              \
        for (int i_ = 0; i_ < 4; i_++)                                                                                \
            for (int j_ = 0; j_ < 4; j_++)                                                                            \
                v[i_ * 4 + j_] = (x).m[j_ * 4 + i_];                                                                  \
        return 16;                                                                                                    \
    } while (0)
    switch (pname) {
    /* the current values */
    case GL_CURRENT_COLOR: *norm = true; COPY(s->cur.color, 4);
    case GL_CURRENT_INDEX: ONE(s->cur.index);
    case GL_CURRENT_NORMAL: *norm = true; COPY(s->cur.normal, 3);
    case GL_CURRENT_TEXTURE_COORDS: COPY(s->cur.tex[u], 4);
    case GL_CURRENT_RASTER_COLOR: *norm = true; COPY(s->cur.rcolor, 4);
    case GL_CURRENT_RASTER_INDEX: ONE(s->cur.rindex);
    case GL_CURRENT_RASTER_TEXTURE_COORDS: COPY(s->cur.rtex[u], 4);
    case GL_CURRENT_RASTER_POSITION: COPY(s->cur.rpos, 4);
    case GL_CURRENT_RASTER_POSITION_VALID: ONE(s->cur.rvalid);
    case GL_CURRENT_RASTER_DISTANCE: ONE(s->cur.rdist);
    case GL_EDGE_FLAG: ONE(s->cur.edge);
    /* transformation */
    case GL_MODELVIEW_MATRIX: MAT(c->mv[c->mv_n]);
    case GL_PROJECTION_MATRIX: MAT(c->proj[c->proj_n]);
    case GL_TEXTURE_MATRIX: MAT(c->tex[u][c->tex_n[u]]);
    case GL_COLOR_MATRIX: MAT(c->color[c->color_n]);
    case GL_TRANSPOSE_MODELVIEW_MATRIX: TMAT(c->mv[c->mv_n]);
    case GL_TRANSPOSE_PROJECTION_MATRIX: TMAT(c->proj[c->proj_n]);
    case GL_TRANSPOSE_TEXTURE_MATRIX: TMAT(c->tex[u][c->tex_n[u]]);
    case GL_TRANSPOSE_COLOR_MATRIX: TMAT(c->color[c->color_n]);
    case GL_MODELVIEW_STACK_DEPTH: ONE(c->mv_n + 1);
    case GL_PROJECTION_STACK_DEPTH: ONE(c->proj_n + 1);
    case GL_TEXTURE_STACK_DEPTH: ONE(c->tex_n[u] + 1);
    case GL_COLOR_MATRIX_STACK_DEPTH: ONE(c->color_n + 1);
    case GL_VIEWPORT: COPY(s->viewport, 4);
    case GL_DEPTH_RANGE: v[0] = s->depth_near, v[1] = s->depth_far; return 2;
    case GL_MATRIX_MODE: ONE(s->matrix_mode);
    /* colouring */
    case GL_FOG_COLOR: *norm = true; COPY(s->fog_color, 4);
    case GL_FOG_INDEX: ONE(s->fog_index);
    case GL_FOG_DENSITY: ONE(s->fog_density);
    case GL_FOG_START: ONE(s->fog_start);
    case GL_FOG_END: ONE(s->fog_end);
    case GL_FOG_MODE: ONE(s->fog_mode);
    case GL_SHADE_MODEL: ONE(s->shade_model);
    /* lighting */
    case GL_COLOR_MATERIAL_PARAMETER: ONE(s->cm_mode);
    case GL_COLOR_MATERIAL_FACE: ONE(s->cm_face);
    case GL_LIGHT_MODEL_AMBIENT: *norm = true; COPY(s->model_ambient, 4);
    case GL_LIGHT_MODEL_LOCAL_VIEWER: ONE(s->local_viewer);
    case GL_LIGHT_MODEL_TWO_SIDE: ONE(s->two_side);
    case GL_LIGHT_MODEL_COLOR_CONTROL: ONE(s->color_control);
    /* rasterization */
    case GL_POINT_SIZE: ONE(s->point_size);
    case GL_LINE_WIDTH: ONE(s->line_width);
    case GL_LINE_STIPPLE_PATTERN: ONE(s->stipple_pattern);
    case GL_LINE_STIPPLE_REPEAT: ONE(s->stipple_factor);
    case GL_CULL_FACE_MODE: ONE(s->cull_mode);
    case GL_FRONT_FACE: ONE(s->front_face);
    case GL_POLYGON_MODE: v[0] = s->poly_mode[0], v[1] = s->poly_mode[1]; return 2;
    case GL_POLYGON_OFFSET_FACTOR: ONE(s->offset_factor);
    case GL_POLYGON_OFFSET_UNITS: ONE(s->offset_units);
    /* texturing */
    case GL_TEXTURE_BINDING_1D: ONE(s->bound[u][0]);
    case GL_TEXTURE_BINDING_2D: ONE(s->bound[u][1]);
    case GL_TEXTURE_BINDING_3D: ONE(s->bound[u][2]);
    case GL_ACTIVE_TEXTURE: ONE(GL_TEXTURE0 + (GLenum)u);
    case GL_CLIENT_ACTIVE_TEXTURE: ONE(GL_TEXTURE0 + (GLenum)c->a.client_unit);
    /* pixel operations */
    case GL_SCISSOR_BOX: COPY(s->scissor, 4);
    case GL_ALPHA_TEST_FUNC: ONE(s->alpha_func);
    case GL_ALPHA_TEST_REF: ONE(s->alpha_ref);
    case GL_STENCIL_FUNC: ONE(s->stencil_func);
    case GL_STENCIL_VALUE_MASK: ONE(s->stencil_mask);
    case GL_STENCIL_REF: ONE(s->stencil_ref);
    case GL_STENCIL_FAIL: ONE(s->stencil_fail);
    case GL_STENCIL_PASS_DEPTH_FAIL: ONE(s->stencil_zfail);
    case GL_STENCIL_PASS_DEPTH_PASS: ONE(s->stencil_zpass);
    case GL_DEPTH_FUNC: ONE(s->depth_func);
    case GL_BLEND_SRC: case GL_BLEND_SRC_RGB: case GL_BLEND_SRC_ALPHA: ONE(s->blend_src);
    case GL_BLEND_DST: case GL_BLEND_DST_RGB: case GL_BLEND_DST_ALPHA: ONE(s->blend_dst);
    case GL_BLEND_EQUATION: case GL_BLEND_EQUATION_ALPHA: ONE(s->blend_eq);
    case GL_BLEND_COLOR: *norm = true; COPY(s->blend_color, 4);
    case GL_LOGIC_OP_MODE: ONE(s->logic_op);
    /* framebuffer control */
    case GL_DRAW_BUFFER: ONE(s->draw_buffer);
    case GL_INDEX_WRITEMASK: ONE(s->index_mask);
    case GL_COLOR_WRITEMASK: COPY(s->color_mask, 4);
    case GL_DEPTH_WRITEMASK: ONE(s->depth_mask);
    case GL_STENCIL_WRITEMASK: ONE(s->stencil_writemask);
    case GL_COLOR_CLEAR_VALUE: *norm = true; COPY(s->clear_color, 4);
    case GL_INDEX_CLEAR_VALUE: ONE(s->clear_index);
    case GL_DEPTH_CLEAR_VALUE: ONE(s->clear_depth);
    case GL_STENCIL_CLEAR_VALUE: ONE(s->clear_stencil);
    case GL_ACCUM_CLEAR_VALUE: *norm = true; COPY(s->clear_accum, 4);
    /* pixels */
    case GL_UNPACK_SWAP_BYTES: ONE(c->unpack.swap);
    case GL_UNPACK_LSB_FIRST: ONE(c->unpack.lsb);
    case GL_UNPACK_ROW_LENGTH: ONE(c->unpack.row_length);
    case GL_UNPACK_SKIP_ROWS: ONE(c->unpack.skip_rows);
    case GL_UNPACK_SKIP_PIXELS: ONE(c->unpack.skip_pixels);
    case GL_UNPACK_ALIGNMENT: ONE(c->unpack.alignment);
    case GL_UNPACK_IMAGE_HEIGHT: ONE(c->unpack.image_height);
    case GL_UNPACK_SKIP_IMAGES: ONE(c->unpack.skip_images);
    case GL_PACK_SWAP_BYTES: ONE(c->pack.swap);
    case GL_PACK_LSB_FIRST: ONE(c->pack.lsb);
    case GL_PACK_ROW_LENGTH: ONE(c->pack.row_length);
    case GL_PACK_SKIP_ROWS: ONE(c->pack.skip_rows);
    case GL_PACK_SKIP_PIXELS: ONE(c->pack.skip_pixels);
    case GL_PACK_ALIGNMENT: ONE(c->pack.alignment);
    case GL_PACK_IMAGE_HEIGHT: ONE(c->pack.image_height);
    case GL_PACK_SKIP_IMAGES: ONE(c->pack.skip_images);
    case GL_MAP_COLOR: ONE(s->map_color);
    case GL_MAP_STENCIL: ONE(s->map_stencil);
    case GL_INDEX_SHIFT: ONE(s->index_shift);
    case GL_INDEX_OFFSET: ONE(s->index_offset);
    case GL_RED_SCALE: ONE(s->scale[0]);
    case GL_GREEN_SCALE: ONE(s->scale[1]);
    case GL_BLUE_SCALE: ONE(s->scale[2]);
    case GL_ALPHA_SCALE: ONE(s->scale[3]);
    case GL_DEPTH_SCALE: ONE(s->scale[4]);
    case GL_RED_BIAS: ONE(s->bias[0]);
    case GL_GREEN_BIAS: ONE(s->bias[1]);
    case GL_BLUE_BIAS: ONE(s->bias[2]);
    case GL_ALPHA_BIAS: ONE(s->bias[3]);
    case GL_DEPTH_BIAS: ONE(s->bias[4]);
    case GL_ZOOM_X: ONE(s->zoom_x);
    case GL_ZOOM_Y: ONE(s->zoom_y);
    case GL_READ_BUFFER: ONE(s->read_buffer);
    case GL_PIXEL_MAP_I_TO_I_SIZE: case GL_PIXEL_MAP_S_TO_S_SIZE: case GL_PIXEL_MAP_I_TO_R_SIZE:
    case GL_PIXEL_MAP_I_TO_G_SIZE: case GL_PIXEL_MAP_I_TO_B_SIZE: case GL_PIXEL_MAP_I_TO_A_SIZE:
    case GL_PIXEL_MAP_R_TO_R_SIZE: case GL_PIXEL_MAP_G_TO_G_SIZE: case GL_PIXEL_MAP_B_TO_B_SIZE:
    case GL_PIXEL_MAP_A_TO_A_SIZE:
        ONE(s->pixmap_size[pname - GL_PIXEL_MAP_I_TO_I_SIZE]);
    /* evaluators */
    case GL_MAP1_GRID_DOMAIN: COPY(s->grid1, 2);
    case GL_MAP2_GRID_DOMAIN: COPY(s->grid2, 4);
    case GL_MAP1_GRID_SEGMENTS: ONE(s->grid1_n);
    case GL_MAP2_GRID_SEGMENTS: v[0] = s->grid2_n[0], v[1] = s->grid2_n[1]; return 2;
    /* hints */
    case GL_PERSPECTIVE_CORRECTION_HINT: ONE(s->hint_persp);
    case GL_POINT_SMOOTH_HINT: ONE(s->hint_point);
    case GL_LINE_SMOOTH_HINT: ONE(s->hint_line);
    case GL_POLYGON_SMOOTH_HINT: ONE(s->hint_poly);
    case GL_FOG_HINT: ONE(s->hint_fog);
    case GL_GENERATE_MIPMAP_HINT: ONE(s->hint_mipmap);
    /* the implementation's */
    case GL_MAX_LIGHTS: ONE(LIGHTS);
    case GL_MAX_CLIP_PLANES: ONE(CLIPS);
    case GL_MAX_MODELVIEW_STACK_DEPTH: ONE(MV_DEPTH);
    case GL_MAX_PROJECTION_STACK_DEPTH: ONE(PROJ_DEPTH);
    case GL_MAX_TEXTURE_STACK_DEPTH: ONE(TEX_DEPTH);
    case GL_MAX_COLOR_MATRIX_STACK_DEPTH: ONE(2);
    case GL_SUBPIXEL_BITS: ONE(4);
    case GL_MAX_TEXTURE_SIZE: ONE(MAX_TEXTURE);
    case GL_MAX_3D_TEXTURE_SIZE: ONE(MAX_3D_TEXTURE);
    case GL_MAX_TEXTURE_UNITS: ONE(UNITS);
    case GL_MAX_PIXEL_MAP_TABLE: ONE(MAX_PIXEL_MAP);
    case GL_MAX_NAME_STACK_DEPTH: ONE(NAME_DEPTH);
    case GL_MAX_LIST_NESTING: ONE(LIST_NESTING);
    case GL_MAX_EVAL_ORDER: ONE(MAX_EVAL_ORDER);
    case GL_MAX_VIEWPORT_DIMS: v[0] = v[1] = 16384; return 2;
    case GL_MAX_ATTRIB_STACK_DEPTH: ONE(ATTRIB_DEPTH);
    case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: ONE(CLIENT_DEPTH);
    case GL_MAX_ELEMENTS_VERTICES: case GL_MAX_ELEMENTS_INDICES: ONE(65536);
    case GL_ALIASED_POINT_SIZE_RANGE: case GL_SMOOTH_POINT_SIZE_RANGE: v[0] = 1, v[1] = 64; return 2;
    case GL_SMOOTH_POINT_SIZE_GRANULARITY: ONE(0.125);
    case GL_ALIASED_LINE_WIDTH_RANGE: case GL_SMOOTH_LINE_WIDTH_RANGE: v[0] = 1, v[1] = 64; return 2;
    case GL_SMOOTH_LINE_WIDTH_GRANULARITY: ONE(0.125);
    case GL_AUX_BUFFERS: ONE(0);
    case GL_RGBA_MODE: ONE(!c->index_mode);
    case GL_INDEX_MODE: ONE(c->index_mode);
    case GL_DOUBLEBUFFER: ONE(1);
    case GL_STEREO: ONE(0);
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: ONE(c->index_mode ? 0 : 8);
    case GL_INDEX_BITS: ONE(c->index_mode ? 8 : 0);
    case GL_DEPTH_BITS: ONE(c->depth_bits > 0 ? 24 : 0);
    case GL_STENCIL_BITS: ONE(c->stencil_bits > 0 ? 8 : 0);
    case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS:
        ONE(c->index_mode ? 0 : c->accum_bits);
    case GL_POST_CONVOLUTION_RED_SCALE: case GL_POST_CONVOLUTION_GREEN_SCALE: case GL_POST_CONVOLUTION_BLUE_SCALE:
    case GL_POST_CONVOLUTION_ALPHA_SCALE:
        ONE(s->pc_scale[pname - GL_POST_CONVOLUTION_RED_SCALE]);
    case GL_POST_CONVOLUTION_RED_BIAS: case GL_POST_CONVOLUTION_GREEN_BIAS: case GL_POST_CONVOLUTION_BLUE_BIAS:
    case GL_POST_CONVOLUTION_ALPHA_BIAS:
        ONE(s->pc_bias[pname - GL_POST_CONVOLUTION_RED_BIAS]);
    case GL_POST_COLOR_MATRIX_RED_SCALE: case GL_POST_COLOR_MATRIX_GREEN_SCALE: case GL_POST_COLOR_MATRIX_BLUE_SCALE:
    case GL_POST_COLOR_MATRIX_ALPHA_SCALE:
        ONE(s->pcm_scale[pname - GL_POST_COLOR_MATRIX_RED_SCALE]);
    case GL_POST_COLOR_MATRIX_RED_BIAS: case GL_POST_COLOR_MATRIX_GREEN_BIAS: case GL_POST_COLOR_MATRIX_BLUE_BIAS:
    case GL_POST_COLOR_MATRIX_ALPHA_BIAS:
        ONE(s->pcm_bias[pname - GL_POST_COLOR_MATRIX_RED_BIAS]);
    /* the stacks and the rest */
    case GL_LIST_BASE: ONE(s->list_base);
    case GL_LIST_INDEX: ONE(c->list_mode ? c->list_name : 0);
    case GL_LIST_MODE: ONE(c->list_mode);
    case GL_ATTRIB_STACK_DEPTH: ONE(c->attrib_n);
    case GL_CLIENT_ATTRIB_STACK_DEPTH: ONE(c->client_n);
    case GL_NAME_STACK_DEPTH: ONE(c->nnames);
    case GL_RENDER_MODE: ONE(c->render_mode);
    case GL_SELECTION_BUFFER_SIZE: ONE(c->select_size);
    case GL_FEEDBACK_BUFFER_SIZE: ONE(c->fb_size);
    case GL_FEEDBACK_BUFFER_TYPE: ONE(c->fb_type);
    case GL_VERTEX_ARRAY_SIZE: ONE(c->a.vertex.size);
    case GL_VERTEX_ARRAY_TYPE: ONE(c->a.vertex.type);
    case GL_VERTEX_ARRAY_STRIDE: ONE(c->a.vertex.stride);
    case GL_NORMAL_ARRAY_TYPE: ONE(c->a.normal.type);
    case GL_NORMAL_ARRAY_STRIDE: ONE(c->a.normal.stride);
    case GL_COLOR_ARRAY_SIZE: ONE(c->a.color.size);
    case GL_COLOR_ARRAY_TYPE: ONE(c->a.color.type);
    case GL_COLOR_ARRAY_STRIDE: ONE(c->a.color.stride);
    case GL_INDEX_ARRAY_TYPE: ONE(c->a.index.type);
    case GL_INDEX_ARRAY_STRIDE: ONE(c->a.index.stride);
    case GL_TEXTURE_COORD_ARRAY_SIZE: ONE(c->a.tex[c->a.client_unit].size);
    case GL_TEXTURE_COORD_ARRAY_TYPE: ONE(c->a.tex[c->a.client_unit].type);
    case GL_TEXTURE_COORD_ARRAY_STRIDE: ONE(c->a.tex[c->a.client_unit].stride);
    case GL_EDGE_FLAG_ARRAY_STRIDE: ONE(c->a.edge.stride);
    case GL_VERTEX_ARRAY: ONE(c->a.vertex.on);
    case GL_NORMAL_ARRAY: ONE(c->a.normal.on);
    case GL_COLOR_ARRAY: ONE(c->a.color.on);
    case GL_INDEX_ARRAY: ONE(c->a.index.on);
    case GL_TEXTURE_COORD_ARRAY: ONE(c->a.tex[c->a.client_unit].on);
    case GL_EDGE_FLAG_ARRAY: ONE(c->a.edge.on);
    case GL_PIXEL_PACK_BUFFER_BINDING: ONE(0);
    default: return 0;
    }
#undef ONE
#undef COPY
#undef MAT
#undef TMAT
}

#define GETTER(name, T, conv)                                                                                         \
    void name(GLenum pname, T *out)                                                                                   \
    {                                                                                                                 \
        double v[16];                                                                                                 \
        bool norm;                                                                                                    \
        int n = get(pname, v, &norm);                                                                                 \
        if (!n) {                                                                                                     \
            bbgl_error(GL_INVALID_ENUM);                                                                              \
            return;                                                                                                   \
        }                                                                                                             \
        for (int i = 0; i < n; i++)                                                                                   \
            out[i] = conv;                                                                                            \
    }
GETTER(bbgl_GetDoublev, GLdouble, v[i])
GETTER(bbgl_GetFloatv, GLfloat, (GLfloat)v[i])
GETTER(bbgl_GetBooleanv, GLboolean, (GLboolean)(v[i] != 0))
GETTER(bbgl_GetIntegerv, GLint,
       norm ? (GLint)llrint((clampf((float)v[i], -1, 1) * 4294967295.0 - 1) / 2)
            : (GLint)(v[i] > 4294967295.0 ? 2147483647
                      : v[i] > 2147483647.0 ? (GLint)(uint32_t)llrint(v[i]) /* masks: all their bits */
                      : v[i] < -2147483648.0 ? (-2147483647 - 1)
                                             : llrint(v[i])))
