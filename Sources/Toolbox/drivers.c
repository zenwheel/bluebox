/*
 * The Device Manager's native drivers: drivers of our own, opened by name
 * (".IPP") like the ROM's and the System's, with negative reference
 * numbers (-1 - unit) that PBControl, PBStatus, PBRead, PBWrite, PBClose
 * and PBKillIO route here.  A driver answers a call at once, or, when it
 * cannot yet and the call was asynchronous, leaves ioResult at 1 (in
 * progress) and completes the call itself later.
 */
#include <ctype.h>
#include <string.h>

#include "tb_internal.h"

#define LM_SoundDCE 0x027A /* the Sound Driver's device control entry */

/* The CD-ROM driver (.AppleCD, on SCSI ID 3) that a mounted volume's drive
 * belongs to: programs find a volume's drive in the drive queue and look
 * at its driver's name to learn that it is a CD (Prince of Persia 2's
 * Mohawk engine).  It gives the drive's status, and the drive icons the
 * Finder draws its volumes with (diskdriver.c). */
static int16_t cd_status(gaddr pb, bool async) { return disk_drive_status(pb); }
static int16_t cd_control(gaddr pb, bool async)
{
    int16_t r = disk_icon_control(pb, true);
    return r == -1 ? -17 /* controlErr */ : r;
}
/* Its volumes are locked: the blocks of files mapped on them read, not written. */
static int16_t cd_read(gaddr pb, bool async) { return fm_block_io(pb, false); }
static int16_t cd_write(gaddr pb, bool async) { return -44; /* wPrErr */ }
static const native_driver cd_driver = { ".AppleCD", CD_UNIT, NULL, NULL, cd_control, cd_status, cd_read, cd_write, NULL };

static const native_driver *const drivers[] = {
    &cd_driver, &disk_driver, &sony_driver, &sound_driver, &print_driver, &mactcp_driver, &mpp_driver, &atp_driver, &xpp_driver, &dsp_driver, &serial_drivers[0], &serial_drivers[1], &serial_drivers[2], &serial_drivers[3], &video_driver,
};
enum { NDRIVERS = sizeof drivers / sizeof drivers[0] };

/* dce[] is by place in drivers[], and each driver's unit numbers its
 * reference number (hibernate.c's fingerprint). */
static uint64_t drivers_layout(void)
{
    uint64_t h = 0;
    for (int i = 0; i < NDRIVERS; i++) {
        h = bb_layout_hash_str(h, drivers[i]->name);
        h = bb_layout_hash(h, &drivers[i]->unit, sizeof drivers[i]->unit);
    }
    return h;
}
BB_LAYOUT_FN("drivers.c drivers", drivers_layout);

/* Ours, except .Print while it is the printer driver's own (print_own.c). */
static bool ours(const native_driver *d) { return d != &print_driver || !print_own_installed(); }

static const native_driver *driver_for(int16_t refnum)
{
    if (refnum >= 0)
        return NULL;
    int16_t unit = (int16_t)(-1 - refnum);
    for (int i = 0; i < NDRIVERS; i++)
        if (drivers[i]->unit == unit)
            return ours(drivers[i]) ? drivers[i] : NULL;
    return NULL;
}

/* The unit table (UTableBase, UnitNtryCnt): a device control entry for
 * each driver, whose dCtlDriver points at a driver header with the name.
 * Programs look there to see whether a driver is installed (MacTCP's
 * .IPP, the serial drivers) and GetDCtlEntry reads it; the calls
 * themselves still come here by reference number. */
enum { UNITS = 64, dOpened = 0x20 };
/* AuxDCE's fields after the DCtlEntry's */
enum { dCtlSlot = 40, dCtlSlotId = 41, dCtlDevBase = 42, AUX_DCE_SIZE = 64 };
static gaddr dce[NDRIVERS];

void drivers_reset(void)
{
    drv68k_reset();
    gaddr table = tb_NewPtr(UNITS * 4, true, true);
    wr32(LM_UTableBase, table);
    wr16(LM_UnitNtryCnt, UNITS);
    for (int i = 0; i < NDRIVERS; i++) {
        const native_driver *d = drivers[i];
        size_t n = strlen(d->name);
        gaddr hdr = tb_NewPtr((int32_t)(18 + 1 + n), true, true);
        uint16_t flags = (uint16_t)((d->read ? 0x0100 : 0) | (d->write ? 0x0200 : 0) | (d->control ? 0x0400 : 0) |
                                    (d->status ? 0x0800 : 0));
        wr16(hdr, flags); /* drvrFlags; its routines' offsets stay 0: calls come to us */
        wr8(hdr + 18, (uint8_t)n);
        for (size_t k = 0; k < n; k++)
            wr8(hdr + 19 + (uint32_t)k, (uint8_t)d->name[k]);
        /* An AuxDCE: the video driver's says its slot and sResource,
         * where programs look for the slot to install retrace tasks in. */
        gaddr h = tb_NewHandle(AUX_DCE_SIZE, true, true);
        gaddr e = rd32(h);
        wr32(e + DCtlEntry_dCtlDriver_off, hdr);
        wr16(e + DCtlEntry_dCtlFlags_off, flags); /* a ROM-style driver: a pointer, not RAM-based */
        wr16(e + DCtlEntry_dCtlRefNum_off, (uint16_t)(-1 - d->unit));
        if (d == &video_driver) {
            wr8(e + dCtlSlot, 0);
            wr8(e + dCtlSlotId, 0x80);
            wr32(e + dCtlDevBase, GA_SCREEN);
            flags |= dOpened; /* opened at startup */
            wr16(e + DCtlEntry_dCtlFlags_off, flags);
        }
        dce[i] = e;
        if (d->unit >= 0 && d->unit < UNITS)
            wr32(table + 4 * (uint32_t)d->unit, h);
    }
    /* SoundDCE: StartSound's glue puts the playing write's parameter block,
     * when it moves it, at the head of this DCE's queue (sound.c); with
     * none it wrote over the bus and address error vectors. */
    wr32(LM_SoundDCE, driver_dce(-4));
}

