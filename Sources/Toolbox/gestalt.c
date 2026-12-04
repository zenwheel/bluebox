/*
 * Gestalt.  Values describe the machine we present; the environment profile
 * can override any selector (gestalt_set).
 */
#include "hw68k.h"
#include "m68k.h"
#include "ppc_bridge.h"
#include "r3d.h"
#include "tb_internal.h"
#include "trap.h"
#include "qt_vr.h"

#define MAX_GESTALT 128

typedef struct {
    uint32_t selector;
    uint32_t value;
    gaddr proc; /* guest selector function, if installed with NewGestalt */
} gestalt_entry;

static gestalt_entry table[MAX_GESTALT];
static unsigned count;
/* The run's own answers (--gestalt), kept over the PowerPC ones. */
static gestalt_entry overrides[16];
static unsigned noverrides;

void gestalt_set(uint32_t selector, uint32_t value)
{
    for (unsigned i = 0; i < count; i++) {
        if (table[i].selector == selector) {
            table[i].value = value;
            table[i].proc = 0;
            return;
        }
    }
    if (count < MAX_GESTALT)
        table[count++] = (gestalt_entry){ selector, value, 0 };
}

void gestalt_override(uint32_t selector, uint32_t value)
{
    gestalt_set(selector, value);
    if (selector == fourcc("sysv")) {
        wr16(LM_SysVersion, (uint16_t)value);
        system_vers_refresh();
    }
    for (unsigned i = 0; i < noverrides; i++)
        if (overrides[i].selector == selector) {
            overrides[i].value = value;
            return;
        }
    if (noverrides < sizeof overrides / sizeof overrides[0])
        overrides[noverrides++] = (gestalt_entry){ selector, value, 0 };
}

bool gestalt_exists(uint32_t selector)
{
    for (unsigned i = 0; i < count; i++)
        if (table[i].selector == selector)
            return true;
    return false;
}

void gestalt_delete(uint32_t selector)
{
    for (unsigned i = 0; i < count; i++)
        if (table[i].selector == selector) {
            table[i] = table[--count];
            return;
        }
}

/* A selector's fixed value (not one answered by a guest function). */
uint32_t gestalt_value(uint32_t selector, uint32_t fallback)
{
    for (unsigned i = 0; i < count; i++)
        if (table[i].selector == selector && !table[i].proc)
            return table[i].value;
    return fallback;
}

/* A classic Mac chosen by name (--machine): its numbers, and for those that
 * ran System 6 only what System 6.0.8's Gestalt knew (no Apple Events,
 * PPC Toolbox, Help Manager and the rest of System 7). */
static void gestalt_machine(const hw_profile *m)
{
    /* 'mach', 'proc', 'fpu ', 'mmu ' and 'addr' are gestalt_init's, from
     * machine.c, which has the machine and the processor it was given. */
    gestalt_set(fourcc("kbd "), (uint32_t)m->gestalt_kbd);
    gestalt_set(fourcc("rom "), m->rom_version);
    gestalt_set(fourcc("romv"), m->rom_version);
    gestalt_set(fourcc("sysv"), m->sys_version);
    gestalt_set(fourcc("scri"), m->sys_version);
    gestalt_set(fourcc("qd  "), m->color_qd ? 0x0100 : 0); /* Color QuickDraw, or the original */
    gestalt_set(fourcc("hdwr"), m->adb ? (m->via_sound ? 0x0091 : 0x009B) : 0x0091);
    if (m->sys_version >= 0x0700)
        return;
    static const char *const system7[] = {
        "evnt", "os  ", "ppc ", "edtn", "help", "alis", "fold", "fs  ", "stdf", "icon", "tmgr", "snd ", "qdgx", "pmgr",
        "teat", "drag", "cmnu", "pop!", "nmgr", "ttsc", "font", "appr", "apvr", "qtim", "cpnt", "thds", "sysa",
        "otan", "otvr", "qdrw", "rsrc", "scr#", "te  ", "scsi", "vm  ", "lram", "ram ", "rram", "blbx", "xlat", "dict",
        "tree", "cmtc", "cmta",
    };
    for (unsigned i = 0; i < sizeof system7 / sizeof system7[0]; i++)
        gestalt_delete(fourcc(system7[i]));
    gestalt_set(fourcc("ram "), rd32(LM_MemTop)); /* the RAM below the ROM */
}

