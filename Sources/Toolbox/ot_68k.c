/*
 * Open Transport for 68k programs, and for the 68k code in PowerPC ones.
 *
 * A 68k program links Apple's static glue (OpenTransportApp.o, OpenTransport.o,
 * OpenTptInet.o, ...).  Its calls go through stubs that jump to a function
 * pointer they cache, or the first time to the Shared Library Manager's
 * dispatcher, with A0 at the stub's record (the library class to load, as a
 * string, and the function's index in it).  Its start-up asks Gestalt for
 * Open Transport, finds the manager through the Expand Memory record (a
 * pointer at offset $10C to the manager's global, which holds the manager
 * object at $10 and the dispatcher's address at $88) and has the manager
 * initialise itself and load the libraries.
 *
 * Here the manager is ours (aslm.c), there from startup.  Its dispatcher
 * asks this file for the classes of Open Transport's sets: the function is
 * looked up in the table the glue's own declarations give (ot_68k_table.c,
 * with the STREAMS kernel's set for a 68k Mac's modules), bound to a
 * native routine, and the dispatcher jumps to it with the caller's stack
 * as it was.  That routine takes
 * the arguments off the stack by the function's convention (the Open
 * Transport calls are Pascal, or C for the lower-case names), runs the same
 * implementation a PowerPC caller gets, and returns the result in its slot
 * or D0.  Notifiers and other callbacks the program gives are called as 68k
 * code.
 */
#include <stdio.h>
#include <string.h>

#include "aslm.h"
#include "machine.h"
#include "ot_68k.h"
#include "ot_internal.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

static gaddr unsupported_stub;
/* The native routine bound to each table entry, the kernel's table's from
 * KERNEL_ROWS on. */
enum { KERNEL_ROWS = 512 };
static gaddr stub_of[1024];
static const ot68k_fn *bound[8192];        /* a native's table entry, by native index */
static void (*impl[1024])(ppc_cpu *);

static unsigned row_of(const ot68k_fn *f)
{
    if (f >= ot68k_kernel_functions && f < ot68k_kernel_functions + ot68k_kernel_function_count)
        return KERNEL_ROWS + (unsigned)(f - ot68k_kernel_functions);
    return (unsigned)(f - ot68k_functions);
}

/* Return from a routine the 68k code called with a C stack frame: the return
 * address popped, the result in D0. */
static void return_c(cpu68k *c, uint32_t result)
{
    c->d[0] = result;
    uint32_t sp = c->a[7];
    c->pc = rd32(sp);
    c->a[7] = sp + 4;
}

/* ---- Binding ---- */

static const ot68k_fn *lookup(const char *lib, int index)
{
    for (unsigned i = 0; i < ot68k_function_count; i++)
        if (ot68k_functions[i].index == index && !strcmp(ot68k_functions[i].lib, lib))
            return &ot68k_functions[i];
    for (unsigned i = 0; i < ot68k_kernel_function_count; i++)
        if (ot68k_kernel_functions[i].index == index && !strcmp(ot68k_kernel_functions[i].lib, lib))
            return &ot68k_kernel_functions[i];
    return NULL;
}

static void adapter(cpu68k *c, uint16_t tw);

static gaddr bind_function(const ot68k_fn *f)
{
    unsigned i = row_of(f);
    if (!stub_of[i]) {
        stub_of[i] = native_register(adapter, f->name, 0);
        int ni = native_index_for(stub_of[i]);
        if (ni >= 0 && (unsigned)ni < sizeof bound / sizeof bound[0])
            bound[ni] = f;
        impl[i] = cfm_export_fn(f->name);
    }
    return stub_of[i];
}

/* The unsupported call: C, nothing popped, kOTNotSupportedErr in D0. */
static void unsupported(cpu68k *c, uint16_t tw)
{
    (void)tw;
    return_c(c, (uint32_t)kOTNotSupportedErr);
}

/* The routine for a function of Open Transport's sets, for the Shared
 * Library Manager's dispatcher (aslm.c): bound to its native the first
 * time; a function the table doesn't describe answers kOTNotSupportedErr. */
gaddr ot_68k_routine(const char *cls, int index)
{
    const ot68k_fn *f = lookup(cls, index);
    if (f && f->conv != '?')
        return bind_function(f);
    if (!f && !ot_68k_has_set(cls))
        return 0;
    LOGF(LOG_UNIMPL, "OT 68k: %s #%d%s%s not supported\n", cls, index, f ? " " : "", f ? f->name : "");
    if (!unsupported_stub)
        unsupported_stub = native_register(unsupported, "OT unsupported", 0);
    return unsupported_stub;
}

bool ot_68k_has_set(const char *cls)
{
    for (unsigned i = 0; i < ot68k_function_count; i++)
        if (!strcmp(ot68k_functions[i].lib, cls))
            return true;
    return !strcmp(cls, "OTKrnl$mps");
}

