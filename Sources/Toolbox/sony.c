/*
 * The Sony driver (.Sony, reference number -5) for a raw floppy disk image.
 *
 * Key-disk copy protection reads the original floppy's sectors itself: it
 * asks the Sony driver for blocks by offset, for the 12 tag bytes that go
 * with each (SetTagBuffer, csCode 8), and for the drive's status.  An image
 * given to the run (a plain sector dump of 400K, 720K, 800K or 1440K, or a
 * Disk Copy 4.2 image with its tags) is the disk in drive 1, the internal
 * floppy drive (a SuperDrive) in the drive queue, so a program that looks
 * the floppy drive up or just takes drive 1 finds it.  Writes change the
 * image in memory and nothing else.
 *
 * Without an image the drive is there, as on a real Mac, with no disk in
 * it: its status says so, and reads say the drive is offline.  Status calls
 * for other drives get the drive queue's answer (the volumes' drives).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tb_internal.h"

enum { SECTOR = 512, TAG = 12 };
enum { offLinErr = -65, nsDrvErr = -56, controlErr = -17, statusErr = -18, wPrErr = -44 };

static struct {
    uint8_t *data;
    size_t len;
    uint8_t *tags; /* TAG bytes a sector, or NULL: all zero */
    bool present;  /* the disk is in the drive */
    bool locked;
    gaddr tag_buffer;
    uint32_t mark;
    gaddr dq; /* the drive's queue element, after its four flag bytes */
} disk;

enum { DRIVE = FLOPPY_DRIVE, SUPERDRIVE = 4 };

/* Moves on whenever what is in the drive may have changed (the IWM's
 * tracks are made again); a snapshot put back may have changed it too
 * (sony_disk_generation counts the restores in). */
BB_HOST static uint32_t generation;

static uint32_t be32_at(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

bool machine_set_floppy(const char *path, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errlen, "cannot open %s", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = n > 0 ? bb_malloc((size_t)n, BB_BYTES) : NULL;
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        bb_free(buf);
        snprintf(err, errlen, "cannot read %s", path);
        return false;
    }
    fclose(f);
    bb_free(disk.data);
    bb_free(disk.tags);
    memset(&disk, 0, sizeof disk);
    /* Disk Copy 4.2: a 84-byte header (name, data size, tag size, checksums,
     * disk and format bytes, 0x0100), then the data and the tags. */
    if (n > 84 && buf[0] < 64 && buf[82] == 0x01 && buf[83] == 0x00 && be32_at(buf + 64) % SECTOR == 0 &&
        (size_t)84 + be32_at(buf + 64) + be32_at(buf + 68) <= (size_t)n) {
        uint32_t dsize = be32_at(buf + 64), tsize = be32_at(buf + 68);
        disk.data = bb_malloc(dsize, BB_BYTES);
        memcpy(disk.data, buf + 84, dsize);
        disk.len = dsize;
        if (tsize >= (dsize / SECTOR) * TAG) {
            disk.tags = bb_malloc(tsize, BB_BYTES);
            memcpy(disk.tags, buf + 84 + dsize, tsize);
        }
        bb_free(buf);
    } else if (n % SECTOR == 0 && n >= 80 * SECTOR) {
        disk.data = buf;
        disk.len = (size_t)n;
    } else {
        bb_free(buf);
        snprintf(err, errlen, "%s is not a floppy disk image", path);
        return false;
    }
    disk.present = true;
    generation++;
    return true;
}

bool sony_has_disk(void) { return disk.data != NULL; }

/* The disk as the drive's head sees it (hw68k.c's IWM): a sector's 512
 * bytes and 12 tag bytes, while the disk is in the drive; and a count that
 * moves on whenever what is on it may have changed. */
const uint8_t *sony_sector_data(uint32_t sector, uint8_t tags[TAG])
{
    if (!disk.data || !disk.present || (size_t)(sector + 1) * SECTOR > disk.len)
        return NULL;
    if (disk.tags)
        memcpy(tags, disk.tags + (size_t)sector * TAG, TAG);
    else
        memset(tags, 0, TAG);
    return disk.data + (size_t)sector * SECTOR;
}
uint32_t sony_disk_generation(void) { return generation + g_restore_epoch; }

/* A sector as the drive's head wrote it (the IWM, hw68k.c): its data and
 * tags into the image in memory, as the driver's writes go.  False if the
 * disk isn't there, the sector is past its end, or it is locked. */