void gestalt_init(void)
{
    count = 0;
    noverrides = 0;
    gestalt_set(fourcc("sysv"), 0x0710);      /* System 7.1 */
    gestalt_set(fourcc("thds"), 0x3);         /* the Thread Manager, with exact-match pools */
    gestalt_set(fourcc("sysa"), 1);           /* 68k architecture */
    /* The machine chosen, or the one standing for the processor
     * (machine.c): a Mac SE, II, IIci or Quadra 800. */
    gestalt_set(fourcc("mach"), (uint32_t)machine_gestalt_type());
    /* gestaltMachineIcon: the machine's icon family in the System file
     * (sysres.py's MACHINE_ICON), which About This Macintosh shows with
     * the machine's name ('STR#' -16395 by 'mach'). */
    gestalt_set(fourcc("micn"), (uint32_t)-16400);
    /* Open Transport for 68k programs, on the host's sockets: through the glue and the
     * Shared Library Manager (aslm.c, ot_68k.c; the same TCP/IP and AppleTalk
     * the PowerPC programs get) */
    gestalt_set(fourcc("otan"), 0x33 | (appletalk_enabled() ? 0x0C : 0));
    gestalt_set(fourcc("otvr"), 0x01208000);
    /* gestalt68000 1, gestalt68020 3, gestalt68030 4, gestalt68040 5; the
     * FPU (gestalt68881 1, gestalt68882 2, gestalt68040FPU 3) and MMU as
     * MMUType has them. */
    int model = machine_cpu_model(), fpu = machine_fpu_model();
    gestalt_set(fourcc("proc"), model == 68000 ? 1 : (uint32_t)(model - 68000) / 10 + 1);
    gestalt_set(fourcc("fpu "), fpu == 68881 ? 1 : fpu == 68882 ? 2 : fpu == 68040 ? 3 : 0);
    gestalt_set(fourcc("mmu "), (uint32_t)machine_mmu_type());
    gestalt_set(fourcc("qd  "), 0x0230);      /* gestalt32BitQD13: 32-Bit QuickDraw 1.3 */
    /* gestaltQuickdrawFeatures: colour, deep GWorlds, direct pixel maps,
     * grayish text-or. */
    gestalt_set(fourcc("qdrw"), 0x0F);
    /* gestaltAddressingModeAttr: 32-bit addressing, system zone and
     * capable; in 24-bit mode capable only (not on a 68000, or a machine
     * from System 6's days, whose ROM wasn't 32-bit clean). */
    gestalt_set(fourcc("addr"), !g_mem_24bit ? 0x7 : model == 68000 || hw_machine_chosen() ? 0 : 0x4);
    gestalt_set(fourcc("ram "), g_mem_report_cap);
    /* The memory installed, which Mac OS 9's About This Computer shows as
     * its Built-in Memory ('ram ' may be less there, of what the system
     * can use). */
    gestalt_set(fourcc("rram"), g_mem_report_cap);
    /* QuickTime 4.1.2, the last for 68k Macs: its importers and exporters,
     * graphics importers and exporters, wired sprites, tweens, effects,
     * streaming and QuickTime VR are there */
    gestalt_set(fourcc("qtim"), 0x04128000);
    gestalt_set(fourcc("qtst"), 0x04128000); /* QuickTime Streaming (QTStreamLib) */
    if (qt_vr_available()) {
        gestalt_set(fourcc("qtvr"), 0xF);    /* the API; objects, cylindrical and cubic panoramas */
        gestalt_set(fourcc("qtvv"), 0x03008000); /* QuickTime VR 3.0, QuickTime 4's */
    }
    gestalt_set(fourcc("cpnt"), 0x00030000); /* the Component Manager, as QuickTime 2.5 has it */
    /* ColorSync 2.5, the last for 68k Macs (colorsync.c): its calls on
     * _CMDispatch, with QuickDraw's high-level matching. */
    gestalt_set(fourcc("cmtc"), 0x0250);     /* gestaltColorMatchingVersion */
    gestalt_set(fourcc("cmta"), 0x1);        /* gestaltHighLevelMatching */
    gestalt_set(fourcc("lram"), g_mem_report_cap);
    gestalt_set(fourcc("vm  "), 0);
    gestalt_set(fourcc("rsrc"), 0x3);         /* Resource Manager: partial, has GetResourceSizeOnDisk */
    gestalt_set(fourcc("rom "), 0x077D);      /* ROM version */
    gestalt_set(fourcc("romv"), 0x077D);
    gestalt_set(fourcc("kbd "), 4);           /* Apple Extended Keyboard */
    /* gestaltOSAttr: growable system zone, LaunchApplication that can
     * return, full file specs, launch control, temporary memory (real and
     * tracked); no PPC Toolbox or debugger support.  Solitaire Till Dawn
     * took the old lone bit for an older System. */
    gestalt_set(fourcc("os  "), 0x7F);
    /* the Apple Event Manager present, with recording (Script Editor's Record
     * button: the runs record each other, as_record.c) and the Object
     * Support Library in the system */
    gestalt_set(fourcc("evnt"), 0x7);
    /* What else System 7.1 answered, for the managers we provide. */
    gestalt_set(fourcc("vers"), 1);           /* Gestalt itself */
    /* The trap tables' bases (gestaltOSTable, gestaltToolboxTable and
     * gestaltExtToolboxTable, the toolbox table's second 512): Cascade
     * Light's trap glue calls its traps' routines through them. */
    gestalt_set(fourcc("ostt"), OS_TRAP_TABLE);
    gestalt_set(fourcc("tbtt"), TB_TRAP_TABLE);
    gestalt_set(fourcc("xttt"), TB_TRAP_TABLE + 512 * 4);
    gestalt_set(fourcc("scri"), 0x0710);      /* Script Manager */
    gestalt_set(fourcc("scr#"), 1);           /* one script system: Roman */
    gestalt_set(fourcc("te  "), 5);           /* TextEdit (gestaltTE5) */
    gestalt_set(fourcc("hdwr"), 0x009B);      /* VIA1, VIA2, ASC, SCC, SCSI */
    gestalt_set(fourcc("scsi"), 0x3);         /* SCSI Manager 4.3, in ROM (scsi.c: no devices) */
    gestalt_set(fourcc("ppc "), 0x1000);      /* the PPC Toolbox, real-time sessions on this machine (ppctoolbox.c) */
    gestalt_set(fourcc("edtn"), 0x1);         /* Edition Manager present */
    gestalt_set(fourcc("help"), 0x1);         /* Help Manager present */
    gestalt_set(fourcc("alis"), 0x1);         /* Alias Manager present */
    gestalt_set(fourcc("fold"), 0x1);         /* Folder Manager (FindFolder) present */
    /* gestaltFSAttr: the FSSpec calls, and every _HFSDispatch selector
     * (gestaltFullExtFSDispatching), PBHGetVolParms among them.  Installer
     * VISE asks PBHGetVolParms for PBCatSearch only with that bit, and its
     * searching without CatSearch is a segment its installers leave out. */
    gestalt_set(fourcc("fs  "), 0x3);
    gestalt_set(fourcc("stdf"), 0x1);         /* Standard File 5.8 calls */
    /* The Icon Utilities, with Icon Services' 48-pixel icons, 32-bit
     * colour and 8-bit masks, and Icon Services itself (IconServicesLib). */
    gestalt_set(fourcc("icon"), 0x1F);
    gestalt_set(fourcc("tmgr"), 3);           /* extended Time Manager */
    /* Sound Manager 3: stereo, stereo mixing, the Sound I/O Manager, a
     * built-in sound input device (the host's microphone), playing while
     * recording, 16-bit sound I/O, stereo input, SndPlayDoubleBuffer,
     * several channels, 16-bit audio. */
    gestalt_set(fourcc("snd "), 0x1DFB);
    /* QuickDraw GX 1.1 (printing, shapes); not with a printer driver's own
     * code printing (print_own.c), as on a Mac without GX, so that programs
     * print through the Printing Manager and so through the driver. */
    if (!print_own_setting()) {
        gestalt_set(fourcc("qdgx"), 0x01100000); /* gestaltGXVersion */
        gestalt_set(fourcc("pmgr"), 0x01100000); /* gestaltGXPrintingMgrVersion */
    }
    gestalt_set(fourcc("teat"), 0x1);           /* gestaltTEAttr: TEGetHiliteRgn */
    /* The Translation Manager (Macintosh Easy Open, translation.c), with
     * GetPathFromTranslationDialog, giving translators their source and
     * destination hints the right way round (Easy Open 1.0's swapped them;
     * a translator such as PC Clipboard Translators swaps them back unless
     * gestaltTranslationMgrHintOrder says so); the Dictionary Manager and
     * the AVL trees (dictionary.c).  Programs ask before using them: the
     * YA-NewsWatcher family refuses to run without 'xlat'. */
    gestalt_set(fourcc("xlat"), 0xB); /* gestaltTranslationMgrExists, HintOrder, GetPathAPIAvail */
    gestalt_set(fourcc("dict"), 0x1);           /* gestaltDictionaryMgrPresent */
    gestalt_set(fourcc("tree"), 0x1);           /* gestaltAVLTreeAttr: present */
    gestalt_set(fourcc("drag"), 0x1);           /* gestaltDragMgrAttr: the Drag Manager */
    /* The Contextual Menu Manager: bit 0 (gestaltContextualMenuUnusedBit,
     * its "present" bit from Mac OS 8.0) and the trap.  Photoshop 6 sets
     * the tool for a click in a document only with bit 0 set. */
    gestalt_set(fourcc("cmnu"), 0x3);
    /* gestaltPopupPresent (the pop-up menu CDEF, 63) and
     * gestaltNotificationPresent, which System 7 has: AgendaMaker stops
     * with an error at launch without them. */
    gestalt_set(fourcc("pop!"), 0x1);
    gestalt_set(fourcc("nmgr"), 0x1);
    gestalt_set(fourcc("ttsc"), 0x1);           /* gestaltSpeechAttr: the Speech Manager */
    /* gestaltOutlineFonts: the Font Manager has the outline font calls
     * (FontDispatch), as every System 7 has; the text itself is drawn
     * from bitmap strikes. MacPerl's runtime takes it to mean System 7
     * and won't run without it. */
    gestalt_set(fourcc("font"), 0x1);
    /* The Appearance Manager for 68k programs too (as if the Appearance
     * extension were installed): programs ask before using its calls, and
     * draw their lists and controls in Platinum when it is there.  Version
     * 1.1, Mac OS 8.5's: programs take it to mean Mac OS 8.5 and its
     * libraries (Greg's Browser then calls Icon Services), and some require
     * it (sixtyforce). */
    gestalt_set(fourcc("appr"), 0x1);         /* gestaltAppearanceExists */
    gestalt_set(fourcc("apvr"), 0x0110);      /* gestaltAppearanceVersion */
    /* Blue Box itself, for software written for it: version 1.0 in the
     * high word; the host, macOS (bit 0) or Linux (bit 1).  Not Classic's
     * 'bbox', which says Mac OS X is underneath. */
#ifdef __APPLE__
    gestalt_set(fourcc("blbx"), 0x01000001);
#else
    gestalt_set(fourcc("blbx"), 0x01000002);
#endif
    if (hw_machine_chosen())
        gestalt_machine(hw_machine());
}

