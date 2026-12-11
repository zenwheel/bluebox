/*
 * The chosen printer driver's own code.
 *
 * With the print-driver setting "own" and a printer driver file chosen in
 * the Chooser (the printer "driver:NAME", NAME a file in the System Folder
 * or its Extensions, or a serial printer whose driver is there by its
 * name: Apple's StyleWriter for "stylewriter:PORT", its port in SPPrint),
 * the Printing Manager is the System's rather than
 * Blue Box's: each call runs the driver file's code, as the _PrGlue trap
 * (and Inside Macintosh II's PrLink glue before it) ran it.
 *
 * - The document loop (PrOpenDoc, PrCloseDoc, PrOpenPage, PrClosePage) is
 *   the 'PDEF' the print record's bJDocLoop names (0 draft, 1 spool, ...);
 *   PrOpenDoc keeps that number in PrintVars ($946's low two bits) for the
 *   others.  The dialogs and PrintDefault ... PrJobMerge are 'PDEF' 4,
 *   PrPicFile 5, PrGeneral 7.  Each is called at the offset the
 *   selector's low byte gives (its top bit: unlocked afterwards), the
 *   arguments on the stack as for the trap.  A 'PDEF' not found in the
 *   resource chain is looked for in the printer's resource file,
 *   reopened if PrClose closed it; none is resNotFound.
 * - .Print, unit 2, is the file's DRVR -8192 (".XPrint", as the System's
 *   .Print shell passed every call on to it), so that the driver's own
 *   Open, Control and Status run with the device control entry programs
 *   find through PrDrvrDCE; PrCtlCall is a Control call to it.
 * - PrOpen opens that driver and the resource file STR -8192 names (its
 *   refnum in PrintVars at $952, -1 when none); PrClose closes the file
 *   through _CloseResFile, so that a driver's patch of it runs.
 *
 * The driver keeps its own state in PrintVars ($948, $94C) and its own
 * blocks, set up by its 'PDEF's.  QuickDraw GX printing is not offered
 * then (gestalt.c), so that programs that would print through it print
 * through the Printing Manager, as on a Mac without GX.
 */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "chooser.h"
#include "lw.h"
#include "tb_internal.h"
#include "trap.h"

enum { PrFlags = 0x946, PrRefNum = 0x952 }; /* PrintVars: the document loop (low two bits), the printer's file */
enum { PRINT_REFNUM = -3, PB_SIZE = 80 };

int16_t rm_open_path(const char *path, int8_t perm); /* rsrcmgr.c */

static bool own_setting; /* print-driver own */
static bool installed;   /* unit 2 is the driver's .XPrint */
static gaddr xprint;     /* its DRVR, a copy of the resource */

void machine_set_print_driver(bool own) { own_setting = own; }
bool print_own_setting(void) { return own_setting; }
bool print_own_installed(void) { return installed; }

/* The chosen driver's file, when its own code is to run: a Chooser
 * extension's (driver:NAME), or the file of the serial printer's name
 * ("StyleWriter" for stylewriter:PORT, as STR -8192 names it). */
static bool driver_path(char *out, size_t size)
{
    const char *sys = fm_system_folder_host(), *spec = g_chooser.printer;
    char name[256];
    if (!own_setting || !sys)
        return false;
    if (!strncmp(spec, "driver:", 7) && spec[7])
        snprintf(name, sizeof name, "%s", spec + 7);
    else if (imagewriter_port(spec) >= 0)
        chooser_driver_name(name, sizeof name); /* (ASCII) */
    else
        return false;
    static const char *const in[] = { "/Extensions", "" };
    for (int k = 0; k < 2; k++) {
        snprintf(out, size, "%s%s/%s", sys, in[k], name);
        if (fm_host_exists(out))
            return true;
    }
    return false;
}

bool print_own(void)
{
    char path[PATH_MAX];
    return driver_path(path, sizeof path);
}

void print_own_reset(void)
{
    installed = false;
    xprint = 0;
    wr16(PrRefNum, 0xFFFF);
}

static void set_error(int16_t e) { wr16(LM_PrintErr, (uint16_t)e); }

