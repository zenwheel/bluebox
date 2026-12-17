/*
 * OpenGL as Apple's OpenGL for Mac OS 9 (OpenGLLibrary and OpenGLUtility)
 * uses it: opengl.c has the gl and glu calls and the contexts (Blue Box's
 * own OpenGL, bbgl.c, drawn by the Metal renderer), agl.c the AGL calls
 * that make them and show their frames.
 */
#ifndef HOSTGL_H
#define HOSTGL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mem.h"
#include "ppc_bridge.h"
#include "present.h"

/* A host context: its own framebuffer (a colour buffer and, when asked
 * for, a depth and stencil buffer) of the drawable's size. */
typedef struct hostgl_ctx hostgl_ctx;

/* Whether this host can render OpenGL (Metal on macOS; not Linux yet). */
bool hostgl_available(void);
/* A context with depth_bits of depth and stencil_bits of stencil (0: none),
 * sharing textures and display lists with `share`; NULL when it can't be. */
hostgl_ctx *hostgl_create(hostgl_ctx *share, int depth_bits, int stencil_bits);
void hostgl_destroy(hostgl_ctx *h);
/* Its pixel format's other buffers: an accumulation buffer of accum_bits
 * a component (0: none), colour index mode instead of RGBA. */
void hostgl_set_modes(hostgl_ctx *h, int accum_bits, bool index_mode);
/* The context the program's gl calls go to (NULL: none, and they do nothing). */
void hostgl_set_current(hostgl_ctx *h);
/* The framebuffer's size; the first time, the viewport and scissor box
 * become the whole of it, as attaching a drawable does. */
void hostgl_resize(hostgl_ctx *h, int width, int height);
/* Copy part of the colour buffer (x, y from its bottom left) into guest
 * memory at dst, top row first, as 32-bit pixels (xRGB, big-endian). */
void hostgl_read_frame(hostgl_ctx *h, int x, int y, int width, int height, gaddr dst, uint32_t row_bytes);
/* The same, not waited for (lateframe.c): the rectangle read into a
 * buffer of the context's own while the GPU finishes, and
 * hostgl_collect_frame puts the oldest so read into guest memory (as
 * hostgl_read_frame does; dst 0: let go of), waiting only if the GPU
 * hasn't finished it yet.  Two at most wait; a third lets the oldest go.
 * False when it can't be done (no host context): read it now instead. */
bool hostgl_read_late(hostgl_ctx *h, int x, int y, int width, int height);
bool hostgl_collect_frame(hostgl_ctx *h, gaddr dst, uint32_t row_bytes);
/* Shown on the GPU without reading it back (r3d_end_shown: at place p,
 * scaled as it says, where mask is not 0): 1, or 0 if ended but
 * not shown, -1 if it can't be (read it late instead).  Then, when the
 * guest's memory wants it: buffer ring's rectangle read into guest memory
 * as hostgl_read_frame does (dst 0: only read), and no longer shown. */
int hostgl_show_late(hostgl_ctx *h, const present_3d_place *p, const uint8_t *mask, int depth, int *ring);
bool hostgl_shown_frame(hostgl_ctx *h, int ring, int x, int y, int width, int height, gaddr dst, uint32_t row_bytes);
void hostgl_shown_hide(hostgl_ctx *h);
/* The frame of an aglSwapBuffers waiting to be shown (agl.c), shown now. */
void agl_late_finish(void);
void agl_late_reset(void); /* let go of, unshown */
/* aglCopyContext: the state in mask (glPushAttrib's bits) from src to dst. */
void hostgl_copy_state(hostgl_ctx *src, hostgl_ctx *dst, uint32_t mask);
/* aglUseFont: display list `list` draws one glyph, a 1-bit bitmap of
 * width by height (rows top first, row_bytes each) with its origin at
 * (xorig, yorig) from the bitmap's bottom left, advancing xmove. */
void hostgl_glyph_list(uint32_t list, int width, int height, int row_bytes, float xorig, float yorig, float xmove,
                       const uint8_t *bits);

/* The gl and glu exports (opengl.c), empty without a host OpenGL. */
extern const ppc_export gl_exports[];
extern const unsigned gl_export_count;
/* OpenGLMemory's exports (glm.c), and their state let go of with a
 * program's memory. */
extern const ppc_export glm_exports[];
extern const unsigned glm_export_count;
void glm_reset(void);
/* The AGL exports (agl.c). */
extern const ppc_export agl_exports[];
extern const unsigned agl_export_count;
/* Conix's AGL (aglShdLib, agl.c): its calls whose forms differ from
 * Apple's, by name, or NULL. */
void (*agl_conix_export_fn(const char *name))(ppc_cpu *);

/* AGL's macro dispatch (agl_macro.c): a context's table of transition
 * vectors, one per OpenGL 1.1 call, and the vectors themselves (8 bytes
 * each) in guest memory. */
enum { AGL_DISPATCH_COUNT = 336 };
void agl_macro_fill(gaddr table, gaddr vectors);

/* Guest memory gone (machine reset): the strings and names made in it. */
void hostgl_reset(void);

/* GLU's tessellators, NURBS and strings (glu.c), Blue Box's own, by
 * name, or NULL; their objects let go of with guest memory. */
void (*glu_export_fn(const char *name))(ppc_cpu *);
void glu_reset(void);

/* Hibernating (opengl_hib.c): why a context cannot be saved as it is, or
 * NULL; before the snapshot each context's state read back into the
 * machine, after it let go of; resumed, each context made again from it
 * at its first use.  hostgl_saved_bytes and hostgl_display_lists: what
 * the machine holds for it, for the tests. */
const char *hostgl_blocker(void);
void hostgl_before_hibernate(void);
void hostgl_after_hibernate(void);
void hostgl_after_resume(void);
/* A save point about to be put back in this process: each context's state
 * read back into the machine (should the restore fail, it is made again
 * from it), then the host's contexts let go of, which the snapshot's
 * contexts would otherwise leave behind for good.  hostgl_live_contexts:
 * those the host has, for the tests. */
void hostgl_before_restore(void);
int hostgl_live_contexts(void);
size_t hostgl_saved_bytes(void);
int hostgl_display_lists(void);

/* glFlush or glFinish from the program: AGL shows the frame of a
 * single-buffered context, or one the program drew to the front of
 * (agl.c). */
void agl_flushed(bool front);
/* Contexts and pixel formats gone with the program (machine reset). */
void agl_reset(void);

#endif
