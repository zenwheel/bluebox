/*
 * Code Fragment Manager: PowerPC applications (PEF containers, and the
 * first tools' XCOFF).
 *
 * An application's 'cfrg' 0 names its PowerPC fragment (usually the whole
 * data fork).  Its sections are instantiated in the application heap
 * (pattern-initialized data unpacked), imports are bound to transition
 * vectors, the loader's relocations are run, and the fragment's init
 * routine and then main run on the PowerPC interpreter.
 *
 * Imports from InterfaceLib (and the other system libraries) bind to the
 * generated glue (ppc_glue_gen.c) or to the natives here; each becomes a
 * transition vector whose code is one NATIVE word.  An import nobody
 * provides binds to a stub that stops with its name when called.
 */
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "carbon_events.h"
#include "cfm68k.h"
#include "forks.h"
#include "hostgl.h"
#include "machine.h"
#include "os9rest.h"
#include "os9left.h"
#include "os9svc.h"
#include "carbon_hi.h"
#include "os9_toolbox.h"
#include "ppc_bridge.h"
#include "qt_calls.h"
#include "qt_stream.h"
#include "qt_vr.h"
#include "som.h"
#include "qd3d.h"
#include "tb_internal.h"
#include "veclib.h"
#include "trap.h"

ppc_cpu g_ppc;
gaddr cfm_ppc_stack_lo;
gaddr cfm_ppc_appl_limit; /* ApplLimit when the stack was made */
bool g_ppc_mode;

/* ---------------------------------------------------------------------- */
/* Natives callable from PowerPC code */

#define MAX_PPC_NATIVES 4096
BB_LAYOUT("cfm.c natives", MAX_PPC_NATIVES);
BB_LAYOUT("cfm.c native opcode", PPC_NATIVE_OP);

typedef struct {
    void (*fn)(ppc_cpu *c);
    char name[64];   /* for the unimplemented stub's message */
    gaddr tvector;   /* the transition vector made for it, once */
    bool idle;       /* an event loop's idle call, where a drain stops (drain.c) */
} ppc_native;

static ppc_native natives[MAX_PPC_NATIVES];
static int nnatives;
static gaddr glue_area; /* code words and transition vectors */
static uint32_t glue_used, glue_size;

static gaddr glue_alloc(uint32_t n)
{
    n = (n + 7) & ~7u;
    if (!glue_area || glue_used + n > glue_size) {
        glue_size = 0x10000;
        glue_area = tb_NewPtr((int32_t)glue_size, true, true);
        glue_used = 0;
        if (!glue_area)
            return 0;
    }
    gaddr p = glue_area + glue_used;
    glue_used += n;
    return p;
}

static void unimplemented_import(ppc_cpu *c);
static void missing_library_import(ppc_cpu *c);

/* The calls a program's event loop makes, where a drain stops best
 * (drain.c): each can be made again after resuming as if for the first
 * time. */
static bool idle_import(const char *name)
{
    static const char *const idle[] = { "WaitNextEvent", "GetNextEvent", "SystemTask", "ModalDialog", "Alert",
                                        "StopAlert", "NoteAlert", "CautionAlert", "Delay", "ReceiveNextEvent",
                                        "RunApplicationEventLoop" };
    for (unsigned i = 0; i < sizeof idle / sizeof idle[0]; i++)
        if (!strcmp(name, idle[i]))
            return true;
    return false;
}

/* The native called at the program's own level now, for a drain's
 * reasons and its abandoning (drain.c); -1 outside one. */
BB_HOST static int level_call = -1;

int cfm_level_call(void) { return level_call; }
bool cfm_level_call_is(void (*fn)(ppc_cpu *)) { return level_call >= 0 && natives[level_call].fn == fn; }
const char *cfm_native_name(uint32_t index) { return index < (uint32_t)nnatives ? natives[index].name : "?"; }

/* The registers a call at the program's level was made with: put back
 * when the native abandons it to let the machine drain, with the program
 * counter on its NATIVE word, so it is made again after resuming.  The
 * caller's parameter area is the caller's and natives only read it. */
typedef struct {
    uint32_t gpr[32];
    uint32_t cr, lr, ctr, xer;
} call_regs;

/* A Toolbox call on a Mac runs on its caller's stack: Mixed Mode's
 * frames, the 68k emulator's and the routine's own go over what lies
 * below r1.  Ours run on the host's, and a local the program never set
 * would read what its own code left there long before; it reads zeros
 * instead, as left by a call (MacMidas joins a Str255 it never set to a
 * window's title, and ran over its return address when the byte left
 * there, from the clock, was large).  Only within a stack we know: the
 * application's or a thread's. */
#define NATIVE_STACK_USE 1024u

static void clear_below_stack(gaddr sp)
{
    gaddr bottom = thread_ppc_stack_bottom(sp);
    if (!bottom)
        return;
    gaddr lo = sp - bottom > NATIVE_STACK_USE ? sp - NATIVE_STACK_USE : bottom;
    gmemset(lo, 0, sp - lo);
}

static void dispatch_native(ppc_cpu *c, uint32_t index)
{
    if (index >= (uint32_t)nnatives) {
        ppc_halt(c, "PowerPC native %u: no such native", index);
        return;
    }
    if (natives[index].fn == unimplemented_import) {
        ppc_halt(c, "unimplemented: %s (PowerPC import)", natives[index].name);
        return;
    }
    if (natives[index].fn == missing_library_import) {
        ppc_halt(c, "library not found: %s", natives[index].name);
        return;
    }
    gaddr at = c->pc - 4; /* the NATIVE word */
    bool level = drain_program_level();
    if ((level || thread_current_index() != 0) && drain_at_native(c, at, natives[index].idle, natives[index].name))
        return;
    trap_set_current_word(0); /* not a trap: no HFS or async bits */
    LOGF(LOG_TRAPS, "%08X PowerPC %s\n", c->lr, natives[index].name);
    walker_note_call(c->lr, index);
    idle_native(index, natives[index].name);
    bool checks = mm_call_checks_on(); /* (none in an ordinary run) */
    if (checks && !mm_debug_before_call(natives[index].name)) {
        ppc_halt(c, "heap damaged before %s", natives[index].name);
        return;
    }
    if (checks && !code_check_before_call(natives[index].name)) {
        ppc_halt(c, "code changed before %s", natives[index].name);
        return;
    }
    /* The debugger's trap breaks, traces and records (macsbug.c): true
     * when the call is not to be made (its PC moved there). */
    if (g_macsbug_traps && macsbug_native(c, natives[index].name, at))
        return;
    call_regs r;
    int outer = level_call;
    if (level) {
        memcpy(r.gpr, c->gpr, sizeof r.gpr);
        r.cr = c->cr, r.lr = c->lr, r.ctr = c->ctr, r.xer = c->xer;
        level_call = (int)index;
    }
    clear_below_stack(c->gpr[1]);
    natives[index].fn(c);
    level_call = outer;
    if (g_macsbug_traps)
        macsbug_native_done(c);
    if (level && !c->halted && drain_take_rewind_ppc(c, natives[index].name)) {
        memcpy(c->gpr, r.gpr, sizeof r.gpr);
        c->cr = r.cr, c->lr = r.lr, c->ctr = r.ctr, c->xer = r.xer;
        c->pc = at;
        c->icount--; /* not made: made again when the machine goes on */
        c->tb--;
        return;
    }
    if (!checks)
        return;
    if (!mm_debug_after_call(natives[index].name))
        ppc_halt(c, "heap damaged by %s%s", natives[index].name, mm_damage_hint());
    else if (!code_check_after_call(natives[index].name))
        ppc_halt(c, "code changed by %s", natives[index].name);
}

static gaddr native_tvector(void (*fn)(ppc_cpu *), const char *name);

/* For cfm68k.c: the call to the native behind one of our transition
 * vectors made for a CFM-68K caller, the arguments in c's registers where
 * a PowerPC caller's would be and c->lr its return address. */
bool cfm_call_native(ppc_cpu *c, gaddr tv)
{
    gaddr code = tv ? rd32(tv) : 0;
    uint32_t op = code ? rd32(code) : 0;
    if ((op & 0xFC000000u) != PPC_NATIVE_OP)
        return false;
    c->pc = code + 4;
    dispatch_native(c, op & 0x03FFFFFFu);
    return true;
}

/* A transition vector (code, TOC) whose code calls fn. */
gaddr cfm_native_tvector(void (*fn)(ppc_cpu *), const char *name) { return native_tvector(fn, name); }

static gaddr native_tvector(void (*fn)(ppc_cpu *), const char *name)
{
    for (int i = 0; i < nnatives; i++)
        if (natives[i].fn == fn && fn != unimplemented_import && fn != missing_library_import && natives[i].tvector)
            return natives[i].tvector;
    if (nnatives >= MAX_PPC_NATIVES)
        return 0;
    int i = nnatives++;
    natives[i].fn = fn;
    snprintf(natives[i].name, sizeof natives[i].name, "%s", name);
    natives[i].idle = idle_import(name);
    gaddr code = glue_alloc(4), tv = glue_alloc(8);
    if (!code || !tv)
        return 0;
    wr32(code, PPC_NATIVE_OP | (uint32_t)i);
    wr32(tv, code);
    wr32(tv + 4, 0);
    natives[i].tvector = tv;
    return tv;
}

static void unimplemented_import(ppc_cpu *c) { (void)c; }
static void missing_library_import(ppc_cpu *c) { (void)c; }

/* ---- Hand-written exports: calls whose 68k forms are raw traps ---- */

static void ppc_ExitToShell(ppc_cpu *c)
{
    spool_drain(); /* Background Printing's jobs printed as the program goes */
    stdclib_terminate();
    rm_update_all();
    fm_flush_disks(); /* a program's disks written back through their drivers */
    const char *why = shutdown_exit_reason();
    cpu_halt(g_cpu, "%s", why);
    ppc_halt(c, "%s", why);
}

static void ppc_Debugger(ppc_cpu *c) { debugger_ppc(c, "Debugger", DEBUGGER_ARG_NONE); }
static void ppc_DebugStr(ppc_cpu *c) { debugger_ppc(c, "DebugStr", DEBUGGER_ARG_PSTR); }
static void ppc_debugstr(ppc_cpu *c) { debugger_ppc(c, "DebugStr", DEBUGGER_ARG_CSTR); }

static void ppc_SysBeep(ppc_cpu *c)
{
    tb_SysBeep((int16_t)c->gpr[3]);
    c->pc = c->lr;
}

static const ppc_export manual_exports[] = {
    { "AEProcessAppleEvent", aem_ppc_ProcessAppleEvent }, /* its handlers called on the program's stack */
    { "Debugger", ppc_Debugger },
    { "DebugStr", ppc_DebugStr },
    { "debugstr", ppc_debugstr },
    { "ExitToShell", ppc_ExitToShell },
    { "SysBeep", ppc_SysBeep },
};