/* A PowerPC application: a PowerPC Mac's answers (a G4 or G3 with Mac OS
 * 9.2.2, the Code Fragment Manager, Mixed Mode, QuickTime's PowerPC
 * library).  9.2.2, the last classic system, whose additions are here
 * (the File Manager's FSRef calls, Multiprocessing Services 2.x, the Text
 * Encoding Converter, the Keychain, Find by Content, Navigation Services,
 * and CarbonLib 1.6 below) over 8.5 and 8.6's managers (the Window, Menu,
 * Control and Dialog Managers, Appearance 1.1, Icon Services, ATSUI 1.1):
 * programs of the time refuse an older system (Illustrator 9 and
 * Photoshop 6 want 8.5, FontBook 3.9, icnsConverter, ID3X and
 * ProjectPlanner want 9 or 9.1). */
void gestalt_powerpc(void)
{
    cfm_install_68k_trap(); /* and its 68k code has the Code Fragment Manager's trap */
    gestalt_set(fourcc("sysa"), 2);      /* gestaltPowerPC */
    gestalt_set(fourcc("sysv"), 0x0922);
    wr16(LM_SysVersion, 0x0922);         /* SysEnvirons reads it */
    /* gestaltFSAttr with gestaltHasHFSPlusAPIs: Mac OS 9's FSRef, fork and
     * catalog calls (hfsplus.c). */
    gestalt_set(fourcc("fs  "), 0x1003);
    /* What Mac OS 8.5 and 8.6 answer for their managers.  The 'menu' and
     * 'wind' values are masks (Universal Interfaces 3.2's mistake, kept):
     * the 8.5 Menu Manager; the 8.5 Window Manager, whose floating window
     * calls work (carbon_wm.c). */
    gestalt_set(fourcc("menu"), 0x1);    /* gestaltMenuMgrPresent */
    gestalt_set(fourcc("wind"), 0x5);    /* gestaltWindowMgrPresent, gestaltHasFloatingWindows */
    gestalt_set(fourcc("cntl"), 0x1);    /* gestaltControlMgrPresent */
    gestalt_set(fourcc("dlog"), 0x1);    /* gestaltDialogMgrPresent */
    /* The Drag Manager with its PowerPC DragLib: floating windows, drag
     * images and drags from a floating window (Thoth asks for 1.1). */
    gestalt_set(fourcc("drag"), 0x1F);
    gestalt_set(fourcc("xlat"), 0xF);    /* and the Translation Manager's PowerPC library */
    /* QuickDraw Text as 8.5 rebuilt it (FetchFontInfo, QDTextBounds, the
     * anti-aliasing switch); no feature bits, the text being drawn from
     * the fonts' bitmaps. */
    gestalt_set(fourcc("qdtx"), 0x0100); /* gestaltAllegroQDText */
    gestalt_set(fourcc("qdtf"), 0);
    /* ATSUI 1.1, 8.6's (carbon_atsui.c): its tracking, memory, fallback,
     * glyph bounds, line control and layout copy and cache calls. */
    gestalt_set(fourcc("uisv"), 2u << 16); /* gestaltATSUUpdate1 */
    gestalt_set(fourcc("uisf"), 0x1);
    /* The Text Services Manager 1.5 with TSMTE built in (tsm.c,
     * carbonrest_misc.c), and TSMTE as System 8.2 numbered it. */
    gestalt_set(fourcc("tsmv"), 0x0150);
    gestalt_set(fourcc("tsma"), 0x3);    /* gestaltTSMDisplayMgrAwareBit, gestaltTSMdoesTSMTEBit */
    gestalt_set(fourcc("tmTE"), 0x1);    /* gestaltTSMTEPresent */
    gestalt_set(fourcc("tmTV"), 0x0152); /* gestaltTSMTE152 */
    gestalt_set(fourcc("fbcv"), 0x0011); /* Find by Content (carbonrest_fbc.c), gestaltFBCCurrentVersion */
    /* ColorSync 2.6.1, 8.6's, with its PowerPC library (colorsync.c):
     * gestaltHighLevelMatching, gestaltColorMatchingLibLoaded. */
    gestalt_set(fourcc("cmtc"), 0x0261);
    gestalt_set(fourcc("cmta"), 0x3);
    gestalt_set(fourcc("qtrs"), 0x1);    /* gestaltPPCQuickTimeLibPresent */
    gestalt_set(fourcc("dplv"), 0x00020000); /* the Display Manager, 2.0 */
    gestalt_set(fourcc("dply"), 0x1);    /* gestaltDisplayMgrPresent */
    gestalt_set(fourcc("thds"), 0x7);    /* and gestaltThreadsLibraryPresent */
    /* Open Transport with TCP/IP over the host's sockets (opentransport.c),
     * and AppleTalk on our stack when it's on (ot_appletalk.c) */
    gestalt_set(fourcc("otan"), 0x33 | (appletalk_enabled() ? 0x0C : 0)); /* present and loaded; TCP, AppleTalk */
    gestalt_set(fourcc("otvr"), 0x01208000); /* 1.2 */
    /* The processor (machine_set_powerpc): a G4, an MPC7400, whose
     * family is the G4's too (gestaltCPUG4), or a G3 (gestaltCPU750); and
     * gestaltPowerPCProcessorFeatures as those had them: fres, frsqrte and
     * fsel (bit 0) and stfiwx (1), and on a G4 dcba (3), the vector
     * instructions (4) and the data stream touches (5).  Neither has
     * fsqrt in hardware (2), though Blue Box runs it. */
    uint32_t cpu = ppc_altivec ? 0x010C : 0x0108;
    gestalt_set(fourcc("cput"), cpu);
    gestalt_set(fourcc("cpuf"), cpu);
    gestalt_set(fourcc("ppcf"), ppc_altivec ? 0x3B : 0x03);
    gestalt_set(fourcc("cfrg"), 0x1);    /* gestaltCFMPresent */
    /* gestaltTeleMgrAttr: the Telephone Manager and its PowerPC library,
     * with TELNewWithResult (telephone.c), and no telephone tools. */
    gestalt_set(fourcc("tele"), 0x43);
    gestalt_set(fourcc("mixd"), 0x1);    /* gestaltPowerPCAware */
    /* CarbonLib 1.6 (gestaltCarbonVersion), the last for Mac OS 9: every
     * call of its interfaces (carbon_*.c, carbonrest*.c, carbon16.c) but
     * Mac OS X's own and the obsolete QuickTime music ones. */
    gestalt_set(fourcc("cbon"), 0x0160);
    gestalt_set(fourcc("fpu "), 0);
    /* 256 MB of RAM, as a G4 of 1999 had (the Memory Manager still
     * reports at most 128 MB free).  Photoshop 6 compares its 128 MB
     * partition with the RAM less the system's and warned it was larger
     * than the memory there was. */
    gestalt_set(fourcc("ram "), 1u << 28);
    gestalt_set(fourcc("rram"), 1u << 28);
    gestalt_set(fourcc("lram"), 1u << 28);
    /* QuickDraw 3D 1.6 and its Viewer, where the host can render them
     * (q3_*.c, r3d.h). */
    if (r3d_available()) {
        gestalt_set(fourcc("qd3d"), 0x1);        /* gestaltQD3DAvailable */
        gestalt_set(fourcc("q3v "), 0x01608000); /* gestaltQD3DVersion: 1.6 */
        gestalt_set(fourcc("q3vc"), 0x1);        /* gestaltQD3DViewerAvailable */
    }
    for (unsigned i = 0; i < noverrides; i++)
        gestalt_override(overrides[i].selector, overrides[i].value);
    system_vers_refresh();
}

