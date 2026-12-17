/* Booting the environment and launching an application. */
#include <dirent.h>
#include <stdatomic.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "bbclock.h"
#include "carbon_events.h"
#include "filemgr_internal.h"
#include "forks.h"
#include "hw68k.h"
#include "hostgl.h"
#include "legacy.h"
#include "qd_internal.h"
#include "qt_codec.h"
#include "sysfonts.h"
#include "carbon_hi.h"
#include "os9_toolbox.h"
#include "tb_internal.h"
#include "thme.h"
#include "sysres_gen.h"
#include "chooser.h"
#include "deskacc_internal.h"
#include "cfm68k.h"
#include "machine.h"
#include "qd3d.h"
#include "jit.h"
#include "m68k.h"
#include "ppc.h"
#include "present.h"
#include "present_backend.h"

enum { LM_FMDefaultSize = 0x0987 }; /* a byte (not in lowmem_gen.h) */

cpu68k *g_cpu;
char g_app_dir[1024];
char g_app_path[1024];
uint32_t g_app_creator;
/* The run is the Finder (file type 'FNDR'): the Process Manager reports it
 * as the system's Finder process rather than an application. */
bool g_is_finder;
bool machine_is_finder(void) { return g_is_finder; }

static cpu68k cpu;
static int screen_w = 1024, screen_h = 768;

void machine_set_screen(int width, int height)
{
    if (width >= 512 && height >= 342 && width <= 4096 && height <= 4096) {
        screen_w = width;
        screen_h = height;
    }
}

/* Why the running program's screen cannot change size, or NULL (see
 * wm_screen_fixed): a machine chosen by name keeps its built-in screen. */
const char *machine_screen_fixed(void)
{
    if (hw_machine_chosen() && hw_machine()->screen_w)
        return "its Mac's screen is built in";
    return wm_screen_fixed();
}

/* The same for a screen of a given size: a program with the whole screen
 * (a game) laid out what it shows for the screen it has, from the top
 * left at places it worked out itself, and a smaller screen would cut it
 * off; it may have a larger one (the view pans over a smaller window). */
const char *machine_screen_fixed_at(int width, int height)
{
    const char *why = machine_screen_fixed();
    if (why)
        return why;
    machine_fit_screen(&width, &height);
    if ((width < g_screen_width || height < g_screen_height) && machine_screen_whole())
        return "it has the whole screen, laid out for a larger one";
    return NULL;
}

/* The running program's screen made another size, as a Mac's resolution
 * was changed under it (a resumed program on another display, or at
 * another scale): QuickDraw's screen and ports, the Window Manager's
 * desk, ports and windows, the cursor's pin rectangle, the video card's
 * parameters, and a Display Notice for a program that takes one. */
static bool resize_screen(int width, int height, bool asked)
{
    if (!asked) {
        machine_fit_screen(&width, &height);
        /* Its depth stays: a screen too large for the video memory at
         * that depth (a 24-bit program's megabyte) is made smaller, its
         * shape kept, as large as fits. */
        for (int w = width; w >= 512 && !qd_screen_size_fits(width, height); w -= 64) {
            int h = (int)((int64_t)height * w / width) / 2 * 2;
            if (qd_screen_size_fits(w, h)) {
                width = w;
                height = h;
            }
        }
    }
    if (width == g_screen_width && height == g_screen_height)
        return true;
    int old_w = g_screen_width, old_h = g_screen_height;
    /* The program asking for the size itself knows the screen changes:
     * only a named Mac's built-in screen keeps its size then. */
    const char *fixed = asked ? (hw_machine_chosen() && hw_machine()->screen_w ? "built in" : NULL)
                              : machine_screen_fixed_at(width, height);
    if (fixed || !qd_screen_set_size(width, height))
        return false;
    machine_set_screen(width, height);
    qrect_put(LM_CrsrPin, (qrect){ 0, 0, (int16_t)height, (int16_t)width });
    uint32_t pt = rd32(LM_MouseLocation);
    int16_t v = (int16_t)(pt >> 16), h = (int16_t)pt;
    if (v >= height || h >= width) {
        v = v >= height ? (int16_t)(height - 1) : v;
        h = h >= width ? (int16_t)(width - 1) : h;
        pt = (uint32_t)(uint16_t)v << 16 | (uint16_t)h;
        wr32(LM_MTemp, pt);
        wr32(LM_MouseLocation, pt);
        wr32(LM_MouseLocation2, pt);
    }
    slots_screen_changed();
    wm_screen_resized(old_w, old_h);
    aem_display_notice();
    return true;
}

bool machine_resize_screen(int width, int height) { return resize_screen(width, height, false); }

/* The program changing the display's resolution itself (aglSetFullScreen):
 * the Mac's screen takes the size it asks for exactly, as a monitor did,
 * and the host shows it as it shows any screen (its window following,
 * or scaled to fit the display).  The host's own display never changes. */
bool machine_set_screen_mode(int width, int height) { return resize_screen(width, height, true); }

/* The host's window or display changed size while the program runs: the
 * screen follows at the program's next event call, where its state is
 * whole (machine_screen_request_poll), as at a resume. */
BB_HOST static _Atomic uint64_t screen_request; /* 1 << 32 | width << 16 | height */

void ev_wake(void);

void machine_request_screen_size(int width, int height)
{
    atomic_store(&screen_request, 1ull << 32 | (uint64_t)(uint16_t)width << 16 | (uint16_t)height);
    ev_wake();
}

void machine_screen_request_poll(void)
{
    uint64_t r = atomic_exchange(&screen_request, 0);
    if (r)
        machine_resize_screen((int)(r >> 16 & 0xFFFF), (int)(r & 0xFFFF));
}

/* A screen a Mac could have had for a host area of width x height: as wide
 * as a whole number of 64 pixels and as tall as a whole number of 2, as
 * every Mac screen was (512x342, 640x480, 832x624, 1152x870, 1600x1200).
 * Programs relied on both: Bachman centres its 512-wide window and draws in
 * long words, and Space Junkie centres its field at
 * (height - 384) * rowBytes / 2, half a row out on an odd height, which
 * drew its screen's halves swapped. */
void machine_fit_screen(int *width, int *height)
{
    *width = *width / 64 * 64;
    *height = *height / 2 * 2;
}
static uint64_t ticks_base_ns;
static uint64_t skipped_ns; /* Delay's skips (see machine_time_ns) */
/* The environment profile's low memory (PLAN 2.6): the double-click,
 * caret and key-repeat times (ticks) from the host's own settings, and
 * overrides of the real settings, applied once the machine is up. */
static uint32_t input_timing[4] = { 30, 32, 16, 4 }; /* DoubleTime, CaretTime, KeyThresh, KeyRepThresh */

uint32_t mac_now(void);

/* The date at boot: Time follows the machine's clock from it. */
static bb_host_value32 boot_time; /* the date at boot, by the host's clock: a resume moves it on */

static uint16_t hilite_rgb[3] = { 0xCCCC, 0xCCCC, 0xFFFF };

void machine_set_hilite_color(uint16_t r, uint16_t g, uint16_t b)
{
    hilite_rgb[0] = r;
    hilite_rgb[1] = g;
    hilite_rgb[2] = b;
    appearance_hilite_changed(r, g, b); /* a running machine's follows */
}

static uint64_t now_ns(void)
{
    return bb_clock_ns();
}

/* The processor we present: a 68040 with its FPU (a Quadra 800) by
 * default; a 68000 (a Mac SE), a 68020 (a Mac II) or a 68030 (a Mac IIci)
 * for programs written for those, each with the FPU it had or the one
 * chosen; and 24- or 32-bit addressing.  A machine chosen by name
 * (hw_select_machine) sets all three to its own first; --cpu, --fpu and
 * --addressing then change them. */
static int cpu_model = 68040;
static int fpu_choice = -1; /* -1: the model's own */
static int addressing;      /* 0: 32-bit where the processor can */
void machine_set_cpu(int model)
{
    cpu_model = model == 68000 || model == 68020 || model == 68030 ? model : 68040;
}
void machine_set_powerpc(int g) { ppc_altivec = g != 3; }
int machine_powerpc(void) { return ppc_altivec ? 4 : 3; }
uint64_t machine_vector_instructions(void) { return ppc_vec_count; }
void machine_set_fpu(int fpu) { fpu_choice = fpu == 0 || fpu == 68881 || fpu == 68882 || fpu == 68040 ? fpu : -1; }
void machine_set_addressing(int bits) { addressing = bits == 24 || bits == 32 ? bits : 0; }

/* The FPU a model gets: its own coprocessor (the 68040's is inside it;
 * the 68020 defaults to none, as before there was a choice), or the one
 * chosen where that model could have it. */
static int fpu_for(int model)
{
    if (model == 68000)
        return 0;
    if (model == 68040)
        return fpu_choice == 0 ? 0 : 68040; /* a 68LC040 has none */
    if (fpu_choice == 68881 || fpu_choice == 68882 || fpu_choice == 0)
        return fpu_choice;
    return model == 68030 ? 68882 : 0;
}

int machine_cpu_model(void) { return g_cpu ? g_cpu->model : cpu_model; }
int machine_fpu_model(void) { return g_cpu ? g_cpu->fpu : fpu_for(cpu_model); }
int machine_addressing(void) { return g_mem_24bit ? 24 : 32; }

/* The memory layout for the machine and processor: a compact Mac's is
 * always 24-bit (its bus decoded 24 address bits whatever the processor);
 * a 68000 has only 24 address lines; otherwise as chosen. */
static int layout_for(void)
{
    const hw_profile *m = hw_machine();
    bool bits24 = m->compact_io || cpu_model == 68000 || addressing == 24;
    if (!bits24)
        return MEM_LAYOUT_32;
    if (m->compact_io)
        return MEM_LAYOUT_COMPACT;
    return hw_machine_chosen() ? MEM_LAYOUT_MACII : MEM_LAYOUT_24;
}

/* Everything that reports the machine answers from here: Gestalt,
 * SysEnvirons, CPUFlag, MMUType and HWCfgFlags.  A machine chosen by name
 * is itself whatever processor it was given; the default one is the
 * machine standing for its processor. */
int machine_gestalt_type(void)
{
    if (hw_machine_chosen())
        return hw_machine()->gestalt_mach;
    switch (machine_cpu_model()) {
    case 68000: return 5;  /* gestaltMacSE */
    case 68020: return 6;  /* gestaltMacII */
    case 68030: return 11; /* gestaltMacIIci */
    default: return 35;    /* gestaltQuadra800 */
    }
}

/* SysEnvirons' machineType: Gestalt's less two for every machine. */
int machine_env_type(void) { return machine_gestalt_type() - 2; }

/* MMUType's (and Gestalt 'mmu ''s) numbering: none, the Mac II's AMU,
 * the 68030's and the 68040's own. */
int machine_mmu_type(void)
{
    switch (machine_cpu_model()) {
    case 68000: return 0;
    case 68020: return 1;
    case 68030: return 3;
    default: return 4;
    }
}