static void (*export_fn(const char *name))(ppc_cpu *)
{
    for (unsigned i = 0; i < sizeof manual_exports / sizeof manual_exports[0]; i++)
        if (!strcmp(manual_exports[i].name, name))
            return manual_exports[i].fn;
    for (unsigned i = 0; i < hfs_export_count; i++)
        if (!strcmp(hfs_exports[i].name, name))
            return hfs_exports[i].fn;
    void (*vec)(ppc_cpu *) = veclib_export_fn(name); /* vecLib */
    if (vec)
        return vec;
    for (unsigned i = 0; i < isp_export_count; i++)
        if (!strcmp(isp_exports[i].name, name))
            return isp_exports[i].fn;
    for (unsigned i = 0; i < nsp_export_count; i++)
        if (!strcmp(nsp_exports[i].name, name))
            return nsp_exports[i].fn;
    if (!strncmp(name, "SSp", 3))
        for (unsigned i = 0; i < sndsprocket_export_count; i++)
            if (!strcmp(sndsprocket_exports[i].name, name))
                return sndsprocket_exports[i].fn;
    for (unsigned i = 0; i < carbon_export_count; i++)
        if (!strcmp(carbon_exports[i].name, name))
            return carbon_exports[i].fn;
    for (unsigned i = 0; i < ce_export_count; i++)
        if (!strcmp(ce_exports[i].name, name))
            return ce_exports[i].fn;
    for (unsigned i = 0; i < mp_export_count; i++)
        if (!strcmp(mp_exports[i].name, name))
            return mp_exports[i].fn;
    void (*carbonhi)(ppc_cpu *) = carbonhi_export_fn(name); /* CarbonLib's drawing, windows and menus */
    if (carbonhi)
        return carbonhi;
    for (unsigned i = 0; i < carbon_ctl_export_count; i++)
        if (!strcmp(carbon_ctl_exports[i].name, name))
            return carbon_ctl_exports[i].fn;
    for (unsigned i = 0; i < carbonupps_export_count; i++) /* CarbonLib's remaining UPPs */
        if (!strcmp(carbonupps_exports[i].name, name))
            return carbonupps_exports[i].fn;
    for (unsigned i = 0; i < lmacc_export_count; i++) /* the rest of LowMem.h's accessors */
        if (!strcmp(lmacc_exports[i].name, name))
            return lmacc_exports[i].fn;
    for (unsigned i = 0; i < carbongaps_export_count; i++) /* CarbonLib's small additions */
        if (!strcmp(carbongaps_exports[i].name, name))
            return carbongaps_exports[i].fn;
    for (unsigned i = 0; i < carbonwg_export_count; i++) /* window groups */
        if (!strcmp(carbonwg_exports[i].name, name))
            return carbonwg_exports[i].fn;
    for (unsigned i = 0; i < carbon16_export_count; i++) /* CarbonLib 1.3 to 1.6's additions */
        if (!strcmp(carbon16_exports[i].name, name))
            return carbon16_exports[i].fn;
    for (unsigned i = 0; i < gimport_export_count; i++) /* QuickTime's graphics importers */
        if (!strcmp(gimport_exports[i].name, name))
            return gimport_exports[i].fn;
    for (unsigned i = 0; i < walk_export_count; i++) /* weak imports the archive walk's programs called */
        if (!strcmp(walk_exports[i].name, name))
            return walk_exports[i].fn;
    for (unsigned i = 0; i < qtcapture_export_count; i++) /* QuickTime's capture and import calls */
        if (!strcmp(qtcapture_exports[i].name, name))
            return qtcapture_exports[i].fn;
    for (unsigned i = 0; i < vam_export_count; i++) /* found missing by the archive walk */
        if (!strcmp(vam_exports[i].name, name))
            return vam_exports[i].fn;
    for (unsigned i = 0; i < priv_os9_export_count; i++) /* Mac OS 9's private names */
        if (!strcmp(priv_os9_exports[i].name, name))
            return priv_os9_exports[i].fn;
    for (unsigned i = 0; i < finder_export_count; i++) /* the Finder's own (finder_ppc.c) */
        if (!strcmp(finder_exports[i].name, name))
            return finder_exports[i].fn;
    for (unsigned i = 0; i < carbonuser_export_count; i++) /* CarbonLib's user and machine names */
        if (!strcmp(carbonuser_exports[i].name, name))
            return carbonuser_exports[i].fn;
    for (unsigned i = 0; i < tel_export_count; i++) /* the Telephone Manager, without tools */
        if (!strcmp(tel_exports[i].name, name))
            return tel_exports[i].fn;
    void (*svc)(ppc_cpu *) = carbonsvc_export_fn(name);
    if (svc)
        return svc;
    void (*rest)(ppc_cpu *) = carbonrest_export_fn(name); /* the remaining Carbon managers */
    if (rest)
        return rest;
    void (*som)(ppc_cpu *) = som_export_fn(name); /* SOMobjects (som.c) */
    if (som)
        return som;
    void (*left)(ppc_cpu *) = os9left_export_fn(name); /* Mac OS 9's libraries' leftovers */
    if (left)
        return left;
    void (*os9)(ppc_cpu *) = os9svc_export_fn(name); /* Mac OS 9's service libraries */
    if (os9)
        return os9;
    void (*orest)(ppc_cpu *) = os9rest_export_fn(name); /* and their remaining exports */
    if (orest)
        return orest;
    void (*cf)(ppc_cpu *) = carbon_cf_export_fn(name);
    if (cf)
        return cf;
    for (unsigned i = 0; i < snd_export_count; i++)
        if (!strcmp(snd_exports[i].name, name))
            return snd_exports[i].fn;
    for (unsigned i = 0; i < dsp_export_count; i++)
        if (!strcmp(dsp_exports[i].name, name))
            return dsp_exports[i].fn;
    for (unsigned i = 0; i < ot_export_count; i++)
        if (!strcmp(ot_exports[i].name, name))
            return ot_exports[i].fn;
    for (unsigned i = 0; i < ota_export_count; i++)
        if (!strcmp(ota_exports[i].name, name))
            return ota_exports[i].fn;
    for (unsigned i = 0; i < ots_export_count; i++)
        if (!strcmp(ots_exports[i].name, name))
            return ots_exports[i].fn;
    void (*ot2)(ppc_cpu *) = ot2_export_fn(name); /* Open Transport's utilities, ports, options, XTI ... */
    if (ot2)
        return ot2;
    for (unsigned i = 0; i < ctb_export_count; i++)
        if (!strcmp(ctb_exports[i].name, name))
            return ctb_exports[i].fn;
    for (unsigned i = 0; i < ml_export_count; i++)
        if (!strcmp(ml_exports[i].name, name))
            return ml_exports[i].fn;
    void (*stdc)(ppc_cpu *) = stdclib_export_fn(name);
    if (stdc)
        return stdc;
    for (unsigned i = 0; i < lib_export_count; i++)
        if (!strcmp(lib_exports[i].name, name))
            return lib_exports[i].fn;
    for (unsigned i = 0; i < cfm_export_count; i++)
        if (!strcmp(cfm_exports[i].name, name))
            return cfm_exports[i].fn;
    for (unsigned i = 0; i < mm_export_count; i++)
        if (!strcmp(mm_exports[i].name, name))
            return mm_exports[i].fn;
    for (unsigned i = 0; i < tec_export_count; i++)
        if (!strcmp(tec_exports[i].name, name))
            return tec_exports[i].fn;
    for (unsigned i = 0; i < ppc_glue_export_count; i++)
        if (!strcmp(ppc_glue_exports[i].name, name))
            return ppc_glue_exports[i].fn;
    void (*util)(ppc_cpu *) = ilutil_export_fn(name);
    if (util)
        return util;
    if (name[0] == 'a' && name[1] == 'g' && name[2] == 'l')
        for (unsigned i = 0; i < agl_export_count; i++)
            if (!strcmp(agl_exports[i].name, name))
                return agl_exports[i].fn;
    if (name[0] == 'g' && name[1] == 'l' && name[2] == 'm')
        for (unsigned i = 0; i < glm_export_count; i++)
            if (!strcmp(glm_exports[i].name, name))
                return glm_exports[i].fn;
    if (name[0] == 'g' && name[1] == 'l' && name[2] == 'u' && glu_export_fn(name))
        return glu_export_fn(name); /* GLU's tessellators, NURBS and strings (glu.c) */
    if (name[0] == 'g' && name[1] == 'l')
        for (unsigned i = 0; i < gl_export_count; i++)
            if (!strcmp(gl_exports[i].name, name))
                return gl_exports[i].fn;
    void (*q3)(ppc_cpu *) = qd3d_export_fn(name); /* QuickDraw 3D, its Viewer and RAVE */
    if (q3)
        return q3;
    if (os9tbx_export_fn(name)) /* WindowsLib, ControlsLib, MenusLib and AppearanceLib's own */
        return os9tbx_export_fn(name);
    if (qt_export_fn(name)) /* QuickTime's component calls, QuickTime VR and streaming */
        return qt_export_fn(name);
    if (qtstream_export_fn(name)) /* QTStreamLib's presentations, messages and the rest */
        return qtstream_export_fn(name);
    if (qt_vr_export_fn(name)) /* QuickTimeVRLib */
        return qt_vr_export_fn(name);
    /* The shared system heap's, when this run shares it (PowerPC and
     * CFM-68K programs' imports alike). */
    if (!strncmp(name, "NewPtrSys", 9) || !strncmp(name, "NewHandleSys", 12)) {
        void (*shared)(ppc_cpu *) = sharedheap_export_fn(name);
        if (shared)
            return shared;
    }
    unsigned lo = 0, hi = ppc_export_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        int c = strcmp(ppc_exports[mid].name, name);
        if (!c)
            return ppc_exports[mid].fn;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

/* An export looked up by name as the program runs is kept once found
 * (the tables never change): YieldToAnyThread looks YieldToThread up at
 * every call, and RTM JPEGShow, yielding in a loop, spent its time
 * searching every table of exports, tens of thousands of names. */
void (*cfm_export_fn(const char *name))(ppc_cpu *)
{
    enum { NMEMO = 64 };
    BB_HOST static struct {
        char name[48];
        void (*fn)(ppc_cpu *);
    } memo[NMEMO];
    size_t len = strlen(name);
    if (len >= sizeof memo[0].name)
        return export_fn(name);
    uint32_t h = 2166136261u;
    for (const char *p = name; *p; p++)
        h = (h ^ (uint8_t)*p) * 16777619u;
    unsigned i = h % NMEMO;
    if (memo[i].name[0] && !strcmp(memo[i].name, name))
        return memo[i].fn;
    void (*fn)(ppc_cpu *) = export_fn(name);
    memcpy(memo[i].name, name, len + 1);
    memo[i].fn = fn;
    return fn;
}

/* Whether a library's export is ours (bluebox exports), as an import of it
 * is resolved: a routine by name, data by the data exports. */
bool machine_provides_export(const char *name, bool data)
{
    return (!data && export_fn(name)) || ppc_data_export_known(name);
}

/* ---------------------------------------------------------------------- */
/* PEF */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

enum { kCode = 0, kUnpackedData, kPatternData, kConstant, kLoader, kDebug, kExecData, kException, kTraceback };

typedef struct {
    gaddr base;
    uint32_t size;
    int kind;
    uint32_t delta; /* base less the section's default address: what relocations add */
} section;

/* Pattern-initialized data's variable-length count: 7 bits a byte, the
 * high bit set on all but the last. */
static uint32_t pat_arg(const uint8_t **p, const uint8_t *end)
{
    uint32_t v = 0;
    while (*p < end) {
        uint8_t b = *(*p)++;
        v = (v << 7) | (b & 0x7F);
        if (!(b & 0x80))
            break;
    }
    return v;
}

static bool unpack_pattern(const uint8_t *p, const uint8_t *end, gaddr out, uint32_t outsize)
{
    uint32_t at = 0;
#define PUT(byte) do { if (at < outsize) wr8(out + at, (byte)); at++; } while (0)
    while (p < end) {
        uint8_t b = *p++;
        int opcode = b >> 5;
        uint32_t count = b & 31;
        if (!count)
            count = pat_arg(&p, end);
        switch (opcode) {
        case 0: /* zero */
            at += count;
            break;
        case 1: /* block copy */
            for (uint32_t i = 0; i < count && p < end; i++)
                PUT(*p++);
            break;
        case 2: { /* repeated block: count bytes, repeated repeatCount + 1 times */
            uint32_t repeat = pat_arg(&p, end) + 1;
            for (uint32_t r = 0; r < repeat; r++)
                for (uint32_t i = 0; i < count; i++)
                    PUT(p[i]);
            p += count;
            break;
        }
        case 3: /* interleave a repeated common block with custom blocks */
        case 4: { /* the same, the common block being zeros */
            uint32_t common = count, custom = pat_arg(&p, end), repeat = pat_arg(&p, end);
            const uint8_t *cb = p;
            if (opcode == 3)
                p += common;
            for (uint32_t r = 0; r <= repeat; r++) {
                for (uint32_t i = 0; i < common; i++)
                    PUT(opcode == 3 ? cb[i] : 0);
                if (r == repeat)
                    break;
                for (uint32_t i = 0; i < custom && p < end; i++)
                    PUT(*p++);
            }
            break;
        }
        default:
            return false;
        }
    }
#undef PUT
    return true;
}

/* Relocations: the loader's instructions for one section, run as a little
 * machine (Inside Macintosh: PowerPC System Software, 8-41).  The repeat
 * instructions run the preceding instructions again, so the interpreter
 * works on ranges of the instruction stream. */
typedef struct {
    const uint8_t *instr;
    const section *sections;
    int nsections;
    const gaddr *imports;
    const gaddr *is_routine; /* [index]: 1 if the import is a routine (its slot is set, not added to) */
    const char *const *absent; /* each missing weak import's "symbol from library" */
    uint32_t nimports;
    gaddr target_base, reloc, sect_c, sect_d;
    uint32_t import_index;
    char *err;
    size_t errlen;
    int depth;
} reloc_state;

/* Where the missing weak imports went: a call through one of them (an
 * illegal instruction at 0) is then named. */
typedef struct {
    gaddr slot;
    char *name;
} absent_slot;
static absent_slot *absent_slots;
static size_t absent_count, absent_cap;

static void note_absent_slot(gaddr slot, const char *name)
{
    if (absent_count == absent_cap) {
        size_t cap = absent_cap ? absent_cap * 2 : 64;
        absent_slot *grown = bb_realloc(absent_slots, cap * sizeof *grown, BB_TAG(absent_slot));
        if (!grown)
            return;
        absent_slots = grown;
        absent_cap = cap;
    }
    absent_slots[absent_count++] = (absent_slot){ slot, bb_strdup(name) };
}

static void free_absent(char **absent, uint32_t n)
{
    for (uint32_t i = 0; absent && i < n; i++)
        bb_free(absent[i]);
    bb_free(absent);
}

/* The missing weak import a call to 0 came through: the cross-TOC glue
 * (lwz r12,d(r2); stw r2,20(r1); lwz r0,0(r12); ...; bctr) saved the
 * caller's TOC at 20(r1), and its first instruction gives the slot.  A
 * call through a nil transition vector goes where location 0 points (the
 * zeros there, cfm_launch) and stops a word on; its glue is found from
 * the bl before the return address. */
static void name_nil_call(ppc_cpu *c)
{
    gaddr nil = rd32(0);
    bool via_nil = nil && (c->op_pc == nil || (c->op_pc == nil + 4 && c->prev_pc == nil));
    if (c->op_pc != 0 && !via_nil)
        return;
    gaddr glue_end = c->prev_pc;
    if (via_nil) {
        uint32_t bl = rd32(c->lr - 4);
        if ((bl & 0xFC000003u) != 0x48000001u) { /* not a bl: a pointer called from the program */
            size_t n = strlen(c->halt_reason);
            snprintf(c->halt_reason + n, sizeof c->halt_reason - n, ": a call through a nil routine pointer");
            return;
        }
        int32_t disp = (int32_t)(bl & 0x03FFFFFCu);
        if (disp & 0x02000000)
            disp -= 0x04000000;
        glue_end = c->lr - 4 + (uint32_t)disp + 4; /* its first instruction only */
    }
    gaddr toc = rd32(c->gpr[1] + 20);
    for (int back = 1; back <= (via_nil ? 1 : 8); back++) {
        uint32_t op = rd32(glue_end - 4u * back);
        if ((op & 0xFFFF0000u) != 0x81820000u) /* lwz r12,d(r2) */
            continue;
        gaddr slot = toc + (uint32_t)(int16_t)(op & 0xFFFF);
        for (size_t i = absent_count; i-- > 0;)
            if (absent_slots[i].slot == slot) {
                size_t n = strlen(c->halt_reason);
                snprintf(c->halt_reason + n, sizeof c->halt_reason - n, ": weak %s, not there",
                         absent_slots[i].name);
                return;
            }
        if (via_nil) {
            size_t n = strlen(c->halt_reason);
            snprintf(c->halt_reason + n, sizeof c->halt_reason - n,
                     ": a call through a nil transition vector (TOC %08X slot %08X)", toc, slot);
        }
        return;
    }
    if (via_nil) { /* a pointer glue's (__ptr_glue: the vector in r12) */
        size_t n = strlen(c->halt_reason);
        snprintf(c->halt_reason + n, sizeof c->halt_reason - n, ": a call through a nil routine pointer");
    }
}

static gaddr import_at(reloc_state *s, uint32_t index)
{
    if (index >= s->nimports)
        return 0;
    if (!s->imports[index] && s->absent && s->absent[index])
        note_absent_slot(s->reloc, s->absent[index]);
    return s->imports[index];
}
/* What a relocation by a section adds: its address less its default one. */
static gaddr section_base(reloc_state *s, uint32_t index)
{
    return (int)index < s->nsections ? s->sections[index].delta : 0;
}

static bool reloc_run(reloc_state *s, uint32_t from, uint32_t to)
{
#define ADD(v) do { wr32(s->reloc, rd32(s->reloc) + (v)); s->reloc += 4; } while (0)
    /* A routine's slot is set to its vector: whatever the container had
     * there is not an addend (an XCMD saved after it was prepared on the
     * author's machine has its old addresses in every slot, and added to
     * the new ones they made garbage). */
#define ADD_IMPORT(idx) do { uint32_t ix_ = (idx); gaddr v_ = import_at(s, ix_); \
        if (ix_ < s->nimports && s->is_routine[ix_]) wr32(s->reloc, 0); \
        ADD(v_); } while (0)
    uint32_t i = from;
    while (i < to) {
        uint32_t here = i;
        uint16_t w = be16(s->instr + i * 2);
        i++;
        if ((w & 0xC000) == 0x0000) { /* RelocBySectDWithSkip */
            s->reloc += ((w >> 6) & 0xFF) * 4;
            for (uint32_t k = 0, n = w & 0x3F; k < n; k++)
                ADD(s->sect_d);
        } else if ((w & 0xE000) == 0x4000) { /* the run group */
            uint32_t sub = (w >> 9) & 0xF, run = (w & 0x1FF) + 1;
            for (uint32_t k = 0; k < run; k++) {
                switch (sub) {
                case 0: ADD(s->sect_c); break;                             /* RelocBySectC */
                case 1: ADD(s->sect_d); break;                             /* RelocBySectD */
                case 2: ADD(s->sect_c); ADD(s->sect_d); s->reloc += 4; break; /* RelocTVector12 */
                case 3: ADD(s->sect_c); ADD(s->sect_d); break;             /* RelocTVector8 */
                case 4: ADD(s->sect_d); s->reloc += 4; break;              /* RelocVTable8 */
                case 5: ADD_IMPORT(s->import_index); s->import_index++; break; /* RelocImportRun */
                default:
                    snprintf(s->err, s->errlen, "relocation run subopcode %u", sub);
                    return false;
                }
            }
        } else if ((w & 0xE000) == 0x6000) { /* the small index group */
            uint32_t sub = (w >> 9) & 0xF, index = w & 0x1FF;
            switch (sub) {
            case 0: ADD_IMPORT(index); s->import_index = index + 1; break; /* RelocSmByImport */
            case 1: s->sect_c = section_base(s, index); break;                  /* RelocSmSetSectC */
            case 2: s->sect_d = section_base(s, index); break;                  /* RelocSmSetSectD */
            case 3: ADD(section_base(s, index)); break;                         /* RelocSmBySection */
            default:
                snprintf(s->err, s->errlen, "relocation index subopcode %u", sub);
                return false;
            }
        } else if ((w & 0xF000) == 0x8000) { /* RelocIncrPosition */
            s->reloc += (w & 0x0FFF) + 1;
        } else if ((w & 0xF000) == 0x9000 || (w & 0xFC00) == 0xB000) {
            /* RelocSmRepeat / RelocLgRepeat: the preceding `blocks` halfwords,
             * `times` more times. */
            uint32_t blocks, times;
            if ((w & 0xF000) == 0x9000) {
                blocks = ((w >> 8) & 0xF) + 1;
                times = (w & 0xFF) + 1;
            } else {
                blocks = ((w >> 6) & 0xF) + 1;
                times = ((uint32_t)(w & 0x3F) << 16) | be16(s->instr + i * 2);
                i++;
            }
            if (blocks > here || s->depth > 8) {
                snprintf(s->err, s->errlen, "relocation repeat out of range");
                return false;
            }
            s->depth++;
            for (uint32_t t = 0; t < times; t++)
                if (!reloc_run(s, here - blocks, here))
                    return false;
            s->depth--;
        } else if ((w & 0xFC00) == 0xA000) { /* RelocSetPosition */
            uint32_t off = ((uint32_t)(w & 0x3FF) << 16) | be16(s->instr + i * 2);
            i++;
            s->reloc = s->target_base + off;
        } else if ((w & 0xFC00) == 0xA400) { /* RelocLgByImport */
            uint32_t index = ((uint32_t)(w & 0x3FF) << 16) | be16(s->instr + i * 2);
            i++;
            ADD_IMPORT(index);
            s->import_index = index + 1;
        } else if ((w & 0xFC00) == 0xB400) { /* RelocLgSetOrBySection */
            uint32_t sub = (w >> 6) & 0xF;
            uint32_t index = ((uint32_t)(w & 0x3F) << 16) | be16(s->instr + i * 2);
            i++;
            gaddr base = section_base(s, index);
            if (sub == 0)
                ADD(base);
            else if (sub == 1)
                s->sect_c = base;
            else if (sub == 2)
                s->sect_d = base;
        } else {
            snprintf(s->err, s->errlen, "relocation opcode %04X", w);
            return false;
        }
    }
#undef ADD_IMPORT
#undef ADD
    return true;
}

/* For the CFM-68K loader (cfm68k.c): 68k containers' pattern data and
 * relocations are PowerPC ones'. */
bool cfm_pef_unpack(const uint8_t *p, const uint8_t *end, gaddr out, uint32_t outsize)
{
    return unpack_pattern(p, end, out, outsize);
}

bool cfm_pef_relocate(const uint8_t *instr, uint32_t count, const uint32_t *deltas, int nsections, gaddr target,
                      const gaddr *imports, const gaddr *is_routine, uint32_t nimports, char *err, size_t errlen)
{
    section *sections = bb_calloc((size_t)(nsections > 0 ? nsections : 1), sizeof *sections, BB_TAG(section));
    for (int i = 0; i < nsections; i++)
        sections[i].delta = deltas[i];
    reloc_state st = {
        .instr = instr,
        .sections = sections,
        .nsections = nsections,
        .imports = imports,
        .is_routine = is_routine,
        .nimports = nimports,
        .target_base = target,
        .reloc = target,
        .sect_c = nsections > 0 ? deltas[0] : 0,
        .sect_d = nsections > 1 ? deltas[1] : 0,
        .err = err,
        .errlen = errlen,
    };
    bool ok = reloc_run(&st, 0, count);
    bb_free(sections);
    return ok;
}