static int16_t gestalt_lookup(int32_t selector, uint32_t *responsep)
{
    for (unsigned i = 0; i < count; i++) {
        if (table[i].selector == (uint32_t)selector) {
            if (table[i].proc) {
                /* FUNCTION selFunc(selector: OSType; VAR response: LONGINT): OSErr */
                cpu68k *c = g_cpu;
                gaddr resp = tb_NewPtr(4, false, true);
                gaddr sp0 = c->a[7];
                cpu_push16(c, 0);
                cpu_push32(c, (uint32_t)selector);
                cpu_push32(c, resp);
                guest_call(table[i].proc);
                int16_t err = (int16_t)guest_result(sp0, 2);
                *responsep = rd32(resp);
                tb_DisposePtr(resp);
                return err;
            }
            *responsep = table[i].value;
            return noErr;
        }
    }
    /* One another run sharing its system heap published (sharedheap.c). */
    uint32_t value;
    bool proc;
    if (sharedheap_gestalt((uint32_t)selector, &value, &proc)) {
        if (!proc) {
            *responsep = value;
            return noErr;
        }
        cpu68k *c = g_cpu;
        gaddr resp = tb_NewPtr(4, false, true);
        gaddr sp0 = c->a[7];
        cpu_push16(c, 0);
        cpu_push32(c, (uint32_t)selector);
        cpu_push32(c, resp);
        guest_call(value);
        int16_t err = (int16_t)guest_result(sp0, 2);
        *responsep = rd32(resp);
        tb_DisposePtr(resp);
        return err;
    }
    /* One another run registered (machine_ae_publish_gestalt). */
    if (machine_ae_other_gestalt((uint32_t)selector, &value)) {
        *responsep = value;
        return noErr;
    }
    *responsep = 0;
    return gestaltUnknownErr;
}

