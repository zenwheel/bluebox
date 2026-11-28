/*
 * The native SDK's private side (docs/SDK.md): what the shims (sdk_gen.c)
 * and the hand-written parts share.  The public names (BlueBoxSDK.h) and
 * the Toolbox core's (tb_protos_gen.h, guest memory, the 68k CPU) meet
 * here; the core's internal header (tb_internal.h) is left out, as its
 * error and event constants have the classic names the public header
 * gives the program.
 */
#ifndef SDK_INTERNAL_H
#define SDK_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "BlueBoxSDK.h"
#include "mem.h"
#include "m68k.h"
#include "trap.h"
#include "tb_protos_gen.h"

extern cpu68k *g_cpu; /* the machine's one CPU (machine.c) */
void machine_pass_time(uint64_t ns); /* headless: the instruction clock moves on (trap.c) */

/* A reference's guest address, and the reference to a guest address.  A
 * reference is the address itself in a pointer's clothing: (WindowPtr)-1
 * ("in front of all") truncates to $FFFFFFFF, as it should. */
#define SDK_G(ref) ((gaddr)(uintptr_t)(ref))
#define SDK_N(g) ((void *)(uintptr_t)(gaddr)(g))

/* A call's guest copies: on the 68k stack below A7 (put back by
 * sdk_leave), or for anything large a guest NewPtr freed then. */
enum { SDK_FRAME_BLOCKS = 8 };
typedef struct {
    uint32_t sp;
    int nblocks;
    gaddr blocks[SDK_FRAME_BLOCKS];
    const char *name;
} sdk_frame;

void sdk_enter(sdk_frame *f, const char *name);
void sdk_leave(sdk_frame *f);
gaddr sdk_alloc(sdk_frame *f, size_t n);
/* A Pascal string's copy in a 256-byte block (0 for NULL), and a result
 * copied back. */
gaddr sdk_pstr_in(sdk_frame *f, const unsigned char *s);
void sdk_pstr_out(gaddr g, unsigned char *s);
/* n bytes of host memory copied for the call (0 for NULL). */
gaddr sdk_buf_in(sdk_frame *f, const void *p, size_t n);
/* A guest copy of a native handle's NavTypeList, in the guest's byte order,
 * for a call that only reads it (the caller disposes of it; 0 for NULL). */
gaddr sdk_NavTypeList_handle_in(Handle h);

/* Callbacks: each kind a native the slots' stubs jump to (sdk_gen.c's
 * table, in sdk.yaml's order). */
typedef struct {
    const char *name;
    native_fn fn;
} sdk_callback_kind;
extern const sdk_callback_kind sdk_callback_kinds[];
extern const int sdk_callback_kind_count;
/* A slot for proc: its stub's guest address (0 when none is left). */
gaddr sdk_callback_new(int kind, void (*proc)(void));
void sdk_callback_dispose(int kind, gaddr stub);
/* The host procedure in a slot, if it is of that kind. */
void (*sdk_callback_proc(int kind, int slot))(void);

/* The QuickDraw globals' thePort, in guest memory (sdk_runtime.c). */
gaddr sdk_qd_globals(void);

#endif
