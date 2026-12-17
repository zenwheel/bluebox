/*
 * Blue Box's own OpenGL 1.2 (with the extensions Apple's OpenGL for Mac OS
 * 9 had) and GLU's drawing calls, drawn through the Metal renderer (r3d.h):
 * what Apple's OpenGLLibrary, Conix's aglShdLib and OpenGLUtility give a
 * program (opengl.c turns the guest's calls into these), with no host
 * OpenGL.  The calls have OpenGL's own names (bbgl_api.h makes each a
 * bbgl_ function) and its semantics; a context is an r3d frame (colour,
 * depth and stencil) and the state of the specification's tables.
 *
 * The vertices are transformed, lit, given their texture coordinates and
 * fog distance on the CPU and drawn by the GPU in clip space (which clips
 * them); the fragment state goes with each draw (r3d_glstate).  Selection,
 * feedback, polygon modes other than fill, wide and stippled lines are
 * clipped on the CPU.  Display lists are opengl.c's records, run again.
 */
#ifndef BBGL_H
#define BBGL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "present.h"

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef double GLclampd;
typedef void GLvoid;
typedef long GLintptr;
typedef long GLsizeiptr;

#include "bbgl_enums.h"

/* (named as GLU's own, which opengl.c's saved statics point to) */
typedef struct GLUquadric GLUquadric;
typedef struct GLUquadric GLUquadricObj;

#include "bbgl_api.h"

/* A context: its framebuffer (an r3d frame of the drawable's size), with
 * depth and stencil when asked for, sharing texture objects with `share`
 * (display lists are opengl.c's). */
typedef struct bbgl_ctx bbgl_ctx;
typedef struct r3d_frame r3d_frame;

bool bbgl_available(void);
/* frame: one kept from before (a resumed program's), or NULL for a new one. */
bbgl_ctx *bbgl_create(bbgl_ctx *share, int depth_bits, int stencil_bits, r3d_frame *frame);
void bbgl_destroy(bbgl_ctx *c);
int bbgl_live_contexts(void); /* made and not destroyed, for the tests */
/* The pixel format's buffers: an accumulation buffer of accum_bits a
 * component (0: none), colour index mode instead of RGBA. */
void bbgl_set_modes(bbgl_ctx *c, int accum_bits, bool index_mode);
void bbgl_make_current(bbgl_ctx *c);
bbgl_ctx *bbgl_current(void);
/* The framebuffer's size (a new frame when it changes); the frame. */
void bbgl_resize(bbgl_ctx *c, int width, int height);
r3d_frame *bbgl_frame(bbgl_ctx *c);
/* Everything drawn so far sent to the GPU, and read back late into the
 * frame's buffers (r3d_flush_late): false if it can't be. */
bool bbgl_flush_late(bbgl_ctx *c);
/* The frame so far shown on the GPU without reading it back (r3d_end_shown;
 * the frame going on). */
int bbgl_end_shown(bbgl_ctx *c, const present_3d_place *p, const uint8_t *mask, int depth, int *ring);
/* The GPU's textures let go of (before a snapshot: made again from the
 * texture objects when next drawn with). */
void bbgl_release_textures(bbgl_ctx *c);
/* Hibernating (opengl_hib.c): what of c the gets can't give back or set
 * again, the imaging subset's state (its tables, filters, histogram and
 * minmax, enables, colour matrix stack, scales and biases) and the
 * accumulation buffer's contents, copied into the machine's memory, and
 * loaded into a context made again from it. */
typedef struct bbgl_saved bbgl_saved;
bbgl_saved *bbgl_save(bbgl_ctx *c);
void bbgl_load(bbgl_ctx *c, const bbgl_saved *x);
void bbgl_saved_free(bbgl_saved *x);
size_t bbgl_saved_bytes(const bbgl_saved *x);
/* aglCopyContext: the state groups in mask (glPushAttrib's bits). */
void bbgl_copy(bbgl_ctx *src, bbgl_ctx *dst, GLbitfield mask);

/* opengl.c's display lists, which bbgl runs: whether list `name` exists in
 * the current context's group, and running it (its calls made again). */
bool glh_list_exists(GLuint name);
void glh_list_run(GLuint name);

#endif