/* The printer's resource file: PrintVars' while it is open, else opened. */
static int16_t printer_file(void)
{
    int16_t rn = (int16_t)rd16(PrRefNum);
    if (rn > 0) {
        int16_t cur = tb_CurResFile();
        tb_UseResFile(rn);
        bool open = rd16(LM_ResErr) == noErr;
        tb_UseResFile(cur);
        if (open)
            return rn;
    }
    char path[PATH_MAX];
    if (!driver_path(path, sizeof path))
        return -1;
    rn = rm_open_path(path, 0 /* fsCurPerm */);
    wr16(PrRefNum, (uint16_t)(rn > 0 ? rn : -1));
    LOGF(LOG_TRAPS, "  the printer's driver: %s, refnum %d\n", path, rn);
    return rn > 0 ? rn : -1;
}

/* A parameter block for .Print. */
static gaddr print_pb(void)
{
    gaddr pb = mm_scratch_ptr(PB_SIZE, true);
    if (pb)
        wr16(pb + IOParam_ioRefNum_off, (uint16_t)PRINT_REFNUM);
    return pb;
}

/* .Print the System's again: the driver closed, our entry back. */
static void uninstall(void)
{
    if (!installed)
        return;
    gaddr pb = print_pb();
    if (pb) {
        drv68k_call(pb, false, DRIVER_CLOSE);
        tb_DisposePtr(pb);
    }
    gaddr table = rd32(LM_UTableBase);
    gaddr entry = table ? rd32(table + 4 * 2) : 0;
    installed = false;
    drivers_restore_entry(PRINT_REFNUM);
    if (entry)
        tb_DisposeHandle(entry);
    if (xprint)
        tb_DisposeHandle(xprint);
    xprint = 0;
}

/* .Print the driver's .XPrint. */
static int16_t install(void)
{
    if (installed)
        return noErr;
    int16_t rn = printer_file();
    if (rn <= 0)
        return fnfErr;
    int16_t cur = tb_CurResFile();
    tb_UseResFile(rn);
    gaddr res = tb_Get1Resource((int32_t)fourcc("DRVR"), -8192);
    tb_UseResFile(cur);
    if (!res || !rd32(res))
        return resNotFound;
    int32_t n = tb_GetHandleSize(res);
    gaddr h = tb_NewHandle(n, true, false);
    if (!h)
        return memFullErr;
    gmemcpy(rd32(h), rd32(res), (uint32_t)n);
    if (drv68k_install_named(h, PRINT_REFNUM, ".Print") != noErr) {
        tb_DisposeHandle(h);
        return memFullErr;
    }
    xprint = h;
    installed = true;
    LOGF(LOG_TRAPS, "  .Print is the printer driver's own .XPrint\n");
    return noErr;
}

/* PrOpen, PrDrvrOpen and PrLoadDriver while Blue Box prints: the
 * driver's .XPrint, if it was in, taken out. */
void print_own_leave(void) { uninstall(); }

void print_own_prepare(void)
{
    if (print_own())
        install();
    else
        uninstall();
}

void print_own_drvr_open(void)
{
    int16_t e = install();
    if (e == noErr) {
        gaddr pb = print_pb();
        if (!pb) {
            set_error(memFullErr);
            return;
        }
        gaddr name = mm_scratch_ptr(8, true);
        wr8(name, 6);
        gput(name + 1, ".Print", 6);
        wr32(pb + IOParam_ioNamePtr_off, name);
        if (!driver_open(pb, &e))
            e = fnfErr;
        tb_DisposePtr(name);
        tb_DisposePtr(pb);
    }
    set_error(e);
}

void print_own_drvr_close(void)
{
    gaddr pb = print_pb();
    set_error(pb ? driver_call(pb, false, DRIVER_CLOSE) : memFullErr);
    if (pb)
        tb_DisposePtr(pb);
}

void print_own_open(void)
{
    /* A serial printer's port, where the Chooser kept it for the drivers
     * (SPPrint: not 0, the modem port; Apple's StyleWriter driver reads it
     * into its print records). */
    int port = imagewriter_port(g_chooser.printer);
    if (port >= 0)
        wr8(LM_SPPrint, port == 0 ? 1 : 0);
    print_own_drvr_open();
    if ((int16_t)rd16(LM_PrintErr) == noErr && printer_file() <= 0)
        set_error(rd16(LM_ResErr) ? (int16_t)rd16(LM_ResErr) : fnfErr);
}