/* HWCfgFlags (SCSIFlags): the machine's own bits (SCSI, the clock chip,
 * extended PRAM, ADB), and an FPU and a paged MMU (a 68030's or 68040's;
 * the Mac II's AMU isn't one) as the processor has them. */
int machine_hwcfg(void)
{
    uint16_t own = hw_machine_chosen() ? hw_machine()->hwcfg : 0xE400;
    int model = machine_cpu_model();
    return (own & ~0x1800) | (machine_fpu_model() ? 0x1000 : 0) | (model >= 68030 ? 0x0800 : 0);
}

static void init_lowmem(void)
{
    int model = g_cpu->model;
    /* RAM ends where the layout has it (where the ROM starts in 32-bit
     * mode); in 24-bit mode the partition's top is under what sits at
     * the top of RAM (a compact Mac's screen pages and sound buffers). */
    wr32(LM_MemTop, g_mem_top);
    wr32(LM_BufPtr, g_mem_24bit ? g_low_top : GA_A5WORLD_TOP);
    wr32(LM_ROMBase, GA_ROM);
    wr16(LM_ROM85, 0x3FFF);           /* new ROMs, Color QuickDraw */
    wr8(LM_CPUFlag, (uint8_t)(model == 68000 ? 0 : (model - 68000) / 10)); /* 0, 2, 3 or 4 */
    wr8(LM_MMUType, (uint8_t)machine_mmu_type());
    /* The highlight colour: the host's selection colour when the host gave
     * one, else Mac OS 8's lavender (the Color control panel's). */
    uint16_t hl[3] = { hilite_rgb[0], hilite_rgb[1], hilite_rgb[2] };
    if (thme_in_use()) /* a theme's own, when its scene has one */
        thme_highlight_rgb(hl);
    wr16(LM_HiliteRGB, hl[0]);
    wr16(LM_HiliteRGB + 2, hl[1]);
    wr16(LM_HiliteRGB + 4, hl[2]);
    wr8(LM_HiliteMode, 0xFF); /* no highlighting pending */
    wr8(LM_MMU32Bit, g_mem_24bit ? 0 : 1); /* the addressing mode */
    wr16(LM_SCSIFlags, (uint16_t)machine_hwcfg());
    wr16(LM_SysVersion, 0x0710);
    wr32(LM_Lo3Bytes, 0x00FFFFFF);
    wr32(LM_MinusOne, 0xFFFFFFFF);
    wr32(LM_OneOne, 0x00010001);
    boot_time = 0; /* the last boot's clock (SetDateTime) is not this one's */
    boot_time = mac_now();
    wr32(LM_Time, boot_time);
    wr32(LM_Ticks, 0);
    wr16(LM_monkeylives, 0xFFFF);     /* negative: the Monkey is not running */
    wr8(LM_KbdType, 2);               /* Apple Extended Keyboard (ADB) */
    wr8(LM_KbdLast, 2);               /* its ADB address */
    wr8(LM_SdVolume, 7);              /* the speaker at full volume */
    wr8(LM_SEvtEnb, 0xFF);            /* SystemEvent enabled */
    gput(LM_FinderName, (const uint8_t *)"\006Finder", 7); /* the Finder's name */
    wr32(LM_RndSeed, boot_time);      /* a seed that varies from run to run */
    /* Loop counts per millisecond, for programs that time short delays by
     * them (an emulated 68040 runs about ten instructions a microsecond). */
    wr16(LM_TimeDBRA, 10000);
    wr16(LM_TimeSCCDB, 2500);
    wr16(LM_TimeSCSIDB, 2500);
    wr16(0x0CEA, 1500);               /* TimeVIADB */
    /* The parameter RAM copy (SysParam): valid, the serial ports at 9600
     * baud 8N2, no alarm, Geneva as the application font, key repeat,
     * speaker volume 7, double-click and caret times (8 x 4 ticks). */
    wr8(LM_SPValid, 0xA8);
    wr16(LM_SPPortA, 0xCC0A);
    wr16(LM_SPPortB, 0xCC0A);
    wr16(LM_SPFont, 0);               /* applFont less one */
    wr8(LM_SPKbd, 0x63);
    wr8(LM_SPVolCtl, 7);
    wr8(LM_SPClikCaret, 0x88);
    wr8(LM_SPMisc2, 0x4C);
    wr32(LM_MinStack, 0x400);
    wr32(LM_DefltStack, 0x2000);
    gput(LM_SysResName, (const uint8_t *)"\006System", 7);
    /* The Sound Driver glue (StartSound in the programs' libraries) makes
     * its handle when SoundGlue is negative, and uses what is there when
     * it isn't: zero sent Classic Daleks's first sound from address 0. */
    wr32(LM_SoundGlue, 0xFFFFFFFFu);
    wr16(LM_PaintWhite, 0xFFFF);      /* erase what is exposed */
    wr16(LM_SaveUpdate, 0xFFFF);      /* and queue its update */
    wr8(LM_QDExist, 0xFF);            /* QuickDraw not initialised */
    wr8(LM_WWExist, 0xFF);            /* Window Manager not initialised */
    wr32(LM_DoubleTime, input_timing[0]);
    wr32(LM_CaretTime, input_timing[1]);
    wr16(LM_KeyThresh, (uint16_t)input_timing[2]);
    wr16(LM_KeyRepThresh, (uint16_t)input_timing[3]);
    wr16(LM_SysFontFam, (uint16_t)(thme_in_use() ? thme_system_family() : 0)); /* a theme's is Mac OS 8's */
    wr16(LM_SysFontSiz, 12);
    /* FMDefaultSize, the Font Manager's size for a txSize of 0: Apple's
     * StyleWriter driver divides by it for text a program drew at size 0
     * (SimpleText's page numbers). */
    wr8(LM_FMDefaultSize, 12);
    wr16(LM_MBarHeight, (uint16_t)machine_menu_bar_height());
    wr32(LM_ScrnBase, GA_SCREEN);
    wr16(LM_ApFontID, 3); /* applFont is Geneva (our Classic Sans) */
    wr8(LM_ScrDmpEnb, 0xFF);
    /* RGBBlack and RGBWhite, which Color QuickDraw set up: System 7.5's
     * Key Caps draws its line of text with them. */
    for (int i = 0; i < 3; i++) {
        wr16(0x0C10u + (uint32_t)i * 2, 0);
        wr16(0x0C16u + (uint32_t)i * 2, 0xFFFF);
    }

    /* Fake ROM header: version word at ROMBase+8. */
    wr32(GA_ROM, 0x420DBFF3);
    wr16(GA_ROM + 8, 0x077D);
}


void machine_set_input_timing(int double_time, int caret_time, int key_thresh, int key_rep)
{
    int v[4] = { double_time, caret_time, key_thresh, key_rep };
    for (int i = 0; i < 4; i++)
        if (v[i] > 0 && v[i] < 600)
            input_timing[i] = (uint32_t)v[i];
}

static const char *const settable[] = {
    "DoubleTime", "CaretTime", "KeyThresh", "KeyRepThresh", "SdVolume", "MenuFlash", "DlgFont",
    "SysFontFam", "ApFontID", "ScrDmpEnb", "SPVolCtl", "SPClikCaret", "SPKbd", "SPMisc2", "SPFont", "SPAlarm",
};
typedef struct { unsigned addr, size; uint32_t value; } lowmem_override;
static lowmem_override overrides[32];
static int noverrides;

bool machine_set_lowmem(const char *name, uint32_t value)
{
    if (!name) { /* none any more */
        noverrides = 0;
        return true;
    }
    bool ok = false;
    for (size_t i = 0; i < sizeof settable / sizeof settable[0] && !ok; i++)
        ok = !strcmp(settable[i], name);
    for (unsigned i = 0; ok && i < lowmem_count; i++)
        if (!strcmp(lowmem_table[i].name, name)) {
            if (noverrides == 32)
                return false;
            overrides[noverrides++] = (lowmem_override){ lowmem_table[i].addr, lowmem_table[i].size, value };
            return true;
        }
    return false;
}

static void apply_lowmem_overrides(void)
{
    for (int i = 0; i < noverrides; i++) {
        if (overrides[i].size == 1)
            wr8(overrides[i].addr, (uint8_t)overrides[i].value);
        else if (overrides[i].size == 2)
            wr16(overrides[i].addr, (uint16_t)overrides[i].value);
        else
            wr32(overrides[i].addr, overrides[i].value);
    }
}

void threads_reset(void);
void startup_run_inits(void);
bool startup_is_cdev_file(void);
uint32_t startup_cdev_entry(void);
bool startup_is_da_file(void);
uint32_t startup_da_entry(void);
void help_reset(void);
void scriptmgr_reset(void);
void dialog_reset(void);
void wdef0_native(cpu68k *c, uint16_t tw);
void wdef124_native(cpu68k *c, uint16_t tw);
void mdef0_native(cpu68k *c, uint16_t tw);
void cdef0_native(cpu68k *c, uint16_t tw);
void cdef1_native(cpu68k *c, uint16_t tw);
void cdef63_native(cpu68k *c, uint16_t tw);
void theme_system_icons(rsrc_spec *specs, size_t *n, size_t max);
void ldef0_native(cpu68k *c, uint16_t tw);
void ldef_cpanel_native(cpu68k *c, uint16_t tw);
void mbdf0_native(cpu68k *c, uint16_t tw);
void dcmp_native(cpu68k *c, uint16_t tw);
void events_reset(void);
void fm_init(const char *root);
void display_reset(void);
void aem_reset(void);
void aem_reset_handlers(void);

/* A definition procedure resource: `NATIVE index; RTS`. */
static void defproc_stub(uint8_t out[8], native_fn fn, const char *name)
{
    uint32_t stub = native_register(fn, name, 0);
    int idx = native_index_for(stub);
    uint8_t s[8] = { 0x71, 0xFF, (uint8_t)(idx >> 8), (uint8_t)idx, 0x4E, 0x75, 0x4E, 0x71 };
    memcpy(out, s, 8);
}

/* A 'vers' resource for a system version in Gestalt's BCD ($0922 is
 * 9.2.2): what a System file's 'vers' 1 said, which About This Computer
 * shows after "Mac OS". */
static size_t system_vers(uint16_t v, uint8_t out[64])
{
    char ver[16];
    unsigned major = (v >> 8) & 0xFF, minor = (v >> 4) & 0xF, bug = v & 0xF;
    major = (major >> 4) * 10 + (major & 0xF);
    if (bug)
        snprintf(ver, sizeof ver, "%u.%u.%u", major, minor, bug);
    else
        snprintf(ver, sizeof ver, "%u.%u", major, minor);
    char longv[48];
    snprintf(longv, sizeof longv, "%s, Blue Box", ver);
    size_t n = 0;
    out[n++] = (uint8_t)(v >> 8);   /* major revision (BCD) */
    out[n++] = (uint8_t)v;          /* minor and bug-fix revisions */
    out[n++] = 0x80;                /* final */
    out[n++] = 0;                   /* prerelease */
    out[n++] = 0;                   /* region: U.S. */
    out[n++] = 0;
    out[n++] = (uint8_t)strlen(ver);
    memcpy(out + n, ver, strlen(ver));
    n += strlen(ver);
    out[n++] = (uint8_t)strlen(longv);
    memcpy(out + n, longv, strlen(longv));
    n += strlen(longv);
    return n;
}

