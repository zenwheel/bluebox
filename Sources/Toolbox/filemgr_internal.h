/*
 * The File Manager's host side, for its HFS Plus calls (hfsplus.c).
 *
 * Every host path the File Manager has seen has a node number, the index
 * of its entry in the directory table (filemgr.c): a directory's ID, and
 * less 0x10000 a file's number.  A node follows its object when the File
 * Manager renames or moves it.
 */
#ifndef FILEMGR_INTERNAL_H
#define FILEMGR_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mem.h"

#define FM_ROOT_ID 2
#define FM_FILE_ID_BASE 0x10000 /* a file's number: its node and this */

int32_t fm_node_of_path(const char *host);
bool fm_path_of_node(int32_t node, char *out, size_t outsize);
int16_t fm_vref_of_path(const char *host);
/* Whether a host path is a volume's root (and so has no parent). */
bool fm_is_volume_root(const char *host);
/* Whether it is a folder at the main volume's root that stands for the
 * host's (Host, or ~ for the home folder): fixed, in the root. */
bool fm_is_host_root(const char *host);
/* A directory's ID or a file's number, as its volume reports it. */
uint32_t fm_cat_id(const char *host);
/* The ID of the folder an object is in; 1 for a volume's root. */
uint32_t fm_parent_cat_id(const char *host);
/* The host path a (vRefNum, dirID, name) triple names (an HFS call). */
int16_t fm_resolve(int16_t vref, int32_t dirid, gaddr name, char *out, size_t outsize);
bool fm_is_dir(const char *host);
bool fm_visible(const char *host);
bool fm_writable(const char *host);
/* An FSSpec for an existing object, volume roots included. */
void fm_spec_of_path(const char *host, gaddr spec);
/* A host path's name as its volume shows it (UTF-8): the Host folder's,
 * and a volume's for its root. */
void fm_display_name(const char *host, char *out, size_t outsize);
/* The visible entries of a directory, sorted, as host paths (the Host
 * folder as "/"); the caller frees each and the array. */
int fm_list_dir(const char *dir, char ***paths);
/* An entry of a directory by its host name: the name itself when it
 * exists, else one equal to it ignoring case. */
void fm_child_path(const char *dir, const char *name, char *out, size_t outsize);

int16_t fm_create_file(const char *host);
int16_t fm_create_dir(const char *host);
int16_t fm_delete(const char *host);
int16_t fm_rename(const char *from, const char *to);
/* Move an object into a directory; its new path in dest. */
int16_t fm_move(const char *from, const char *dir, char *dest, size_t destsize);
int16_t fm_exchange(const char *a, const char *b);

/* Catalog information for a host path. */
typedef struct {
    bool dir;
    uint8_t finder_info[32]; /* FInfo/DInfo and FXInfo/DXInfo */
    uint32_t data_len, rsrc_len;
    uint32_t created, modified; /* Mac local time */
    uint32_t valence;           /* a directory's entries */
    bool data_open, rsrc_open;
} fm_info;
bool fm_info_of(const char *host, fm_info *out);
/* A file's lock (the host file's locked flag), and changing it. */
bool fm_locked(const char *host);
int16_t fm_set_locked(const char *host, bool lock);
/* Change what a file keeps: its Finder information (either half may be
 * NULL) and dates (0 leaves one alone).  A directory keeps nothing. */
int16_t fm_set_info(const char *host, const uint8_t *finfo, const uint8_t *fxinfo, uint32_t created,
                    uint32_t modified);

/* Forks. */
int16_t fm_open_fork(const char *host, bool rsrc, uint8_t perm, int16_t *refnum);
int16_t fm_write_refnum(const char *host, bool rsrc);
int16_t fm_close_fork(int16_t refnum);
int16_t fm_flush_fork(int16_t refnum);
/* An open fork's state (a Resource Manager file's too, read-only). */
bool fm_fork_state(int16_t refnum, char *path, size_t pathsize, bool *rsrc, bool *write, uint32_t *pos,
                   uint32_t *len);
/* Read or write at a position (fsAtMark, fsFromStart, fsFromLEOF,
 * fsFromMark and an offset); the mark ends after the bytes moved. */
int16_t fm_fork_io(int16_t refnum, bool write, uint16_t mode, int64_t off, uint32_t count, gaddr buf,
                   uint32_t *actual);
int16_t fm_fork_seek(int16_t refnum, uint16_t mode, int64_t off);
int16_t fm_fork_set_eof(int16_t refnum, uint16_t mode, int64_t off);
/* The open forks in FCB order: the refnum after `after` (0 for the first),
 * or 0 when there are no more. */
int16_t fm_next_fork(int16_t after);

/* Volumes: by index (1 the main volume, then the mounted ones), or by
 * refnum when the index is 0. */
