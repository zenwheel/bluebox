/*
 * SGI's polygon tessellator (libtess, from the OpenGL Sample
 * Implementation's GLU, SGI Free Software License B 2.0), under names of
 * its own: glutess_new is gluNewTess and so on, with the same arguments
 * and the same callbacks.  GLU's constants are the caller's (they are
 * GLU's own numbers).  Blue Box's GLU (Sources/Toolbox/glu.c) feeds it a
 * whole polygon in gluTessEndPolygon and passes what it calls back to
 * the program.
 */
#ifndef SGI_TESS_H
#define SGI_TESS_H

typedef struct GLUtesselator glutess;

glutess *glutess_new(void);
void glutess_delete(glutess *tess);
void glutess_property(glutess *tess, unsigned int which, double value);
void glutess_get_property(glutess *tess, unsigned int which, double *value);
void glutess_normal(glutess *tess, double x, double y, double z);
void glutess_callback(glutess *tess, unsigned int which, void (*fn)(void));
void glutess_vertex(glutess *tess, double *coords, void *data);
void glutess_begin_polygon(glutess *tess, void *data);
void glutess_begin_contour(glutess *tess);
void glutess_end_contour(glutess *tess);
void glutess_end_polygon(glutess *tess);

#endif