/* The System file's 'vers' 1 follows Gestalt's 'sysv', which changes
 * after the file is made (a PowerPC program's run answers 9.2.2). */
void system_vers_refresh(void)
{
    if (!rd32(LM_SysMapHndl))
        return;
    int16_t cur = tb_CurResFile();
    tb_UseResFile((int16_t)rd16(LM_SysMap));
    gaddr h = tb_Get1Resource((int32_t)fourcc("vers"), 1);
    tb_UseResFile(cur);
    if (!h)
        return;
    uint8_t v[64];
    size_t n = system_vers((uint16_t)gestalt_value(fourcc("sysv"), 0x0710), v);
    tb_SetHandleSize(h, (int32_t)n);
    if (rd32(h) && tb_GetHandleSize(h) == (int32_t)n)
        gput(rd32(h), v, (uint32_t)n);
}

static bool open_system_file(void)
{
    uint8_t wdef0[8], wdef124[8], mdef0[8], cdef0[8], cdef1[8], cdef63[8], ldef0[8], ldefcp[8], mbdf0[8];
    defproc_stub(wdef0, wdef0_native, "WDEF 0");
    defproc_stub(wdef124, wdef124_native, "WDEF 124");
    defproc_stub(mdef0, mdef0_native, "MDEF 0");
    defproc_stub(cdef0, cdef0_native, "CDEF 0");
    defproc_stub(cdef1, cdef1_native, "CDEF 1");
    defproc_stub(cdef63, cdef63_native, "CDEF 63");
    defproc_stub(ldef0, ldef0_native, "LDEF 0");
    defproc_stub(ldefcp, ldef_cpanel_native, "LDEF -15904");
    defproc_stub(mbdf0, mbdf0_native, "MBDF 0");
    /* The packages, for programs that get a PACK resource to keep it in
     * memory, or call it: MOVE.L trap's address,-(SP); RTS, so it runs
     * the package as its trap does (ResEdit's icon editor wants PACK 0). */
    static const uint16_t pack_traps[16] = { 0xA9E7, 0, 0xA9E9, 0xA9EA, 0xA9EB, 0xA9EC, 0xA9ED, 0xA9EE,
                                             0xA816, 0xA82B, 0xA82C, 0xA82D, 0xA82E, 0xA82F, 0xA830, 0xA831 };
    uint8_t packs[16][6];
    for (int i = 0; i < 16; i++) {
        uint16_t entry = (uint16_t)(TB_TRAP_TABLE + (pack_traps[i] & 0x3FF) * 4u);
        uint8_t s[6] = { 0x2F, 0x38, (uint8_t)(entry >> 8), (uint8_t)entry, 0x4E, 0x75 };
        memcpy(packs[i], s, 6);
    }
    /* The System's decompressors, 'dcmp' 0 to 3, laid out as Apple's are
     * (BRA.W to the code, 'dcmp', a version word, the id), for programs
     * that call them: `NATIVE index; RTS`, the id in its trapword. */
    uint8_t dcmps[4][18];
    for (int i = 0; i < 4; i++) {
        const char *names[4] = { "dcmp 0", "dcmp 1", "dcmp 2", "dcmp 3" };
        int idx = native_index_for(native_register(dcmp_native, names[i], (uint16_t)(0x0800 | i)));
        uint8_t s[18] = { 0x60, 0x00, 0x00, 0x0A, 'd', 'c', 'm', 'p', 0x00, 0x00, 0x00, (uint8_t)i,
                          0x71, 0xFF, (uint8_t)(idx >> 8), (uint8_t)idx, 0x4E, 0x75 };
        memcpy(dcmps[i], s, sizeof s);
    }
    /* The Appearance Manager's CDEFs. */
    static uint8_t ap_cdefs[32][8];
    static char ap_names[32][12];
    for (int i = 0; i < ap_cdef_stub_count && i < 32; i++) {
        snprintf(ap_names[i], sizeof ap_names[i], "CDEF %d", ap_cdef_stubs[i].id);
        defproc_stub(ap_cdefs[i], ap_cdef_stubs[i].fn, ap_names[i]);
    }
    rsrc_spec specs[512] = {
        { fourcc("WDEF"), 0, NULL, RES_SYS_HEAP, wdef0, 8 },
        /* Rounded-corner windows (procIDs 16 to 23) are drawn as WDEF 0's,
         * as NewWindow does for them; some programs get WDEF 1 and call it
         * themselves (DeskMates, for its regions). */
        { fourcc("WDEF"), 1, NULL, RES_SYS_HEAP, wdef0, 8 },
        { fourcc("WDEF"), 124, NULL, RES_SYS_HEAP, wdef124, 8 },
        { fourcc("MDEF"), 0, NULL, RES_SYS_HEAP, mdef0, 8 },
        { fourcc("CDEF"), 0, NULL, RES_SYS_HEAP, cdef0, 8 },
        { fourcc("CDEF"), 1, NULL, RES_SYS_HEAP, cdef1, 8 },
        { fourcc("CDEF"), 63, NULL, RES_SYS_HEAP, cdef63, 8 },
        { fourcc("LDEF"), 0, NULL, RES_SYS_HEAP, ldef0, 8 },
        /* The Control Panel's icon list (System 6.0.8's Sound cdev uses it
         * for its microphones). */
        { fourcc("LDEF"), -15904, NULL, RES_SYS_HEAP, ldefcp, 8 },
        { fourcc("MBDF"), 0, NULL, RES_SYS_HEAP, mbdf0, 8 },
    };
    size_t n = 0;
    while (n < 512 && specs[n].type) /* the entries above */
        n++;
    for (int i = 0; i < 16; i++)
        if (pack_traps[i])
            specs[n++] = (rsrc_spec){ fourcc("PACK"), (int16_t)i, NULL, RES_SYS_HEAP, packs[i], 6 };
    for (int i = 0; i < ap_cdef_stub_count && i < 32; i++)
        specs[n++] = (rsrc_spec){ fourcc("CDEF"), ap_cdef_stubs[i].id, NULL, RES_SYS_HEAP, ap_cdefs[i], 8 };
    for (int i = 0; i < 4; i++)
        specs[n++] = (rsrc_spec){ fourcc("dcmp"), (int16_t)i, NULL, RES_SYS_HEAP | RES_LOCKED, dcmps[i], 18 };
    /* Standard cursors, alert icons, the U.S. keyboard layout,
     * international resources and alert sounds (Generators/sysres.py). */
    for (unsigned i = 0; i < sysres_count && n < 512; i++)
        specs[n++] = (rsrc_spec){ sysres[i].type, sysres[i].id, sysres[i].name, RES_SYS_HEAP | RES_PURGEABLE,
                                  sysres[i].data, sysres[i].len };
    /* Bitmap fonts: generated from the OFL faces (Generators/fonts.py). */
    for (unsigned i = 0; i < sysfont_count && n < 512; i++)
        specs[n++] = (rsrc_spec){ sysfonts[i].type, sysfonts[i].id, sysfonts[i].name, RES_SYS_HEAP | RES_PURGEABLE,
                                  sysfonts[i].data, sysfonts[i].len };
    /* The Chooser, its icons, and the strings it keeps (chooser.c). */
    n = chooser_system_resources(specs, n, 512);
    /* Where our desk accessories' files go on into (deskacc.c). */
    n = da_system_resources(specs, n, 512);
    /* What was added to it since (SimpleSound's recordings). */
    n = da_system_additions(specs, n, 512);
    /* Which system this is ('vers' 1, kept as Gestalt's 'sysv' changes). */
    uint8_t vers1[64];
    size_t vers1_len = system_vers((uint16_t)gestalt_value(fourcc("sysv"), 0x0710), vers1);
    if (n < 512)
        specs[n++] = (rsrc_spec){ fourcc("vers"), 1, NULL, RES_SYS_HEAP, vers1, (uint32_t)vers1_len };
    /* The special folders' names ('fld#' 0: type, version 0, name, to a
     * word), the folders directly in the System Folder: Apple's Installer
     * reads them to place what a script sends to special-extn: or
     * special-ctrl: (without them it put MacLinkPlus's extension in the
     * System Folder itself). */
    uint8_t fld[2048];
    size_t fld_len = 0;
    uint32_t ftype;
    const char *fname;
    for (int i = 0; fm_standard_folder(i, &ftype, &fname); i++) {
        size_t nl = fname ? strlen(fname) : 0;
        bool dup = !nl || strchr(fname, '/') || nl > 31;
        for (int j = 0; j < i && !dup; j++) {
            uint32_t t2;
            const char *n2;
            dup = fm_standard_folder(j, &t2, &n2) && n2 && !strcmp(n2, fname);
        }
        if (dup || fld_len + 6 + 1 + nl + 1 > sizeof fld)
            continue;
        for (int k = 0; k < 4; k++)
            fld[fld_len++] = (uint8_t)(ftype >> (24 - 8 * k));
        fld[fld_len++] = 0;
        fld[fld_len++] = 0;
        fld[fld_len++] = (uint8_t)nl;
        memcpy(fld + fld_len, fname, nl);
        fld_len += nl;
        if (fld_len & 1)
            fld[fld_len++] = 0;
    }
    if (n < 512 && fld_len)
        specs[n++] = (rsrc_spec){ fourcc("fld#"), 0, NULL, RES_SYS_HEAP, fld, (uint32_t)fld_len };
    /* A theme's own Finder and system icons replace ours. */
    theme_system_icons(specs, &n, 512);
    uint8_t *fork;
    size_t len;
    bool built = rsrc_build(specs, n, &fork, &len);
    da_system_additions_done(); /* copied into the fork */
    if (!built)
        return false;
    int16_t rn = rm_open_host_file(NULL, fork, (uint32_t)len, true);
    bb_free(fork);
    if (rn < 0)
        return false;
    rm_set_system(rn);
    /* The standard definition procedures are in memory from the start,
     * as the ROM's were, so a master pointer a program frees and then
     * releases again is never one of theirs: RamDisk releases its INIT 3
     * a second time after its dialog, whose WDEF 0, read in after the
     * first release, had the freed master pointer, and DisposeDialog
     * called the window's definition through a free block. */
    for (size_t i = 0; i < n && specs[i].type != fourcc("PACK"); i++)
        tb_GetResource((int32_t)specs[i].type, specs[i].id);
    return true;
}

/* Hardware a program may address through low memory (the VIA, the serial
 * chip, the floppy controller, the sound buffer): harmless memory of
 * their own, so a program poking them writes there and not over the
 * vectors near address 0; what it writes into the sound buffer is played,
 * as later Macs did (hw68k.c).  (The driver unit table is drivers.c's.) */