/* Open Transport's selectors asked from 68k code (the trap, as the glue linked
 * into 68k programs and the 68k code in PowerPC ones asks): the glue goes on
 * to find the Shared Library Manager through the Expand Memory record, which
 * aslm.c made at startup (made again here if a program cleared it). */
static bool asked_by_68k_code(uint32_t selector)
{
    if (selector != fourcc("otan") && selector != fourcc("otvr"))
        return false;
    if (!g_cpu || (rd16(g_cpu->op_pc) & 0xFEFF) != 0xA0AD) /* not from the trap */
        return false;
    return !ppc_trap_word_at(g_cpu->op_pc);
}

int16_t tb_Gestalt(int32_t selector, uint32_t *responsep)
{
    int16_t err = gestalt_lookup(selector, responsep);
    if (!err && asked_by_68k_code((uint32_t)selector))
        ot_68k_prepare();
    if (g_log_mask & LOG_TRAPS) {
        char tc[5];
        log_printf("  Gestalt '%s' -> %d, %08X\n", fourcc_str((uint32_t)selector, tc), err, *responsep);
    }
    return err;
}

int16_t tb_NewGestalt(int32_t selector, gaddr selFunc)
{
    for (unsigned i = 0; i < count; i++)
        if (table[i].selector == (uint32_t)selector)
            return -5552; /* gestaltDupSelectorErr */
    if (count >= MAX_GESTALT)
        return memFullErr;
    table[count++] = (gestalt_entry){ (uint32_t)selector, 0, selFunc };
    sharedheap_publish_gestalt((uint32_t)selector, selFunc, true);
    return noErr;
}

