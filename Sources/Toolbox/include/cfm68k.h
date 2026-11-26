/*
 * CFM-68K: the Code Fragment Manager's runtime for 68k code in PEF
 * containers (cfm68k.c).
 */
#ifndef TOOLBOX_CFM68K_H
#define TOOLBOX_CFM68K_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "m68k.h"
#include "mem.h"

struct ppc_cpu;

/* Each exported name's arguments, in longs, as a CFM-68K caller pushes
 * them (cfm68k_gen.c, from the interface definitions). */
typedef struct {
    const char *name;
    uint8_t longs;
} cfm68k_arg_count;
extern const cfm68k_arg_count cfm68k_arg_counts[];
extern const unsigned cfm68k_arg_count_n;
/* A name's count from these and the hand-made table, -1 if not known. */
int cfm68k_arg_longs(const char *name);

/* The current resource file's 'cfrg' 0 names a 68k application fragment. */
bool cfm68k_has_app_fragment(void);
/* A launch: no 68k fragments. */
void cfm68k_reset(void);
/* A CFM-68K application, its process made as a classic one's (seg_launch,
 * whose A5 world is at a5): its fragment and the libraries it imports
 * loaded; the address to start at (its init routines, then main), or 0. */
gaddr cfm68k_launch(const char *app_path, gaddr a5, char *err, size_t errlen);
/* _CodeFragmentDispatch's selector sel with its arguments in regs (as a
 * PowerPC caller's): true if it was for a 68k fragment and is done. */
bool cfm68k_dispatch(uint16_t sel, struct ppc_cpu *regs);
/* Mixed Mode: 68k code called a routine descriptor whose routine is a
 * CFM-68K one (kCFM68kRTA), at transition vector tv; the caller's return
 * address is on top of the stack, its arguments as procInfo pi says.  The
 * routine's address is left on top, for _MixedModeMagic to return to. */
void cfm68k_enter(cpu68k *c, gaddr tv, uint32_t pi);
/* Native code calling a CFM-68K routine (transition vector tv) with the
 * arguments procInfo pi describes; its result. */
uint32_t cfm68k_call(gaddr tv, uint32_t pi, const uint32_t *args, int nargs);
/* p is a CFM-68K program's routine pointer: one of its transition
 * vectors, in a 68k fragment's data, at code in one. */
bool cfm68k_is_tvector(gaddr p);
/* For the debugger: the 68k fragment whose code holds a. */
bool cfm68k_describe(gaddr a, char *frag, size_t fn, uint32_t *frag_off);

/* cfm.c's PEF machinery, which 68k containers share. */
bool cfm_pef_unpack(const uint8_t *p, const uint8_t *end, gaddr out, uint32_t outsize);
bool cfm_pef_relocate(const uint8_t *instr, uint32_t count, const uint32_t *deltas, int nsections, gaddr target,
                      const gaddr *imports, const gaddr *is_routine, uint32_t nimports, char *err, size_t errlen);
gaddr cfm_data_symbol(const char *name);
bool cfm_call_native(struct ppc_cpu *c, gaddr tv);

#endif