bool fm_volume(uint32_t index, int16_t vref, int16_t *vref_out, char *root, size_t rootsize, uint8_t name[32],
               int16_t *drive, int16_t *driver);
void fm_flush_volume(void);
/* A volume's Finder information (32 bytes), and changing it. */
void fm_volume_finder_info(int16_t vref, uint8_t out[32]);
int16_t fm_set_volume_finder_info(int16_t vref, const uint8_t info[32]);

/* A disk on a drive a program's driver serves, as its master directory
 * block described it when it was mounted. */
typedef struct {
    uint16_t signature, attributes;
    uint32_t create_date, modify_date, backup_date;
    uint32_t block_size, total_blocks, free_blocks, first_block, clump_size, write_count;
    uint8_t finder_info[32];
    bool locked; /* write-protected, locked, or a kind Blue Box can't write back */
} fm_disk_info;
/* Mount a folder holding such a disk's files as its volume (a VCB at the
 * end of the queue); its vRefNum. */
int16_t fm_mount_disk(const char *root, const uint8_t *name, int16_t drive, int16_t dref, const fm_disk_info *info,
                      int16_t *vref);
/* The startup disk's folder. */
const char *fm_volume_root(void);
/* A mounted disk's description (false for other volumes). */
bool fm_disk_info_of(int16_t vref, fm_disk_info *out);
/* Every writable disk's open files and blocks written back. */
int16_t fm_flush_disks(void);
/* A host name's Mac name, as the File Manager shows it (Str31). */
void fm_mac_name(const char *host, uint8_t out[32]);

/* The volume notices (finder.c): the routines the Finder asked for with
 * RequestVolumeNotification are told of a volume coming, and of one about
 * to go, which they may refuse (the Finder does while it copies to it);
 * the first error a routine answers.  As System 7.1's and Mac OS 8's
 * Finders read the notice: its length, the event, the volume and, if the
 * going failed, why (the volume is kept).  Nothing is said after a volume
 * has gone: the Finder's routine looks at its volumes again after each
 * notice, and the Finder's own Put Away, still holding the volume it put
 * away, would lose it under itself (Mac OS 8.1's, told so, crashed). */
enum {
    VN_LENGTH = 0, VN_EVENT = 4, VN_VREFNUM = 6, VN_REFCON = 8, VN_RESULT = 12, VN_SIZE = 16,
    VN_MOUNTED = 0, VN_ABOUT_TO_GO_OFFLINE = 1, VN_OFFLINE = 2, VN_ABOUT_TO_UNMOUNT = 3
};
int16_t finder_volume_notice(int16_t event, int16_t vref, int16_t result);

/* Disks on drives programs serve (drivevol.c). */
void drivevol_reset(void);
int16_t drivevol_mount(int16_t drive, gaddr pb);
int16_t drivevol_write_back(int16_t vref);
uint32_t drivevol_free_blocks(int16_t vref);
void drivevol_forget(int16_t vref);
int16_t drivevol_eject(int16_t drive);
int16_t drivevol_disk_inserted(int16_t drive);

/* Folder Manager: a folder type's host folder (made if create). */
int16_t fm_find_folder(uint32_t type, bool create, char *out, size_t outsize);
int16_t fm_find_folder_on(int16_t vref, uint32_t type, bool create, char *out, size_t outsize);
int16_t fm_copy_file(const char *from, const char *dest);
/* The standard folders by index (name NULL: the Desktop or System Folder). */
bool fm_standard_folder(int i, uint32_t *type, const char **name);
/* The folders programs describe (folders.c): one's host folder, and a new run. */
int16_t folders_find_added(uint32_t type, bool create, char *out, size_t outsize);
void folders_reset(void);

/* The Resource Manager by host path (rsrcmgr.c). */
int16_t rm_open_path(const char *path, int8_t perm);
void rm_create_path(const char *path, uint32_t type, uint32_t creator);
bool rm_path_open(const char *path, bool *in_chain, int16_t *refnum);

/* FSRefs (hfsplus.c): one made for a host path, and the path of one. */
void hfs_make_fsref(gaddr ref, const char *path);
int16_t hfs_fsref_path(gaddr ref, char *out, size_t outsize);

/* The HFS Plus calls' state, cleared at each launch (hfsplus.c). */
void hfsplus_reset(void);


/* The File System Manager's utilities (os9rest_fsm.c): FCB slots, working
 * directories. */
int16_t fm_fcb_claim(int16_t *refnum);
int16_t fm_fcb_release(int16_t refnum);
gaddr fm_fcb_addr(int16_t refnum);
int16_t fm_fcb_refnum_at(gaddr fcb);
int fm_fcb_slots(void);
bool fm_fcb_is_claimed(int16_t refnum);
bool fm_fcb_in_use(int16_t refnum);
bool fm_wd_resolve(int16_t ref, int16_t *vref, int32_t *dirid);
int fm_wd_index(int16_t ref);

#endif