bool sony_write_sector(uint32_t sector, const uint8_t data[SECTOR], const uint8_t tags[TAG])
{
    if (!disk.data || !disk.present || disk.locked || (size_t)(sector + 1) * SECTOR > disk.len)
        return false;
    memcpy(disk.data + (size_t)sector * SECTOR, data, SECTOR);
    static const uint8_t zero[TAG];
    if (!disk.tags && memcmp(tags, zero, TAG))
        disk.tags = bb_calloc(disk.len / SECTOR, TAG, BB_BYTES);
    if (disk.tags)
        memcpy(disk.tags + (size_t)sector * TAG, tags, TAG);
    generation++;
    return true;
}
bool sony_disk_locked(void) { return disk.locked; }
uint32_t sony_disk_size(void) { return (uint32_t)disk.len; }
/* The tag bytes of a sector as the driver gives them (tests). */
bool sony_sector_tags(uint32_t sector, uint8_t out[TAG])
{
    if (!disk.data || (size_t)(sector + 1) * SECTOR > disk.len)
        return false;
    if (disk.tags)
        memcpy(out, disk.tags + (size_t)sector * TAG, TAG);
    else
        memset(out, 0, TAG);
    return true;
}

void sony_reset(void)
{
    bb_free(disk.data);
    bb_free(disk.tags);
    memset(&disk, 0, sizeof disk);
}

/* The flag bytes before the queue element, and its size in blocks: the disk's. */
static void drive_flags(void)
{
    if (!disk.dq)
        return;
    bool in = disk.data && disk.present;
    gaddr f = disk.dq - 4;
    wr8(f, in && disk.locked ? 0xFF : 0);                       /* write-protected */
    wr8(f + 1, in ? 1 : 0);                                     /* a disk in place */
    wr8(f + 2, 1);                                              /* installed */
    wr8(f + 3, !disk.data || disk.len > 409600 ? 0xFF : 0);     /* two-sided */
    uint32_t blocks = in ? (uint32_t)(disk.len / SECTOR) : 0;
    wr16(disk.dq + DrvQEl_dQDrvSz_off, (uint16_t)blocks);
    wr16(disk.dq + DrvQEl_dQDrvSz2_off, (uint16_t)(blocks >> 16));
}

/* Drive 1's queue element, the first in the queue (filemgr.c). */
void sony_install_drive(gaddr zone)
{
    gaddr dq = mm_new_ptr_in(zone, 4 + DrvQEl_SIZEOF, true);
    disk.dq = 0;
    if (!dq)
        return;
    gaddr e = dq + 4;
    wr16(e + DrvQEl_qType_off, 1); /* dQDrvSz2 is valid */
    wr16(e + DrvQEl_dQDrive_off, DRIVE);
    wr16(e + DrvQEl_dQRefNum_off, (uint16_t)-5);
    wr16(e + DrvQEl_dQFSID_off, 0);
    disk.dq = e;
    drive_flags();
    if (rd32(LM_DrvQHdr + 6))
        wr32(rd32(LM_DrvQHdr + 6), e);
    else
        wr32(LM_DrvQHdr + 2, e);
    wr32(LM_DrvQHdr + 6, e);
}

/* The disk leaves the drive (Eject, DiskEject, the driver's csEject). */
int16_t sony_eject(void)
{
    if (!disk.data || !disk.present)
        return offLinErr;
    disk.present = false;
    generation++;
    drive_flags();
    return noErr;
}

/* Is the call for the floppy drive. */
static bool ours(gaddr pb) { return (int16_t)rd16(pb + IOParam_ioVRefNum_off) == DRIVE; }

static int16_t sony_rw(gaddr pb, bool write)
{
    if (!ours(pb))
        return nsDrvErr;
    if (!disk.data || !disk.present)
        return offLinErr;
    if (write && disk.locked)
        return wPrErr;
    gaddr buf = rd32(pb + IOParam_ioBuffer_off);
    uint32_t count = rd32(pb + IOParam_ioReqCount_off), off;
    int mode = rd16(pb + IOParam_ioPosMode_off) & 3;
    off = mode == 0 ? disk.mark : rd32(pb + IOParam_ioPosOffset_off); /* fsAtMark, or from the start */
    if (mode == 3) /* fsFromLEOF */
        off = (uint32_t)disk.len + rd32(pb + IOParam_ioPosOffset_off);
    if (count % SECTOR || off % SECTOR)
        return paramErr;
    if ((uint64_t)off + count > disk.len) {
        wr32(pb + IOParam_ioActCount_off, 0);
        return paramErr;
    }
    LOGF(LOG_TRAPS, "  .Sony %s %u bytes at %u\n", write ? "write" : "read", count, off);
    if (write) {
        gget(disk.data + off, buf, count);
    } else {
        gput(buf, disk.data + off, count);
    }
    /* The tag bytes, as the Disk Driver kept them (Inside Macintosh II-211):
     * each sector's in the low-memory tag buffer at TagData+2 ($2FC, BufTgFNum),
     * the last one's left there, and, with a buffer given by SetTagBuffer,
     * each in turn there too, 12 bytes a sector; a write takes them from
     * the one or the other.  (Alternate Reality checks its key disk's
     * sector 19 by the file number left at $2FC.) */
    uint32_t first = off / SECTOR, n = count / SECTOR;
    for (uint32_t k = 0; k < n; k++) {
        gaddr from = disk.tag_buffer ? disk.tag_buffer + k * TAG : LM_BufTgFNum;
        uint8_t *t = disk.tags ? disk.tags + (size_t)(first + k) * TAG : NULL;
        if (write) {
            if (!disk.tags)
                disk.tags = bb_calloc(disk.len / SECTOR, TAG, BB_BYTES);
            gget(disk.tags + (size_t)(first + k) * TAG, from, TAG);
            if (disk.tag_buffer)
                gput(LM_BufTgFNum, disk.tags + (size_t)(first + k) * TAG, TAG);
        } else {
            if (t)
                gput(LM_BufTgFNum, t, TAG);
            else
                gmemset(LM_BufTgFNum, 0, TAG);
            if (disk.tag_buffer) {
                if (t)
                    gput(from, t, TAG);
                else
                    gmemset(from, 0, TAG);
            }
        }
    }
    if (write)
        generation++;
    disk.mark = off + count;
    wr32(pb + IOParam_ioActCount_off, count);
    wr32(pb + IOParam_ioPosOffset_off, disk.mark);
    return noErr;
}

