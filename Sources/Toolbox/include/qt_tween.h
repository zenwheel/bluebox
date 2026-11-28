/* QuickTime's tweens (qt_tween.c), for the tween media's tracks too. */
#ifndef QT_TWEEN_H
#define QT_TWEEN_H

#include <stddef.h>
#include <stdint.h>

/* A tween's value percent (0 to 1) of the way through it: the tween atom
 * (a 'twen') of an atom container in host memory, its data atom (0: its
 * first), into *out (malloc'd, *len bytes), its type in *type.  An error
 * (featureUnsupported, invalidAtomErr) or noErr. */
int16_t qt_tween_value(const uint8_t *c, size_t n, uint32_t tween, uint32_t data_atom, double percent, uint8_t **out,
                       size_t *len, uint32_t *type);

/* The percent of a tween at a time (in its own units) into a stretch of
 * the given duration: its start offset and duration ('twst', 'twdu'). */
double qt_tween_percent(const uint8_t *c, size_t n, uint32_t tween, double at, double duration);

#endif
