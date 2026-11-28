/*
 * Mac OS 9's vecLib (veclib.c, veclib_int.c): vDSP, vBLAS, vectorOps,
 * vfp, vBasicOps and vBigNum, for PowerPC programs.
 */
#ifndef TOOLBOX_VECLIB_H
#define TOOLBOX_VECLIB_H

#include <stdbool.h>

#include "ppc.h"

/* Whether vecLib's floating-point batches (FFTs, convolutions, vector
 * and matrix arithmetic, the BLAS) go to the host's Accelerate (true on
 * macOS) or Blue Box's own C (Linux; and the reference the tests hold
 * Accelerate to).  Not saved: each host chooses its own. */
extern bool veclib_host;

/* The routine of a vecLib export, or NULL. */
void (*veclib_export_fn(const char *name))(ppc_cpu *);

#endif
