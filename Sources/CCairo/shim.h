/* cairo, its PDF back end, and fontconfig: the Linux host's printing
 * (Sources/BlueBoxHost/PrintCairo.swift draws the Printing Manager's pages
 * into PDF with them).  Included by their folder, so no pkg-config search
 * path is needed (SwiftPM would look for one on macOS too, and warn). */
#include <cairo/cairo.h>
#include <cairo/cairo-pdf.h>
#include <fontconfig/fontconfig.h>

/* cairo-ft.h's one call used here: it would also want FreeType's headers,
 * which live outside the include path. */
cairo_font_face_t *cairo_ft_font_face_create_for_pattern(FcPattern *pattern);