/* A native driver's entry put back in the unit table (after print_own.c's
 * .Print). */
void drivers_restore_entry(int16_t refnum)
{
    gaddr table = rd32(LM_UTableBase);
    gaddr e = driver_dce(refnum);
    int unit = -1 - refnum;
    if (table && e && unit >= 0 && unit < UNITS)
        wr32(table + 4 * (uint32_t)unit, tb_RecoverHandle(e, true));
}

gaddr driver_dce(int16_t refnum)
{
    for (int i = 0; i < NDRIVERS; i++)
        if (-1 - drivers[i]->unit == refnum)
            return dce[i];
    return 0;
}

static void set_opened(const native_driver *d, bool open)
{
    for (int i = 0; i < NDRIVERS; i++)
        if (drivers[i] == d && dce[i]) {
            uint16_t f = rd16(dce[i] + DCtlEntry_dCtlFlags_off);
            wr16(dce[i] + DCtlEntry_dCtlFlags_off, (uint16_t)(open ? f | dOpened : f & ~dOpened));
        }
}

bool driver_open(gaddr pb, int16_t *err)
{
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    if (!namep)
        return false;
    int n = rd8(namep);
    /* .Print: the chosen printer driver's own .XPrint when it runs (old
     * printing glue opens it so), ours when it doesn't. */
    if (n == 6 && rd8(namep + 1) == '.' && tolower(rd8(namep + 2)) == 'p' && tolower(rd8(namep + 3)) == 'r' &&
        tolower(rd8(namep + 4)) == 'i' && tolower(rd8(namep + 5)) == 'n' && tolower(rd8(namep + 6)) == 't')
        print_own_prepare();
    for (int i = 0; i < NDRIVERS; i++) {
        const char *want = drivers[i]->name;
        if ((int)strlen(want) != n || !ours(drivers[i]))
            continue;
        bool same = true;
        for (int k = 0; k < n && same; k++)
            same = tolower(rd8(namep + 1 + (uint32_t)k)) == tolower((unsigned char)want[k]);
        if (!same)
            continue;
        wr16(pb + IOParam_ioRefNum_off, (uint16_t)(-1 - drivers[i]->unit));
        *err = drivers[i]->open ? drivers[i]->open(pb) : noErr;
        if (*err == noErr)
            set_opened(drivers[i], true);
        return true;
    }
    return drv68k_open_name(pb, err);
}

bool driver_is_native(int16_t refnum) { return driver_for(refnum) != NULL; }

bool driver_refnum(int16_t refnum) { return driver_for(refnum) != NULL || drv68k_refnum(refnum); }

static int16_t call(const native_driver *d, gaddr pb, bool async, int kind)
{
    switch (kind) {
    case DRIVER_CONTROL: return d->control ? d->control(pb, async) : -17;  /* controlErr */
    case DRIVER_STATUS: return d->status ? d->status(pb, async) : -18;     /* statusErr */
    case DRIVER_READ: return d->read ? d->read(pb, async) : -19;           /* readErr */
    case DRIVER_WRITE: return d->write ? d->write(pb, async) : -20;        /* writErr */
    case DRIVER_CLOSE: return d->close ? d->close(pb) : noErr;
    case DRIVER_KILLIO: {
        int16_t r = d->kill_io ? d->kill_io(pb) : noErr;
        io_complete_now_for((int16_t)(-1 - d->unit)); /* before the program frees their blocks */
        return r;
    }
    default: return -51;
    }
}

int16_t driver_call(gaddr pb, bool async, int kind)
{
    const native_driver *d = driver_for((int16_t)rd16(pb + IOParam_ioRefNum_off));
    if (!d)
        return drv68k_call(pb, async, kind); /* a driver of a program's, or none */
    int16_t r = call(d, pb, async, kind);
    if (kind == DRIVER_CLOSE && r == noErr)
        set_opened(d, false);
    if (kind == DRIVER_CONTROL || kind == DRIVER_STATUS)
        LOGF(LOG_TRAPS, "  %s csCode %d -> %d\n", d->name, (int16_t)rd16(pb + CntrlParam_csCode_off), r);
    return r;
}

/* DrvrInstall: a program's own driver gets a device control entry in the
 * unit table (driver68k.c runs its routines); a unit one of ours has keeps
 * ours (the installation is accepted, as it was before there were
 * entries). */
int16_t driver_install(gaddr drvr, int16_t refnum)
{
    if (driver_for(refnum))
        return noErr;
    return drv68k_install(drvr, refnum);
}
