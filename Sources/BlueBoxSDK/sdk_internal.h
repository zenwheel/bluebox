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

#include <pthread.h>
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
/* A volume's parameters (the Mac's 20 bytes at gb) as the program's GetVolParmsInfoBuffer. */
long sdk_volparms_out(char *hb, long want, gaddr gb);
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
/* The host procedure in a slot, if it is of that kind (its context is
 * BBCallbackContext's from then until the next is called). */
void (*sdk_callback_proc(int kind, int slot))(void);
/* A kind of the hand-written parts' own: its number (the same for the same
 * native). */
int sdk_callback_kind_add(const char *name, native_fn fn);
/* The slot whose stub is at stub, or -1. */
int sdk_callback_slot_of(gaddr stub);

/* A callback runs on whichever thread the Toolbox calls it from (a host
 * panel asks for a file filter's answer on AppKit's thread while the
 * machine's waits in the call): that thread owns the machine meanwhile. */
typedef pthread_t sdk_owner;
sdk_owner sdk_callback_enter(void);
void sdk_callback_leave(sdk_owner saved);

/* A pointer-wide value the Toolbox keeps for the program (a handler's
 * refcon, Navigation's callBackUD) as a 32-bit token, and back. */
uint32_t sdk_refcon_in(const void *v);
void *sdk_refcon_out(uint32_t token);

/* A THPrint's guest copy for a call (sdk_print.c): the open document's own
 * when it is that document's record; _out copies it back and disposes of
 * it unless the document keeps it. */
gaddr sdk_TPrint_handle_in(Handle h);
void sdk_TPrint_handle_out(Handle h, gaddr g);

/* Converters sdk_gen.c exports (exported_records, and records kept in
 * native handles), and the hand records' (sdk_nav.c). */
void sdk_put_TPrint(gaddr g, const TPrint *n);
void sdk_get_TPrint(gaddr g, TPrint *n);
void sdk_put_EventRecord(gaddr g, const EventRecord *n);
void sdk_get_EventRecord(gaddr g, EventRecord *n);
void sdk_put_FInfo(gaddr g, const FInfo *n);
void sdk_get_FInfo(gaddr g, FInfo *n);
void sdk_put_FXInfo(gaddr g, const FXInfo *n);
void sdk_get_FXInfo(gaddr g, FXInfo *n);
void sdk_put_DInfo(gaddr g, const DInfo *n);
void sdk_get_DInfo(gaddr g, DInfo *n);
void sdk_put_DXInfo(gaddr g, const DXInfo *n);
void sdk_get_DXInfo(gaddr g, DXInfo *n);
void sdk_put_AEDesc(gaddr g, const AEDesc *n);
void sdk_get_AEDesc(gaddr g, AEDesc *n);
void sdk_put_StandardFileReply(gaddr g, const StandardFileReply *n);
void sdk_get_StandardFileReply(gaddr g, StandardFileReply *n);
extern const unsigned sdk_guest_size_StandardFileReply;
void sdk_put_CInfoPBRec(sdk_frame *f, gaddr g, const CInfoPBRec *n);
void sdk_get_CInfoPBRec(gaddr g, CInfoPBRec *n);
void put_NavCBRec(gaddr g, const NavCBRec *n);
void get_NavCBRec(gaddr g, NavCBRec *n);
void put_NavFileOrFolderInfo(gaddr g, const NavFileOrFolderInfo *n);
void get_NavFileOrFolderInfo(gaddr g, NavFileOrFolderInfo *n);

/* The native handle whose data holds p, or NULL (sdk_memory.c). */
Handle sdk_handle_holding(const void *p);

/* LaunchApplication's handler for a headless run (sdk_process.c). */
void sdk_install_launcher(bool headless);

/* The QuickDraw globals' thePort, in guest memory (sdk_runtime.c). */
gaddr sdk_qd_globals(void);

#endif
