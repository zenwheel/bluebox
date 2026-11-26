/*
 * The main volume's disk driver (reference number -33, SCSI ID 0's, the drive the
 * Macintosh HD volume is on): what the Finder asks a disk's driver for to
 * draw it (the drive and media icons, the drive's kind), the drive's
 * status, and the blocks of the files jLg2Phys mapped on it (filemgr.c).  The mounted volumes' drives are the CD driver's; it answers
 * the same icon calls through disk_icon_control.
 */
#include <string.h>

#include "tb_internal.h"

enum { kDriveIcon = 21, kMediaIcon = 22, kDriveInfo = 23, drvStsCode = 8 };
enum { controlErr_ = -17, statusErr_ = -18, nsDrvErr_ = -56 };
enum { DISK_UNIT = DISK_DRIVER_UNIT };

/* The icon (ICN#, data and mask) a driver hands back: a pointer to its 256
 * bytes, which stay put, and after them the Pascal string Get Info shows
 * as where the drive is (SoftPC copies it out as it looks the drives
 * over: with no string there it took the next bytes' for a length and
 * copied over its own stack).  The System's hard disk icon, and its
 * floppy disk icon for the Sony driver. */
static gaddr hd_icon, floppy_icon;

static gaddr icon_copy(gaddr *slot, int16_t id, const char *where)
{
    if (!*slot) {
        gaddr h = tb_GetResource((int32_t)fourcc("ICN#"), id);
        if (!h || !rd32(h) || tb_GetHandleSize(h) < 256)
            return 0;
        uint32_t n = (uint32_t)strlen(where);
        *slot = mm_new_ptr_in(rd32(LM_SysZone), 256 + 1 + n, false);
        if (*slot) {
            gmemcpy(*slot, rd32(h), 256);
            wr8(*slot + 256, (uint8_t)n);
            gput(*slot + 257, where, n);
        }
    }
    return *slot;
}

static gaddr icon_bytes(void) { return icon_copy(&hd_icon, -3995, "Internal hard disk"); }
gaddr disk_floppy_icon(void) { return icon_copy(&floppy_icon, -3998, "Internal floppy drive"); }

void disk_driver_reset(void) { hd_icon = floppy_icon = 0; }

/* kDriveIcon, kMediaIcon and kDriveInfo for a drive; -1 when the call is
 * another. */
int16_t disk_icon_control(gaddr pb, bool removable)
{
    gaddr cs = pb + CntrlParam_csParam_off;
    switch ((int16_t)rd16(pb + CntrlParam_csCode_off)) {
    case kDriveIcon:
    case kMediaIcon: {
        gaddr p = icon_bytes();
        if (!p)
            return controlErr_;
        wr32(cs, p);
        return noErr;
    }
    case kDriveInfo:
        /* The drive's kind in the low byte: 1 a SCSI hard disk, 7 a CD-ROM
         * drive; internal (the location byte 0) and fixed unless removable. */
        wr32(cs, removable ? 0x00000207u : 0x00000001u);
        return noErr;
    }
    return -1;
}

/* The drive's status (DrvSts) from its drive queue element. */
int16_t disk_drive_status(gaddr pb)
{
    if ((int16_t)rd16(pb + CntrlParam_csCode_off) != drvStsCode)
        return statusErr_;
    int16_t drive = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    for (gaddr e = rd32(LM_DrvQHdr + 2); e; e = rd32(e)) {
        if ((int16_t)rd16(e + DrvQEl_dQDrive_off) != drive)
            continue;
        gaddr st = pb + CntrlParam_csParam_off;
        gmemset(st, 0, DrvSts_SIZEOF);
        for (uint32_t i = 0; i < 4; i++) /* writeProt, diskInPlace, installed, sides */
            wr8(st + DrvSts_writeProt_off + i, rd8(e - 4 + i));
        gmemcpy(st + DrvSts_qLink_off, e, DrvSts_twoSideFmt_off - DrvSts_qLink_off);
        return noErr;
    }
    return nsDrvErr_;
}

static int16_t disk_control(gaddr pb, bool async)
{
    int16_t r = disk_icon_control(pb, false);
    return r == -1 ? controlErr_ : r;
}

static int16_t disk_status(gaddr pb, bool async) { return disk_drive_status(pb); }

/* Blocks: those of the files jLg2Phys placed on the drive. */
static int16_t disk_read(gaddr pb, bool async) { return fm_block_io(pb, false); }
static int16_t disk_write(gaddr pb, bool async) { return fm_block_io(pb, true); }

const native_driver disk_driver = { ".BlueBoxDisk", DISK_UNIT, NULL, NULL, disk_control, disk_status, disk_read, disk_write,
                                    NULL };
