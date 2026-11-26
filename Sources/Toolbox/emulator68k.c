/* The 68k emulator's own instructions.  A PowerPC Mac's emulator took
 * some of coprocessor 7's line-F words as instructions of its own
 * (Apple's TrapsPrivate.a):
 *
 *   $FE00  _RiscCoprocessorNop  a no-op where there is a RISC processor
 *   $FE08  _ReadTimeBase32      d0 <- the time base's low 32 bits
 *   $FE09  _ReadTimeBase64      a0 <- its high 32 bits, d0 <- the low
 *   $FE0A  _VMDispatch          the nanokernel's VM calls: the selector
 *                               in d0, the page in a0 and a1 (d1),
 *                               the result in d0
 *
 * Cache and processor tools call them from 68k code they hand Mixed Mode
 * (Gauge PRO and Crescendo's installer map a page with VMDispatch,
 * Connectix VGS reads the time base).  Blue Box has no MMU: a page's
 * physical page is itself (as GetPhysical has it), every page is
 * resident, and the calls that change the mapping or the caching have
 * nothing to change.  Words the emulator didn't take ($FE03, $FE04,
 * $FE05, $FE07 want the nanokernel's own state) stay F-line exceptions,
 * as do all of them on the 68000s, 68020s and 68030s Blue Box can be
 * (machines that had no emulator). */
#include <string.h>

#include "hw68k.h"
#include "log.h"
#include "m68k.h"
#include "mem.h"
#include "tb_internal.h"

/* The time base's rate: UpTime's AbsoluteTime (driverservices.c), 40 ns. */
enum { NS_PER_TB = 40 };
enum { PAGE = 4096 };

/* The selectors (TrapsPrivate.a). */
enum {
    mmuInit, mmuUnInit, mmuFinalInit, mmuIsResident, mmuIsUnmodified, mmuIsInited,
    mmuShouldClean, mmuMarkResident, mmuMarkBacking, mmuMarkCleanUnused,
    mmuGetPhysicalPage, mmuGetPhysicalAddress, mmuExchangePages, mmuReload,
    mmuFlushAddressTranslationCache, mmuFlushDataCache, mmuFlushCodeCache,
    mmuMakePageCacheable, mmuMakePageNonCacheable, getPTEntryGivenPage,
    setPTEntryGivenPage, mmuPTest, mmuLRU, mmuMarkUndefined,
    mmuMakePageWriteThrough, mmuAllocateMemory, mmuPDSReset,
    mmuSTPDeathChimes, mmuSwitchTo040
};

static void exchange_pages(gaddr a, gaddr b)
{
    uint8_t ta[PAGE], tb[PAGE];
    gget(ta, a, PAGE);
    gget(tb, b, PAGE);
    gput(a, tb, PAGE);
    gput(b, ta, PAGE);
}

uint32_t emulator_vm_dispatch(cpu68k *c, uint32_t sel, uint32_t a0, uint32_t a1)
{
    switch (sel) {
    case mmuIsResident:
    case mmuIsInited:
        return 1;
    case mmuIsUnmodified: /* every page written as far as a pager knows */
    case mmuShouldClean:
        return 0;
    case mmuGetPhysicalPage:
        return a0;
    case mmuGetPhysicalAddress:
        return a0;
    case mmuExchangePages:
        if (a0 != a1)
            exchange_pages(a0 * PAGE, a1 * PAGE);
        return 0;
    case mmuFlushCodeCache:
        cpu_icache_flush(c, 0, 0);
        return 0;
    case getPTEntryGivenPage:
        /* The 68040's page descriptor, as the emulator's VM shows it:
         * the physical page, copyback (CM 01), modified, used, resident. */
        return a0 * PAGE | 0x20 | 0x10 | 0x08 | 0x01;
    case mmuPTest: /* the address resident and writable: no fault */
        return 0;
    case mmuAllocateMemory: /* no memory the nanokernel can hand out */
        return (uint32_t)-1;
    case mmuInit: case mmuUnInit: case mmuFinalInit: case mmuMarkResident:
    case mmuMarkBacking: case mmuMarkCleanUnused: case mmuReload:
    case mmuFlushAddressTranslationCache: case mmuFlushDataCache:
    case mmuMakePageCacheable: case mmuMakePageNonCacheable:
    case setPTEntryGivenPage: case mmuLRU: case mmuMarkUndefined:
    case mmuMakePageWriteThrough: case mmuPDSReset: case mmuSTPDeathChimes:
    case mmuSwitchTo040:
        return 0;
    default:
        return (uint32_t)-50; /* paramErr */
    }
}

static bool emulator_op(cpu68k *c, uint16_t op)
{
    /* Only the 68040 Blue Box is by default stands for the PowerPC Mac's
     * emulator (a 68LC040); a machine chosen by name is that machine. */
    if (c->model != 68040 || hw_machine_chosen())
        return false;
    switch (op) {
    case 0xFE00:
        return true;
    case 0xFE08:
    case 0xFE09: {
        uint64_t tb = machine_time_ns() / NS_PER_TB;
        c->d[0] = (uint32_t)tb;
        if (op == 0xFE09)
            c->a[0] = (uint32_t)(tb >> 32);
        return true;
    }
    case 0xFE0A: {
        uint32_t sel = c->d[0];
        uint32_t r = emulator_vm_dispatch(c, sel, c->a[0], c->a[1]);
        LOGF(LOG_TRAPS, "%08X VMDispatch selector %u (a0 %08X a1 %08X) -> %08X\n", c->op_pc, sel, c->a[0],
             c->a[1], r);
        c->d[0] = r;
        return true;
    }
    default:
        return false;
    }
}

void emulator68k_install(void) { cpu_emulator_op = emulator_op; }
