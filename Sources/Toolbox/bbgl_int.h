/*
 * Blue Box's OpenGL inside (bbgl.c, bbgl_vtx.c, bbgl_pix.c, bbgl_eval.c,
 * bbglu.c): a context's state, grouped as glPushAttrib's bits group it.
 * The host's memory: a hibernated program's contexts are made again from
 * what opengl_hib.c reads back through the gets.
 */
#ifndef BBGL_INT_H
#define BBGL_INT_H

#include <math.h>
#include <string.h>

#include "bbgl.h"
#include "r3d.h"

enum {
    UNITS = R3D_GL_UNITS, /* GL_MAX_TEXTURE_UNITS, as the Rage 128 and Radeon had */
    LIGHTS = 8,
    CLIPS = R3D_GL_CLIPS,
    MV_DEPTH = 32,
    PROJ_DEPTH = 32,
    TEX_DEPTH = 10,
    ATTRIB_DEPTH = 16,
    CLIENT_DEPTH = 16,
    NAME_DEPTH = 64,
    LIST_NESTING = 64,
    MAX_LEVELS = 13,      /* 4096 */
    MAX_TEXTURE = 2048,   /* GL_MAX_TEXTURE_SIZE, as Mac OS 9's renderers said */
    MAX_3D_TEXTURE = 256,
    MAX_EVAL_ORDER = 30,
    MAX_PIXEL_MAP = 256,
    PIXEL_MAPS = 10,
    CLIENT_UNITS = 8,     /* texture coordinate arrays opengl.c may set (those past UNITS unused) */
    LEVELS_ASKED = 16,    /* levels a get may name (none past MAX_LEVELS) */
};

typedef struct {
    float m[16]; /* column-major, as OpenGL's */
} mat4;

/* ---- Texture objects ---- */

typedef struct {
    int w, h, d, border;
    GLint internal;  /* as the program gave it */
    int base;        /* R3D_GL_ALPHA ... */
    uint32_t *px;    /* w * h * d, 0xAARRGGBB, rows from the bottom (OpenGL's) */
} bbgl_level;

typedef struct bbgl_tex {
    GLuint name;
    GLenum target; /* 0 until first bound */
    bbgl_level level[MAX_LEVELS];
    GLenum min, mag, wrap_s, wrap_t, wrap_r;
    float border[4], priority, min_lod, max_lod;
    int base_level, max_level;
    bool generate;   /* GL_GENERATE_MIPMAP_SGIS */
    int r3d;         /* its host texture, or 0 */
    int r3d_dims, r3d_w, r3d_h, r3d_d, r3d_levels;
    bool dirty;      /* the host's to be made again or filled */
    bool complete;   /* as last looked at */
} bbgl_tex;

/* Texture objects a share group has, by name. */
typedef struct {
    int refs;
    bbgl_tex **tex;
    int ntex, cap;
} bbgl_group;

/* ---- Lights ---- */

typedef struct {
    float ambient[4], diffuse[4], specular[4];
    float position[4];  /* in eye coordinates */
    float spot_dir[3];  /* in eye coordinates */
    float spot_exp, spot_cutoff;
    float att[3];       /* constant, linear, quadratic */
} bbgl_light;

typedef struct {
    float ambient[4], diffuse[4], specular[4], emission[4];
    float shininess;
    float indexes[3];
} bbgl_material;

/* ---- Evaluators ---- */

typedef struct {
    int k;                 /* values a point: 1 to 4 */
    int uorder, vorder;    /* 0: not defined */
    float u1, u2, v1, v2;
    float *pts;            /* uorder * vorder * k */
} bbgl_map;

/* ---- The server's state, by attribute group ---- */

typedef struct {
    /* GL_CURRENT_BIT */
    float color[4], normal[3], tex[UNITS][4], index;
    bool edge;
    float rpos[4], rdist, rcolor[4], rtex[UNITS][4], rindex;
    bool rvalid;
} bbgl_curvals;

typedef struct {
    /* GL_ENABLE_BIT: every enable */
    bool alpha_test, auto_normal, blend, clip[CLIPS], color_material, cull_face, depth_test, dither, fog;
    bool light[LIGHTS], lighting, line_smooth, line_stipple, color_logic_op, index_logic_op;
    bool map1[9], map2[9];
    bool normalize, rescale_normal, point_smooth, offset_fill, offset_line, offset_point;
    bool polygon_smooth, polygon_stipple, scissor_test, stencil_test;
    bool tex1d[UNITS], tex2d[UNITS], tex3d[UNITS], texgen[UNITS][4];
    /* the imaging subset's */
    bool color_table, post_conv_table, post_cm_table, conv1d, conv2d, separable, histogram, minmax;
} bbgl_enables;