/* Where location 0 points (below): 16K either side of it, out of every
 * heap, so the system heap is laid out as it was without it (Wizard's
 * Fire's sound queue, which its completion routine fills at interrupt
 * time, overran its block once the system heap was 16K fuller).  Under
 * 2 GB above the A5 world in 32-bit mode; in the 24-bit layouts at
 * $E00000, past the screen and its card's slot space, below the I/O
 * (the compact Macs' chips leave $E00000-$E7FFFF free).  NIL_TARGET_SIZE
 * is tb_internal.h's (the heap watch knows the place too). */
static gaddr nil_target(void) { return g_mem_24bit ? 0x00E04000u : 0x7FFF8000u; }

static void hardware_globals(void)
{
    /* The chips are at their machine's addresses (hw68k.c). */
    /* 370 words, and one more: the Talking Moose silences 371. */
    wr32(LM_SoundBase, mm_new_ptr_in(GA_SYSHEAP, 371 * 2, true));
    /* ScrapName: the Clipboard file's name. */
    static const uint8_t scrap[] = "\016Clipboard File";
    gaddr name = mm_new_ptr_in(GA_SYSHEAP, sizeof scrap, true);
    if (name)
        gput(name, scrap, sizeof scrap - 1);
    wr32(LM_ScrapName, name);
    /* Location 0, what a nil handle's master pointer reads: zeros of its
     * own, so a program writing through a nil handle writes
     * there and not over the exception vectors (a Mac kept a value there
     * that pointed nowhere it could hurt).  Pirates! Gold's FastFadeOut
     * and SimCity 2000's palette animation clear and copy colour tables
     * they haven't made yet; with the vectors gone, the next trap ran the
     * ROM's first bytes.  Its middle: a size GetHandleSize gave as an
     * error (-109) makes the offset negative (MidiPhone appends to a
     * dialog's nil dataHandle at its "size").  A PowerPC program finds
     * the first long there pointing at zeros (cfm.c). */
    gmemset(nil_target() - NIL_TARGET_SIZE, 0, 2 * NIL_TARGET_SIZE);
    wr32(0, nil_target());
    hw_boot();
}

/* BLUEBOX_68K_TRACE=n: the last n 68k instructions, printed when an
 * exception stops the run (for finding how a program got into data). */
static struct { uint32_t pc, a7, d0; uint16_t op; } *hist;
static unsigned hist_len, hist_pos;

static void trace_68k(cpu68k *c)
{
    /* A run through zeroed memory (ORI.B #0,D0 after ORI.B) is kept as
     * its first instruction, so the jump into it stays in the history. */
    uint16_t op = rd16(c->pc);
    unsigned last = (hist_pos + hist_len - 1) % hist_len;
    if (op == 0 && hist[last].op == 0 && hist[last].pc && c->pc > hist[last].pc)
        return;
    hist[hist_pos].pc = c->pc;
    hist[hist_pos].a7 = c->a[7];
    hist[hist_pos].d0 = c->d[0];
    hist[hist_pos].op = op;
    hist_pos = (hist_pos + 1) % hist_len;
}

void machine_dump_68k_trace(void)
{
    if (!hist)
        return;
    for (unsigned i = 0; i < hist_len; i++) {
        unsigned k = (hist_pos + i) % hist_len;
        if (hist[k].pc)
            log_printf("68k %08X %04X  a7 %08X d0 %08X\n", hist[k].pc, hist[k].op, hist[k].a7, hist[k].d0);
    }
    memset(hist, 0, hist_len * sizeof *hist); /* printed once */
}

bool machine_boot(bool census)
{
    if (!mem_init())
        return false;
    if (!mem_set_layout(layout_for()))
        return false;
    mem_reset();
    heapwatch_reset();
    cpu_init(&cpu);
    cpu_set_model(&cpu, cpu_model, fpu_for(cpu_model));
    cpu.addr_mask = g_mem_24bit ? 0x00FFFFFFu : 0xFFFFFFFFu;
    /* The caches on, as the ROM left them: the 68020's instruction
     * cache; the 68030's with burst fill, and its data cache (write
     * allocate, burst); the 68040's both. */
    cpu.cacr = cpu_model == 68020 ? 0x1 : cpu_model == 68030 ? 0x3111 : cpu_model == 68040 ? 0x80008000u : 0;
    g_cpu = &cpu;
    cpu.aline = trap_aline;
    cpu.native = trap_native;
    emulator68k_install();
    cpu.sr = 0x2000; /* supervisor, interrupts enabled */
    const char *tr = getenv("BLUEBOX_68K_TRACE");
    if (tr && atoi(tr) > 0) {
        hist_len = (unsigned)atoi(tr);
        bb_free(hist);
        hist = bb_calloc(hist_len, sizeof *hist, BB_BYTES);
        hist_pos = 0;
        cpu.trace = trace_68k;
    }

    g_trap_census = census;
    init_lowmem();
    trap_init();
    gestalt_init();

    /* Heaps: the system zone, then a growable application zone. */
    mm_init_zone(GA_SYSHEAP, GA_SYSHEAP_END, 64);
    wr32(LM_SysZone, GA_SYSHEAP);
    mm_init_zone(GA_APPHEAP, GA_APPHEAP + 0x00100000u, 64);
    wr32(LM_ApplZone, GA_APPHEAP);
    wr32(LM_TheZone, GA_APPHEAP);
    gaddr appl_limit = g_mem_24bit ? g_low_top - GA_STACK_24 : GA_APPLLIMIT;
    wr32(LM_ApplLimit, appl_limit);
    wr32(LM_HeapEnd, Zone_bkLim(GA_APPHEAP));
    mm_set_appl_growth(appl_limit);
    mm_set_appl_heap_size(0); /* until a program's SIZE says */
    trap_autovectors();
    hardware_globals();

    /* The System file: built here, with our definition procedures as
     * 68k stubs that call native code. */
    rm_init();
    fm_reset();
    qd_text_reset();
    sane_reset();
    time_reset();
    vam_reset();
    priv_os9_reset();
    os9tbx_reset();
    threads_reset();
    help_reset();
    dialog_reset();
    appearance_reset();
    controls_reset();
    ap_cdefs_reset();
    menu_reset();
    wr32(LM_TheZone, GA_SYSHEAP);
    if (!open_system_file())
        return false;
    wr32(LM_TheZone, GA_APPHEAP);
    events_reset();
    /* The desktop's region, as the system had it before any program ran:
     * a background-only program that never calls InitWindows still shows
     * its windows through it (Web Archer's search bar). */
    wm_rebuild_desk();
    wmhold_reset(); /* a fresh machine: no stores, settling or hold from the last */
    display_reset();
    idle_reset();
    pace_reset();
    speech_reset();
    macintalk_reset();
    drag_reset();
    print_reset();
    carbonsvc_reset();
    carbonrest_reset();
    colorsync_reset();
    icm_reset();
    gx_reset();
    aem_reset();
    aem_reset_handlers();
    scriptmgr_reset(); /* from the System's 'itlc' */
    dialogs_reset();
    afterdark_reset();
    sound_reset();
    components_reset();
    translation_reset();
    icm_components_reset(); /* the Standard Image Compression component */
    osa_register();         /* AppleScript, our own, and the applet shell */
    quicktime_reset();
    opentransport_reset();
    aslm_reset(); /* the Shared Library Manager: its libraries are this run's */
    drivers_reset();
    video_reset();
    mactcp_reset();
    ctb_reset(); /* the CRM's queue first: the serial ports go in it */
    serial_reset();
    appletalk_reset();
    chooser_reset(); /* after the serial ports and AppleTalk */
    deskacc_reset();
    ppc_glue_reset();
    ppc_libs_reset();
    sound_converters_reset();
    carbon_reset();
    carbon_events_reset();
    carbonhi_reset();
    ilutil_reset();
    slots_reset();
    cursor_devices_reset();
    legacy_reset();
    notify_reset();
    icons_reset();
    disk_driver_reset();
    finder_reset();
    aslm_boot(); /* the Shared Library Manager loaded at startup, as its INIT did (ExpandMem's $10C) */
    finder_ppc_reset();
    process_reset();
    shutdown_reset();
    iconservices_reset();
    late_frames_reset(); /* 3D frames waiting for the old screen */
    agl_reset(); /* OpenGL's contexts, on the host */
    glm_reset(); /* and OpenGLMemory's blocks */
    qd3d_reset(); /* QuickDraw 3D's and RAVE's objects */

    qd_screen_init(screen_w, screen_h);
    /* CrsrPin: the mouse stays on the screen. */
    qrect_put(LM_CrsrPin, (qrect){ 0, 0, (int16_t)screen_h, (int16_t)screen_w });

    /* No documents to open. */
    gaddr parms = tb_NewHandle(4, false, true);
    wr32(LM_AppParmHandle, parms);
    apply_lowmem_overrides();

    ticks_base_ns = machine_unpaused_ns(now_ns());
    skipped_ns = 0;
    return true;
}

bool machine_add_resource_file(const char *path, char *err, size_t errlen)
{
    mac_file mf;
    if (!appledouble_read(path, &mf, err, errlen))
        return false;
    /* Only fonts: a System file's code resources must not shadow ours.
     * Outlines too: Mac OS 8's Chicago and Charcoal are TrueType alone. */
    static const uint32_t font_types[] = { 0x464F4E44 /* FOND */, 0x4E464E54 /* NFNT */, 0x464F4E54 /* FONT */,
                                           0x73666E74 /* sfnt */ };
    uint8_t *fonts;
    size_t flen;
    bool ok = rsrc_filter(mf.rsrc, mf.rsrc_len, font_types, 4, &fonts, &flen, err, errlen);
    mac_file_free(&mf);
    if (!ok)
        return false;
    gaddr saved = rd32(LM_TheZone);
    wr32(LM_TheZone, rd32(LM_SysZone));
    int16_t rn = rm_open_host_file(path, fonts, (uint32_t)flen, true);
    wr32(LM_TheZone, saved);
    bb_free(fonts);
    if (rn < 0) {
        snprintf(err, errlen, "%s: no usable resource fork", path);
        return false;
    }
    return true;
}

int g_appearance = MACHINE_APPEARANCE_BW;

void machine_set_appearance(int appearance)
{
    g_appearance = appearance;
    machine_set_screen_depth(32);
}

static char **launch_docs;
static int nlaunch_docs;

void machine_set_launch_documents(const char *const *paths, int n)
{
    for (int i = 0; i < nlaunch_docs; i++)
        bb_free(launch_docs[i]);
    bb_free(launch_docs);
    launch_docs = n ? bb_calloc((size_t)n, sizeof *launch_docs, BB_TAG(char *)) : NULL;
    for (int i = 0; i < n; i++)
        launch_docs[i] = bb_strdup(paths[i]);
    nlaunch_docs = n;
}

int16_t fm_wd_for_path(const char *path, gaddr name_out);
uint32_t fm_type_of_path(const char *path);