static int16_t sony_read(gaddr pb, bool async) { return sony_rw(pb, false); }
static int16_t sony_write(gaddr pb, bool async) { return sony_rw(pb, true); }

enum { csVerify = 5, csFormat = 6, csEject = 7, csSetTag = 8, csTrackCache = 9, csDriveIcon = 21, csMediaIcon = 22,
       csDriveInfo = 23 };

static int16_t sony_control(gaddr pb, bool async)
{
    int16_t cs = (int16_t)rd16(pb + CntrlParam_csCode_off);
    if (cs == csSetTag) { /* the buffer for the tag bytes, whichever drive */
        disk.tag_buffer = rd32(pb + CntrlParam_csParam_off);
        return noErr;
    }
    if (!ours(pb))
        return nsDrvErr;
    bool in = disk.data && disk.present;
    switch (cs) {
    case csVerify: return in ? noErr : offLinErr;
    case csFormat: return !in ? offLinErr : disk.locked ? wPrErr : controlErr; /* a disk image is not formatted again */
    case csEject: return sony_eject();
    case csTrackCache: return noErr;
    case csDriveIcon: /* the drive's icon, and the disk's: the floppy disk */
    case csMediaIcon: {
        gaddr icon = disk_floppy_icon();
        if (!icon)
            return controlErr;
        wr32(pb + CntrlParam_csParam_off, icon);
        return noErr;
    }
    case csDriveInfo: /* a SuperDrive (FDHD), internal, primary, removable media */
        wr32(pb + CntrlParam_csParam_off, SUPERDRIVE);
        return noErr;
    }
    return controlErr;
}



static int16_t sony_status(gaddr pb, bool async)
{
    int16_t cs = (int16_t)rd16(pb + CntrlParam_csCode_off);
    if (!ours(pb))
        return cs == 8 ? disk_drive_status(pb) : statusErr; /* the volumes' drives, as the drive queue has them */
    bool in = disk.data && disk.present;
    switch (cs) {
    case 6: { /* the formats the drive writes: a list of (capacity in blocks, flags) */
        if (!in)
            return offLinErr;
        gaddr p = pb + CntrlParam_csParam_off;
        wr16(p, 1);                                                  /* one format: the disk's */
        wr32(p + 2, (uint32_t)(disk.len / SECTOR));                  /* blocks */
        wr16(p + 6, disk.len > 409600 ? 0x0002 : 0x0001);            /* sides flag */
        return noErr;
    }
    case 8: { /* drive status */
        gaddr st = pb + CntrlParam_csParam_off;
        gmemset(st, 0, DrvSts_SIZEOF);
        if (disk.dq) /* qLink through dQFSID, as the queue has them */
            gmemcpy(st + DrvSts_qLink_off, disk.dq, DrvSts_twoSideFmt_off - DrvSts_qLink_off);
        wr8(st + DrvSts_writeProt_off, in && disk.locked ? 0xFF : 0);
        wr8(st + DrvSts_diskInPlace_off, in ? 1 : 0);
        wr8(st + DrvSts_installed_off, 1);
        wr8(st + DrvSts_sides_off, !disk.data || disk.len > 409600 ? 0xFF : 0); /* two-sided */
        wr16(st + DrvSts_dQDrive_off, DRIVE);
        wr16(st + DrvSts_dQRefNum_off, (uint16_t)-5);
        wr8(st + DrvSts_twoSideFmt_off, in && disk.len > 409600 ? 0xFF : 0);
        return noErr;
    }
    }
    return statusErr;
}

static int16_t sony_kill(gaddr pb) { return noErr; }

const native_driver sony_driver = { ".Sony", 4, NULL, NULL, sony_control, sony_status, sony_read, sony_write, sony_kill };