/* The imports nothing provides, "Library:symbol" separated by spaces, for
 * the census; data imports are marked with a star. */
static char *missing_imports;
static size_t missing_len, missing_count;

static void note_missing(const char *lib, const char *sym, bool data)
{
    size_t n = strlen(lib) + strlen(sym) + 3;
    char *grown = bb_realloc(missing_imports, missing_len + n + 1, BB_BYTES);
    if (!grown)
        return;
    missing_imports = grown;
    snprintf(missing_imports + missing_len, n + 1, "%s%s:%s%s", missing_len ? " " : "", lib, sym, data ? "*" : "");
    missing_len += strlen(missing_imports + missing_len);
    missing_count++;
}

unsigned machine_ppc_missing(const char **names)
{
    *names = missing_imports ? missing_imports : "";
    return (unsigned)missing_count;
}

/* ---------------------------------------------------------------------- */
/* Fragments */

enum { kImportLibraryCFrag = 0, kApplicationCFrag = 1, kDropInCFrag = 2 };
enum { kMemoryCFragLocator = 0, kDataForkCFragLocator = 1, kResourceCFragLocator = 2 };
enum { kPrivateCFragCopy = 5 }; /* a load option: a new instance whatever is prepared */
enum {
    cfragNoSymbolErr = -2802,
    cfragNoLibraryErr = -2804,
    cfragFragmentFormatErr = -2806,
    cfragConnectionIDErr = -2801,
};
enum { kCodeCFragSymbol = 0, kDataCFragSymbol = 1, kTVectorCFragSymbol = 2 };

typedef struct {
    char *name;
    gaddr addr;
    uint8_t cls;
} frag_export;

typedef struct {
    char name[64];       /* the fragment's name (MacRoman), "" for the application */
    char app_name[64];   /* the application's name in its 'cfrg', which libraries may import from */
    char path[1024];     /* the file it came from */
    uint32_t offset, length;
    gaddr main_tv, init_tv, term_tv;
    frag_export *exports;
    uint32_t nexports;
    bool native;         /* a library we provide (InterfaceLib ...): no PEF */
    gaddr memory;        /* a code resource's container, prepared from memory */
    bool loading;
    gaddr code, data;    /* its first code and data sections */
    uint32_t code_size, data_size;
    gaddr container;     /* the container in guest memory, when it has exception tables */
} fragment;

#define MAX_FRAGMENTS 64
static fragment frags[MAX_FRAGMENTS];
static int nfrags;
static char app_dir[1024], app_file[1024];
/* Init routines still to run at launch, in order (fragment indices). */
static int init_queue[MAX_FRAGMENTS];
static int ninit, init_next;
/* Each fragment's instantiated sections (FragGetSectionInfo), and the
 * fragments it imports from, a bit each (its closure: FragGetClosureInfo). */
#define MAX_FRAG_SECTIONS 8
static struct {
    gaddr addr;
    uint32_t size;
} frag_sections[MAX_FRAGMENTS][MAX_FRAG_SECTIONS];
static uint64_t frag_uses[MAX_FRAGMENTS];
/* The routines FragAddNotifyProc installed. */
#define MAX_FRAG_NOTIFY 16
static gaddr frag_notify[MAX_FRAG_NOTIFY];

/* Libraries whose exports are ours. */
static const char *const native_libraries[] = {
    "InterfaceLib", "MathLib", "StdCLib", "QuickTimeLib", "DragLib", "ThreadsLib", "AppearanceLib",
    "PrivateInterfaceLib", "ObjectSupportLib", "AppleScriptLib", "TranslationLib", "ControlStripLib",
    "WindowsLib", "MenusLib", "ControlsLib", "DialogsLib", "NavigationLib", "SoundLib", "SpeechLib",
    "InternetConfigLib", "ICAp;InternetConfigLib", "CodeFragmentMgr", "DisplayLib", "DrawSprocketLib", "InputSprocketLib",
    "NetSprocketLib", "SoundSprocketLib", "vecLib",
    "OTClientLib", "OTClientUtilLib", "OTInetClientLib", "OTUtilityLib", "OTXTILib", "OpenTransportLib",
    "OpenTptInternetLib", "OpenTptClientLib", "OpenTptUtilityLib", "OTATalkClientLib", "OTATalkSharedLib",
    "OpenTptAppleTalkLib", "OTNtvUtilLib", "OTNativeClientLib", "OTConfigLib",
    /* the STREAMS kernel's, which a program's own STREAMS modules import */
    "OTKernelLib", "OTKernelUtilLib",
    /* the Network Setup library (Mac OS 8.5 and 9's), the configuration
     * database IPNetRouter and IPNetMonitor change (ot_netsetup.c) */
    "CfgOpenTpt",
    /* the Apple Shared Library Manager's global, which its PowerPC glue
     * finds by this library's __gSLMGlobal (aslm_ppc.c) */
    "SLMGlobal",
    /* Quinn's "OT AutoPush Support" extension's library (its INIT patched
     * Open Transport at startup; ours autopushes itself) */
    "OTAutoPushSupportLib",
    "QuickDrawGXLib", "CollectionsLib", "ContextualMenu", "IconServicesLib",
    "TextCommon", "UnicodeConverter", "TextEncodingConverter", "CarbonLib",
    "FontManager", "MPLibrary", "DriverServicesLib", "PowerMgrLib", "URLAccessLib", "NameRegistryLib",
    "DriverLoaderLib", "KeychainLib", "FoldersLib", "FileSigningLib", "UTCUtils", "QTStreamLib",
    "Apple;Carbon;Multimedia", "Apple;Carbon;Networking", /* CarbonLib's other names */
    "QuickTimeVRLib",
    /* Mac OS 8.5 and 9's own, which programs (and CarbonLib) link to
     * weakly: the Dialog Manager's 8.5 calls (QuickEditor's
     * SetDialogTimeout), the Color Picker, ATSUI, locales, Math64, the
     * Unicode utilities, FontSync, the dictionary, language analysis,
     * speech recognition and network services managers, and DebugLib. */
    "MacDialogsLib", "ColorPickerLib", "ATSUnicodeLib", "LocalesLib", "Math64Lib", "UnicodeUtilitiesLib",
    "UnicodeUtilitiesCoreLib", "FontSyncLib", "DictionaryMgrLib", "LanguageAnalysisMgrLib", "SpeechRecognitionLib",
    "NSLPPCLib", "DebugLib",
    /* 8.5's Find by Content (HTML Scout's searches), and the Translation
     * Manager under the name 136 corpus programs import it by (iWrite's
     * GetDocumentKindString). */
    "Find by Content", "Translation",
    /* The Telephone Manager's, in the System file since 7.5 (telephone.c). */
    "TelephoneLib",
    /* ColorSync 2's (colorsync.c): Photoshop 6's and Illustrator 9's
     * ACELib, GraphicConverter, Cumulus, the LaserWriter 8 driver; and
     * its scripting library's image calls (colorsync_image.c). */
    "ColorSync", "CSScriptingLib",
    /* 8.5's HTML Rendering Library (os9left_html.c): iArchive, NetSmith's
     * HTML plug-in, PowerMail 3, Thoth, Ptah. */
    "HTMLRenderingLib",
    /* The Process Manager's library of the Code Fragment Manager's
     * per-process calls: WebTen's (Tenon's) MachLib, UnixLib and libc ask
     * it for the current process's context (GetCurrentProcessFragContext). */
    "ProcessMgrSupport",
    /* MPW's C++ runtime (stdclib.c), which MrCpp's programs import by its
     * file's name too (DLOGManagerSample's "PPCCPlusLib.\xb9.pef"). */
    "PPCCPlusLib", "PPCCPlusLib.\xb9.pef",
    /* Mac OS 8's heaps apart from the zones, which its Finder keeps its
     * objects in (finder_ppc.c). */
    "Memory Manager",
    /* Mac OS 9's private libraries its Finder imports: font files
     * activated, the Toolbox's notifications, and packages (finder_ppc.c). */
    "FontObjects", "ToolboxUtils", "DesktopItemsLib",
    /* SOMobjects for Mac OS, and the class the Contextual Menu Manager's
     * plug-ins derive from (som.c). */
    "SOM", "AbstractCMPlugin",
};

/* Apple libraries left unloaded even where an installer put them: the
 * Text Encoding Converter's globals (Internet Explorer 4's installer adds
 * it), which its own libraries found through a table its boot-time code
 * made.  The converter is ours (tec.c), and has no use for them. */
static bool unloaded_library(const char *name) { return !strcmp(name, "TextCommonGlobals"); }

static bool core_library(const char *name)
{
    return !strcmp(name, "InterfaceLib") || !strcmp(name, "MathLib") || !strcmp(name, "StdCLib");
}

/* Conix's OpenGL for Mac OS (1.3.3, 1998), Apple's before Apple's own:
 * its interface library (gl and AGL), GLU and memory manager, which
 * programs carried in their folders for the user to put in Extensions
 * (X-Plane 4.21's "put stuff in here in extensions").  Mac OS knew no
 * other library by these names, and Apple's OpenGL, which grew from it,
 * took new ones (OpenGLLibrary and the rest), so the Code Fragment
 * Manager, binding by name and then version, never let a later OpenGL
 * answer them.  Ours does, as for QuickDraw 3D's libraries that programs
 * carry: OpenGL as the system has it, drawn by the host, in place of
 * Conix's software renderer run instruction by instruction. */
static bool conix_library(const char *name)
{
    return !strcmp(name, "aglShdLib") || !strcmp(name, "gluShdLib") || !strcmp(name, "glMemory");
}

/* Whether our library answers an import linked against versions old_imp
 * to cur.  The Code Fragment Manager takes a definition when the import's
 * old implementation version is at most the definition's current version
 * and the definition's old definition version at most the import's
 * current version.  Ours stands for Conix's 1.x containers (current 1,
 * old definition 0); a program linked against a later Conix gets its own
 * copy. */
static bool native_version_ok(const char *name, uint32_t old_imp, uint32_t cur)
{
    (void)cur; /* the old definition version, 0, is at most any */
    return !conix_library(name) || old_imp <= 1;
}

static bool is_native_library(const char *name)
{
    /* Apple's OpenGL, where the host has one to draw with (opengl.c),
     * and the memory manager installed with it (glm.c); Conix's, before
     * it, on the same. */
    if (!strcmp(name, "OpenGLLibrary") || !strcmp(name, "OpenGLUtility") || !strcmp(name, "OpenGLMemory") ||
        conix_library(name))
        return hostgl_available();
    if (qd3d_library(name)) /* QuickDraw 3D, where the host can render it */
        return true;
    for (unsigned i = 0; i < sizeof native_libraries / sizeof native_libraries[0]; i++)
        if (!strcmp(native_libraries[i], name))
            return true;
    return false;
}

static void pname_to_c(const uint8_t *p, char *out, size_t outsize)
{
    size_t n = p[0] < outsize - 1 ? p[0] : outsize - 1;
    memcpy(out, p + 1, n);
    out[n] = 0;
}

/* Data imports we provide: a block of zeros of their own each (the C
 * library's globals, mostly).  Named, so every importer gets the same. */
static struct { char name[64]; gaddr addr; } data_blocks[128];
static int ndata_blocks;

static gaddr data_import(const char *name)
{
    for (int i = 0; i < ndata_blocks; i++)
        if (!strcmp(data_blocks[i].name, name))
            return data_blocks[i].addr;
    gaddr a = ppc_data_export(name);
    if (!a)
        a = tb_NewPtr(256, false, true);
    if (ndata_blocks < (int)(sizeof data_blocks / sizeof data_blocks[0])) {
        snprintf(data_blocks[ndata_blocks].name, sizeof data_blocks[0].name, "%s", name);
        data_blocks[ndata_blocks++].addr = a;
    }
    return a;
}

gaddr cfm_data_symbol(const char *name) { return data_import(name); }

static bool frag_find_export(const fragment *f, const char *name, gaddr *addr, uint8_t *cls)
{
    for (uint32_t i = 0; i < f->nexports; i++)
        if (!strcmp(f->exports[i].name, name)) {
            *addr = f->exports[i].addr;
            if (cls)
                *cls = f->exports[i].cls;
            return true;
        }
    return false;
}

/* An export's code address: a routine's transition vector holds it. */
/* A routine of ours as library lname exports it: Conix's AGL calls where
 * their forms differ from Apple's, else by name. */
static void (*library_export_fn(const char *lname, const char *name))(ppc_cpu *)
{
    void (*fn)(ppc_cpu *) = !strcmp(lname, "aglShdLib") ? agl_conix_export_fn(name) : NULL;
    return fn ? fn : export_fn(name);
}

void (*cfm_library_export_fn(const char *lib, const char *name))(ppc_cpu *) { return library_export_fn(lib, name); }

bool cfm_answers_library(const char *lib, uint32_t old_imp, uint32_t cur)
{
    return native_version_ok(lib, old_imp, cur) && is_native_library(lib);
}

static gaddr export_code(const frag_export *e)
{
    return e->cls == kTVectorCFragSymbol ? rd32(e->addr) : e->cls == kCodeCFragSymbol ? e->addr : 0;
}

/* For the debugger (macsbug.c): the fragment whose code holds a, as
 * "Fragment" (the application's file name for the application) and the
 * nearest exported routine at or before a. */
bool cfm_describe(gaddr a, char *frag, size_t fn, char *sym, size_t sn, uint32_t *sym_off, uint32_t *frag_off)
{
    for (int i = 0; i < nfrags; i++) {
        const fragment *f = &frags[i];
        if (!f->code || a < f->code || a - f->code >= f->code_size)
            continue;
        const char *slash = strrchr(f->path, '/');
        snprintf(frag, fn, "%s", f->name[0] ? f->name : f->app_name[0] ? f->app_name : slash ? slash + 1 : f->path);
        *frag_off = a - f->code;
        const frag_export *best = NULL;
        for (uint32_t j = 0; j < f->nexports; j++) {
            gaddr c = export_code(&f->exports[j]);
            if (c && c <= a && (!best || c > export_code(best)))
                best = &f->exports[j];
        }
        if (sn)
            sym[0] = 0;
        if (best) {
            snprintf(sym, sn, "%s", best->name);
            *sym_off = a - export_code(best);
        }
        return true;
    }
    return false;
}

/* For ahead-of-time translation (pretranslate.c): fragment i's first code
 * section, when it came from a file (Blue Box's own libraries have none),
 * and the addresses in it the fragment gives out, each passed to root:
 * main, init and term, the exports, and the words of its data section
 * that point into its code (the loader's relocations made them: transition
 * vectors, tables of routines).  False past the last fragment. */
bool cfm_fragment_code(int i, gaddr *code, uint32_t *size, void (*root)(gaddr a, void *ctx), void *ctx)
{
    if (i < 0 || i >= nfrags)
        return false;
    const fragment *f = &frags[i];
    *code = 0;
    *size = 0;
    if (f->native || !f->code || !f->code_size)
        return true;
    *code = f->code;
    *size = f->code_size;
    const gaddr tvs[3] = { f->main_tv, f->init_tv, f->term_tv };
    for (int k = 0; k < 3; k++)
        if (tvs[k])
            root(tvs[k] - f->code < f->code_size ? tvs[k] : rd32(tvs[k]), ctx);
    for (uint32_t j = 0; j < f->nexports; j++)
        if (export_code(&f->exports[j]))
            root(export_code(&f->exports[j]), ctx);
    if (f->data)
        for (uint32_t off = 0; off + 4 <= f->data_size; off += 4) {
            gaddr a = rd32(f->data + off);
            if (a - f->code < f->code_size && !(a & 3))
                root(a, ctx);
        }
    return true;
}

/* The end of the code section of the fragment whose code holds a (0 if none). */
gaddr cfm_code_end(gaddr a)
{
    for (int i = 0; i < nfrags; i++)
        if (frags[i].code && a >= frags[i].code && a - frags[i].code < frags[i].code_size)
            return frags[i].code + frags[i].code_size;
    return 0;
}

/* The code address of a routine some fragment exports by that name. */
bool cfm_symbol_code(const char *name, gaddr *addr)
{
    for (int i = 0; i < nfrags; i++)
        for (uint32_t j = 0; j < frags[i].nexports; j++)
            if (!strcmp(frags[i].exports[j].name, name) && export_code(&frags[i].exports[j])) {
                *addr = export_code(&frags[i].exports[j]);
                return true;
            }
    return false;
}

/* Export i of a loader section, at addr. */
static void add_export(fragment *f, const uint8_t *loader, uint32_t strings, const uint8_t *keys,
                       const uint8_t *esyms, uint32_t i, gaddr addr)
{
    uint32_t namelen = be32(keys + i * 4) >> 16;
    uint32_t cn = be32(esyms + i * 10);
    frag_export *x = &f->exports[f->nexports++];
    x->name = bb_strndup((const char *)loader + strings + (cn & 0xFFFFFF), namelen);
    x->addr = addr;
    x->cls = (uint8_t)(cn >> 24) & 0x0F;
}