/* The Finder's launch parameters: message, count, then AppFile records
 * (vRefNum, type, version, filler, name padded to even). */
static void build_app_parms(void)
{
    /* Apps that take high-level events get an Open Documents event instead. */
    int n = (g_app_size_flags & 0x0040) || g_app_creator == fourcc("tran") ? 0 : nlaunch_docs;
    gaddr h = rd32(LM_AppParmHandle);
    tb_SetHandleSize(h, 4);
    wr16(rd32(h), 0); /* appOpen */
    wr16(rd32(h) + 2, (uint16_t)n);
    gaddr name = tb_NewPtr(256, false, true);
    for (int i = 0; i < n; i++) {
        fm_grant(launch_docs[i], false);
        /* One of a type it doesn't open goes as what a translator makes
         * of it (Easy Open's), the program not knowing. */
        char converted[1024];
        const char *doc = xlat_launch_document(launch_docs[i], converted, sizeof converted) ? converted : launch_docs[i];
        int16_t vref = fm_wd_for_path(doc, name);
        uint32_t nl = rd8(name);
        uint32_t rec = 8 + ((nl + 2) & ~1u);
        int32_t size = tb_GetHandleSize(h);
        tb_SetHandleSize(h, size + (int32_t)rec);
        gaddr p = rd32(h) + (uint32_t)size;
        wr16(p, (uint16_t)vref);
        wr32(p + 2, fm_type_of_path(doc));
        wr8(p + 6, 0);
        wr8(p + 7, 0);
        gmemcpy(p + 8, name, nl + 1);
    }
    tb_DisposePtr(name);
}

/* The documents given to a document converter, converted beside them
 * (machine_launch). */
BB_HOST static char converter_path[1024];

static void run_converter(cpu68k *c, uint16_t tw)
{
    (void)tw;
    /* The Toolbox set up as the Finder had it, for the translators' and
     * the choice's dialogs (the converter's own code never runs) */
    gaddr qd = tb_NewPtr(206, true, true);
    if (qd)
        tb_InitGraf(qd + 202); /* thePort, the QuickDraw globals' last field */
    tb_InitFonts();
    tb_InitWindows();
    tb_InitMenus();
    tb_TEInit();
    tb_InitDialogs(0);
    tb_InitCursor();
    int done = 0;
    for (int i = 0; i < nlaunch_docs; i++) {
        fm_grant(launch_docs[i], false);
        char made[1024] = "";
        int16_t e = xlat_convert_document(launch_docs[i], converter_path, made, sizeof made);
        const char *base = strrchr(launch_docs[i], '/'), *out = strrchr(made, '/');
        base = base ? base + 1 : launch_docs[i];
        if (!e) {
            done++;
            LOGF(LOG_UNIMPL, "document converter: %s -> %s\n", base, out ? out + 1 : made);
        } else {
            LOGF(LOG_UNIMPL, "document converter: %s not converted (%d)\n", base, (int)e);
        }
    }
    cpu_halt(c, "document converter: %d of %d documents converted", done, nlaunch_docs);
}

static bool prefer_ppc;
void machine_set_prefer_ppc(bool on) { prefer_ppc = on; }
BB_HOST static bool power_mac_68k; /* a setting, given again at each launch */
void machine_set_power_mac(bool on) { power_mac_68k = on; }
bool machine_power_mac(void) { return power_mac_68k; }
bool machine_prefers_ppc(void) { return prefer_ppc; }

BB_HOST static bool jit_on;
BB_HOST static char jit_cache_dir[1024]; /* the run's choice */

bool machine_set_jit(bool on, const char *cache_dir)
{
    if (on && !(ppc_jit_available() && cpu_jit_available()))
        return false;
    jit_on = on;
    snprintf(jit_cache_dir, sizeof jit_cache_dir, "%s", cache_dir ? cache_dir : "");
    if (!on) {
        ppc_jit_enable(false, NULL, NULL);
        cpu_jit_enable(false, NULL, NULL);
    }
    return true;
}

/* The JITs for the application at path (68k code runs in PowerPC
 * programs too).  Their cache files are named after the application, not
 * where it is: its creator, type, data fork length and name, so a copy
 * moved elsewhere finds them (blocks are found by their code and checked
 * against it anyway, so two programs sharing a name lose nothing but room). */
void machine_jit_cache_name(const char *path, char *out, size_t outsize)
{
    struct {
        uint32_t creator, type;
        uint64_t data_len;
        char name[64];
    } id;
    memset(&id, 0, sizeof id);
    mac_file mf;
    char err[256];
    if (appledouble_read(path, &mf, err, sizeof err)) {
        id.creator = mac_file_creator(&mf);
        id.type = mac_file_type(&mf);
        id.data_len = mf.data_len;
        snprintf(id.name, sizeof id.name, "%s", mf.name);
        mac_file_free(&mf);
    }
    if (!id.name[0]) {
        const char *slash = strrchr(path, '/');
        snprintf(id.name, sizeof id.name, "%s", slash ? slash + 1 : path);
    }
    snprintf(out, outsize, "%016llx", (unsigned long long)jit_hash(&id, sizeof id, 0));
}

bool machine_jit_on(void) { return jit_on; }

void machine_jit_cache_counts(bool ppc, uint64_t *records, uint64_t *bytes)
{
    if (ppc)
        ppc_jit_cache_counts(records, bytes);
    else
        cpu_jit_cache_counts(records, bytes);
}

void machine_jit_cache_close(void)
{
    if (!jit_on)
        return;
    ppc_jit_enable(ppc_jit_enabled, NULL, NULL);
    cpu_jit_enable(cpu_jit_enabled, NULL, NULL);
}

static void start_jit(const char *path)
{
    if (!jit_on)
        return;
    const char *dir = jit_cache_dir[0] ? jit_cache_dir : NULL;
    char id[32], name[64];
    machine_jit_cache_name(path, id, sizeof id);
    snprintf(name, sizeof name, "%s-ppc.bbjit", id);
    ppc_jit_enable(true, dir, name);
    snprintf(name, sizeof name, "%s-68k.bbjit", id);
    cpu_jit_enable(true, dir, name);
}

/* A resumed program (no machine_launch): the JITs as the run chose, for the
 * application's cache files.  Their translations start empty, and the 68k
 * one finds its model and address mask from the CPU (check_mode). */
void machine_jit_resume(const char *app_path) { start_jit(app_path); }

/* One CPU's line of the report, appended to buf (nothing if it ran no
 * instructions). */
static void jit_line(char *buf, size_t len, const char *cpu, uint64_t translated, uint64_t from_cache, uint64_t ns,
                     uint64_t jitted, uint64_t interpreted, uint64_t blocks, uint64_t chained, uint64_t invalidated,
                     uint64_t flushes, uint64_t moved, uint64_t fixed)
{
    uint64_t all = jitted + interpreted;
    size_t at = strlen(buf);
    if (!all || at + 1 >= len)
        return;
    snprintf(buf + at, len - at,
             "%sjit (%s): %llu blocks translated (%llu from the cache) in %.1f ms, %.1f%% of %llu instructions "
             "translated, %llu block runs, %llu chained, %llu invalidated, %llu flushes",
             at ? "\n" : "", cpu, (unsigned long long)(translated + from_cache), (unsigned long long)from_cache,
             (double)ns / 1e6, 100.0 * (double)jitted / (double)all, (unsigned long long)all,
             (unsigned long long)blocks, (unsigned long long)chained, (unsigned long long)invalidated,
             (unsigned long long)flushes);
    at = strlen(buf);
    if ((moved || fixed) && at + 1 < len)
        snprintf(buf + at, len - at, " (cache: %llu found at another address, %llu kept for their address only)",
                 (unsigned long long)moved, (unsigned long long)fixed);
}

void machine_jit_report(char *buf, size_t len)
{
    if (!len)
        return;
    buf[0] = 0;
    if (!jit_on)
        return;
    cpu_jit_stats k;
    cpu_jit_get_stats(&k);
    jit_line(buf, len, "68k", k.translated, k.from_cache, k.translate_ns, k.jitted, k.interpreted, k.blocks,
             k.chained, k.invalidated, k.flushes, k.cache_moved, k.cache_fixed);
    ppc_jit_stats p;
    ppc_jit_get_stats(&p);
    jit_line(buf, len, "ppc", p.translated, p.from_cache, p.translate_ns, p.jitted, p.interpreted, p.blocks,
             p.chained, p.invalidated, p.flushes, p.cache_moved, p.cache_fixed);
}

static int cmp_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The font files in the System Folder's Fonts folder (the user's own, from
 * a System disk image: `bluebox fonts import`), opened as the System's
 * Fonts folder is at startup: their families come before ours. */
static void open_user_fonts(void)
{
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s/Fonts", fm_system_folder_host());
    DIR *d = opendir(dir);
    if (!d)
        return;
    char *names[256];
    int n = 0;
    for (struct dirent *e; (e = readdir(d)) && n < 256;)
        if (e->d_name[0] != '.')
            names[n++] = bb_strdup(e->d_name);
    closedir(d);
    qsort(names, (size_t)n, sizeof *names, cmp_names);
    for (int i = 0; i < n; i++) {
        char path[PATH_MAX], ignored[256];
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        machine_add_resource_file(path, ignored, sizeof ignored); /* not a font file: skipped */
        bb_free(names[i]);
    }
}

/* An installer: by its name, by the installer builders' creators
 * (Installer VISE, Apple's Installer, StuffIt InstallerMaker), or by a
 * VISE archive in its data fork ('SVCT'), which installers given their
 * product's creator have (DataViz's Web Buddy 2.0's, 'WBIN'). */
static bool is_installer(const char *name, uint32_t creator, const char *app_path)
{
    static const char *const creators[] = { "VIS3", "VISE", "bjbc", "STi0", "STi3", "STi5" };
    for (size_t i = 0; i < sizeof creators / sizeof *creators; i++)
        if (creator == fourcc(creators[i]))
            return true;
    FILE *f = fopen(app_path, "rb");
    if (f) {
        uint8_t sig[4] = { 0 };
        bool vise = fread(sig, 1, 4, f) == 4 && !memcmp(sig, "SVCT", 4);
        fclose(f);
        if (vise)
            return true;
    }
    for (const char *p = name; *p; p++)
        if (!strncasecmp(p, "install", 7))
            return true;
    return false;
}