/* Mac OS 7.5's values (_GestaltValueDispatch, and InterfaceLib's): a
 * selector answered with a value rather than a function.  New fails on one
 * that exists, Replace and Delete on one that doesn't, Set does either. */
static void log_value(const char *call, int32_t selector, int32_t value)
{
    if (g_log_mask & LOG_TRAPS) {
        char tc[5];
        log_printf("  %s '%s' %08X\n", call, fourcc_str((uint32_t)selector, tc), (uint32_t)value);
    }
}

/* A value a program registers is told to the other runs (each program its
 * own run, where a Mac had one Gestalt table), unless it may be an address
 * in this run's memory, from the system heap to the top of RAM, which
 * would mean nothing in another's (Mac OS 8's Finder registers its
 * attributes in 'fndr', which Find File asks for, and a pointer in
 * 'hcsl'). */
static void tell_others(uint32_t selector, uint32_t value)
{
    bool address = value >= rd32(LM_SysZone) && value < rd32(LM_MemTop);
    machine_ae_publish_gestalt(selector, value, address);
}

int16_t tb_NewGestaltValue(int32_t selector, int32_t newValue)
{
    log_value("NewGestaltValue", selector, newValue);
    if (gestalt_exists((uint32_t)selector))
        return -5552; /* gestaltDupSelectorErr */
    if (count >= MAX_GESTALT)
        return memFullErr;
    gestalt_set((uint32_t)selector, (uint32_t)newValue);
    sharedheap_publish_gestalt((uint32_t)selector, (uint32_t)newValue, false);
    tell_others((uint32_t)selector, (uint32_t)newValue);
    return noErr;
}