static int library_named(const char *name, bool native_ok, char *err, size_t errlen);

/* What an import of sname (class cls) from library lname binds to: an
 * address (a transition vector or data), or 0 for a missing weak one.
 * li is the library's fragment, or -1 where it wasn't found. */
static gaddr bind_import(const char *lname, int li, const char *sname, int cls, bool weak, bool weak_lib)
{
    const fragment *from = li >= 0 && !frags[li].native ? &frags[li] : NULL;
    gaddr addr = 0;
    if (from) {
        if (frag_find_export(from, sname, &addr, NULL))
            return addr;
    } else if (li >= 0 || !weak_lib) {
        /* By name, as CFM binds: a routine imported as data
         * (Hardwood Solitaire II's GetCurrentProcess) is still its
         * transition vector, unless we have data of that name. */
        void (*fn)(ppc_cpu *) =
            cls == kDataCFragSymbol && ppc_data_export(sname) ? NULL : library_export_fn(lname, sname);
        if (fn)
            return native_tvector(fn, sname);
        /* Our data exports, whatever class the importer gave them
         * (CallComponentUPP comes as a transition vector in some). */
        if (li >= 0 && ppc_data_export(sname) != 0)
            return data_import(sname);
    }
    /* A weak symbol, or one from a weakly linked library that isn't
     * there, is 0.  But InterfaceLib, MathLib and StdCLib are always
     * there with everything Mac OS 9 had in them, so what they lack
     * here is ours to add: a stub that says so. */
    if (li >= 0 && !strncmp(lname, "OT", 2)) {
        /* Open Transport's other calls say they're not supported. */
        LOGF(LOG_UNIMPL, "cfm: %s from %s: not supported\n", sname, lname);
        return native_tvector(ot_unsupported, sname);
    }
    if ((weak || weak_lib) && (li < 0 || !core_library(lname))) {
        LOGF(LOG_SEG, "cfm: weak %s from %s: not there\n", sname, lname);
        return 0;
    }
    if (cls == kDataCFragSymbol) {
        LOGF(LOG_UNIMPL, "cfm: data %s from %s not provided\n", sname, lname);
        note_missing(lname, sname, true);
        return data_import(sname);
    }
    if (li < 0) {
        /* A library Mac OS didn't have either, found nowhere searched:
         * one the program needs installed (a NOVA saverlet run away from
         * NOVA, whose library is in it).  Called, it stops naming the
         * library. */
        char both[64];
        snprintf(both, sizeof both, "%s (for %s)", lname, sname);
        return native_tvector(missing_library_import, both);
    }
    LOGF(LOG_UNIMPL, "cfm: %s from %s not provided\n", sname, lname);
    note_missing(lname, sname, false);
    return native_tvector(unimplemented_import, sname);
}

/* An XCOFF container, as the first PowerPC tools wrote them (Anvil's,
 * IBM's) and the Code Fragment Manager loaded too: Boingo Electro and
 * Bumbler Bee-Luxe have one in the data fork.  Its sections (.text,
 * .data, .bss) go where PEF's would; the .loader section names the
 * imports by library, relocates the words that hold addresses and lists
 * the exports, and the auxiliary header gives main's descriptor. */
enum { kXCOFFMagic = 0x01DF, kSTYP_TEXT = 0x20, kSTYP_DATA = 0x40, kSTYP_BSS = 0x80, kSTYP_LOADER = 0x1000 };
enum { kXMC_PR = 0, kXMC_DS = 10, kL_IMPORT = 0x40, kL_EXPORT = 0x10 };

static bool xcoff_load(const uint8_t *x, size_t len, fragment *f, char *err, size_t errlen)
{
    uint16_t nscns = be16(x + 2), opthdr = be16(x + 16);
    if (20 + (size_t)opthdr + nscns * 40u > len || nscns > 32) {
        snprintf(err, errlen, "truncated XCOFF");
        return false;
    }
    /* Section i (1-based, as the loader counts them): where it went, and
     * the address the linker gave it. */
    gaddr base[33] = { 0 };
    uint32_t vaddr[33] = { 0 }, flags[33] = { 0 };
    const uint8_t *loader = NULL;
    uint32_t loader_len = 0;
    int text = 0, data = 0, bss = 0;
    for (int i = 1; i <= nscns; i++) {
        const uint8_t *h = x + 20 + opthdr + (i - 1) * 40;
        uint32_t size = be32(h + 16), ptr = be32(h + 20);
        vaddr[i] = be32(h + 12);
        flags[i] = be32(h + 36) & 0xFFFF;
        if (flags[i] != kSTYP_BSS && (size_t)ptr + size > len) {
            snprintf(err, errlen, "XCOFF section %d beyond the container", i);
            return false;
        }
        if (flags[i] == kSTYP_LOADER) {
            loader = x + ptr;
            loader_len = size;
            continue;
        }
        if (flags[i] != kSTYP_TEXT && flags[i] != kSTYP_DATA && flags[i] != kSTYP_BSS)
            continue;
        gaddr b = tb_NewPtr((int32_t)(size + 16), false, true);
        if (!b) {
            snprintf(err, errlen, "no memory for XCOFF section %d (%u bytes)", i, size);
            return false;
        }
        base[i] = (b + 15) & ~15u;
        gmemset(base[i], 0, size);
        if (flags[i] != kSTYP_BSS)
            gput(base[i], x + ptr, size);
        if (flags[i] == kSTYP_TEXT && !text) {
            text = i;
            f->code = base[i], f->code_size = size;
            code_check_add(base[i], size, f->name[0] ? f->name : "the application's code");
        } else if (flags[i] == kSTYP_DATA && !data) {
            data = i;
            f->data = base[i], f->data_size = size;
        } else if (flags[i] == kSTYP_BSS && !bss) {
            bss = i;
        }
        LOGF(LOG_SEG, "cfm: XCOFF section %d (%04X) at %08X, %u bytes\n", i, flags[i], base[i], size);
    }
    if (!loader || loader_len < 32) {
        snprintf(err, errlen, "no loader section");
        return false;
    }
    uint32_t nsyms = be32(loader + 4), nreloc = be32(loader + 8), nimpid = be32(loader + 16);
    uint32_t impoff = be32(loader + 20), stoff = be32(loader + 28);
    if (32 + (size_t)nsyms * 24 + (size_t)nreloc * 12 > loader_len || impoff > loader_len || stoff > loader_len) {
        snprintf(err, errlen, "truncated XCOFF loader section");
        return false;
    }
    /* The libraries: each import file ID is a path, a base name and an
     * archive member, NUL-ended; the first is the default search path. */
    const char *libname[64] = { 0 };
    const char *p = (const char *)loader + impoff, *end = (const char *)loader + loader_len;
    for (uint32_t i = 0; i < nimpid && i < 64; i++) {
        const char *path = p, *basename;
        p += strnlen(p, (size_t)(end - p)) + 1;
        basename = p < end ? p : "";
        p += strnlen(p, (size_t)(end - p)) + 1;
        p += strnlen(p, (size_t)(end - p)) + 1;
        if (p > end)
            break;
        libname[i] = basename[0] ? basename : path;
    }
    int libfrag[64];
    for (int i = 0; i < 64; i++)
        libfrag[i] = -2; /* not looked up yet */

    /* Symbols: imports bound, defined ones at their sections' places. */
    gaddr *sym = bb_calloc(nsyms ? nsyms : 1, sizeof *sym, BB_BYTES);
    char **names = bb_calloc(nsyms ? nsyms : 1, sizeof *names, BB_TAG(char *));
    f->exports = bb_calloc(nsyms ? nsyms : 1, sizeof *f->exports, BB_TAG(frag_export));
    f->nexports = 0;
    for (uint32_t i = 0; i < nsyms; i++) {
        const uint8_t *e = loader + 32 + i * 24;
        if (be32(e) == 0) {
            uint32_t o = stoff + be32(e + 4);
            names[i] = o < loader_len ? bb_strndup((const char *)loader + o, loader_len - o) : bb_strdup("");
        } else {
            names[i] = bb_strndup((const char *)e, 8);
        }
        uint32_t value = be32(e + 8);
        int16_t scn = (int16_t)be16(e + 12);
        uint8_t type = e[14], smclas = e[15];
        uint32_t ifile = be32(e + 16);
        int cls = smclas == kXMC_DS ? kTVectorCFragSymbol : smclas == kXMC_PR ? kCodeCFragSymbol : kDataCFragSymbol;
        if (type & kL_IMPORT) {
            const char *lname = ifile < 64 && libname[ifile] ? libname[ifile] : "InterfaceLib";
            if (ifile < 64 && libfrag[ifile] == -2) {
                char lerr[256];
                libfrag[ifile] = library_named(lname, true, lerr, sizeof lerr);
                if (libfrag[ifile] < 0)
                    LOGF(LOG_UNIMPL, "cfm: library %s: %s\n", lname, lerr);
                else
                    frag_uses[f - frags] |= 1ull << libfrag[ifile];
            }
            sym[i] = bind_import(lname, ifile < 64 ? libfrag[ifile] : -1, names[i], cls, false, false);
        } else if (scn >= 1 && scn <= nscns && base[scn]) {
            sym[i] = base[scn] + (value - vaddr[scn]);
            if (type & kL_EXPORT) {
                frag_export *xp = &f->exports[f->nexports++];
                xp->name = bb_strdup(names[i]);
                xp->addr = sym[i];
                xp->cls = (uint8_t)cls;
            }
        }
    }
    /* Relocations: each adds to a word what its symbol moved by (a
     * section's own symbols 0-2, or a defined symbol), or an import's
     * address.  Only whole words (R_POS and its load forms) are left for
     * a loader to do. */
    bool ok = true;
    const uint8_t *rel = loader + 32 + nsyms * 24;
    for (uint32_t r = 0; r < nreloc && ok; r++) {
        const uint8_t *e = rel + r * 12;
        uint32_t at = be32(e), ndx = be32(e + 4);
        uint8_t rsize = e[8], rtype = e[9];
        int16_t secnm = (int16_t)be16(e + 10);
        if (secnm < 1 || secnm > nscns || !base[secnm] || (rsize & 0x3F) != 31 ||
            (rtype != 0x00 && rtype != 0x0C && rtype != 0x0D)) {
            snprintf(err, errlen, "XCOFF relocation %u: type %02X size %u in section %d", r, rtype, rsize, secnm);
            ok = false;
            break;
        }
        uint32_t add;
        int implicit = ndx == 0 ? text : ndx == 1 ? data : ndx == 2 ? bss : 0;
        if (ndx < 3) {
            add = implicit ? base[implicit] - vaddr[implicit] : 0;
        } else if (ndx - 3 < nsyms) {
            const uint8_t *s = loader + 32 + (ndx - 3) * 24;
            int16_t scn = (int16_t)be16(s + 12);
            if (s[14] & kL_IMPORT)
                add = sym[ndx - 3];
            else
                add = scn >= 1 && scn <= nscns && base[scn] ? base[scn] - vaddr[scn] : 0;
        } else {
            snprintf(err, errlen, "XCOFF relocation %u: symbol %u of %u", r, ndx, nsyms);
            ok = false;
            break;
        }
        gaddr where = base[secnm] + (at - vaddr[secnm]);
        wr32(where, rd32(where) + add);
    }
    /* main: the descriptor the auxiliary header names. */
    if (ok && opthdr >= 72) {
        const uint8_t *a = x + 20;
        uint32_t entry = be32(a + 16);
        uint16_t snentry = be16(a + 32);
        if (snentry >= 1 && snentry <= nscns && base[snentry])
            f->main_tv = base[snentry] + (entry - vaddr[snentry]);
    }
    for (uint32_t i = 0; i < nsyms; i++)
        bb_free(names[i]);
    bb_free(names);
    bb_free(sym);
    return ok;
}

/* Load a PEF container into fragment f: sections, imports (loading the
 * libraries it needs), relocations, exports.  With an image of the
 * container in guest memory (at, else 0), its code and unpacked data are
 * used where they are in it, as CFM uses a container in memory:
 * FutureBASIC^3's runtime keeps glue and variables between its code and
 * data sections and reaches them from both. */
static bool pef_load(const uint8_t *pef, size_t len, gaddr at, fragment *f, char *err, size_t errlen)
{
    frag_uses[f - frags] = 0;
    memset(frag_sections[f - frags], 0, sizeof frag_sections[0]);
    if (len >= 20 && be16(pef) == kXCOFFMagic)
        return xcoff_load(pef, len, f, err, errlen);
    if (len < 40 || memcmp(pef, "Joy!peff", 8)) {
        snprintf(err, errlen, "not a PEF container");
        return false;
    }
    if (memcmp(pef + 8, "pwpc", 4)) {
        snprintf(err, errlen, "PEF for %.4s, not PowerPC", (const char *)pef + 8);
        return false;
    }
    int nsect = be16(pef + 32), ninst = be16(pef + 34);
    if (40 + (size_t)nsect * 28 > len) {
        snprintf(err, errlen, "truncated PEF");
        return false;
    }
    section *sections = bb_calloc((size_t)(ninst > 0 ? ninst : 1), sizeof *sections, BB_TAG(section));
    const uint8_t *loader = NULL;
    uint32_t loader_len = 0;
    for (int s = 0; s < nsect; s++) {
        const uint8_t *h = pef + 40 + s * 28;
        uint32_t total = be32(h + 8), unpacked = be32(h + 12), packed = be32(h + 16), off = be32(h + 20);
        int kind = h[24];
        if (off + (size_t)packed > len) {
            snprintf(err, errlen, "section %d beyond the container", s);
            bb_free(sections);
            return false;
        }
        if (kind == kLoader) {
            loader = pef + off;
            loader_len = packed;
            continue;
        }
        if (s >= ninst)
            continue;
        if (at && (kind == kCode || kind == kUnpackedData) && packed == total) {
            sections[s] = (section){ at + off, total, kind, at + off - be32(h + 4) };
            LOGF(LOG_SEG, "cfm: section %d (kind %d) in place at %08X, %u bytes\n", s, kind, at + off, total);
            continue;
        }
        gaddr base = tb_NewPtr((int32_t)(total + 16), false, true);
        if (!base) {
            snprintf(err, errlen, "no memory for section %d (%u bytes)", s, total);
            bb_free(sections);
            return false;
        }
        base = (base + 15) & ~15u;
        gmemset(base, 0, total);
        sections[s] = (section){ base, total, kind, base - be32(h + 4) };
        LOGF(LOG_SEG, "cfm: section %d (kind %d) at %08X, %u bytes\n", s, kind, base, total);
        /* Pattern data that doesn't decode is a damaged fragment, as the
         * Code Fragment Manager found it (cfragFragmentCorruptErr): going
         * on left the rest of the section zero, and ListenDo!'s vtables
         * there sent its calls into low memory. */
        if (kind == kPatternData) {
            if (!unpack_pattern(pef + off, pef + off + packed, base, unpacked)) {
                snprintf(err, errlen, "the fragment is damaged: section %d's pattern data does not decode", s);
                bb_free(sections);
                return false;
            }
        } else
            gput(base, pef + off, packed < total ? packed : total);
    }
    if (!loader || loader_len < 56) {
        snprintf(err, errlen, "no loader section");
        bb_free(sections);
        return false;
    }
    int32_t main_sect = (int32_t)be32(loader), init_sect = (int32_t)be32(loader + 8);
    int32_t term_sect = (int32_t)be32(loader + 16);
    uint32_t main_off = be32(loader + 4), init_off = be32(loader + 12), term_off = be32(loader + 20);
    uint32_t nlibs = be32(loader + 24), nsyms = be32(loader + 28), nreloc = be32(loader + 32);
    uint32_t reloc_off = be32(loader + 36), strings = be32(loader + 40);
    uint32_t hash_off = be32(loader + 44), hash_power = be32(loader + 48), nexports = be32(loader + 52);

    /* Exports first, before the libraries this one needs are loaded: one
     * of them may need this one in turn (Internet Explorer's C++ library
     * and its MS Memory Library each import the other).  The key table
     * gives each name's length, the symbol table its class, name and
     * place. */
    const uint8_t *keys = loader + hash_off + (4u << hash_power);
    const uint8_t *esyms = keys + nexports * 4;
    f->exports = bb_calloc(nexports ? nexports : 1, sizeof *f->exports, BB_TAG(frag_export));
    f->nexports = 0;
    for (uint32_t i = 0; i < nexports; i++) {
        const uint8_t *e = esyms + i * 10;
        uint32_t value = be32(e + 4);
        int16_t sect = (int16_t)be16(e + 8);
        if (sect >= 0 && sect < ninst)
            add_export(f, loader, strings, keys, esyms, i, sections[sect].base + value);
        else if (sect == -2)
            add_export(f, loader, strings, keys, esyms, i, value); /* absolute */
    }

    /* Imports: an address each (a transition vector or data), or 0 for
     * missing weak ones. */
    gaddr *imports = bb_calloc(nsyms ? 2 * (size_t)nsyms : 1, sizeof *imports, BB_BYTES);
    char **absent = bb_calloc(nsyms ? nsyms : 1, sizeof *absent, BB_TAG(char *));
    const uint8_t *libs = loader + 56, *syms = libs + nlibs * 24;
    uint32_t next = 0; /* where the libraries so far end */
    for (uint32_t l = 0; l < nlibs; l++) {
        const uint8_t *lib = libs + l * 24;
        const char *lname = (const char *)loader + strings + be32(lib);
        uint32_t count = be32(lib + 12), first = be32(lib + 16);
        /* Each library's symbols follow the one before's: SmalltalkAgents'
         * linker gave its runtime library first 0 after InterfaceLib's one
         * symbol, so its last (RuntimeInit) was never bound.  Libraries
         * whose symbols are merely in another order keep theirs. */
        if (first < next && next + count <= nsyms)
            first = next;
        if (first + count > next)
            next = first + count;
        bool weak_lib = (lib[20] & 0x40) != 0;
        char lerr[256];
        int li = library_named(lname, native_version_ok(lname, be32(lib + 4), be32(lib + 8)), lerr, sizeof lerr);
        if (li < 0)
            LOGF(weak_lib ? LOG_SEG : LOG_UNIMPL, "cfm: library %s: %s\n", lname, lerr);
        else
            frag_uses[f - frags] |= 1ull << li;
        for (uint32_t k = first; k < first + count && k < nsyms; k++) {
            uint32_t w = be32(syms + k * 4);
            const char *sname = (const char *)loader + strings + (w & 0xFFFFFF);
            imports[k] = bind_import(lname, li, sname, (w >> 24) & 0x0F, (w >> 24) & 0x80, weak_lib);
            imports[nsyms + k] = ((w >> 24) & 0x0F) != kDataCFragSymbol && ((w >> 24) & 0x0F) != 3 /* TOC */;
            if (!imports[k] && absent) { /* a weak import not there: named if it's called */
                char both[256];
                snprintf(both, sizeof both, "%s from %s", sname, lname);
                absent[k] = bb_strdup(both);
            }
        }
    }
    /* Relocations, section by section. */
    const uint8_t *rhead = syms + nsyms * 4;
    for (uint32_t r = 0; r < nreloc; r++) {
        const uint8_t *rh = rhead + r * 12;
        int target = be16(rh);
        uint32_t count = be32(rh + 4), first = be32(rh + 8);
        if (target >= ninst || !sections[target].base)
            continue;
        reloc_state st = {
            .instr = loader + reloc_off + first,
            .sections = sections,
            .nsections = ninst,
            .imports = imports,
            .is_routine = imports + nsyms,
            .absent = (const char *const *)absent,
            .nimports = nsyms,
            .target_base = sections[target].base,
            .reloc = sections[target].base,
            .sect_c = ninst > 0 ? sections[0].delta : 0,
            .sect_d = ninst > 1 ? sections[1].delta : 0,
            .err = err,
            .errlen = errlen,
        };
        if (!reloc_run(&st, 0, count)) {
            bb_free(imports);
            free_absent(absent, nsyms);
            bb_free(sections);
            return false;
        }
    }
    /* Re-exported imports, now that the imports are known. */
    for (uint32_t i = 0; i < nexports; i++) {
        const uint8_t *e = esyms + i * 10;
        uint32_t value = be32(e + 4);
        if ((int16_t)be16(e + 8) == -3 && value < nsyms)
            add_export(f, loader, strings, keys, esyms, i, imports[value]);
    }
    for (int i = ninst - 1; i >= 0; i--) {
        if (sections[i].kind == kCode)
            f->code = sections[i].base, f->code_size = sections[i].size;
        else if (sections[i].base && sections[i].kind != kConstant)
            f->data = sections[i].base, f->data_size = sections[i].size;
    }
    for (int i = 0; i < ninst && i < MAX_FRAG_SECTIONS; i++)
        frag_sections[f - frags][i].addr = sections[i].base, frag_sections[f - frags][i].size = sections[i].size;
    for (int i = 0; i < ninst; i++)
        if (sections[i].kind == kCode && sections[i].base)
            code_check_add(sections[i].base, sections[i].size, f->name[0] ? f->name : "the application's code");
    /* C++ exception handling (MrCExceptionsLib) reads the exception
     * section from the container itself (FragFindOwnerOfPC). */
    f->container = 0;
    for (int i = 0; i < nsect; i++)
        if (pef[40 + i * 28 + 24] == kException && (f->container = tb_NewPtr((int32_t)len, false, false)) != 0) {
            gput(f->container, pef, (uint32_t)len);
            break;
        }
    f->main_tv = main_sect >= 0 && main_sect < ninst ? sections[main_sect].base + main_off : 0;
    f->init_tv = init_sect >= 0 && init_sect < ninst ? sections[init_sect].base + init_off : 0;
    f->term_tv = term_sect >= 0 && term_sect < ninst ? sections[term_sect].base + term_off : 0;
    bb_free(imports);
    free_absent(absent, nsyms);
    bb_free(sections);
    return true;
}