/* PrClose closes the printer's file through _CloseResFile, as the System's
 * Printing Manager did: a driver may have patched it to learn its file is
 * going.  Apple's StyleWriter II driver does, to take down the A5 world of
 * its own (the 'SNKR' block at PrintVars $94C) whose segments the file
 * held; left up, the next PrOpen jumped through its stale jump table. */
static void close_res_file(int16_t rn)
{
    gaddr fn = rd32(TB_TRAP_TABLE + 0x19Au * 4);
    if (!g_cpu || !fn || native_index_for(fn) >= 0) {
        tb_CloseResFile(rn);
        return;
    }
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, (uint16_t)rn);
    guest_call(fn);
    guest_result(sp0, 0);
}

void print_own_close(void)
{
    int16_t rn = (int16_t)rd16(PrRefNum);
    if (rn > 0)
        close_res_file(rn);
    wr16(PrRefNum, 0xFFFF);
}

int16_t print_own_load(void)
{
    int16_t e = printer_file() > 0 ? install() : fnfErr;
    set_error(e);
    return e;
}

void print_own_ctl_call(int16_t code, int32_t p1, int32_t p2, int32_t p3)
{
    gaddr pb = print_pb();
    if (!pb) {
        set_error(memFullErr);
        return;
    }
    wr16(pb + CntrlParam_csCode_off, (uint16_t)code);
    wr32(pb + CntrlParam_csParam_off, (uint32_t)p1);
    wr32(pb + CntrlParam_csParam_off + 4, (uint32_t)p2);
    wr32(pb + CntrlParam_csParam_off + 8, (uint32_t)p3);
    set_error(driver_call(pb, false, DRIVER_CONTROL));
    tb_DisposePtr(pb);
}

/* .Print's device control entry: its handle, from the unit table. */
gaddr print_own_dce(void)
{
    gaddr table = rd32(LM_UTableBase);
    return table ? rd32(table + 4 * 2) : 0;
}

/* The driver's version, which its Open puts in its entry's queue flags. */
int16_t print_own_vers(void)
{
    gaddr h = print_own_dce();
    return h && rd32(h) ? rd8(rd32(h) + DCtlEntry_dCtlQHdr_off + 1) : 0;
}

/* One of the 'PDEF' routines: sel the call's _PrGlue selector, the
 * arguments as the trap had them (sizes 2 or 4 bytes, in order), result
 * bytes 0, 2 or 4 (a Boolean the word's high byte). */
uint32_t print_own_call(uint32_t sel, int result, const uint32_t *args, const uint8_t *sizes, int n)
{
    int id = (int)((sel >> 16) & 0xFF);
    if (!(sel >> 27)) { /* PrOpenDoc: the record's document loop */
        gaddr p = args[0] ? rd32(args[0]) : 0;
        int loop = p ? rd8(p + 68) & 3 : 0; /* bJDocLoop */
        wr8(PrFlags, (uint8_t)((rd8(PrFlags) & 0xFC) | loop));
        id = loop;
    } else if (!id)
        id = rd8(PrFlags) & 3;
    int16_t cur = tb_CurResFile();
    gaddr h = tb_GetResource((int32_t)fourcc("PDEF"), (int16_t)id);
    if (!h || !rd32(h)) {
        int16_t rn = printer_file();
        if (rn > 0) {
            tb_UseResFile(rn);
            h = tb_GetResource((int32_t)fourcc("PDEF"), (int16_t)id);
        }
        tb_UseResFile(cur);
    }
    if (!h || !rd32(h)) {
        LOGF(LOG_TRAPS, "  the printer's driver has no PDEF %d\n", id);
        set_error(resNotFound);
        return 0;
    }
    tb_HLock(h);
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    if (result == 2)
        cpu_push16(c, 0);
    else if (result == 4)
        cpu_push32(c, 0);
    for (int i = 0; i < n; i++) {
        if (sizes[i] == 2)
            cpu_push16(c, (uint16_t)args[i]);
        else
            cpu_push32(c, args[i]);
    }
    LOGF(LOG_TRAPS, "  PDEF %d at %u\n", id, (unsigned)(sel & 0x7F));
    guest_call(rd32(h) + (sel & 0x7F));
    uint32_t r = guest_result(sp0, result);
    if (sel & 0x80)
        tb_HUnlock(h);
    return r;
}