int machine_app_addressing(const char *app_path)
{
    mac_file mf;
    char err[256];
    if (!appledouble_read(app_path, &mf, err, sizeof err))
        return 32;
    rsrc_index idx;
    int bits = 32;
    if (mf.rsrc_len && rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        const rsrc_entry *size = NULL;
        bool code = false, ppc = false;
        for (size_t i = 0; i < idx.count; i++) {
            const rsrc_entry *e = &idx.entries[i];
            if (e->type == fourcc("SIZE") && (e->id == -1 || (e->id == 0 && !size)))
                size = e;
            code |= e->type == fourcc("CODE") && e->id == 0;
            ppc |= e->type == fourcc("cfrg");
        }
        /* SIZE -1 (user-modified) over SIZE 0, as at launch; a program
         * from before MultiFinder has none, and was 24-bit. */
        const uint8_t *d = size && size->data_len >= 2 ? rsrc_data(mf.rsrc, &idx, size) : NULL;
        /* One whose minimum partition is more than a 24-bit Mac could give
         * it (the RAM below the screen, less the system heap) was run in
         * 32-bit mode, whatever its flags say (Dream Wars asks for 16 MB
         * and leaves the flag clear). */
        uint32_t min = d && size->data_len >= 10 ? (uint32_t)d[6] << 24 | (uint32_t)d[7] << 16 | (uint32_t)d[8] << 8 | d[9] : 0;
        if (code && !ppc && !(d && (d[1] & 0x80)) && min <= GA24_TOP - 0x00400000u)
            bits = 24;
        rsrc_index_free(&idx);
    }
    mac_file_free(&mf);
    return bits;
}

bool machine_launch(const char *app_path, char *err, size_t errlen)
{
    /* A path from the current folder made whole: the program's own file
     * keeps it, and the File Manager names its folder by it (CCaption's
     * copy protection finds its file by name there, and a relative path
     * is outside every place the program may see). */
    char whole[PATH_MAX];
    if (app_path[0] != '/') {
        char cwd[PATH_MAX];
        if (getcwd(cwd, sizeof cwd) && strlen(cwd) + 1 + strlen(app_path) < sizeof whole) {
            snprintf(whole, sizeof whole, "%s/%s", cwd, app_path);
            app_path = whole;
        }
    }
    mac_file mf;
    if (!appledouble_read(app_path, &mf, err, errlen))
        return false;
    if (mf.rsrc_len == 0) {
        snprintf(err, errlen, "%s has no resource fork", app_path);
        mac_file_free(&mf);
        return false;
    }
    /* The app's folder stands in for the default volume until the File Manager exists. */
    snprintf(g_app_dir, sizeof g_app_dir, "%s", app_path);
    char *slash = strrchr(g_app_dir, '/');
    if (slash)
        *slash = 0;
    else
        strcpy(g_app_dir, ".");

    fm_init(g_app_dir);
    open_user_fonts();
    mactcp_install_resolver();
    macintalk_install_file();
    snprintf(g_app_path, sizeof g_app_path, "%s", app_path);
    g_app_creator = mac_file_creator(&mf);
    g_is_finder = mac_file_type(&mf) == fourcc("FNDR");

    /* The name the File Manager shows for the file, in MacRoman: a program
     * opens its own data fork by CurApName (StuffIt InstallerMaker's
     * installers read their archive so), and the host's UTF-8 name, with a
     * "ƒ" in it, is not found. */
    if (mf.name[0]) {
        pstr_from_c(LM_CurApName, mf.name);
        if (rd8(LM_CurApName) > 31)
            wr8(LM_CurApName, 31);
    } else {
        uint8_t pname[32];
        fm_mac_name(app_path, pname);
        gput(LM_CurApName, pname, (uint32_t)pname[0] + 1);
    }

    afterdark_apply_settings(app_path, mac_file_type(&mf), &mf.rsrc, &mf.rsrc_len); /* a module's kept settings */
    int16_t rn = rm_open_host_file(app_path, mf.rsrc, (uint32_t)mf.rsrc_len, true);
    mac_file_free(&mf);
    if (rn < 0) {
        snprintf(err, errlen, "cannot open the application's resource fork");
        return false;
    }
    wr16(LM_CurApRefNum, (uint16_t)rn);
    if (g_is_finder)
        finder_system_folder(app_path); /* the Finder in the System Folder, as it checks */
    else
        finder_system_file(); /* the System file in it, as installers look for it */

    /* SIZE -1 (user-modified) takes precedence over SIZE 0. */
    gaddr size = tb_Get1Resource((int32_t)fourcc("SIZE"), -1);
    if (!size)
        size = tb_Get1Resource((int32_t)fourcc("SIZE"), 0);
    g_app_size_flags = size && rd32(size) ? rd16(rd32(size)) : 0;
    /* Its preferred partition, less the stack (seg_launch takes off the
     * A5 world too): the heap MaxApplZone makes. */
    uint32_t partition = size && rd32(size) && tb_GetHandleSize(size) >= 6 ? rd32(rd32(size) + 2) : 0;
    uint32_t stack = rd32(LM_DefltStack);
    mm_set_appl_heap_size(partition > stack ? partition - stack : 0);
    build_app_parms();

    /* An After Dark module: the screen saver's host stands in, with an A5
     * world and stack where an application's are (modules ask StackSpace,
     * which counts from ApplLimit: Zooma Zooma wants room for its
     * recursion). */
    if (afterdark_is_module_file()) {
        /* One with PowerPC code ran on a Power Mac, whose Gestalt it asks
         * before calling it (Twist PPC, Quantum Vichyssoise); After Dark
         * itself was 68k there too. */
        if (prefer_ppc && afterdark_has_powerpc(app_path))
            gestalt_powerpc();
        gaddr top = g_mem_24bit ? GA_A5WORLD_TOP_24 : GA_A5WORLD_TOP;
        gaddr a5 = (top - 64) & ~3u, base = a5 - 1024;
        gmemset(base, 0, top - base);
        wr32(LM_CurrentA5, a5);
        wr32(LM_CurStackBase, base);
        cpu.a[5] = a5;
        cpu.a[7] = base;
        g_ppc_mode = false;
        cfm_reset();
        startup_run_inits();
        cpu.pc = afterdark_module_entry();
        return true;
    }
    /* A cdev file has no program: the Control Panel's host stands in; a
     * file of desk accessories gets the desk accessory host (dahost.c). */
    bool cdev = startup_is_cdev_file();
    if (cdev || startup_is_da_file()) {
        gaddr stack = tb_NewPtr(65536, false, true);
        cpu.a[7] = stack + 65536 - 16;
        g_ppc_mode = false;
        cfm_reset();
        startup_run_inits();
        cpu.pc = cdev ? startup_cdev_entry() : startup_da_entry();
        return true;
    }

    /* PowerPC: an application with no 68k code, or any with a PowerPC
     * fragment when PowerPC is preferred. */
    g_ppc_mode = false;
    bool prefer_ppc_now = prefer_ppc;
    bool has_68k = tb_Get1Resource((int32_t)fourcc("CODE"), 0) != 0;
    /* A fat application whose PowerPC fragment isn't there to load
     * (RoboWar 4.1.2's data fork is BinHex text, not PEF) runs its 68k
     * code, as on a 68k Mac. */
    if (has_68k && prefer_ppc && cfm_has_ppc() && !cfm_app_fragment_loadable(app_path)) {
        LOGF(LOG_SEG, "launch: the PowerPC fragment is not a container; running the 68k code\n");
        prefer_ppc_now = false;
    }
    /* PowerPC code runs only with 32-bit addressing. */
    if (g_mem_24bit && cfm_has_ppc()) {
        if (!has_68k) {
            snprintf(err, errlen, "a PowerPC application needs 32-bit addressing");
            return false;
        }
        prefer_ppc_now = false;
    }
    if (cfm_has_ppc() && (!has_68k || prefer_ppc_now)) {
        start_jit(app_path);
        return cfm_launch(app_path, err, errlen);
    }
    /* A CFM-68K application: its process is a classic one's, and its
     * fragment is prepared and run by the CFM-68K runtime (cfm68k.c) in
     * place of its CODE resources' launcher.  A fat one has it too, run
     * when 68k code is wanted (--68k). */
    bool cfm68k_app = cfm_has_m68k_only() || (!prefer_ppc_now && cfm68k_has_app_fragment());
    /* An installer is told it runs on a PowerPC Mac, as a 68k installer
     * was on a Power Mac, with what a PowerPC program sees (Mac OS 8.1,
     * Open Transport, the Code Fragment Manager), so a fat one installs the
     * PowerPC build, which runs here: Internet Explorer 4.01's otherwise
     * installs its CFM-68K build, which doesn't, and wants Open Transport
     * for the PowerPC one.  Other 68k programs keep seeing a Quadra. */
    char name[32];
    snprintf(name, sizeof name, "%.*s", rd8(LM_CurApName), (const char *)gptr(LM_CurApName + 1));
    if (is_installer(name, g_app_creator, app_path) || power_mac_68k)
        gestalt_powerpc();
    cfm_reset();
    uint32_t a5;
    start_jit(app_path);
    uint32_t entry = seg_launch(rn, &a5, err, errlen);
    if (!entry)
        return false;
    if (cfm68k_app && !(entry = cfm68k_launch(app_path, a5, err, errlen)))
        return false;
    startup_run_inits(); /* the INITs asked for, before the program's first instruction */
    cpu.pc = entry;
    /* A document converter given documents: Easy Open converted them as
     * the Finder opened them with it, and the converter didn't run (on its
     * own it only says Easy Open must be there).  The conversion is the
     * run's, so its dialogs take the run's keys. */
    if (g_app_creator == fourcc("tran") && nlaunch_docs && !g_is_finder) {
        snprintf(converter_path, sizeof converter_path, "%s", app_path);
        cpu.pc = native_register(run_converter, "Easy Open's document converter", 0);
    }
    return true;
}

/* The machine's clock.  With a host attached it is the wall clock; in a
 * headless run nobody is watching, so it follows the instructions executed
 * (100 ns each, a 10 MIPS machine) and runs are fast and repeatable.
 * Delay moves it forward either way. */
bool events_host_attached(void);

BB_HOST static bool realtime; /* the run's choice, kept when a snapshot is put back */
void machine_set_realtime(bool on) { realtime = on; }
bool machine_wall_clock(void) { return events_host_attached() || realtime; }

void ev_idle_sleep(uint64_t ns);
void ev_wake(void);

/* What interrupt-time work must be done every few milliseconds while the
 * program waits: sound refilled, speech spoken, completions and deferred
 * tasks run, a network's, serial port's or MIDI port's traffic served, a
 * VIA timer's interrupts.  With none of it, the machine's thread may sleep
 * to the next tick or Time Manager task. */
bool machine_service_soon(void)
{
    return sound_active() || speech_waiting() || time_io_pending() || hw_in_flight() || appletalk_in_flight() ||
           opentransport_in_flight() || ot_tasks_in_flight() || mactcp_in_flight() || serial_in_flight() ||
           cm_in_flight() || ppc_toolbox_in_flight() || os9svc_in_flight() || midi_in_flight() ||
           qt_callbacks_in_flight();
}

/* What the machine's thread sleeping must wake for: a Time Manager task's
 * time, the next tick while VBL tasks are installed, every few ms while
 * there is interrupt-time work to keep up with (machine_service_soon).  An
 * open sound channel with nothing to play, or a task far off, no longer
 * wakes it every 5 ms. */