/* A cfrg 0 resource's members: calls fn for each PowerPC one until it
 * returns true. */
typedef struct {
    int usage, where;
    uint32_t offset, length;
    uint32_t rtype;
    int16_t rid;
    int16_t libdir; /* an application's: its library directory's 'alis' ID, 0 for none */
    char name[64];
} cfrg_member;

static bool cfrg_each(const uint8_t *p, size_t len, bool (*fn)(const cfrg_member *, void *), void *ctx)
{
    if (len < 32)
        return false;
    uint32_t n = be32(p + 28);
    size_t at = 32;
    for (uint32_t i = 0; i < n && at + 43 <= len; i++) {
        const uint8_t *m = p + at;
        uint16_t size = be16(m + 40);
        if (be32(m) == 0x70777063u /* pwpc */) {
            /* A fragment in a resource has the resource's type and ID
             * where one in the data fork has its offset and length. */
            cfrg_member cm = { .usage = m[22], .where = m[23], .offset = be32(m + 24), .length = be32(m + 28),
                               .rtype = be32(m + 24), .rid = (int16_t)be32(m + 28),
                               .libdir = (int16_t)be16(m + 20) };
            pname_to_c(m + 42, cm.name, sizeof cm.name);
            if (fn(&cm, ctx))
                return true;
        }
        if (!size)
            break;
        at += size;
    }
    return false;
}

/* The bytes of a fragment in a file (host memory, malloc'd). */
static uint8_t *member_bytes(const mac_file *mf, const cfrg_member *m, size_t *len)
{
    const uint8_t *src = NULL;
    size_t avail = 0;
    if (m->where == kDataForkCFragLocator) {
        if (m->offset > mf->data_len)
            return NULL;
        src = mf->data + m->offset;
        avail = mf->data_len - m->offset;
    } else if (m->where == kResourceCFragLocator) {
        rsrc_index idx;
        char err[128];
        if (!mf->rsrc || !rsrc_parse(mf->rsrc, mf->rsrc_len, &idx, err, sizeof err))
            return NULL;
        for (size_t i = 0; i < idx.count && !src; i++)
            if (idx.entries[i].type == m->rtype && idx.entries[i].id == m->rid) {
                src = rsrc_data(mf->rsrc, &idx, &idx.entries[i]);
                avail = idx.entries[i].data_len;
            }
        rsrc_index_free(&idx);
        if (!src)
            return NULL;
        uint8_t *plain;
        size_t plain_len;
        if (rsrc_is_compressed(src, avail) && rsrc_decompress(src, avail, &plain, &plain_len, err, sizeof err)) {
            *len = plain_len;
            return plain;
        }
    } else {
        return NULL;
    }
    size_t take = m->where == kDataForkCFragLocator && m->length && m->length < avail ? m->length : avail;
    /* A container whose sections reach past the length its 'cfrg' gives
     * (LogotypeMaker's, a SuperCard player whose entry was not updated
     * as its code grew) is read to its last section, as the Code
     * Fragment Manager reads sections by their offsets in the file. */
    if (take < avail && take >= 40 && !memcmp(src, "Joy!peff", 8)) {
        int nsect = be16(src + 32);
        for (int i = 0; i < nsect && 40 + (size_t)(i + 1) * 28 <= take; i++) {
            const uint8_t *h = src + 40 + i * 28;
            size_t end = (size_t)be32(h + 20) + be32(h + 16);
            if (end > take && end <= avail)
                take = end;
        }
    }
    uint8_t *bytes = bb_malloc(take ? take : 1, BB_BYTES);
    memcpy(bytes, src, take);
    *len = take;
    return bytes;
}

typedef struct {
    const char *want; /* library name, or NULL for the application */
    cfrg_member found;
    bool ok;
} member_search;

static bool match_member(const cfrg_member *m, void *ctx)
{
    member_search *s = ctx;
    /* (a drop-in, a plug-in's, as the Text Encoding Converter's are, loads
     * as a library does) */
    bool hit = s->want ? ((m->usage == kImportLibraryCFrag || m->usage == kDropInCFrag) && !strcmp(m->name, s->want))
                       : m->usage == kApplicationCFrag;
    if (hit) {
        s->found = *m;
        s->ok = true;
    }
    return hit;
}

/* The cfrg 0 resource of a file (host memory, malloc'd). */
static uint8_t *file_cfrg(const char *path, const mac_file *mf, size_t *len)
{
    rsrc_index idx;
    char err[128];
    if (!mf->rsrc || !rsrc_parse(mf->rsrc, mf->rsrc_len, &idx, err, sizeof err))
        return NULL;
    uint8_t *out = NULL;
    for (size_t i = 0; i < idx.count && !out; i++)
        if (idx.entries[i].type == 0x63667267u /* cfrg */ && idx.entries[i].id == 0) {
            const uint8_t *data = rsrc_data(mf->rsrc, &idx, &idx.entries[i]);
            size_t n = idx.entries[i].data_len;
            /* A compressed one (Graphing Calculator's) comes out plain. */
            if (rsrc_is_compressed(data, n) && rsrc_decompress(data, n, &out, len, err, sizeof err))
                continue;
            /* One compressed by a decompressor of the application's own (a
             * REALbasic program's 'dcmp' 200: ViaHTTP's) through the
             * Resource Manager, which runs it, once the application's
             * resources are open. */
            gaddr h;
            if (rsrc_is_compressed(data, n) && app_file[0] && !strcmp(path, app_file) &&
                (h = tb_GetResource((int32_t)fourcc("cfrg"), 0)) && rd32(h)) {
                *len = (size_t)tb_GetHandleSize(h);
                out = bb_malloc(*len ? *len : 1, BB_BYTES);
                gget(out, rd32(h), (uint32_t)*len);
                continue;
            }
            *len = n;
            out = bb_malloc(n ? n : 1, BB_BYTES);
            memcpy(out, data, n);
        }
    rsrc_index_free(&idx);
    return out;
}

static bool pef_libraries_present(const uint8_t *pef, size_t len, char *name, size_t namesize);

/* Set for a GetSharedLibrary: the library it asks for is loaded only if
 * the libraries it needs are there (pef_libraries_present); those it
 * loads in turn bind as the application's imports do.  Only during the
 * call: not saved. */
BB_HOST static bool check_next_libraries;

/* Load the fragment `want` (NULL: the application's) from a file into a
 * new fragment slot; returns its index or -1. */
static int load_from_file(const char *path, const char *want, char *err, size_t errlen)
{
    mac_file mf;
    if (!appledouble_read(path, &mf, err, errlen))
        return -1;
    size_t clen;
    uint8_t *cfrg = file_cfrg(path, &mf, &clen);
    member_search s = { .want = want };
    if (cfrg)
        cfrg_each(cfrg, clen, match_member, &s);
    bb_free(cfrg);
    if (!s.ok) {
        mac_file_free(&mf);
        snprintf(err, errlen, "no fragment %s in %s", want ? want : "(application)", path);
        return -1;
    }
    size_t len = 0;
    uint8_t *pef = NULL;
    if (s.found.where == kResourceCFragLocator && !strcmp(path, app_file)) {
        /* The application's own resource: through the Resource Manager,
         * which runs the application's own decompressor if it has one. */
        gaddr h = tb_GetResource((int32_t)s.found.rtype, s.found.rid);
        if (h && rd32(h)) {
            len = (size_t)tb_GetHandleSize(h);
            pef = bb_malloc(len ? len : 1, BB_BYTES);
            gget(pef, rd32(h), (uint32_t)len);
        }
    }
    if (!pef)
        pef = member_bytes(&mf, &s.found, &len);
    mac_file_free(&mf);
    if (!pef || nfrags >= MAX_FRAGMENTS) {
        bb_free(pef);
        snprintf(err, errlen, "can't read fragment %s", s.found.name);
        return -1;
    }
    /* A container already loaded under another of its names (a 'cfrg'
     * may name one container twice, as OTModl$Proxy and OTModl$Proxym):
     * the Code Fragment Manager keeps one instance of a container in a
     * context, so the names share its code and its globals. */
    if (want && s.found.where == kDataForkCFragLocator)
        for (int i = 0; i < nfrags; i++)
            if (!frags[i].native && !strcmp(frags[i].path, path) && frags[i].offset == s.found.offset &&
                frags[i].length == (uint32_t)len) {
                bb_free(pef);
                LOGF(LOG_SEG, "cfm: %s is %s, loaded already\n", s.found.name, frags[i].name);
                return i;
            }
    const char *dump = getenv("BLUEBOX_DUMP_FRAGMENTS"); /* a folder: each fragment's PEF, for study */
    if (dump) {
        char out[1200];
        snprintf(out, sizeof out, "%s/%s.pef", dump, want ? s.found.name : "application");
        FILE *fp = fopen(out, "wb");
        if (fp) {
            fwrite(pef, 1, len, fp);
            fclose(fp);
        }
    }
    char missing[64];
    if (check_next_libraries) {
        check_next_libraries = false;
        if (!pef_libraries_present(pef, len, missing, sizeof missing)) {
            bb_free(pef);
            LOGF(LOG_UNIMPL, "cfm: %s not loaded: it needs library %s, not found\n", s.found.name, missing);
            snprintf(err, errlen, "%s", missing);
            return -1;
        }
    }
    int i = nfrags++;
    fragment *f = &frags[i];
    memset(f, 0, sizeof *f);
    snprintf(f->name, sizeof f->name, "%s", want ? s.found.name : "");
    snprintf(f->app_name, sizeof f->app_name, "%s", want ? "" : s.found.name);
    snprintf(f->path, sizeof f->path, "%s", path);
    f->offset = s.found.where == kDataForkCFragLocator ? s.found.offset : 0;
    f->length = (uint32_t)len;
    f->loading = true;
    bool ok = pef_load(pef, len, 0, f, err, errlen);
    bb_free(pef);
    f->loading = false;
    if (!ok) {
        nfrags--;
        return -1;
    }
    if (f->init_tv && ninit < MAX_FRAGMENTS)
        init_queue[ninit++] = i;
    /* A library's init routine may open its own file's resources (from
     * the locator it is given): PatchDance's ToolBox, in a folder beside
     * the application's, has its MDEFs and pictures there. */
    if (want)
        fm_grant(path, false);
    LOGF(LOG_SEG, "cfm: loaded %s from %s (main %08X, init %08X)\n", f->name[0] ? f->name : "application", path,
         f->main_tv, f->init_tv);
    return i;
}

/* Whether an application's PowerPC fragment is a container we can load
 * (PEF or XCOFF), as far as its first bytes tell.  One in a resource is
 * taken on trust: the application may decompress it itself. */
bool cfm_app_fragment_loadable(const char *path)
{
    mac_file mf;
    char err[256];
    if (!appledouble_read(path, &mf, err, sizeof err))
        return false;
    size_t clen, len = 0;
    uint8_t *cfrg = file_cfrg(path, &mf, &clen);
    member_search s = { .want = NULL };
    if (cfrg)
        cfrg_each(cfrg, clen, match_member, &s);
    bb_free(cfrg);
    bool ok = s.ok;
    if (ok && s.found.where == kDataForkCFragLocator) {
        uint8_t *bytes = member_bytes(&mf, &s.found, &len);
        ok = bytes && ((len >= 40 && !memcmp(bytes, "Joy!peff", 8)) || (len >= 20 && be16(bytes) == kXCOFFMagic));
        bb_free(bytes);
    }
    mac_file_free(&mf);
    return ok;
}

/* The resource of this type and ID in a file read (host memory, not to
 * be freed; NULL where there is none). */
static const uint8_t *file_resource(const mac_file *mf, uint32_t type, int16_t id, size_t *len)
{
    rsrc_index idx;
    char err[128];
    if (!mf->rsrc || !rsrc_parse(mf->rsrc, mf->rsrc_len, &idx, err, sizeof err))
        return NULL;
    const uint8_t *out = NULL;
    for (size_t i = 0; i < idx.count && !out; i++)
        if (idx.entries[i].type == type && idx.entries[i].id == id) {
            out = rsrc_data(mf->rsrc, &idx, &idx.entries[i]);
            *len = idx.entries[i].data_len;
        }
    rsrc_index_free(&idx);
    return out;
}

/* Where an alias file leads (its 'alis' 0), if it is one of the type
 * given ('shlb' a library's, 'fdrp' a folder's): the Code Fragment
 * Manager followed both where it searched. */
static bool alias_file_target(const mac_file *mf, const char *path, uint32_t type, char *out, size_t outsize)
{
    if (!mf->has_finder_info || !(be16(mf->finder_info + 8) & 0x8000) || mac_file_type(mf) != type)
        return false;
    size_t len = 0;
    const uint8_t *rec = file_resource(mf, 0x616C6973u /* alis */, 0, &len);
    return rec && alias_host_of_bytes(rec, len, path, out, outsize);
}

