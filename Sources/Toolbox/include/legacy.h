/*
 * The old hardware and networking managers: SCSI, Slot, Power, Start,
 * Data Access, Ethernet, the PPC Toolbox, file mapping and the Device
 * Manager's installation calls (not a public API).
 */
#ifndef LEGACY_H
#define LEGACY_H

#include <stdbool.h>
#include <stdint.h>

#include "mem.h"

/* A new machine: every manager here back to its start. */
void legacy_reset(void);

/* power.c: the Start Manager's parameter RAM */
void startmgr_reset(void);
void startmgr_get_video(gaddr pb);
/* power.c: the sleep queue, empty again */
void sleep_reset(void);
void tb_SleepQInstall(gaddr q);
void tb_SleepQRemove(gaddr q);

/* scsi.c */
void scsi_reset(void);

/* dbaccess.c */
void dbaccess_reset(void);

/* xpp.c: .XPP's ASP and AFP calls */
void xpp_reset(void);
int16_t xpp_asp_control(gaddr pb, bool async);

/* ppctoolbox.c */
void ppc_toolbox_reset(void);
void ppc_toolbox_poll(void);
void ppc_toolbox_set_folder(const char *path);

/* osutil.c: an ADB command, as _ADBOp does it */
int16_t adb_op(gaddr buf, gaddr fn, gaddr data, uint8_t cmd);
/* timemgr.c: the VBL tasks of a retrace, for DoVBLTask */
void time_vbl_task(void);
/* devices.c */
void devices_reset(void);
/* fmap.c */
void fmap_reset(void);

#endif