uint64_t machine_work_due_in(uint64_t ns)
{
    enum { SOON_NS = 4000000, LEAST_NS = 1000000 };
    uint64_t in = ns, now = machine_time_ns();
    if (in > SOON_NS && machine_service_soon())
        in = SOON_NS;
    uint64_t due = time_next_due();
    if (due && (due > now ? due - now : 0) < in)
        in = due > now ? due - now : 0;
    if (time_vbl_tasks()) {
        uint64_t tick = (now * 60 / 1000000000u + 1) * 1000000000u / 60 + 1;
        if (tick - now < in)
            in = tick - now;
    }
    return in < LEAST_NS && ns > LEAST_NS ? LEAST_NS : in;
}

/* The machine's thread waits up to ns of real time, or until input comes
 * (or over says the wait is over), waking when interrupt-time work is due
 * to do it.  The time it waited.  The input is any (a key, a click, the
 * mouse moved: serial ev_input_serial), or with presses only a key or a
 * button (ev_press_serial). */
static uint64_t wall_wait_for(uint64_t ns, bool (*over)(void), uint32_t (*serial)(void))
{
    uint64_t start = now_ns(), now = start;
    while (now - start < ns && !cpu.halted && !(over && over())) {
        uint64_t left = machine_work_due_in(ns - (now - start));
        if (over && left > 4000000)
            left = 4000000;
        uint32_t input = serial();
        ev_idle_sleep(left);
        machine_advance_ticks();
        time_pump();
        now = now_ns();
        if (serial() != input)
            break;
    }
    return now - start;
}

static uint64_t wall_wait(uint64_t ns, bool (*over)(void)) { return wall_wait_for(ns, over, ev_input_serial); }

/* Frame pacing's wait for the next refresh (pace.c), as the throttle's,
 * but over at a key or a click only: a game steered by the mouse
 * (Pararena 1.3) is moved all the time, and with every move ending the
 * wait it went as fast as it could draw, several times its speed; the
 * frame after the wait reads where the mouse is now anyway. */
uint64_t machine_pace_wait(uint64_t ns) { return wall_wait_for(ns, NULL, ev_press_serial); }

/* ... or, while the display's refreshes drive it (present_live), until
 * refresh seq has read the screen.  Never longer than two of the wall
 * clock's refreshes, and over at once if the refreshes stop (the window
 * hidden, the display asleep): pacing then goes by the wall clock. */
BB_HOST static uint64_t vsync_wanted;
static bool vsync_over(void) { return present_read_done(vsync_wanted) || !present_live(); }
uint64_t machine_pace_wait_vsync(uint64_t seq)
{
    vsync_wanted = seq;
    uint64_t start = now_ns(), limit = 2000000000u / 60;
    uint64_t now = start;
    while (now - start < limit && !cpu.halted && !vsync_over()) {
        uint64_t left = machine_work_due_in(limit - (now - start));
        if (left > 1000000)
            left = 1000000; /* a wake-up missed costs no more */
        uint32_t input = ev_press_serial(); /* a key or a click, as machine_pace_wait */
        ev_idle_sleep(left);
        machine_advance_ticks();
        time_pump();
        now = now_ns();
        if (ev_press_serial() != input)
            break;
    }
    return now - start;
}

uint64_t present_machine_progress(void) { return cpu.icount + g_ppc.icount; }

/* A headless --realtime run waits on the wall clock where a window's run
 * would (WaitNextEvent's sleep, GetNextEvent's tick, a Toolbox loop's), so
 * that it uses the host as a window does.  The time waited, 0 otherwise. */
uint64_t machine_realtime_wait(uint64_t ns)
{
    if (!realtime || events_host_attached() || drain_wanted())
        return 0;
    return wall_wait(ns, NULL);
}

/* How much of the host the machine may use while its windows aren't
 * seen (machine_set_host_visibility): in front, all of it; shown behind
 * another application's windows, half; with none of them shown
 * (minimized, hidden, covered), a tenth.  The clock goes on, so a program
 * timed by it keeps its time, drawing fewer frames; interrupt-time work
 * (sound, the Time Manager, the network) goes on between.
 * BLUEBOX_THROTTLE=0 turns it off. */
enum { THROTTLE_PERIOD_NS = 1000000000u / 60 };
static const unsigned throttle_duty[3] = { 100, 50, 10 }; /* percent of a period */
BB_HOST static _Atomic int host_visibility;
BB_HOST static int throttled_at;
BB_HOST static uint64_t throttle_period, throttle_cpu0;
BB_HOST static uint64_t throttle_used, throttle_used_at; /* the period's use at the last look, and when */
BB_HOST static int throttle_enabled = -1; /* the run's environment */

void machine_set_host_visibility(int level)
{
    if (level < 0 || level > 2)
        level = 0;
    if (atomic_exchange(&host_visibility, level) > level)
        ev_wake(); /* seen again: the throttle's wait is over */
}

static bool shown_more(void) { return atomic_load(&host_visibility) < throttled_at; }

static uint64_t thread_cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

/* At a slice's end: once the machine has used its share of this period's
 * host time, it waits out the rest. */
static void throttle(void)
{
    int v = atomic_load(&host_visibility);
    if (throttle_enabled < 0) {
        const char *e = getenv("BLUEBOX_THROTTLE");
        throttle_enabled = !(e && e[0] == '0');
    }
    if (!v || !throttle_enabled || !events_host_attached() || drain_wanted()) {
        throttle_period = 0;
        return;
    }
    uint64_t now = now_ns();
    if (!throttle_period || now - throttle_period >= THROTTLE_PERIOD_NS) {
        throttle_period = throttle_used_at = now;
        throttle_cpu0 = thread_cpu_ns();
        throttle_used = 0;
        return;
    }
    /* The thread's time (dear to read, a hundred times the clock) is
     * looked at only once it may have used its share: it can't have used
     * more since the last look than the time since. */
    uint64_t share = (uint64_t)THROTTLE_PERIOD_NS * throttle_duty[v] / 100;
    if (throttle_used + (now - throttle_used_at) < share)
        return;
    throttle_used = thread_cpu_ns() - throttle_cpu0;
    throttle_used_at = now;
    if (throttle_used < share)
        return;
    throttled_at = v;
    wall_wait(throttle_period + THROTTLE_PERIOD_NS - now, shown_more);
    throttle_period = 0;
}

/* With accurate timing the 68k processor (PLAN M22) keeps a compact Mac's
 * time, a 68000's whatever model it is (a later one's instructions costed
 * as the nearest 68000 one's: the setting is a compact Mac's speed, and a
 * program run on the default 68040 with it ran at the host's): its
 * clocks at 7.8336 MHz, with about a quarter of the bus going to the
 * screen and the sound, as on a Plus or an SE, so it ran as a 6 MHz 68000
 * would.  Early games timed themselves by it (Down Hill Racer divides by
 * the ticks a frame takes).  What the instruction count moved on by
 * without running instructions (a wait for input passing,
 * machine_idle_for) is time at the usual rate.  Otherwise (fast, the
 * default) a 68000 keeps its instruction set but runs at the host's speed,
 * on the clock every other processor has.  Saved with a snapshot: the
 * clock and the slices go on as they were. */
static bool accurate_timing;
void machine_set_accurate_timing(bool on) { accurate_timing = on; }
bool machine_accurate_timing(void) { return accurate_timing; }
static bool timed_68k(void) { return accurate_timing && !g_ppc_mode; }
enum {
    QD_CALL_CYCLES = 4000, /* a drawing call's setup in ROM QuickDraw, about 0.7 ms */
    QD_PIXEL_CYCLES = 2,   /* a 1-bit pixel moved: 16 to a word, shifted and masked */
};
static uint64_t cycles_ns(uint64_t cycles) { return (uint64_t)((unsigned __int128)cycles * 4000000000u / (7833600u * 3)); }

uint64_t machine_time_ns(void)
{
    if (!events_host_attached() && !realtime) {
        if (timed_68k())
            return cycles_ns(cpu.cycles) + (cpu.icount - cpu.timed) * 100u + skipped_ns;
        return cpu.icount * 100u + skipped_ns;
    }
    return machine_unpaused_ns(now_ns()) - ticks_base_ns + skipped_ns;
}

void machine_skip_time(uint64_t ns) { skipped_ns += ns; }

/* A wait on the wall clock really takes its time: skipping the clock
 * instead would leave it ahead of the host's (a --realtime run's Delay, or
 * its sound played out).  A headless run's instruction count moves on as
 * if the program had run meanwhile, as for idle.c's sleeps, so that its
 * scripted input still comes and it meets its instruction limit. */
void machine_pass_time(uint64_t ns);

void machine_sleep_ns(uint64_t ns)
{
    screen_dirty_publish();
    struct timespec ts = { (time_t)(ns / 1000000000u), (long)(ns % 1000000000u) };
    nanosleep(&ts, NULL);
    if (!events_host_attached())
        machine_pass_time(ns);
}

/* QuickDraw's work takes time on the instruction clock as it did on a
 * Mac (10 ns a pixel, a 68040's fills): a trap counts as one instruction
 * however much it draws, and a program drawing until the tick changes
 * (Diamonds' title) otherwise drew a whole screen a few hundred thousand
 * times a tick and never got on.  The wall clock needs nothing. */
/* Headless, a program polling TickCount in a tight loop is waiting for
 * the next tick (Diamonds, between frames): after a few polls the time
 * to it passes at once, as the wait would on a Mac, rather than tens of
 * thousands of trips around the loop a tick. */
void machine_tick_polled(void)
{
    static uint64_t last;
    static int polls;
    if (events_host_attached() || realtime)
        return;
    uint64_t ic = cpu.icount;
    polls = ic - last < 200 ? polls + 1 : 0;
    last = ic;
    if (polls < 8)
        return;
    polls = 0;
    uint64_t now = machine_time_ns();
    uint64_t next = (now * 60 / 1000000000u + 1) * 1000000000u / 60 + 1;
    skipped_ns += next - now;
    machine_advance_ticks();
}

void machine_charge_pixels(uint64_t n)
{
    machine_charge_drawing(n, QD_CALL_CYCLES + n * QD_PIXEL_CYCLES);
}

void machine_charge_drawing(uint64_t pixels, uint64_t cycles)
{
    /* A 68000 drew with its own cycles, the ROM's QuickDraw setting up
     * each call (clipping, the shift and the masks) and then moving the
     * bits: a compact Mac spent most of a game's frame there (Glypha 3.0's
     * eleven blits a frame).  Counted in its cycles, the time is the same
     * headless and, paced by them, in a window. */
    if (timed_68k()) {
        cpu.cycles += cycles;
        return;
    }
    if (!events_host_attached() && !realtime)
        skipped_ns += pixels * 10u;
}

void machine_charge_work(uint64_t ns)
{
    if (!events_host_attached() && !realtime)
        skipped_ns += ns;
}