static bool file_has_library(const char *path, const char *name);

/* Does this file hold an import library of this name?  An alias to a
 * library file stands for its target (*target set to where it is).  An
 * alias to a folder sets *folder (when given) to the folder. */
static bool file_holds_library(const char *path, const char *name, char *target, size_t targetsize, char *folder,
                               size_t foldersize)
{
    mac_file mf;
    /* The resource fork alone: a folder of large documents is searched
     * without reading them. */
    if (!appledouble_read_meta(path, &mf))
        return false;
    char to[1024];
    struct stat st;
    if (folder && alias_file_target(&mf, path, 0x66647270u /* fdrp */, to, sizeof to) && !stat(to, &st) &&
        S_ISDIR(st.st_mode)) {
        mac_file_free(&mf);
        snprintf(folder, foldersize, "%s", to);
        return false;
    }
    if (alias_file_target(&mf, path, 0x73686C62u /* shlb */, to, sizeof to)) {
        mac_file_free(&mf);
        if (strcmp(to, path) && file_has_library(to, name)) {
            snprintf(target, targetsize, "%s", to);
            return true;
        }
        return false;
    }
    size_t clen;
    uint8_t *cfrg = file_cfrg(path, &mf, &clen);
    mac_file_free(&mf);
    member_search s = { .want = name };
    if (cfrg)
        cfrg_each(cfrg, clen, match_member, &s);
    bb_free(cfrg);
    if (s.ok)
        snprintf(target, targetsize, "%s", path);
    return s.ok;
}

static bool file_has_library(const char *path, const char *name)
{
    char target[1024];
    return file_holds_library(path, name, target, sizeof target, NULL, 0) && !strcmp(target, path);
}

/* Look for a library file in a folder (and the folders in it, one level). */
static bool find_library_file(const char *dir, const char *name, int depth, char *out, size_t outsize)
{
    DIR *d = opendir(dir);
    if (!d)
        return false;
    struct dirent *e;
    bool found = false;
    char (*sub)[1024] = bb_malloc(64 * sizeof *sub, BB_BYTES);
    if (!sub) {
        closedir(d);
        return false;
    }
    int nsub = 0;
    while (!found && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
#ifdef DT_DIR
        if (!depth && e->d_type == DT_DIR) /* not to be searched: not looked at (a crowded folder above) */
            continue;
#endif
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st))
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (nsub < 64)
                snprintf(sub[nsub++], sizeof sub[0], "%s", path);
            continue;
        }
        /* An alias to a folder is searched as a folder in this one. */
        char folder[1024] = "";
        if (file_holds_library(path, name, out, outsize, depth > 0 ? folder : NULL, sizeof folder))
            found = true;
        else if (folder[0] && nsub < 64)
            snprintf(sub[nsub++], sizeof sub[0], "%s", folder);
    }
    closedir(d);
    for (int i = 0; i < nsub && !found && depth > 0; i++)
        found = find_library_file(sub[i], name, depth - 1, out, outsize);
    bb_free(sub);
    return found;
}

/* The application's library directory: the folder its 'cfrg' names by
 * an alias resource in its file (Outlook Express 5's, "Office").  False
 * where it names none, or one not there. */
static bool library_directory(char *out, size_t outsize)
{
    if (!frags[0].path[0])
        return false;
    mac_file mf;
    char err[128];
    if (!appledouble_read(frags[0].path, &mf, err, sizeof err))
        return false;
    size_t clen, len = 0;
    uint8_t *cfrg = file_cfrg(frags[0].path, &mf, &clen);
    member_search s = { .want = NULL };
    if (cfrg)
        cfrg_each(cfrg, clen, match_member, &s);
    bb_free(cfrg);
    bool ok = false;
    if (s.ok && s.found.libdir) {
        const uint8_t *rec = file_resource(&mf, 0x616C6973u /* alis */, s.found.libdir, &len);
        struct stat st;
        ok = rec && alias_host_of_bytes(rec, len, frags[0].path, out, outsize) && !stat(out, &st) &&
             S_ISDIR(st.st_mode);
    }
    mac_file_free(&mf);
    return ok;
}

/* A library already loaded, by its fragment's name or (the
 * application) the name in its 'cfrg': -1 if none. */
static int library_loaded(const char *name)
{
    for (int i = 0; i < nfrags; i++)
        if (!strcmp(frags[i].name, name))
            return i;
    /* The application by its fragment's name: MacPerl's is "Perl", whose
     * routines its extensions (shared libraries it loads) import. */
    for (int i = 0; i < nfrags; i++)
        if (frags[i].app_name[0] && !strcmp(frags[i].app_name, name))
            return i;
    return -1;
}

static bool library_file(const char *name, char *path, size_t pathsize);

/* The fragment index of a library, loading it if need be: one already
 * loaded, one of ours, one in the application's file, its library
 * directory, its folder, the Extensions folder (Inside Macintosh:
 * PowerPC System Software, "Import Library Searching"), and last the
 * folders its package put it in above it. */
static int library_named(const char *name, bool native_ok, char *err, size_t errlen)
{
    int loaded = library_loaded(name);
    if (loaded >= 0)
        return loaded;
    if (native_ok && is_native_library(name)) {
        if (nfrags >= MAX_FRAGMENTS)
            return -1;
        fragment *f = &frags[nfrags];
        memset(f, 0, sizeof *f);
        snprintf(f->name, sizeof f->name, "%s", name);
        f->native = true;
        return nfrags++;
    }
    if (unloaded_library(name)) {
        snprintf(err, errlen, "library %s left out", name);
        return -1;
    }
    char path[1024];
    if (library_file(name, path, sizeof path))
        return load_from_file(path, name, err, errlen);
    snprintf(err, errlen, "library %s not found", name);
    return -1;
}

/* The file holding a library not loaded yet, searched for where
 * library_named looks. */
static bool library_file(const char *name, char *path, size_t pathsize)
{
    if (frags[0].path[0] && file_has_library(frags[0].path, name)) {
        snprintf(path, pathsize, "%s", frags[0].path);
        return true;
    }
    char dir[1024];
    if (library_directory(dir, sizeof dir) && find_library_file(dir, name, 0, path, pathsize))
        return true;
    /* The application's folder: the Code Fragment Manager looked at its
     * top level only, but folders in it are searched too, two deep. */
    if (app_dir[0] && find_library_file(app_dir, name, 2, path, pathsize))
        return true;
    /* The folders of the fragments loaded from other files: an After Dark
     * 4 module (GetDiskFragment from its 68k stub) imports "adxpl510",
     * the After Dark 4.0 Shared library its installer kept beside it. */
    for (int i = nfrags - 1; i >= 0; i--) {
        if (frags[i].native || !frags[i].path[0])
            continue;
        snprintf(dir, sizeof dir, "%s", frags[i].path);
        char *slash = strrchr(dir, '/');
        if (!slash)
            continue;
        *slash = 0;
        if (!strcmp(dir, app_dir))
            continue;
        if (find_library_file(dir, name, 0, path, pathsize))
            return true;
    }
    /* Then the Extensions folder, as the Code Fragment Manager searched it
     * (with folders in it: Microsoft's "MS Library Folder"). */
    char ext[1100];
    snprintf(ext, sizeof ext, "%s/Extensions", fm_system_folder_host());
    if (find_library_file(ext, name, 2, path, pathsize))
        return true;
    /* The two folders above the application's (the files in them; the
     * nearer one's folders too, below): a package's library that its installer or host program put in the
     * Extensions folder, where the program in a folder of its own expects
     * it.  Unity DS-1's and Retro AS-1's utilities (their installers'
     * "Move objects lib"), PanoTools' helpers (pano12.lib), and the
     * screen savers FlavorSavers and NOVA launch, whose library is a
     * fragment in the host application, which installs it when first run. */
    /* An application package's own libraries, in the folders beside its
     * Contents/MacOS: Frameworks (Tape's MoreFilesCarbonLib) or Libraries
     * (MacInstall Editor's MoreFilesLib), as the package was made for. */
    size_t al = strlen(app_dir);
    if (al > 15 && !strcmp(app_dir + al - 15, "/Contents/MacOS")) {
        snprintf(dir, sizeof dir, "%.*s", (int)(al - 6), app_dir);
        if (find_library_file(dir, name, 1, path, pathsize)) {
            LOGF(LOG_SEG, "cfm: %s from its application package, %s\n", name, path);
            return true;
        }
    }
    /* The folders beside the application's, two deep: PatchDance's
     * archive has its "ToolBox 3.0" folder there, the library its Read Me
     * says to put next to the application, and QuarkXPress 4.04 Demo's its
     * "Items for System Folder:Place in Extensions folder" (Microsoft's OLE
     * libraries), which its installer would have put in the Extensions
     * folder. */
    snprintf(dir, sizeof dir, "%s", app_dir);
    for (int up = 0; up < 2 && dir[0]; up++) {
        char *slash = strrchr(dir, '/');
        if (!slash || slash == dir)
            break;
        *slash = 0;
        if (find_library_file(dir, name, up == 0 ? 2 : 0, path, pathsize)) {
            LOGF(LOG_SEG, "cfm: %s from its package, %s\n", name, path);
            return true;
        }
    }
    return false;
}

/* Whether every library a container imports, other than weakly, is
 * there to be had: false, with the first that isn't in name, where the
 * Code Fragment Manager would refuse to load it (cfragNoLibraryErr).  A
 * program loading a plug-in (GetDiskFragment and the rest) is told so and
 * goes on without it, as on a Mac: QuarkXPress 4.04 Demo's MS-Word
 * filters need Microsoft's OLE libraries, which that copy came without,
 * and loaded anyway, Quark called OleInitialize in the one not there.
 * The application itself still starts, stopping where it calls a library
 * missing (the stop names it).  InterfaceLib, MathLib and StdCLib are
 * always there; libraries we leave out on purpose count as there. */
static bool pef_libraries_present(const uint8_t *pef, size_t len, char *name, size_t namesize)
{
    if (len < 40 || memcmp(pef, "Joy!peff", 8))
        return true; /* XCOFF, or not a container: pef_load decides */
    int nsect = be16(pef + 32);
    if (40 + (size_t)nsect * 28 > len)
        return true;
    for (int s = 0; s < nsect; s++) {
        const uint8_t *h = pef + 40 + s * 28;
        uint32_t packed = be32(h + 16), off = be32(h + 20);
        if (h[24] != kLoader || off + (size_t)packed > len || packed < 56)
            continue;
        const uint8_t *loader = pef + off;
        uint32_t nlibs = be32(loader + 24), strings = be32(loader + 40);
        if (56 + (size_t)nlibs * 24 > packed)
            return true;
        for (uint32_t l = 0; l < nlibs; l++) {
            const uint8_t *lib = loader + 56 + l * 24;
            if (lib[20] & 0x40 || strings + be32(lib) >= packed)
                continue; /* weak */
            const char *lname = (const char *)loader + strings + be32(lib);
            char path[1024];
            if (core_library(lname) || unloaded_library(lname) || library_loaded(lname) >= 0 ||
                (native_version_ok(lname, be32(lib + 4), be32(lib + 8)) && is_native_library(lname)) ||
                library_file(lname, path, sizeof path))
                continue;
            snprintf(name, namesize, "%s", lname);
            return false;
        }
        return true;
    }
    return true;
}

/* Whether the program runs on CarbonLib (imports from it). */
bool cfm_imports_carbonlib(void)
{
    for (int i = 0; i < nfrags; i++)
        if (!strcmp(frags[i].name, "CarbonLib"))
            return true;
    return false;
}

/* ---------------------------------------------------------------------- */
/* Launching */

bool cfm_has_ppc(void)
{
    gaddr h = tb_Get1Resource((int32_t)fourcc("cfrg"), 0);
    if (!h || !rd32(h) || tb_GetHandleSize(h) < 32)
        return false;
    gaddr p = rd32(h);
    uint32_t n = rd32(p + 28);
    gaddr m = p + 32;
    for (uint32_t i = 0; i < n; i++) {
        if (rd32(m) == 0x70777063u && rd8(m + 22) == kApplicationCFrag)
            return true;
        uint16_t size = rd16(m + 40);
        if (!size)
            break;
        m += size;
    }
    return false;
}

/* The current resource file's cfrg 0 names a 68k application fragment
 * (CFM-68K) and no PowerPC one. */
bool cfm_has_m68k_only(void)
{
    gaddr h = tb_Get1Resource((int32_t)fourcc("cfrg"), 0);
    if (!h || !rd32(h) || tb_GetHandleSize(h) < 32 || cfm_has_ppc())
        return false;
    gaddr p = rd32(h);
    uint32_t n = rd32(p + 28);
    gaddr m = p + 32;
    for (uint32_t i = 0; i < n; i++) {
        if (rd32(m) == 0x6D36386Bu /* m68k */ && rd8(m + 22) == kApplicationCFrag)
            return true;
        uint16_t size = rd16(m + 40);
        if (!size)
            break;
        m += size;
    }
    return false;
}

/* The one context: the application's (a CFragContextID). */
#define CFM_CONTEXT 1

/* The CFragInitBlock for a fragment: the context, its closure and
 * connection (a fragment's closure is known by its connection), its
 * locator (an FSSpec of its file) and name.  M's and Quicken 2000's
 * libraries ask the Code Fragment Manager about their own connection
 * (FragGetSectionInfo) by these. */
static gaddr init_block(const fragment *f)
{
    gaddr b = tb_NewPtr(64, false, true);
    gaddr spec = tb_NewPtr(80, false, true);
    gaddr name = tb_NewPtr(64, false, true);
    if (!b || !spec || !name)
        return b;
    if (f->path[0])
        fm_spec_for_path(f->path, spec);
    size_t n = strlen(f->name);
    uint32_t conn = (uint32_t)(f - frags) + 1;
    wr32(b, CFM_CONTEXT);
    wr32(b + 4, conn);
    wr32(b + 8, conn);
    wr8(name, (uint8_t)n);
    gput(name + 1, f->name, (uint32_t)n);
    wr32(b + 12, kDataForkCFragLocator);
    wr32(b + 16, spec);
    wr32(b + 20, f->offset);
    wr32(b + 24, f->length);
    wr32(b + 28, name);
    return b;
}

static gaddr main_tv, done_code, chain_code;

/* The init routines, one after another (each returns here), then main. */
static void run_next_init(ppc_cpu *c)
{
    if (init_next < ninit) {
        const fragment *f = &frags[init_queue[init_next++]];
        c->pc = rd32(f->init_tv);
        c->gpr[2] = rd32(f->init_tv + 4);
        c->gpr[3] = init_block(f);
        c->lr = chain_code;
        return;
    }
    c->pc = rd32(main_tv);
    c->gpr[2] = rd32(main_tv + 4);
    c->lr = done_code;
}

/* main returned: the application is done. */
static void main_returned(ppc_cpu *c)
{
    spool_drain();
    stdclib_terminate();
    rm_update_all();
    fm_flush_disks(); /* a program's disks written back through their drivers */
    cpu_halt(g_cpu, "ExitToShell (main returned)");
    ppc_halt(c, "ExitToShell (main returned)");
}

/* BLUEBOX_PPC_TRACE: each PowerPC instruction, for study. */
static void trace_instruction(ppc_cpu *c)
{
    /* BLUEBOX_PPC_TRACE=N: from the Nth PowerPC instruction on;
     * =@addr[/k][,n]: from the kth time addr is reached (the first),
     * n instructions. */
    BB_HOST static long long from = -1, left = -1, times = 1;
    BB_HOST static uint32_t at;
    if (from < 0) {
        const char *e = getenv("BLUEBOX_PPC_TRACE");
        from = 0;
        if (e[0] == '@') {
            char *end;
            at = (uint32_t)strtoul(e + 1, &end, 16);
            if (*end == '/')
                times = strtoll(end + 1, &end, 10);
            if (*end == ',')
                left = atoll(end + 1);
        } else {
            from = atoll(e);
        }
    }
    if ((long long)c->icount < from)
        return;
    if (at) {
        if (c->pc != at || --times > 0)
            return;
        at = 0;
    }
    if (left == 0)
        return;
    if (left > 0)
        left--;
    fprintf(stderr, "%08X %08X  r3 %08X r4 %08X r5 %08X lr %08X\n", c->pc, rd32(c->pc), c->gpr[3], c->gpr[4],
            c->gpr[5], c->lr);
}

static bool ppc_cpu_ready;

/* BLUEBOX_PPC_TRACE is the run's, not the program's: a resumed program
 * traces as its own process was asked to. */
static bool ppc_trace_wanted(void) { return getenv("BLUEBOX_PPC_TRACE") != NULL; }

void cfm_after_resume(void)
{
    g_ppc.trace = ppc_cpu_ready && ppc_trace_wanted() ? trace_instruction : NULL;
    macsbug_retrace();
    g_ppc.stop = false;
}

/* A launch starts the Code Fragment Manager afresh: no fragments, no
 * native glue, no PowerPC processor set up yet. */