typedef struct {
    bbgl_enables e;
    /* GL_CURRENT_BIT */
    bbgl_curvals cur;
    /* GL_POINT_BIT, GL_LINE_BIT */
    float point_size, line_width;
    int stipple_factor;
    uint16_t stipple_pattern;
    /* GL_POLYGON_BIT */
    GLenum cull_mode, front_face, poly_mode[2]; /* front, back */
    float offset_factor, offset_units;
    /* GL_POLYGON_STIPPLE_BIT: rows from the bottom, bit 31 the leftmost */
    uint32_t poly_stipple[32];
    /* GL_PIXEL_MODE_BIT */
    bool map_color, map_stencil;
    int index_shift, index_offset;
    float scale[5], bias[5]; /* red, green, blue, alpha, depth */
    float pc_scale[4], pc_bias[4];   /* after convolution */
    float pcm_scale[4], pcm_bias[4]; /* after the colour matrix */
    float zoom_x, zoom_y;
    GLenum read_buffer;
    int pixmap_size[PIXEL_MAPS];
    float pixmap[PIXEL_MAPS][MAX_PIXEL_MAP];
    /* GL_LIGHTING_BIT */
    bbgl_light light[LIGHTS];
    bbgl_material mat[2]; /* front, back */
    float model_ambient[4];
    bool local_viewer, two_side;
    GLenum color_control, cm_face, cm_mode, shade_model;
    /* GL_FOG_BIT */
    GLenum fog_mode;
    float fog_color[4], fog_density, fog_start, fog_end, fog_index;
    /* GL_DEPTH_BUFFER_BIT */
    GLenum depth_func;
    float clear_depth;
    bool depth_mask;
    /* GL_ACCUM_BUFFER_BIT */
    float clear_accum[4];
    /* GL_STENCIL_BUFFER_BIT */
    GLenum stencil_func, stencil_fail, stencil_zfail, stencil_zpass;
    GLint stencil_ref, clear_stencil;
    GLuint stencil_mask, stencil_writemask;
    /* GL_VIEWPORT_BIT */
    GLint viewport[4];
    float depth_near, depth_far;
    /* GL_TRANSFORM_BIT */
    GLenum matrix_mode;
    double clip_plane[CLIPS][4]; /* in eye coordinates */
    /* GL_COLOR_BUFFER_BIT */
    GLenum alpha_func, blend_src, blend_dst, blend_eq, logic_op, draw_buffer;
    float alpha_ref, blend_color[4], clear_color[4], clear_index;
    bool color_mask[4];
    GLuint index_mask;
    /* GL_HINT_BIT */
    GLenum hint_persp, hint_point, hint_line, hint_poly, hint_fog, hint_mipmap;
    /* GL_EVAL_BIT */
    int grid1_n, grid2_n[2];
    float grid1[2], grid2[4];
    /* GL_LIST_BIT */
    GLuint list_base;
    /* GL_TEXTURE_BIT */
    int active_unit;
    GLuint bound[UNITS][3]; /* 1D, 2D, 3D */
    GLenum env_mode[UNITS];
    float env_color[UNITS][4];
    /* GL 1.3's texture combiner (env_mode GL_COMBINE): the RGB and alpha
     * functions, each argument's source and operand, and the two scales. */
    GLenum combine_rgb[UNITS], combine_alpha[UNITS];
    GLenum src_rgb[UNITS][3], src_alpha[UNITS][3];
    GLenum operand_rgb[UNITS][3], operand_alpha[UNITS][3];
    float rgb_scale[UNITS], alpha_scale[UNITS];
    GLenum texgen_mode[UNITS][4];
    double obj_plane[UNITS][4][4], eye_plane[UNITS][4][4];
    /* GL_SCISSOR_BIT */
    GLint scissor[4];
} bbgl_server;

/* The texture parameters glPushAttrib(GL_TEXTURE_BIT) keeps for each bound
 * texture. */
typedef struct {
    GLenum min, mag, wrap_s, wrap_t, wrap_r;
    float border[4], priority, min_lod, max_lod;
    int base_level, max_level;
    bool generate;
} bbgl_texparams;

typedef struct {
    GLbitfield mask;
    bbgl_server s;
    bbgl_texparams tp[UNITS][3];
} bbgl_attrib;

/* ---- The imaging subset (bbgl_img.c) ---- */

enum { TABLE_MAX = 256, CONV_MAX = 11 }; /* GL_MAX_COLOR_TABLE_WIDTH, GL_MAX_CONVOLUTION_WIDTH and HEIGHT */

/* A colour table: its entries as RGBA (the components its format lacks
 * unused), scaled and biased as loaded. */
typedef struct {
    int width;
    GLenum format; /* its internal format; 0: none */
    float scale[4], bias[4];
    float *t;      /* width * 4 */
} bbgl_ctable;

