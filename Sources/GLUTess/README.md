# GLUTess

SGI's polygon tessellator (libtess, by Eric Veach, 1994), from the OpenGL
Sample Implementation's GLU as Mesa keeps it (gitlab.freedesktop.org/mesa/glu,
`src/libtess`, master of 2026-11). This directory is licensed under the SGI
Free Software License B, version 2.0 (`LICENSE.FreeB`, and the notice at the
top of each file); the rest of Blue Box is MIT licensed and uses it only
through `include/sgi_tess.h`.

Blue Box's changes: the entry points take names of their own
(`GL/glu.h` here renames `gluNewTess` to `glutess_new` and so on, so they
never meet the host's GLU), `GL/glu.h` and `gluos.h` give the types and
constants without the host's OpenGL headers. The algorithm is untouched.
`Sources/Toolbox/glu.c` drives it for the programs' GLU (OpenGLUtility,
Conix's gluShdLib) and for the trimmed regions of NURBS surfaces.