void cfm_reset(void)
{
    nnatives = 0;
    glue_area = 0;
    missing_len = missing_count = 0;
    nfrags = ninit = init_next = ndata_blocks = 0;
    memset(frag_sections, 0, sizeof frag_sections);
    memset(frag_uses, 0, sizeof frag_uses);
    memset(frag_notify, 0, sizeof frag_notify);
    for (size_t i = 0; i < absent_count; i++)
        bb_free(absent_slots[i].name);
    absent_count = 0;
    stdclib_reset(); /* the last program's library state went with it */
    carbon_cf_reset();
    ppc_cpu_ready = false;
    cfm_ppc_stack_lo = 0;
    cfm_ppc_appl_limit = 0;
    code_check_reset(); /* the last program's code */
    cfm68k_reset();
    som_reset(); /* its classes were in its fragments */
    cm_plugins_reset();
    tec_plugins_reset(); /* the Text Encoding Converter's, likewise */
}

/* The PowerPC processor, set up once per launch: a stack of its own (1 MB,
 * the back chain ending in 0) and our native calls.  A 68k program gets it
 * when it first calls PowerPC code through a routine descriptor, as on a
 * Power Mac (Installer VISE's own PowerPC routines). */
bool cfm_ppc_cpu(void)
{
    if (ppc_cpu_ready)
        return true;
    const uint32_t stack_size = CFM_PPC_STACK_SIZE;
    gaddr stack = tb_NewPtr((int32_t)stack_size, false, true);
    if (!stack)
        return false;
    cfm_ppc_stack_lo = stack;
    cfm_ppc_appl_limit = rd32(LM_ApplLimit);
    ppc_init(&g_ppc);
    g_ppc.native = dispatch_native;
    g_ppc.illegal = name_nil_call;
    g_ppc.trace = ppc_trace_wanted() ? trace_instruction : NULL;
    macsbug_retrace();
    g_ppc.gpr[1] = (stack + stack_size - 64) & ~15u;
    wr32(g_ppc.gpr[1], 0);
    ppc_cpu_ready = true;
    return true;
}

bool cfm_launch(const char *app_path, char *err, size_t errlen)
{
    cfm_reset();
    inputsprocket_reset();
    netsprocket_reset();
    snprintf(app_dir, sizeof app_dir, "%s", app_path);
    snprintf(app_file, sizeof app_file, "%s", app_path);
    char *slash = strrchr(app_dir, '/');
    if (slash)
        *slash = 0;
    else
        app_dir[0] = 0;
    gestalt_powerpc();
    /* Location 0 points at zeros of their own (machine.c), and for
     * PowerPC programs the first long there points 16 bytes on, at zeros:
     * a list followed through a nil handle then ends at its next field,
     * where with zeros there it led round to itself (iView MediaPro's
     * startup, and Blue Box's own walk of its window's controls, one of
     * them an empty handle, went round for ever), and a nil handle
     * dereferenced is still an address with nothing at it, not 0 (Control
     * Commander walks a nil handle's 12-byte records up to what it points
     * to plus its size less 12, unsigned: from 0, all of memory). */
    gaddr nil_target = rd32(0);
    if (nil_target)
        wr32(nil_target, nil_target + 16);
    /* The application is fragment 0 (named "": imports find it only by
     * its name in the 'cfrg', as MacPerl's extensions do). */
    frags[0].path[0] = 0;
    int a = load_from_file(app_path, NULL, err, errlen);
    if (a < 0)
        return false;
    if (!frags[a].main_tv) {
        snprintf(err, errlen, "the fragment has no main routine");
        return false;
    }
    main_tv = frags[a].main_tv;

    /* An A5 world for the QuickDraw globals' address (InitGraf keeps it at
     * 0(A5)), where a 68k application's would be, with the 68k stack (for
     * the traps and 68k callbacks PowerPC code calls) below it. */
    gaddr a5 = (GA_A5WORLD_TOP - 1024) & ~15u;
    gmemset(a5 - 1024, 0, 2048);
    wr32(LM_CurrentA5, a5);
    wr32(LM_CurStackBase, a5);
    g_cpu->a[5] = a5;
    g_cpu->a[7] = a5 - 64;

    if (!cfm_ppc_cpu()) {
        snprintf(err, errlen, "no memory for the PowerPC stack");
        return false;
    }
    /* The application's stack is the PowerPC one, as on a Power Mac:
     * CurStackBase its top.  Programs take a pointer between r1 and
     * CurStackBase to be on the stack; with the 68k stack's base far above
     * the heap, Fwave IV's runtime kept every block above its stack's as a
     * stack object, never freed, until it ran out of memory of its own. */
    wr32(LM_CurStackBase, cfm_ppc_stack_lo + 1024 * 1024);
    /* CarbonLib set up the Toolbox for its programs as it loaded. */
    for (int i = 0; i < nfrags; i++)
        if (frags[i].native && !strcmp(frags[i].name, "CarbonLib"))
            carbonlib_init();
    done_code = rd32(native_tvector(main_returned, "main returned"));
    chain_code = rd32(native_tvector(run_next_init, "next init"));
    run_next_init(&g_ppc);
    g_ppc_mode = true;
    LOGF(LOG_SEG, "cfm: PowerPC fragment, main %08X (code %08X, TOC %08X), %d fragments\n", main_tv,
         rd32(main_tv), rd32(main_tv + 4), nfrags);
    return true;
}

/* ---------------------------------------------------------------------- */
/* The Code Fragment Manager's calls (connection IDs are fragment index + 1) */

static fragment *connection(uint32_t id) { return id >= 1 && id <= (uint32_t)nfrags ? &frags[id - 1] : NULL; }

/* Run the init routines of fragments loaded since `from` (now, nested),
 * and take them off the queue.  Those queued before stay to be run: a
 * library that loads another as its init routine runs (Macintosh Common
 * Lisp's kernel loads DriverServicesLib) is run before the application,
 * whose own init routine is still to come (Igor Engraver's). */
static void run_new_inits(int from)
{
    int end = ninit;
    for (int q = from; q < end; q++) {
        const fragment *f = &frags[init_queue[q]];
        uint32_t block = init_block(f);
        ppc_call(f->init_tv, &block, 1);
    }
    /* Ones loaded by those init routines ran in their own calls here. */
    ninit = from;
}

static void connect_result(ppc_cpu *c, int i, gaddr conn_p, gaddr main_p, gaddr err_p, const char *err)
{
    if (i < 0) {
        if (err_p) {
            size_t n = strlen(err) > 255 ? 255 : strlen(err);
            wr8(err_p, (uint8_t)n);
            gput(err_p + 1, err, (uint32_t)n);
        }
        c->gpr[3] = (uint32_t)(int32_t)cfragNoLibraryErr;
        return;
    }
    if (conn_p)
        wr32(conn_p, (uint32_t)i + 1);
    if (main_p)
        wr32(main_p, frags[i].main_tv);
    if (err_p)
        wr8(err_p, 0);
    c->gpr[3] = 0;
}

/* GetSharedLibrary(libName, archType, loadFlags, *connID, *mainAddr, errMessage) */
static void ppc_GetSharedLibrary(ppc_cpu *c)
{
    char name[64], err[256];
    pname_to_c(gptr(c->gpr[3]), name, sizeof name);
    int before = ninit;
    check_next_libraries = true;
    int i = library_named(name, true, err, sizeof err);
    check_next_libraries = false;
    if (i < 0)
        LOGF(LOG_SEG, "cfm: GetSharedLibrary %s: %s\n", name, err);
    run_new_inits(before);
    connect_result(c, i, c->gpr[6], c->gpr[7], c->gpr[8], err);
    c->pc = c->lr;
}

/* A fragment prepared from a file's data fork at an offset, or -1. */
static int fragment_from(const char *path, uint32_t offset)
{
    char want[PATH_MAX], have[PATH_MAX];
    if (!realpath(path, want))
        snprintf(want, sizeof want, "%s", path);
    for (int i = 0; i < nfrags; i++) {
        const fragment *f = &frags[i];
        if (f->native || !f->path[0] || f->offset != offset)
            continue;
        if (!realpath(f->path, have))
            snprintf(have, sizeof have, "%s", f->path);
        if (!strcmp(want, have))
            return i;
    }
    return -1;
}

/* GetDiskFragment(fileSpec, offset, length, fragName, loadFlags, *connID, *mainAddr, errMessage) */
static void ppc_GetDiskFragment(ppc_cpu *c)
{
    gaddr spec = c->gpr[3];
    char path[1024], err[256] = "file not found";
    int i = -1;
    bool no_library = false;
    if (fm_host_path((int16_t)rd16(spec), (int32_t)rd32(spec + 2), spec + 6, true, path, sizeof path)) {
        mac_file mf;
        if (appledouble_read(path, &mf, err, sizeof err)) {
            /* The fragment at offset (the whole data fork if none). */
            uint32_t off = c->gpr[4], len = c->gpr[5];
            size_t avail = off <= mf.data_len ? mf.data_len - off : 0;
            size_t take = len && len < avail ? len : avail;
            int had = c->gpr[7] != kPrivateCFragCopy ? fragment_from(path, off) : -1;
            if (had >= 0) {
                /* Prepared already in this context (the application's own
                 * fragment, as RealPlayer G2's libraries ask for it to call
                 * back into it): that instance, not a copy with globals of
                 * its own, unless a private copy is asked for. */
                LOGF(LOG_SEG, "cfm: GetDiskFragment %s: the one prepared already (connection %d)\n", path, had + 1);
                i = had;
            } else if (take >= 40 && !pef_libraries_present(mf.data + off, take, err, sizeof err)) {
                LOGF(LOG_UNIMPL, "cfm: %s not loaded: it needs library %s, not found\n", path, err);
                no_library = true;
            } else if (take >= 40 && nfrags < MAX_FRAGMENTS) {
                fragment *f = &frags[nfrags];
                memset(f, 0, sizeof *f);
                if (c->gpr[6])
                    pname_to_c(gptr(c->gpr[6]), f->name, sizeof f->name);
                if (!f->name[0])
                    snprintf(f->name, sizeof f->name, "%s#%d", path, nfrags);
                snprintf(f->path, sizeof f->path, "%s", path);
                f->offset = off;
                f->length = (uint32_t)take;
                int before = ninit, idx = nfrags++;
                if (pef_load(mf.data + off, take, 0, f, err, sizeof err)) {
                    if (f->init_tv && ninit < MAX_FRAGMENTS)
                        init_queue[ninit++] = idx;
                    i = idx;
                } else {
                    nfrags--;
                }
                run_new_inits(before);
            } else {
                snprintf(err, sizeof err, "no fragment there");
            }
            mac_file_free(&mf);
        }
    }
    connect_result(c, i, c->gpr[8], c->gpr[9], c->gpr[10], err);
    if (i < 0 && !no_library)
        c->gpr[3] = (uint32_t)(int32_t)cfragFragmentFormatErr;
    c->pc = c->lr;
}

/* A library by its fragment name, found and loaded as GetSharedLibrary
 * would (its init routine run): its connection (an index), or -1 with
 * err.  Open Transport loads a STREAMS module's library this way. */
int cfm_library_load(const char *name, char *err, size_t errlen)
{
    int before = ninit;
    int i = library_named(name, false, err, errlen);
    run_new_inits(before);
    return i;
}

static bool first_library(const cfrg_member *m, void *ctx)
{
    member_search *s = ctx;
    if (m->usage != kImportLibraryCFrag && m->usage != kDropInCFrag)
        return false;
    s->found = *m;
    s->ok = true;
    return true;
}

int cfm_load_plugin_file(const char *path, char *name, size_t namesize, char *err, size_t errlen)
{
    mac_file mf;
    if (!appledouble_read(path, &mf, err, errlen))
        return -1;
    size_t clen;
    uint8_t *cfrg = file_cfrg(path, &mf, &clen);
    member_search s = { .want = NULL };
    if (cfrg)
        cfrg_each(cfrg, clen, first_library, &s);
    bb_free(cfrg);
    mac_file_free(&mf);
    if (!s.ok) {
        snprintf(err, errlen, "no PowerPC library in its 'cfrg'");
        return -1;
    }
    snprintf(name, namesize, "%s", s.found.name);
    int before = ninit;
    check_next_libraries = true;
    int i = load_from_file(path, s.found.name, err, errlen);
    check_next_libraries = false;
    run_new_inits(before);
    return i;
}

/* What a loaded library exports by that name: a routine's transition
 * vector or a datum's address, 0 if it has none. */
gaddr cfm_library_symbol(int conn, const char *name)
{
    gaddr a;
    if (conn < 0 || conn >= nfrags || frags[conn].native || !frag_find_export(&frags[conn], name, &a, NULL))
        return 0;
    return a;
}

/* A loaded library's main routine (its loader section's main symbol): a
 * plug-in's entry point, 0 if it has none. */
gaddr cfm_library_main(int conn)
{
    return conn < 0 || conn >= nfrags || frags[conn].native ? 0 : frags[conn].main_tv;
}

/* A shared library file (an extension's plug-in) loaded whole and its
 * initialization routine run, as the extension that looks for its
 * plug-ins loads them (QuickDraw 3D's, at Q3Initialize). */
bool cfm_load_library_file(const char *path, char *err, size_t errlen)
{
    mac_file mf;
    if (!appledouble_read(path, &mf, err, errlen))
        return false;
    bool ok = false;
    char missing[64];
    if (mf.data_len >= 40 && !pef_libraries_present(mf.data, mf.data_len, missing, sizeof missing)) {
        snprintf(err, errlen, "it needs library %s, not found", missing);
    } else if (mf.data_len >= 40 && nfrags < MAX_FRAGMENTS) {
        fragment *f = &frags[nfrags];
        memset(f, 0, sizeof *f);
        snprintf(f->name, sizeof f->name, "%s", path);
        snprintf(f->path, sizeof f->path, "%s", path);
        f->length = (uint32_t)mf.data_len;
        int before = ninit, idx = nfrags++;
        if (pef_load(mf.data, mf.data_len, 0, f, err, errlen)) {
            if (f->init_tv && ninit < MAX_FRAGMENTS)
                init_queue[ninit++] = idx;
            ok = true;
        } else {
            nfrags--;
        }
        run_new_inits(before);
    }
    mac_file_free(&mf);
    return ok;
}

/* A container from memory, copied whole into memory of its own: the
 * fragment's code and data are used there (pef_load), and the original
 * (a code resource, which may move) is left as it was. */
static gaddr memory_image(const uint8_t *bytes, uint32_t len)
{
    gaddr p = tb_NewPtr((int32_t)len, false, false);
    if (p)
        gput(p, bytes, len);
    return p;
}

/* GetMemFragment(memAddr, length, fragName, loadFlags, *connID, *mainAddr, errMessage) */
static void ppc_GetMemFragment(ppc_cpu *c)
{
    char err[256] = "bad fragment";
    int i = -1;
    bool no_library = false;
    uint32_t len = c->gpr[4];
    uint8_t *bytes = len >= 40 ? bb_malloc(len, BB_BYTES) : NULL;
    if (bytes) {
        gget(bytes, c->gpr[3], len);
        if (!pef_libraries_present(bytes, len, err, sizeof err)) {
            LOGF(LOG_UNIMPL, "cfm: a fragment in memory not loaded: it needs library %s, not found\n", err);
            no_library = true;
        }
    }
    if (bytes && !no_library && nfrags < MAX_FRAGMENTS) {
        fragment *f = &frags[nfrags];
        memset(f, 0, sizeof *f);
        if (c->gpr[5])
            pname_to_c(gptr(c->gpr[5]), f->name, sizeof f->name);
        int before = ninit, idx = nfrags++;
        gaddr image = memory_image(bytes, len);
        if (pef_load(bytes, len, image, f, err, sizeof err)) {
            if (f->init_tv && ninit < MAX_FRAGMENTS)
                init_queue[ninit++] = idx;
            i = idx;
        } else {
            nfrags--;
            if (image)
                tb_DisposePtr(image);
        }
        run_new_inits(before);
    }
    bb_free(bytes);
    connect_result(c, i, c->gpr[7], c->gpr[8], c->gpr[9], err);
    if (i < 0 && !no_library)
        c->gpr[3] = (uint32_t)(int32_t)cfragFragmentFormatErr;
    c->pc = c->lr;
}

/* The length of a PEF container from its section headers. */
static uint32_t container_length(gaddr pef)
{
    uint32_t end = 40 + 28u * rd16(pef + 32);
    for (int s = 0; s < rd16(pef + 32); s++) {
        gaddr h = pef + 40 + 28 * (gaddr)s;
        uint32_t e = rd32(h + 20) + rd32(h + 16);
        if (e > end)
            end = e;
    }
    return end;
}

/* Prepare a fragment in memory (an accelerated code resource's): load it
 * once, run its init routine, and return its main's transition vector. */