/* A convolution filter: 1D, 2D, or separable (its row then its column). */
typedef struct {
    int w, h;
    GLenum format;
    GLenum border_mode;
    float border_color[4], scale[4], bias[4];
    float *f;      /* w * h * 4, rows from the bottom; separable: w * 4 then h * 4 */
} bbgl_filter;

typedef struct {
    bbgl_ctable table[3], proxy[3];   /* COLOR_TABLE, POST_CONVOLUTION, POST_COLOR_MATRIX */
    bbgl_filter filter[3];            /* CONVOLUTION_1D, CONVOLUTION_2D, SEPARABLE_2D */
    int hist_width, proxy_hist_width;
    GLenum hist_format, proxy_hist_format;
    bool hist_sink, proxy_hist_sink;
    uint32_t *hist;                   /* hist_width * 4 counts */
    GLenum minmax_format;
    bool minmax_sink;
    float min[4], max[4];
} bbgl_imaging;

/* ---- The client's ---- */

typedef struct {
    bool on;
    int size;
    GLenum type;
    int stride;
    const void *ptr;
} bbgl_array;

typedef struct {
    bool swap, lsb;
    int row_length, skip_rows, skip_pixels, alignment, image_height, skip_images;
} bbgl_store;

typedef struct {
    bbgl_array vertex, normal, color, index, edge, tex[CLIENT_UNITS];
    int client_unit;
} bbgl_arrays;

typedef struct {
    GLbitfield mask;
    bbgl_store pack, unpack;
    bbgl_arrays a;
} bbgl_client_attrib;

/* A vertex as the pipeline has it, ready for the GPU (r3d_glvertex) with
 * what the CPU's paths need besides: its edge flag. */
typedef struct {
    r3d_glvertex v;
    bool edge;
} bbgl_vert;

struct bbgl_ctx {
    bbgl_group *group;
    r3d_frame *frame;
    int width, height, depth_bits, stencil_bits;
    GLenum error;
    bbgl_server s;
    /* matrices */
    mat4 mv[MV_DEPTH], proj[PROJ_DEPTH], tex[UNITS][TEX_DEPTH], color[2];
    int mv_n, proj_n, tex_n[UNITS], color_n;
    bool mv_inv_ok;  /* mv_inv is the modelview's inverse transpose */
    mat4 mv_inv;
    bool tex_identity[UNITS];
    /* textures named 0, the context's own */
    bbgl_tex def[UNITS][3];
    /* evaluators: GL_MAP1_COLOR_4 ... GL_MAP1_VERTEX_4, and the MAP2s */
    bbgl_map map1[9], map2[9];
    /* attribute stacks */
    bbgl_attrib attrib[ATTRIB_DEPTH];
    int attrib_n;
    bbgl_client_attrib client[CLIENT_DEPTH];
    int client_n;
    /* the client's */
    bbgl_store pack, unpack;
    bbgl_arrays a;
    /* display lists */
    GLenum list_mode; /* 0, GL_COMPILE or GL_COMPILE_AND_EXECUTE */
    GLuint list_name;
    int list_depth;
    /* selection and feedback */
    GLenum render_mode;
    GLuint *select_buf;
    int select_size, select_pos, hits;
    bool select_overflow, hit;
    float hit_min, hit_max;
    GLuint names[NAME_DEPTH];
    int nnames;
    GLfloat *fb_buf;
    int fb_size, fb_pos;
    GLenum fb_type;
    bool fb_overflow;
    /* between glBegin and glEnd */
    bool in_begin;
    GLenum prim;
    bbgl_vert *verts;
    int nverts, capverts;
    /* the GPU's state for the next draws, made again when dirty */
    bool gpu_dirty;
    r3d_glstate gpu;
    /* textures made for one draw (pixels, bitmaps), let go of once sent */
    int *temp_tex;
    int ntemp, captemp;
    /* bitmaps' textures, by their bits */
    struct bbgl_bitmap *bitmaps;
    int nbitmaps;
    /* the pixel format's: accumulation buffer bits (0: none), colour
     * index mode (the index in each colour channel of the frame) */
    int accum_bits;
    bool index_mode;
    float *accum; /* accum_w * accum_h * 4, rows from the bottom; made at first use */
    int accum_w, accum_h;
    bbgl_imaging img;
};

extern bbgl_ctx *bbgl_cur;
#define CTX bbgl_cur

/* An error, the first one kept until glGetError (BLUEBOX_GL_ERRORS=1: each
 * said on stderr with the call it came from). */
void bbgl_error_at(GLenum e, const char *where);
#define bbgl_error(e) bbgl_error_at((e), __func__)
/* Calls compiled into a list that isn't run: whether this one is skipped. */
#define LISTED() (CTX->list_mode == GL_COMPILE)
/* The GPU's state is to be made again (a state call changed something). */
#define DIRTY() (CTX->gpu_dirty = true)