/* Bring the 60 Hz tick counter up to the machine's time. */
void machine_advance_ticks(void)
{
    screen_dirty_publish(); /* what the screen shows so far, to the presenters */
    drain_poll();
    machine_pause_point(); /* every wait in the Toolbox comes here */
    uint64_t ns = machine_time_ns();
    uint64_t ticks = ns * 60 / 1000000000u;
    if ((uint32_t)ticks > rd32(LM_Ticks))
        wr32(LM_Ticks, (uint32_t)ticks);
    /* Time, the seconds since 1904, which programs also read in place. */
    uint32_t secs = boot_time + (uint32_t)(ns / 1000000000u);
    if (secs > rd32(LM_Time))
        wr32(LM_Time, secs);
}

/* One of our System file's standard resources (Generators/sysres.py),
 * for the host: the generic icons of files without their own. */
const uint8_t *machine_system_resource(uint32_t type, int16_t id, uint32_t *len)
{
    for (unsigned i = 0; i < sysres_count; i++)
        if (sysres[i].type == type && sysres[i].id == id) {
            *len = sysres[i].len;
            return sysres[i].data;
        }
    *len = 0;
    return NULL;
}

/* The machine's clock goes on from ns in the mode it now has: a resumed
 * machine's clock was rebased by the instructions (no host had attached
 * yet), and a host attaching switches it to the wall clock (reattach.c). */
void machine_clock_continue(uint64_t ns)
{
    if (machine_wall_clock()) {
        ticks_base_ns = machine_unpaused_ns(now_ns()) + skipped_ns - ns;
    } else {
        uint64_t ran = timed_68k() ? cycles_ns(cpu.cycles) + (cpu.icount - cpu.timed) * 100u : cpu.icount * 100u;
        skipped_ns = ns > ran ? ns - ran : 0;
    }
}

/* A snapshot put back in another process (reattach.c): the machine's
 * clock goes on from saved_ns, the time it read when the snapshot was
 * taken, whatever this process's monotonic clock reads (it starts again at
 * every boot); Ticks, the Time Manager, sound and UpTime with it.  The
 * date catches up by the host's seconds since (away), or goes on as if
 * none had passed. */
void machine_resume_clock(uint64_t saved_ns, bool catch_up_date, int64_t away)
{
    machine_clock_continue(saved_ns);
    if (catch_up_date) {
        boot_time += (uint32_t)away;
        uint32_t secs = boot_time + (uint32_t)(machine_time_ns() / 1000000000u);
        wr32(LM_Time, secs);
    } else {
        osutil_clock_back((int64_t)away);
    }
}

/* The date by the machine's clock, as Time counts it; 0 before boot.  A
 * headless run's follows its instructions, so that a program reading the
 * date (or seeding its random numbers from it) reads the same each run,
 * however fast the host ran it. */
uint32_t machine_clock_date(void)
{
    return boot_time ? boot_time + (uint32_t)(machine_time_ns() / 1000000000u) : 0;
}

/* SetDateTime: Time from now on counts from secs. */
void machine_set_time(uint32_t secs)
{
    boot_time = secs - (uint32_t)(machine_time_ns() / 1000000000u);
    wr32(LM_Time, secs);
}

/* With the wall clock, a timed 68k runs no faster than its clocks allow:
 * ahead of them it waits.  A program idle in the host meanwhile (or behind
 * by more than a few ticks) starts the count again rather than racing to
 * catch up. */
static void pace_68000(void)
{
    static uint64_t wall0, cycles0;
    if (!timed_68k() || (!events_host_attached() && !realtime))
        return;
    uint64_t wall = now_ns() - wall0, run = cycles_ns(cpu.cycles - cycles0);
    if (!wall0 || run + 100000000u < wall || run > wall + 100000000u) {
        wall0 = now_ns();
        cycles0 = cpu.cycles;
        return;
    }
    if (run > wall + 1000000u) {
        struct timespec ts = { 0, (long)(run - wall) };
        nanosleep(&ts, NULL);
    }
}

/* BLUEBOX_REALTIME_AT=n: a headless run's clock follows the instructions
 * until n of them, then real time, as with --realtime (a game started by
 * scripted input on the instruction clock, then measured as it plays:
 * scripts/cpu-idle.sh). */
static void realtime_from_here(void)
{
    BB_HOST static uint64_t at; /* 0: not yet read; UINT64_MAX: none */
    if (!at) {
        const char *e = getenv("BLUEBOX_REALTIME_AT");
        at = e && *e ? strtoull(e, NULL, 0) : UINT64_MAX;
    }
    if (cpu.icount < at || realtime || events_host_attached())
        return;
    at = UINT64_MAX;
    uint64_t ns = machine_time_ns();
    realtime = true;
    machine_clock_continue(ns);
    printf("bluebox: the clock follows real time from %llu instructions\n", (unsigned long long)cpu.icount);
    fflush(stdout);
}

run_status machine_run(uint64_t max)
{
    /* Ticks and the VBL tasks move on between slices: a timed 68k processor's
     * are shorter, its instructions taking ten times as long, so that a
     * program timing a loop by Ticks sees them change within a tick. */
    const uint64_t slice = timed_68k() ? 2000 : 20000;
    uint64_t done = 0;
    cpu_set_cycles_counted(&cpu, timed_68k());
    screen_dirty_machine_thread();
    /* Ticks up to date before the first instruction: on the wall clock the
     * host's window took its time to open after the clock started, and a
     * program that read Ticks first thing (the GTK clock test's) read a
     * count most of a second old, which jumped at the first slice's end. */
    if (events_host_attached())
        machine_advance_ticks();
    while (!cpu.halted && done < max) {
        machine_pause_point(); /* suspended: no instructions, no time */
        /* Slices end at whole multiples of the instruction count, not a
         * slice from where this run began: a program resumed from its
         * snapshot (or run on after one, --then) has its interrupts at the
         * instructions they would have come at had it never stopped. */
        uint64_t edge = slice - cpu.icount % slice;
        uint64_t n = max - done < edge ? max - done : edge, ran = 0;
        /* A PowerPC program's call into 68k code at its own level, and its
         * return, switch processors within the slice (mixedmode.c). */
        do {
            if (g_ppc_mode && !mm_level_68k()) {
                /* The 68k CPU's count stays the machine's clock. */
                uint64_t r = ppc_run(&g_ppc, n - ran);
                cpu.icount += r;
                ran += r;
                if (g_ppc.halted && !cpu.halted)
                    cpu_halt(&cpu, "%s", g_ppc.halt_reason);
            } else {
                ran += cpu_run(&cpu, n - ran);
                pace_68000();
            }
        } while (mm_take_switch() && ran < n && !cpu.halted);
        done += ran;
        bool drained = drain_slice_point();
        if (drained) {
            /* A safe point (drain.c): a snapshot's at an idle call, or
             * Suspend's. */
            if (drain_exits() && !drain_between())
                return RUN_DRAINED;
            if (!drain_exits())
                machine_pause_point();
        }
        realtime_from_here();
        idle_slice();
        throttle();
        machine_advance_ticks();
        events_script_pump(cpu.icount);
        events_sync_lowmem();
        time_pump();
        thread_preempt_point(false); /* the application's thread: a preemptive one's turn */
        if (!events_host_attached())
            walker_slice(cpu.icount);
        /* A snapshot's at the slice boundary: taken once the slice's own
         * end is done (its ticks, input and interrupt-time work), as a
         * resumed machine starts with the next slice, which the one that
         * never stopped went on to. */
        if (drained && drain_exits())
            return RUN_DRAINED;
        if (cpu.stopped)
            break;
    }
    machine_screen_publish();
    return cpu.halted ? RUN_HALTED : RUN_LIMIT;
}

void machine_native_slice(void)
{
    if (cpu.halted || !events_host_attached())
        return;
    machine_advance_ticks(); /* the screen published, the pause point */
    events_sync_lowmem();
    time_pump();
}

const char *machine_halt_reason(void) { return cpu.halt_reason; }

bool machine_halted(void) { return cpu.halted; }
uint64_t machine_instruction_count(void) { return cpu.icount; }
uint32_t machine_pc(void) { return g_ppc_mode && !mm_level_68k() ? g_ppc.pc : cpu.pc; }

static void trace_cpu(cpu68k *c)
{
    char buf[64];
    cpu_disasm(c->pc, buf, sizeof buf);
    log_printf("%08X  %-16s d0=%08X d1=%08X a0=%08X a1=%08X a2=%08X a3=%08X a4=%08X a7=%08X sr=%04X\n", c->pc, buf,
               c->d[0], c->d[1], c->a[0], c->a[1], c->a[2], c->a[3], c->a[4], c->a[7], c->sr);
}

void machine_set_log(unsigned mask)
{
    g_log_mask = mask;
    cpu.trace = (mask & LOG_CPU) ? trace_cpu : hist ? trace_68k : NULL;
    macsbug_retrace();
}

unsigned machine_census(census_row *rows, unsigned max)
{
    unsigned n;
    const trap_count *tc = trap_census(&n);
    for (unsigned i = 0; i < n && i < max; i++) {
        const char *name = NULL;
        if (tc[i].selector >= 0) {
            for (unsigned j = 0; j < dispatch_sig_count; j++) {
                uint16_t t = dispatch_sigs[j].trap;
                bool same = (t & 0x0800) ? (tc[i].trap & 0x3FF) == (t & 0x3FF) && (tc[i].trap & 0x0800)
                                         : (tc[i].trap & 0xFF) == (t & 0xFF) && !(tc[i].trap & 0x0800);
                if (same && dispatch_sigs[j].selector == tc[i].selector) {
                    name = dispatch_sigs[j].name;
                    break;
                }
            }
        }
        rows[i] = (census_row){ tc[i].trap, tc[i].selector, name ? name : trap_name(tc[i].trap), tc[i].calls,
                                tc[i].implemented };
    }
    return n;
}

void machine_describe_cpu(char *buf, size_t len)
{
    snprintf(buf, len,
             "pc %08X  sr %04X  instructions %llu\n"
             "d0 %08X d1 %08X d2 %08X d3 %08X d4 %08X d5 %08X d6 %08X d7 %08X\n"
             "a0 %08X a1 %08X a2 %08X a3 %08X a4 %08X a5 %08X a6 %08X a7 %08X",
             cpu.pc, cpu.sr, (unsigned long long)cpu.icount, cpu.d[0], cpu.d[1], cpu.d[2], cpu.d[3], cpu.d[4],
             cpu.d[5], cpu.d[6], cpu.d[7], cpu.a[0], cpu.a[1], cpu.a[2], cpu.a[3], cpu.a[4], cpu.a[5], cpu.a[6],
             cpu.a[7]);
    if (g_ppc_mode) {
        size_t at = strlen(buf);
        at += (size_t)snprintf(buf + at, len - at, "\nPowerPC pc %08X lr %08X ctr %08X cr %08X", g_ppc.pc, g_ppc.lr,
                               g_ppc.ctr, g_ppc.cr);
        for (int i = 0; i < 32 && at < len; i++)
            at += (size_t)snprintf(buf + at, len - at, "%sr%-2d %08X", i % 8 ? " " : "\n", i, g_ppc.gpr[i]);
    }
}