gaddr cfm_prepare_container(gaddr pef)
{
    for (int i = 0; i < nfrags; i++)
        if (frags[i].memory == pef)
            return frags[i].main_tv;
    if (rd32(pef) != 0x4A6F7921u /* Joy! */ || nfrags >= MAX_FRAGMENTS)
        return 0;
    uint32_t len = container_length(pef);
    uint8_t *bytes = bb_malloc(len, BB_BYTES);
    gget(bytes, pef, len);
    fragment *f = &frags[nfrags];
    memset(f, 0, sizeof *f);
    snprintf(f->name, sizeof f->name, "(code resource at %08X)", pef);
    f->memory = pef;
    char err[256];
    int before = ninit, idx = nfrags++;
    gaddr image = memory_image(bytes, len);
    bool ok = pef_load(bytes, len, image, f, err, sizeof err);
    bb_free(bytes);
    if (!ok && image)
        tb_DisposePtr(image);
    if (!ok) {
        LOGF(LOG_UNIMPL, "cfm: code resource at %08X: %s\n", pef, err);
        nfrags--;
        return 0;
    }
    if (f->init_tv && ninit < MAX_FRAGMENTS)
        init_queue[ninit++] = idx;
    run_new_inits(before);
    LOGF(LOG_SEG, "cfm: prepared the code resource at %08X: main %08X\n", pef, f->main_tv);
    return f->main_tv;
}

/* FindSymbol(connID, symName, *symAddr, *symClass) */
static void ppc_FindSymbol(ppc_cpu *c)
{
    fragment *f = connection(c->gpr[3]);
    char name[256];
    pname_to_c(gptr(c->gpr[4]), name, sizeof name);
    gaddr addr = 0;
    uint8_t cls = kTVectorCFragSymbol;
    bool ok = false;
    if (f && !f->native) {
        ok = frag_find_export(f, name, &addr, &cls);
    } else if (f) {
        void (*fn)(ppc_cpu *) = library_export_fn(f->name, name);
        if (fn) {
            addr = native_tvector(fn, name);
            ok = addr != 0;
        } else if (ppc_data_export_known(name)) { /* a datum of ours (SLMGlobal's __gSLMGlobal) */
            addr = data_import(name);
            cls = kDataCFragSymbol;
            ok = addr != 0;
        }
    }
    if (!ok)
        LOGF(LOG_UNIMPL, "cfm: FindSymbol %s: not there\n", name);
    if (c->gpr[5])
        wr32(c->gpr[5], ok ? addr : 0);
    if (c->gpr[6])
        wr8(c->gpr[6], cls);
    c->gpr[3] = !f ? (uint32_t)(int32_t)cfragConnectionIDErr : ok ? 0 : (uint32_t)(int32_t)cfragNoSymbolErr;
    c->pc = c->lr;
}

/* CountSymbols(connID, *symCount) */
static void ppc_CountSymbols(ppc_cpu *c)
{
    fragment *f = connection(c->gpr[3]);
    if (c->gpr[4])
        wr32(c->gpr[4], f ? f->nexports : 0);
    c->gpr[3] = f ? 0 : (uint32_t)(int32_t)cfragConnectionIDErr;
    c->pc = c->lr;
}

/* GetIndSymbol(connID, symIndex, symName, *symAddr, *symClass): the index
 * counts from 0 to CountSymbols - 1 (mTropolis asks each plug-in for its
 * symbol 0). */
static void ppc_GetIndSymbol(ppc_cpu *c)
{
    fragment *f = connection(c->gpr[3]);
    uint32_t i = c->gpr[4];
    if (!f || i >= f->nexports) {
        c->gpr[3] = (uint32_t)(int32_t)(f ? cfragNoSymbolErr : cfragConnectionIDErr);
        c->pc = c->lr;
        return;
    }
    const frag_export *x = &f->exports[i];
    if (c->gpr[5]) {
        size_t n = strlen(x->name) > 255 ? 255 : strlen(x->name);
        wr8(c->gpr[5], (uint8_t)n);
        gput(c->gpr[5] + 1, x->name, (uint32_t)n);
    }
    if (c->gpr[6])
        wr32(c->gpr[6], x->addr);
    if (c->gpr[7])
        wr8(c->gpr[7], x->cls);
    c->gpr[3] = 0;
    c->pc = c->lr;
}

/* FragFindOwnerOfPC(pc, *info) (PrivateInterfaceLib, undocumented): the
 * fragment whose code holds pc.  MrCExceptionsLib reads the container at
 * 0 (its section headers lead to the exception tables) and the code
 * section and its size at 16 and 20; what lies between is our guess (the
 * container's length, the data section and its size). */
static void ppc_FragFindOwnerOfPC(ppc_cpu *c)
{
    gaddr pc = c->gpr[3], info = c->gpr[4];
    c->pc = c->lr;
    for (int i = 0; i < nfrags; i++) {
        const fragment *f = &frags[i];
        if (!f->code || pc < f->code || pc - f->code >= f->code_size)
            continue;
        if (info) {
            gaddr container = f->memory ? f->memory : f->container;
            wr32(info, container);
            wr32(info + 4, container ? f->length : 0);
            wr32(info + 8, f->data);
            wr32(info + 12, f->data_size);
            wr32(info + 16, f->code);
            wr32(info + 20, f->code_size);
        }
        c->gpr[3] = 0;
        return;
    }
    c->gpr[3] = (uint32_t)(int32_t)paramErr;
}

/* ---- The Code Fragment Manager's private calls (PrivateInterfaceLib,
 * undocumented).  Their arguments are as the programs that call them pass
 * them: the SOMobjects runtime that CMTools links in (its notify routine
 * and the search for the fragment holding a class's data), and the
 * libraries M and Quicken 2000 share, which ask about their own data
 * section as they start.  What the records hold beyond what those read is
 * left zero.  Fragments are never unloaded here, so the notify routines
 * (told of closures being unloaded) are kept and never called. ---- */

enum { cfragNoSectionErr = -2803, cfragClosureIDErr = -2829 };

/* FragAddNotifyProc(proc), FragRemoveNotifyProc(proc) */
static void ppc_FragAddNotifyProc(ppc_cpu *c)
{
    gaddr proc = c->gpr[3];
    int32_t err = proc ? -108 /* memFullErr: the table is full */ : paramErr;
    for (int i = 0; proc && i < MAX_FRAG_NOTIFY; i++)
        if (frag_notify[i] == proc || !frag_notify[i]) {
            frag_notify[i] = proc;
            err = 0;
            break;
        }
    c->gpr[3] = (uint32_t)err;
    c->pc = c->lr;
}

static void ppc_FragRemoveNotifyProc(ppc_cpu *c)
{
    int32_t err = paramErr;
    for (int i = 0; c->gpr[3] && i < MAX_FRAG_NOTIFY; i++)
        if (frag_notify[i] == c->gpr[3]) {
            frag_notify[i] = 0;
            err = 0;
        }
    c->gpr[3] = (uint32_t)err;
    c->pc = c->lr;
}

/* The connections of a closure (known by its root's connection): the root
 * and the fragments it imports from, and theirs, as a bit each. */
static uint64_t closure_members(int root)
{
    uint64_t in = 1ull << root, grown;
    do {
        grown = in;
        for (int i = 0; i < nfrags; i++)
            if (in >> i & 1)
                in |= frag_uses[i];
    } while (in != grown);
    return in;
}

/* FragGetClosureInfo(context, closureID, options, *info, startIndex,
 * requestCount, *connectionIDs): the record (16 bytes) holds the closure
 * at 0, its root connection at 4 and how many connections it has at 8;
 * the connections from startIndex on are listed, up to requestCount. */
static void ppc_FragGetClosureInfo(ppc_cpu *c)
{
    fragment *root = connection(c->gpr[4]);
    gaddr info = c->gpr[6], ids = c->gpr[9];
    uint32_t start = c->gpr[7], want = c->gpr[8];
    c->pc = c->lr;
    if (!root) {
        c->gpr[3] = (uint32_t)(int32_t)cfragClosureIDErr;
        return;
    }
    uint64_t in = closure_members((int)(root - frags));
    uint32_t count = 0;
    for (int i = 0; i < nfrags; i++)
        if (in >> i & 1) {
            if (ids && count >= start && count - start < want)
                wr32(ids + 4 * (count - start), (uint32_t)i + 1);
            count++;
        }
    if (info) {
        gmemset(info, 0, 16);
        wr32(info, c->gpr[4]);
        wr32(info + 4, c->gpr[4]);
        wr32(info + 8, count);
    }
    c->gpr[3] = 0;
}

/* FragGetConnectionInfo(context, connectionID, options, *info): with
 * options 1, the connection after connectionID instead (the first after
 * 0), cfragConnectionIDErr past the last.  The record: the connection at
 * 0, the context at 4, the fragment's locator at 20 (its kind, then for a
 * file the FSSpec filled in where 24 points, its offset and length; for
 * memory its address and length), its data section and size at 36 and
 * 40 (SOMobjects and Open Transport take them), how many sections it has
 * at 52 (InputSprocket walks them), its name (a Str63) at 76. */
static void ppc_FragGetConnectionInfo(ppc_cpu *c)
{
    uint32_t id = c->gpr[4];
    gaddr info = c->gpr[6];
    c->pc = c->lr;
    if (c->gpr[5] & 1)
        id++;
    fragment *f = connection(id);
    if (!f) {
        c->gpr[3] = (uint32_t)(int32_t)cfragConnectionIDErr;
        return;
    }
    if (info) {
        gaddr spec = rd32(info + 24);
        gmemset(info, 0, 24);
        gmemset(info + 28, 0, 76 + 64 - 28);
        wr32(info, id);
        wr32(info + 4, CFM_CONTEXT);
        if (f->path[0] && !f->memory) {
            wr32(info + 20, kDataForkCFragLocator);
            if (spec)
                fm_spec_for_path(f->path, spec);
            wr32(info + 28, f->offset);
            wr32(info + 32, f->length);
        } else {
            wr32(info + 20, kMemoryCFragLocator);
            wr32(info + 24, f->memory);
            wr32(info + 28, f->memory ? f->length : 0);
        }
        wr32(info + 36, f->data);
        wr32(info + 40, f->data_size);
        uint32_t nsect = 0;
        for (uint32_t i = 0; i < MAX_FRAG_SECTIONS; i++)
            if (frag_sections[f - frags][i].addr)
                nsect = i + 1;
        if (!nsect)
            nsect = f->data ? 2 : f->code ? 1 : 0; /* XCOFF's */
        wr32(info + 52, nsect);
        size_t n = strlen(f->name) > 63 ? 63 : strlen(f->name);
        wr8(info + 76, (uint8_t)n);
        gput(info + 77, f->name, (uint32_t)n);
    }
    c->gpr[3] = 0;
}

/* FragGetSectionInfo(context, connectionID, sectionIndex, 1, *info): the
 * instantiated section's address at 0 and size at 4, and at 8 a flag M's
 * and Quicken 2000's start-up waits to see set (it is, the sections being
 * there); cfragNoSectionErr past the last, which ends Open Transport's and
 * InputSprocket's walks over a fragment's sections (holding them in memory,
 * making the code executable). */
static void ppc_FragGetSectionInfo(ppc_cpu *c)
{
    fragment *f = connection(c->gpr[4]);
    uint32_t index = c->gpr[5];
    gaddr info = c->gpr[7];
    c->pc = c->lr;
    if (!f) {
        c->gpr[3] = (uint32_t)(int32_t)cfragConnectionIDErr;
        return;
    }
    int k = (int)(f - frags);
    gaddr addr = 0;
    uint32_t size = 0;
    if (index < MAX_FRAG_SECTIONS && frag_sections[k][index].addr) {
        addr = frag_sections[k][index].addr;
        size = frag_sections[k][index].size;
    } else if (!frag_sections[k][0].addr && index <= 1 && (index ? f->data : f->code)) {
        /* An XCOFF fragment: its code and data. */
        addr = index ? f->data : f->code;
        size = index ? f->data_size : f->code_size;
    } else {
        c->gpr[3] = (uint32_t)(int32_t)cfragNoSectionErr;
        return;
    }
    if (info) {
        gmemset(info, 0, 12);
        wr32(info, addr);
        wr32(info + 4, size);
        wr8(info + 8, 1);
    }
    c->gpr[3] = 0;
}

/* GetCurrentProcessFragContext(): the current process's context, the
 * one there is. */
static void ppc_GetCurrentProcessFragContext(ppc_cpu *c)
{
    c->gpr[3] = CFM_CONTEXT;
    c->pc = c->lr;
}

/* CloseConnection(*connID): the fragment stays. */
static void ppc_CloseConnection(ppc_cpu *c)
{
    c->gpr[3] = 0;
    c->pc = c->lr;
}

/* _CodeFragmentDispatch ($AA5A): the Code Fragment Manager as 68k code
 * on a Power Mac called it (CodeFragments.h's inlines push a selector
 * word over the Pascal arguments): the "PPC" After Dark modules' 68k stubs
 * (Twist PPC, Flies 3D PPC) load their PowerPC code with GetMemFragment
 * and FindSymbol and call it through Mixed Mode.  The calls are the
 * PowerPC ones, given the arguments in their registers. */
void raw_CodeFragmentDispatch(cpu68k *c, uint16_t tw)
{
    static const int arg_bytes[8] = { 0, 24, 32, 28, 4, 16, 8, 20 };
    static void (*const calls[8])(ppc_cpu *) = { NULL, ppc_GetSharedLibrary, ppc_GetDiskFragment, ppc_GetMemFragment,
                                                 ppc_CloseConnection, ppc_FindSymbol, ppc_CountSymbols, ppc_GetIndSymbol };
    uint32_t ret = cpu_pop32(c);
    uint16_t sel = cpu_pop16(c);
    /* Private selectors, below 0, which The Fragmalyzer and its PEF
     * Support plug-in call through CallUniversalProc, whose procInfo gives
     * the arguments' sizes: -7 and -8 a pointer (once as the plug-in starts
     * and as it ends, the result not looked at), -9 and -21 two longs, -11
     * a long, a Boolean and a long, -12 six arguments (a Boolean the
     * third), -13 (1.1.2's) a long, a long, a Boolean and a long, -14
     * five longs.  What the Code Fragment Manager did for them
     * is not known: -7 and -8 answer noErr, the others unimpErr, the call
     * not there. */
    static const struct { uint16_t sel; uint8_t bytes; int16_t err; } priv[] = {
        { 0xFFF9, 4, 0 },   { 0xFFF8, 4, 0 },   { 0xFFF7, 8, -4 },  { 0xFFF5, 10, -4 },
        { 0xFFF4, 22, -4 }, { 0xFFF3, 14, -4 }, { 0xFFF2, 20, -4 }, { 0xFFEB, 8, -4 },
    };
    for (size_t i = 0; i < sizeof priv / sizeof priv[0]; i++)
        if (priv[i].sel == sel) {
            c->a[7] += priv[i].bytes;
            LOGF(LOG_TRAPS, "  CodeFragmentDispatch selector %d (private)\n", (int16_t)sel);
            wr16(c->a[7], (uint16_t)priv[i].err); /* the OSErr */
            cpu_push32(c, ret);
            return;
        }
    if (sel < 1 || sel > 7) {
        cpu_halt(c, "CodeFragmentDispatch: selector %u", sel);
        return;
    }
    /* A fragment loaded here may have an init routine to run: the
     * PowerPC processor set up first, as for a routine descriptor (the
     * StuffIt InstallerMaker installers' PowerPC code ran its init on a
     * processor with no stack and no natives). */
    if (!cfm_ppc_cpu()) {
        cpu_halt(c, "CodeFragmentDispatch: no memory for the PowerPC stack");
        return;
    }
    static ppc_cpu regs; /* the arguments, as a PowerPC caller passes them */
    memset(&regs, 0, sizeof regs);
    int n = arg_bytes[sel] / 4;
    for (int i = n - 1; i >= 0; i--)
        regs.gpr[3 + i] = cpu_pop32(c);
    LOGF(LOG_TRAPS, "  CodeFragmentDispatch selector %u\n", sel);
    if (!cfm68k_dispatch(sel, &regs)) /* a 68k fragment's: CFM-68K's */
        calls[sel](&regs);
    wr16(c->a[7], (uint16_t)regs.gpr[3]); /* the OSErr */
    cpu_push32(c, ret);
}

/* Installed when the machine is a Power Mac (gestalt_powerpc): on a 68k
 * Mac the trap was unimplemented, and programs test for it (Tubular
 * Worlds decides by it whether to load its PowerPC code). */
void cfm_install_68k_trap(void)
{
    wr32(TB_TRAP_TABLE + 0x25Au * 4, native_register(raw_CodeFragmentDispatch, "CodeFragmentDispatch", 0xAA5A));
}

const ppc_export cfm_exports[] = {
    { "CloseConnection", ppc_CloseConnection },
    { "CountSymbols", ppc_CountSymbols },
    { "FindSymbol", ppc_FindSymbol },
    { "FragAddNotifyProc", ppc_FragAddNotifyProc },
    { "FragFindOwnerOfPC", ppc_FragFindOwnerOfPC },
    { "FragGetClosureInfo", ppc_FragGetClosureInfo },
    { "FragGetConnectionInfo", ppc_FragGetConnectionInfo },
    { "FragGetSectionInfo", ppc_FragGetSectionInfo },
    { "FragRemoveNotifyProc", ppc_FragRemoveNotifyProc },
    { "GetCurrentProcessFragContext", ppc_GetCurrentProcessFragContext },
    { "GetDiskFragment", ppc_GetDiskFragment },
    { "GetIndSymbol", ppc_GetIndSymbol },
    { "GetMemFragment", ppc_GetMemFragment },
    { "GetSharedLibrary", ppc_GetSharedLibrary },
};
const unsigned cfm_export_count = sizeof cfm_exports / sizeof cfm_exports[0];