/* matrices (bbgl.c) */
void mat_identity(mat4 *m);
void mat_mul(mat4 *r, const mat4 *a, const mat4 *b);
bool mat_invert(mat4 *r, const mat4 *m);
void mat_transform(const mat4 *m, const float in[4], float out[4]);
mat4 *bbgl_top(void); /* the current matrix mode's */
const mat4 *bbgl_mv_inverse(void);
bool bbgl_is_identity(const mat4 *m);

/* the vertex pipeline (bbgl_vtx.c) */
void bbgl_vertex4(float x, float y, float z, float w);
void bbgl_track_color(void);
void bbgl_light_vertex(const float eye[4], const float normal[3], const float color[4], float out_f[4],
                       float out_b[4], float spec_f[4], float spec_b[4]);
void bbgl_flush_gpu(void);
const r3d_glstate *bbgl_gpu_state(void);
void bbgl_raster_pos4(float x, float y, float z, float w);
/* a draw of window-space quads (pixels, bitmaps): x y in window pixels
 * from the bottom left, z the window depth; unit 0 textured by `texture`
 * from (s0, t0) to (s1, t1) */
void bbgl_draw_window_rect(int mode, int texture, float x0, float y0, float x1, float y1, float z, const float color[4],
                           float s0, float t0, float s1, float t1);
void bbgl_temp_texture(int texture);
void bbgl_free_temps(void);
/* selection and feedback (bbgl_vtx.c) */
void bbgl_select_hit(float zmin, float zmax);
void bbgl_feedback_token(float v);
void bbgl_feedback_vertex(const r3d_glvertex *v, int width, int height);
void bbgl_write_hit(void);

/* textures (bbgl_pix.c) */
bbgl_tex *bbgl_tex_get(GLuint name, bool make);
bbgl_tex *bbgl_bound(int unit, int dims);
void bbgl_tex_free(bbgl_tex *t);
int bbgl_tex_host(bbgl_tex *t, int *dims, int *base); /* made and filled for a draw; 0: not complete */
void bbgl_tex_params(bbgl_tex *t, bbgl_texparams *p, bool save);
/* pixels: unpacked from the program's memory into 32-bit pixels and
 * floats (RGBA, 0 to 1), with the transfer state applied */
bool bbgl_unpack_rgba(int w, int h, int d, GLenum format, GLenum type, const void *data, float *out);
bool bbgl_format_ok(GLenum format, GLenum type);
/* RGBA floats packed into the program's memory by the packing state. */
void bbgl_pack_image(int w, int h, int d, GLenum format, GLenum type, const float *rgba, void *data);
/* The same for counts (the histogram's: not normalized). */
void bbgl_pack_counts(int w, GLenum format, GLenum type, const float *counts, void *data);
/* A table's, filter's or minmax's values packed: luminance their red
 * (not the sum of the three, as glReadPixels has it). */
void bbgl_pack_table(int w, int h, GLenum format, GLenum type, const float *rgba, void *data);
/* An image unpacked with no transfer (colour tables, filters). */
bool bbgl_unpack_plain(int w, int h, GLenum format, GLenum type, const void *data, float *out);
/* The colour buffer's pixels read as RGBA floats (rows from the bottom). */
bool bbgl_read_rgba(int x, int y, int w, int h, float *rgba);
int bbgl_base_of(GLint internal);
void bbgl_bitmaps_free(bbgl_ctx *c);

/* the imaging subset (bbgl_img.c): the colour table's stage of the
 * pixel transfer, and those after it a pixel at a time (when no
 * convolution is on: else bbgl_convolve does them); a whole image
 * convolved (the size it has after it into *w, *h; dims the image's: 1
 * or 2), the rest of the stages done; whether the histogram or minmax
 * keeps the pixels (nothing drawn or stored) */
void bbgl_img_table(float c[4]);
void bbgl_img_post(float c[4]);
bool bbgl_img_convolving(int dims);
float *bbgl_convolve(float *rgba, int *w, int *h, int dims);
bool bbgl_img_sinks(void);
bool bbgl_img_any(void); /* any of its stages on (no fast paths) */
void bbgl_img_free(bbgl_ctx *c);
/* colour index mode (bbgl_vtx.c): an index as the frame keeps it */
void bbgl_index_color(float index, float out[4]);
/* the accumulation buffer cleared (bbgl_pix.c) */
void bbgl_accum_clear(void);

/* evaluators (bbgl_eval.c) */
void bbgl_maps_free(bbgl_ctx *c);
int bbgl_map_index(GLenum target, int *dims);

/* the state (bbgl.c) */
void bbgl_set_enable(GLenum cap, bool on);
bool bbgl_get_enable(GLenum cap, bool *ok);

static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

#endif