/* The routine for a table entry: its arguments off the stack, the
 * implementation run, the result and the return. */
static void adapter(cpu68k *c, uint16_t tw)
{
    (void)tw;
    int ni = native_index_for(c->op_pc);
    const ot68k_fn *f = ni >= 0 ? bound[ni] : NULL;
    if (!f) {
        unsupported(c, 0);
        return;
    }
    unsigned entry = row_of(f);
    uint32_t sp = c->a[7], ret = rd32(sp);
    LOGF(LOG_TRAPS, "OT 68k: %s (from %08X)\n", f->name, ret);
    size_t n = strlen(f->sig);
    uint32_t args[24] = { 0 };
    uint32_t popped = 0;
    if (n > 24)
        n = 24;
    if (f->conv == 'P') {
        /* Pascal: the last argument was pushed last; a byte sits in the high
         * half of a word, and everything is at least a word */
        uint32_t off = 4;
        for (size_t i = n; i-- > 0;) {
            switch (f->sig[i]) {
            case 'l': args[i] = rd32(sp + off); off += 4; break;
            case 'w': args[i] = rd16(sp + off); off += 2; break;
            default: args[i] = rd8(sp + off); off += 2; break;
            }
        }
        popped = off - 4;
    } else {
        for (size_t i = 0; i < n; i++)
            args[i] = rd32(sp + 4 + 4 * (uint32_t)i);
    }
    static ppc_cpu regs;
    ppc_cpu saved = regs;
    memset(&regs, 0, sizeof regs);
    for (size_t i = 0; i < n; i++)
        regs.gpr[3 + i] = args[i];
    bool was = ot_from_68k;
    ot_from_68k = true;
    if (impl[entry]) {
        impl[entry](&regs);
        const char *nm = f->name;
        if (!strncmp(nm, "OTCreateDeferredTask", 20) || !strncmp(nm, "OTCreateSystemTask", 18) ||
            !strncmp(nm, "OTCreateTimerTask", 17))
            ot_note_68k_proc(args[0]); /* the task's routine is 68k code */
    } else {
        regs.gpr[3] = (uint32_t)kOTNotSupportedErr;
    }
    ot_from_68k = was;
    uint32_t result = regs.gpr[3];
    regs = saved;
    if (f->conv == 'P') {
        gaddr slot = sp + 4 + popped;
        switch (f->ret) {
        case 'l': wr32(slot, result); break;
        case 'w': wr16(slot, (uint16_t)result); break;
        case 'b': wr8(slot, (uint8_t)result); break;
        default: break;
        }
        c->d[0] = result;
        c->a[7] = slot;
        c->pc = ret;
    } else {
        return_c(c, f->ret == 'v' ? c->d[0] : result);
    }
}

/* ---- Snapshots made before ---- */

/* The natives of the stand-in this file had before the manager was
 * aslm.c's (a snapshot of a 68k Open Transport program then holds their
 * stubs in its guest memory, and its table of natives names these
 * routines): they go on to the manager's. */
__attribute__((used)) static void slm_ok(cpu68k *c, uint16_t tw)
{
    (void)tw;
    return_c(c, 0);
}

__attribute__((used)) static void slm_init(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr var = rd32(c->a[7] + 8), g = aslm_global68();
    if (var && g)
        wr32(var, rd32(g + ASLM_G_ROOT));
    return_c(c, 0);
}

__attribute__((used)) static void slm_cleanup(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr var = rd32(c->a[7] + 8);
    if (var)
        wr32(var, 0);
    return_c(c, 0);
}

__attribute__((used)) static void dispatch(cpu68k *c, uint16_t tw)
{
    (void)tw;
    aslm_dispatch68(c, 3);
}

/* ---- Setting up ---- */

/* The Shared Library Manager the glue finds (aslm.c), made when 68k code
 * first asks Gestalt for Open Transport. */
void ot_68k_prepare(void) { aslm_prepare68(); }

void ot_68k_reset(void)
{
    unsupported_stub = 0;
    memset(stub_of, 0, sizeof stub_of);
    memset(bound, 0, sizeof bound);
    memset(impl, 0, sizeof impl);
}

/* A function of the glue's table by name: its library class, index, convention,
 * argument sizes and result (for the tests, and for a look at what is bound). */
bool ot_68k_find(const char *name, char lib[64], int *index, char *conv, char sig[24], char *ret)
{
    for (unsigned i = 0; i < ot68k_function_count; i++) {
        const ot68k_fn *f = &ot68k_functions[i];
        if (strcmp(f->name, name))
            continue;
        snprintf(lib, 64, "%s", f->lib);
        *index = f->index;
        *conv = f->conv;
        snprintf(sig, 24, "%s", f->sig);
        *ret = f->ret;
        return true;
    }
    return false;
}