int16_t tb_ReplaceGestaltValue(int32_t selector, int32_t replacementValue)
{
    log_value("ReplaceGestaltValue", selector, replacementValue);
    if (!gestalt_exists((uint32_t)selector))
        return -5551; /* gestaltUndefSelectorErr */
    gestalt_set((uint32_t)selector, (uint32_t)replacementValue);
    sharedheap_publish_gestalt((uint32_t)selector, (uint32_t)replacementValue, false);
    tell_others((uint32_t)selector, (uint32_t)replacementValue);
    return noErr;
}

int16_t tb_SetGestaltValue(int32_t selector, int32_t newValue)
{
    log_value("SetGestaltValue", selector, newValue);
    if (!gestalt_exists((uint32_t)selector) && count >= MAX_GESTALT)
        return memFullErr;
    gestalt_set((uint32_t)selector, (uint32_t)newValue);
    sharedheap_publish_gestalt((uint32_t)selector, (uint32_t)newValue, false);
    tell_others((uint32_t)selector, (uint32_t)newValue);
    return noErr;
}

int16_t tb_DeleteGestaltValue(int32_t selector)
{
    if (!gestalt_exists((uint32_t)selector))
        return -5551; /* gestaltUndefSelectorErr */
    gestalt_delete((uint32_t)selector);
    machine_ae_publish_gestalt((uint32_t)selector, 0, true);
    return noErr;
}

int16_t tb_ReplaceGestalt(int32_t selector, gaddr selFunc, uint32_t *oldSelFuncp)
{
    for (unsigned i = 0; i < count; i++) {
        if (table[i].selector == (uint32_t)selector) {
            *oldSelFuncp = table[i].proc;
            table[i].proc = selFunc;
            sharedheap_publish_gestalt((uint32_t)selector, selFunc, true);
            return noErr;
        }
    }
    *oldSelFuncp = 0;
    return gestaltUnknownErr;
}
