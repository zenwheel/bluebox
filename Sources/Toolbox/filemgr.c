/*
 * File Manager over host folders.
 *
 * One volume, "Macintosh HD" (vRefNum -1, drive 5), is a folder of its own
 * under the user's Library (Application Support/Blue Box/Macintosh HD, or
 * the XDG data directory elsewhere): installers and applications write
 * there freely, and the System Folder lives in it.  The host's files appear
 * in a folder at its root, "Host", but only where access was granted: the
 * application's own folder, the documents it was opened with, and the
 * files chosen in the Open and Save panels (with their folders, so saving
 * through a temporary file works).  Elsewhere the host is invisible and
 * read-only.  The user's home folder ($HOME) is a second folder at the
 * root, "~", so that the paths of the files in it stay short: a program in
 * ~/Games/X sees "Macintosh HD:~:Games:X:", not "Macintosh HD:Host:Users:
 * me:Games:X:" (Alpha reads its folder's path length as a signed byte, and
 * from 128 characters overran a buffer).  Each host object keeps one Mac
 * place and one ID: Host does not list the home folder, and an old path
 * through it ("Host:Users:me:...") resolves to the same objects, whose
 * parents lead up through ~.
 *
 * Directory IDs are assigned on first use (the root is 2).  Working directories
 * give old-style vRefNums.  Files are AppleDouble: the data fork is the host
 * file, the resource fork and Finder info live in the "._" sidecar.  An open
 * fork is held in host memory and written back atomically on close/flush.
 *
 * Names are MacRoman inside the Mac, UTF-8 on the host; '/' in a Mac name is
 * ':' on the host (and ':' cannot occur in a Mac name).
 */
#include <dirent.h>
#include <errno.h>
#ifdef __APPLE__
#include <sys/attr.h>
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "catalog.h"
#include "filemgr_internal.h"
#include "forks.h"
#include "deskacc.h"
#include "tb_internal.h"

enum {
    dirFulErr = -33, dskFulErr = -34, nsvErr = -35, ioErrF = -36, bdNamErr = -37, fnOpnErr = -38, eofErr = -39,
    posErr = -40, tmfoErr = -42, fnfErrF = -43, wPrErr = -44, fLckdErr = -45, fBsyErr = -47, dupFNErr = -48,
    opWrErr = -49, rfNumErr = -51, permErr = -54, wrPermErr = -61, dirNFErr = -120, tmwdoErr = -121, badMovErr = -122,
    wrgVolTypErr = -123, controlErr = -17, statusErr = -18, notOpenErr = -28, volOnLinErr = -55,
};
enum { fsAtMark = 0, fsFromStart, fsFromLEOF, fsFromMark };
enum { fsCurPerm = 0, fsRdPerm, fsWrPerm, fsRdWrPerm, fsRdWrShPerm };

#define VREF -1
#define ROOT_ID 2
#define MAX_DIRS 0xFFFF /* files have entries too, numbered from 0x10000 */
#define MAX_WDS 64
#define FCB_FIRST 32 /* refnum slots below this belong to the Resource Manager */
#define MAX_FCBS 300
/* The startup volume's free allocation blocks (of 32K, out of 65535): a
 * gigabyte, below 32768 because programs read the word signed (EvocatioN
 * multiplies it out with MOVEA.W, and at $C000 found "not enough room"
 * on the disk). */
#define HOST_FREE_BLOCKS 0x7FFF
#define FCB_SLOTS (FCB_FIRST + MAX_FCBS)
#define FCB_LEN 94

uint32_t mac_now(void);

/* A host time as Mac time (local time, seconds since 1904). */
static uint32_t mac_time(time_t t)
{
    struct tm lt;
    localtime_r(&t, &lt);
    return (uint32_t)((int64_t)t + lt.tm_gmtoff + 2082844800LL);
}

/* A host path's modification (and status-change, for "created") times. */
static void host_times(const char *path, uint32_t *created, uint32_t *modified)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        *created = *modified = mac_now();
        return;
    }
#ifdef __APPLE__
    *created = mac_time(st.st_birthtimespec.tv_sec);
#else
    *created = mac_time(st.st_mtime);
#endif
    *modified = mac_time(st.st_mtime);
}

static char root_path[PATH_MAX]; /* the volume's folder */
static char vol_name[32]; /* MacRoman */

/* Further volumes: folders mounted as volumes of their own (a CD or disk
 * the application came on, whose programs look for their files at its
 * root), and the disks on drives a program's driver serves, mounted from
 * a folder their files were copied out to (drivevol.c).  Directory IDs
 * stay global; a mounted root's ID is reported as 2 on its volume, and 2
 * (or no directory) on its refnum means that root. */
#define MAX_MOUNTS 16
typedef struct {
    int16_t vref;
    char name[32]; /* MacRoman, Pascal */
    char root[PATH_MAX];
    int32_t root_id;
    int16_t drive, dref; /* its drive and the drive's driver */
    bool disk;           /* a disk on a program's drive: info says what its MDB did */
    fm_disk_info info;
} mount;
static mount mounts[MAX_MOUNTS];
static int nmounts;
static char pending_mount[MAX_MOUNTS][PATH_MAX], pending_name[MAX_MOUNTS][64];
static int npending;

/* A mount that is the floppy in the internal drive (drive 1, the Sony
 * driver's): the volume of a floppy's image, whose disk is in the drive. */
static bool pending_floppy[MAX_MOUNTS];

void machine_mount_folder(const char *path, const char *name)
{
    if (npending >= MAX_MOUNTS)
        return;
    snprintf(pending_mount[npending], PATH_MAX, "%s", path);
    snprintf(pending_name[npending], 64, "%s", name ? name : "");
    pending_floppy[npending] = false;
    npending++;
}

/* A floppy's volume, its image in the drive (machine_set_floppy): on drive
 * 1 as it was, so a program checking that it was started from the floppy
 * in the internal drive (Flight Simulator 1.0's "must be the startup disk
 * using the internal drive": the default volume's vcbDrvNum) finds it so. */
void machine_mount_floppy_folder(const char *path, const char *name)
{
    int n = npending;
    machine_mount_folder(path, name);
    if (npending > n)
        pending_floppy[n] = true;
}

/* The volumes for the host's file panels: 0 the main one, then the mounts
 * (AppleShare volumes among them). */
int machine_volume_count(void) { return 1 + nmounts; }

bool machine_volume_info(int i, char *name, size_t namesize, char *root, size_t rootsize)
{
    const char *mac, *dir;
    if (i == 0) {
        mac = vol_name;
        dir = root_path;
    } else if (i >= 1 && i <= nmounts) {
        mac = mounts[i - 1].name;
        dir = mounts[i - 1].root;
    } else {
        return false;
    }
    macroman_to_utf8((const uint8_t *)mac + 1, (uint8_t)mac[0], name, namesize);
    snprintf(root, rootsize, "%s", dir);
    return true;
}

static mount *mount_of_vref(int16_t vref)
{
    for (int i = 0; i < nmounts; i++)
        if (mounts[i].vref == vref)
            return &mounts[i];
    return NULL;
}

/* A drive number (a positive vRefNum) names the volume in that drive: the
 * main one's is BOOT_DRIVE, each mounted one's its own.  The floppy drive
 * (1) holds none of Blue Box's volumes. */
static mount *mount_of_drive(int16_t drive)
{
    for (int i = 0; i < nmounts; i++)
        if (mounts[i].drive == drive)
            return &mounts[i];
    return NULL;
}

static mount *mount_of_id(int32_t id)
{
    for (int i = 0; i < nmounts; i++)
        if (mounts[i].root_id == id)
            return &mounts[i];
    return NULL;
}

/* The mounted volume a host path is on, or NULL for the main volume. */
static mount *mount_of_path(const char *host)
{
    mount *best = NULL;
    size_t best_len = 0;
    for (int i = 0; i < nmounts; i++) {
        size_t n = strlen(mounts[i].root);
        if (!strncmp(host, mounts[i].root, n) && (host[n] == '/' || host[n] == 0) && n > best_len) {
            best = &mounts[i];
            best_len = n;
        }
    }
    return best;
}

/* A directory ID as its volume reports it: a mounted root is 2. */
static int32_t out_id(int32_t id) { return mount_of_id(id) ? ROOT_ID : id; }
static bool is_root_id(int32_t id) { return id == ROOT_ID || mount_of_id(id); }
static int16_t vref_of_path(const char *host)
{
    mount *m = mount_of_path(host);
    return m ? m->vref : VREF;
}

/* The folder at the volume's root standing for the host's "/". */
static const char host_folder[] = "Host";

/* The folder at the volume's root standing for the user's home folder,
 * and that folder's canonical host path ("" when there is none to show:
 * no $HOME, "/", or one on the volume). */
static const char home_folder[] = "~";
static char home_path[PATH_MAX];
static char home_override[PATH_MAX];

void machine_set_home_folder(const char *path)
{
    snprintf(home_override, sizeof home_override, "%s", path ? path : "");
}

static bool is_home(const char *host) { return home_path[0] && !strcmp(host, home_path); }

/* The application's folder when it is neither on the volume, in ~ nor on
 * a mounted volume: a folder at the volume's root, under its own name, so
 * that its paths stay short as ~'s do ("" when not shown so).  Through
 * Host:Users:... a program run from a deep folder (the hibernate sweep's)
 * had a path past 127 characters, and Alpha, reading its length as a
 * signed byte, asked for a negative size and overran the block it got. */
static char app_root[PATH_MAX];

static bool is_app_root(const char *host) { return app_root[0] && !strcmp(host, app_root); }
static const char *app_root_base(void) { return strrchr(app_root, '/') + 1; }

/* A host folder shown at the volume's root: Host ("/"), ~ or the
 * application's folder. */
static bool at_root(const char *host) { return !strcmp(host, "/") || is_home(host) || is_app_root(host); }

/* The name a host path has inside the Mac: the root's two folders have
 * theirs, others their own last component. */
static const char *mac_base(const char *host)
{
    if (!strcmp(host, "/"))
        return host_folder;
    if (is_home(host))
        return home_folder;
    const char *base = strrchr(host, '/');
    return base ? base + 1 : host;
}

/* Where host paths may be seen and changed. */
typedef enum { GRANT_TREE, GRANT_FILE } grant_kind;
#define MAX_GRANTS 128
static struct {
    char *path;
    grant_kind kind;
} grants[MAX_GRANTS];
static int ngrants;

/* Directory IDs: index i holds the host path of directory ID i (relative);
 * a file's number is its index and 0x10000.  A hash of the paths finds an
 * index (whole volumes are walked, by catalog searches and iterators). */
static char **dirs;
static int ndirs, dirs_cap;
static int32_t *dir_hash; /* indices; 0 is an empty slot */
static uint32_t dir_hash_size;

static struct {
    bool used;
    int32_t dirid;
} wds[MAX_WDS];
/* Working directories the system opened (the Finder's at launch, the
 * System Folder's for SysEnvirons and BootDrive, Standard File's), as
 * with ioWDProcID 'ERIK': a program's PBCloseWD leaves them open.  (The
 * Dictionary Editor opens the System Folder, which is the same working
 * directory, closes it, and then counted through the closed one's files
 * for ever, each answering dirNFErr.) */
static bool wd_held[MAX_WDS];
/* Each working directory's ioWDProcID, as PBOpenWD was given it when it
 * made it: PBGetWDInfo counts only a given owner's (PowerStation closes
 * the ones its process left open at start up, counting with its own). */
static int32_t wd_proc[MAX_WDS];

static int16_t default_vref = VREF;
static int32_t default_dir = ROOT_ID;

typedef struct {
    bool used;
    bool rsrc;
    bool write;
    bool dirty;
    bool host_text; /* a plain host text file: LF/UTF-8 on disk, CR/MacRoman inside */
    bool claimed;   /* a slot a file system plug-in took (UTAllocateFCB), no file's */
    bool gone;      /* its file changed or went while the program hibernated: I/O errors */
    char path[PATH_MAX];
    uint8_t *buf;
    uint32_t len, cap, pos;
    int32_t parid;
    uint8_t name[32];
    int64_t disk[4]; /* the file as read or last written: size and mtime, its sidecar's (disk_stamp) */
} fcb;

static fcb fcbs[MAX_FCBS];
static void block_maps_reset(void);
static void range_locks_reset(void);
static void range_locks_drop(int16_t rn);

static int16_t fcb_refnum(int i) { return (int16_t)(2 + (FCB_FIRST + i) * 94); }
static fcb *fcb_for(int16_t rn)
{
    if (rn < 2 || (rn - 2) % 94)
        return NULL;
    int i = (rn - 2) / 94 - FCB_FIRST;
    return i >= 0 && i < MAX_FCBS && fcbs[i].used ? &fcbs[i] : NULL;
}

/* A resource file the Resource Manager opened is an open resource fork
 * too: its reference number reads the fork through the File Manager, as on
 * a Mac (installers read their own compressed resources so, from the
 * offsets in the resource map).  Read-only views, each with its own mark. */
static struct {
    int16_t rn;
    const uint8_t *data;
    fcb f;
} rsrc_views[8];

static fcb *fcb_readable(int16_t rn)
{
    fcb *f = fcb_for(rn);
    const uint8_t *data;
    uint32_t len;
    if (f || !rm_fork_of(rn, &data, &len))
        return f;
    int slot = 0;
    for (int i = 0; i < 8; i++) {
        if (rsrc_views[i].rn == rn) {
            slot = i;
            break;
        }
        if (!rsrc_views[i].rn)
            slot = i;
    }
    if (rsrc_views[slot].rn != rn || rsrc_views[slot].data != data) {
        memset(&rsrc_views[slot], 0, sizeof rsrc_views[slot]);
        rsrc_views[slot].rn = rn;
        rsrc_views[slot].data = data;
    }
    f = &rsrc_views[slot].f;
    f->used = f->rsrc = true;
    f->buf = (uint8_t *)data;
    f->len = f->cap = len;
    if (f->pos > len)
        f->pos = len;
    return f;
}

/* Writing through such a number (a fork copied in by FSWrite): the
 * Resource Manager's fork takes the bytes, unless it was opened read-only,
 * and the view follows it, its mark after them. */
static int16_t rsrc_view_write(int16_t rn, fcb *f, uint32_t pos, gaddr buf, uint32_t n, bool eof)
{
    int16_t err;
    if (eof) {
        err = rm_fork_set_eof(rn, pos);
    } else {
        uint8_t *tmp = bb_malloc(n ? n : 1, BB_BYTES);
        if (!tmp)
            return memFullErr;
        gget(tmp, buf, n);
        err = rm_fork_write(rn, pos, tmp, n);
        bb_free(tmp);
    }
    const uint8_t *data;
    uint32_t len;
    if (err || !rm_fork_of(rn, &data, &len))
        return err;
    for (int i = 0; i < 8; i++)
        if (rsrc_views[i].rn == rn)
            rsrc_views[i].data = data;
    f->buf = (uint8_t *)data;
    f->len = f->cap = len;
    f->pos = eof ? (f->pos > len ? len : f->pos) : pos + n;
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Names and paths */

static void mac_to_host(const uint8_t *name, int n, char *out, size_t outsize)
{
    uint8_t tmp[64];
    if (n > 63)
        n = 63;
    for (int i = 0; i < n; i++)
        tmp[i] = name[i] == '/' ? ':' : name[i];
    macroman_to_utf8(tmp, (size_t)n, out, outsize);
}

/* A host name as a Mac name (at most 31 MacRoman bytes).  Longer names keep
 * their first 25 bytes and gain '#' and five hex digits of a hash of the
 * whole name, so they stay distinct and map back (see host_component). */
static int host_to_mac(const char *name, uint8_t *out)
{
    char tmp[NAME_MAX + 1];
    snprintf(tmp, sizeof tmp, "%s", name);
    for (char *p = tmp; *p; p++)
        if (*p == ':')
            *p = '/';
    uint8_t full[NAME_MAX * 2 + 1];
    int n = (int)utf8_to_macroman(tmp, full, sizeof full);
    if (n <= 31) {
        memcpy(out, full, (size_t)n);
        return n;
    }
    uint32_t h = 2166136261u; /* FNV-1a */
    for (const unsigned char *p = (const unsigned char *)name; *p; p++)
        h = (h ^ *p) * 16777619u;
    memcpy(out, full, 25);
    char tail[8];
    snprintf(tail, sizeof tail, "#%05X", h & 0xFFFFF);
    memcpy(out + 25, tail, 6);
    return 31;
}

/* Whether a Mac name (n bytes) is the application's folder's at the root. */
static int mac_char_cmp(const uint8_t *a, const uint8_t *b, int n);
static bool names_app_root(const uint8_t *mac, int n)
{
    if (!app_root[0])
        return false;
    uint8_t m[32];
    int ml = host_to_mac(app_root_base(), m);
    return ml == n && !mac_char_cmp(m, mac, n);
}

static const char *entry_name(const char *dir, const char *n);

/* An existing entry's name as the host spells it: a host that ignores
 * case and how accents are composed (macOS) finds it by others, and one
 * object should have one path (and so one directory ID or file number). */
static void disk_name(const char *full, char *name, size_t namesize)
{
#ifdef __APPLE__
    struct attrlist al = { .bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_NAME };
    struct {
        uint32_t len;
        attrreference_t ref;
        char buf[NAME_MAX * 3 + 1];
    } __attribute__((packed)) out;
    if (getattrlist(full, &al, &out, sizeof out, FSOPT_NOFOLLOW) == 0) {
        const char *n = (const char *)&out.ref + out.ref.attr_dataoffset;
        if (out.ref.attr_length > 1 && (size_t)out.ref.attr_length <= namesize)
            snprintf(name, namesize, "%.*s", (int)out.ref.attr_length - 1, n);
    }
#else
    (void)full, (void)name, (void)namesize;
#endif
}

static int mac_char_cmp(const uint8_t *a, const uint8_t *b, int n)
{
    for (int i = 0; i < n; i++)
        if (mac_char_key(a[i], false, false) != mac_char_key(b[i], false, false))
            return 1;
    return 0;
}

/* The host name in `dir` for a Mac name: the same name when it exists,
 * else an entry whose Mac name matches ignoring case (as HFS does) or that
 * was shortened to it; else the plain conversion (for new files). */
static bool find_component(const char *dir, const uint8_t *mac, int n, char *out, size_t outsize);

static void host_component(const char *dir, const uint8_t *mac, int n, char *out, size_t outsize)
{
    as_ensure_dir(dir[0] ? dir : "/"); /* an AppleShare folder looked into: from the server */
    if (find_component(dir, mac, n, out, outsize))
        return;
    /* Not there: on an AppleShare volume, perhaps added on the server
     * since the folder was listed. */
    as_refresh_dir(dir[0] ? dir : "/");
    find_component(dir, mac, n, out, outsize);
}

static bool find_component(const char *dir, const uint8_t *mac, int n, char *out, size_t outsize)
{
    mac_to_host(mac, n, out, outsize);
    char full[PATH_MAX];
    struct stat st;
    snprintf(full, sizeof full, "%s/%s", dir, out);
    if (lstat(full, &st) == 0) {
        disk_name(full, out, outsize);
        return true;
    }
    if (stat(full, &st) == 0)
        return true;
    char *side = appledouble_sidecar_path(full);
    bool have_side = side && stat(side, &st) == 0;
    bb_free(side);
    if (have_side)
        return true;
    DIR *d = opendir(dir[0] ? dir : "/");
    if (!d)
        return false;
    bool found = false;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *name = entry_name(dir, e->d_name);
        if (!name)
            continue;
        uint8_t m[32];
        int ml = host_to_mac(name, m);
        if (ml == n && !mac_char_cmp(m, mac, n)) {
            snprintf(out, outsize, "%s", name);
            found = true;
            break;
        }
    }
    closedir(d);
    if (!found)
        mac_to_host(mac, n, out, outsize); /* a new file's */
    return found;
}

/* Directories are recorded relative to the volume's folder ("" for its
 * root), or as \1 and the absolute path for the host's ("\1" alone for
 * "/", the Host folder).  Those on the volume keep their IDs from run to
 * run in the catalog. */
#define HOST_MARK '\1'

static uint32_t path_hash(const char *s)
{
    uint32_t h = 2166136261u; /* FNV-1a */
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        h = (h ^ *p) * 16777619u;
    return h;
}

static void hash_insert(int32_t i)
{
    uint32_t h = path_hash(dirs[i]) & (dir_hash_size - 1);
    while (dir_hash[h])
        h = (h + 1) & (dir_hash_size - 1);
    dir_hash[h] = i;
}

static void hash_rebuild(void)
{
    uint32_t size = 1024;
    while (size < (uint32_t)dirs_cap * 2)
        size *= 2;
    bb_free(dir_hash);
    dir_hash = bb_calloc(size, sizeof *dir_hash, BB_BYTES);
    dir_hash_size = size;
    for (int i = ROOT_ID; i < ndirs; i++)
        if (dirs[i])
            hash_insert(i);
}

/* Room in the table for an ID. */
static bool dirs_room(int32_t id)
{
    while (id >= dirs_cap) {
        int cap = dirs_cap ? dirs_cap * 2 : 1024;
        char **nd = bb_realloc(dirs, (size_t)cap * sizeof *nd, BB_TAG(char *));
        if (!nd)
            return false;
        memset(nd + dirs_cap, 0, (size_t)(cap - dirs_cap) * sizeof *nd);
        dirs = nd;
        dirs_cap = cap;
    }
    return true;
}

/* A path at an ID (one the catalog gave it, or the next). */
static int32_t place_dir(int32_t id, const char *rel)
{
    if (id >= MAX_DIRS || !dirs_room(id))
        return 0;
    bb_free(dirs[id]);
    dirs[id] = bb_strdup(rel);
    if (id >= ndirs)
        ndirs = id + 1;
    if (!dir_hash || (uint32_t)ndirs * 2 > dir_hash_size)
        hash_rebuild();
    else
        hash_insert(id);
    return id;
}

/* IDs the catalog keeps stop being given out short of the limit, so a
 * run always has room for the paths it meets (the host's are never kept). */
#define KEPT_IDS_MAX (MAX_DIRS - 4096)

static int32_t dir_id_for(const char *rel)
{
    if (dir_hash)
        for (uint32_t h = path_hash(rel) & (dir_hash_size - 1); dir_hash[h]; h = (h + 1) & (dir_hash_size - 1))
            if (dirs[dir_hash[h]] && !strcmp(dirs[dir_hash[h]], rel))
                return dir_hash[h];
    if (ndirs >= MAX_DIRS)
        return 0;
    /* On the volume, the ID is kept in the catalog (another run may have
     * given the path one, or taken the next ID, meanwhile). */
    if (rel[0] && rel[0] != HOST_MARK && ndirs < KEPT_IDS_MAX && !catalog_add_node(rel, ndirs)) {
        int32_t id = catalog_node_id(rel);
        if (id > ROOT_ID && id < MAX_DIRS && (id >= ndirs || !dirs[id]))
            return place_dir(id, rel);
        int32_t top = catalog_node_id(NULL);
        if (top >= ndirs && top + 1 < KEPT_IDS_MAX && catalog_add_node(rel, top + 1))
            return place_dir(top + 1, rel);
    }
    return place_dir(ndirs, rel);
}

static void load_kept_id(const char *rel, int32_t id, void *ctx)
{
    if (id > ROOT_ID && id < MAX_DIRS && rel[0] && rel[0] != HOST_MARK)
        place_dir(id, rel);
}


static bool host_of_dir(int32_t id, char *out, size_t outsize)
{
    if (id < ROOT_ID || id >= ndirs || !dirs[id])
        return false;
    if (dirs[id][0] == HOST_MARK)
        snprintf(out, outsize, "%s", dirs[id][1] ? dirs[id] + 1 : "/");
    else if (dirs[id][0])
        snprintf(out, outsize, "%s/%s", root_path, dirs[id]);
    else
        snprintf(out, outsize, "%s", root_path);
    return true;
}

/* Whether a host path is inside the volume's own folder. */
static bool on_volume(const char *host)
{
    size_t n = strlen(root_path);
    return !strncmp(host, root_path, n) && (host[n] == '/' || host[n] == 0);
}

/* The recorded form of a host path (see host_of_dir). */
static const char *rel_of(const char *host)
{
    static char buf[PATH_MAX + 2];
    if (on_volume(host)) {
        size_t n = strlen(root_path);
        return host[n] == '/' ? host + n + 1 : host + n;
    }
    snprintf(buf, sizeof buf, "%c%s", HOST_MARK, strcmp(host, "/") ? host : "");
    return buf;
}

/* ---- Access to the host's files ---- */

static bool under(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    if (n == 1 && dir[0] == '/')
        return path[0] == '/';
    return !strncmp(path, dir, n) && (path[n] == '/' || path[n] == 0);
}

static mount *mount_of_path(const char *host);

static void parent_of(const char *path, char *out, size_t outsize)
{
    snprintf(out, outsize, "%s", path);
    char *slash = strrchr(out, '/');
    if (slash && slash != out)
        *slash = 0;
    else if (slash)
        slash[1] = 0;
}

static void canonical_path(const char *path, char *full, size_t size);
static void listings_forget(void);

/* Let the application see and change a host path: a folder and all inside
 * it, or a file and the other files in its folder. */
void fm_grant(const char *path, bool tree)
{
    char full[PATH_MAX];
    canonical_path(path, full, sizeof full); /* a file still to be saved need not exist */
    for (int i = 0; i < ngrants; i++)
        if (!strcmp(grants[i].path, full) && grants[i].kind == (tree ? GRANT_TREE : GRANT_FILE))
            return;
    if (ngrants < MAX_GRANTS) {
        grants[ngrants].path = bb_strdup(full);
        grants[ngrants].kind = tree ? GRANT_TREE : GRANT_FILE;
        ngrants++;
        listings_forget(); /* what a folder lists can change */
    }
}

/* Changes are allowed on the volume, inside granted folders, and to
 * granted files and their neighbours; not on a locked disk. */
static bool granted(const char *path);
static bool writable(const char *path)
{
    mount *m = mount_of_path(path);
    if (m && m->disk && m->info.locked)
        return false;
    return granted(path);
}

static bool granted(const char *path)
{
    if (on_volume(path))
        return true;
    char dir[PATH_MAX];
    parent_of(path, dir, sizeof dir);
    for (int i = 0; i < ngrants; i++) {
        if (grants[i].kind == GRANT_TREE && under(path, grants[i].path))
            return true;
        if (grants[i].kind == GRANT_FILE) {
            char gdir[PATH_MAX];
            parent_of(grants[i].path, gdir, sizeof gdir);
            if (!strcmp(path, grants[i].path) || !strcmp(dir, gdir))
                return true;
        }
    }
    return false;
}

/* Visible: what can be changed, and the folders leading to it. */
static bool visible(const char *path)
{
    if (granted(path))
        return true;
    for (int i = 0; i < ngrants; i++)
        if (under(grants[i].path, path))
            return true;
    return false;
}

static void put_name(gaddr namep, const char *host);
static void put_name_fwd(gaddr namep, const char *host) { put_name(namep, host); }

/* Whether the root lists the Host folder: some granted place is outside
 * the home folder and the application's (inside them, all is shown in ~
 * or that folder). */
static bool host_listed(void)
{
    for (int i = 0; i < ngrants; i++)
        if ((!home_path[0] || !under(grants[i].path, home_path)) && (!app_root[0] || !under(grants[i].path, app_root)))
            return true;
    return false;
}

/* Whether it lists ~: something in the home folder is visible. */
static bool home_listed(void) { return home_path[0] && ngrants && visible(home_path); }

static int32_t parent_id_of(const char *host)
{
    if (is_home(host) || is_app_root(host))
        return ROOT_ID; /* ~ and the application's folder sit at the root, as Host does */
    char tmp[PATH_MAX + 2];
    snprintf(tmp, sizeof tmp, "%s", rel_of(host));
    if (tmp[0] == HOST_MARK && !tmp[1])
        return ROOT_ID; /* the Host folder sits at the root */
    char *slash = strrchr(tmp, '/');
    if (!slash)
        return ROOT_ID;
    *slash = 0;
    return dir_id_for(tmp);
}

/* Directory a (vRefNum, dirID) pair names, or 0. */
static int32_t base_dir(int16_t vref, int32_t dirid, bool hfs)
{
    mount *m = vref > 0 ? mount_of_drive(vref) : mount_of_vref(vref);
    if (!m && vref <= -32000 && vref > -32000 - MAX_WDS && hfs && (dirid == 1 || dirid == ROOT_ID)) {
        /* A working directory's root is its own volume's. */
        int i = -32000 - vref;
        char wpath[PATH_MAX];
        if (wds[i].used && host_of_dir(wds[i].dirid, wpath, sizeof wpath))
            m = mount_of_path(wpath);
    }
    if (m) {
        if (hfs && dirid && dirid != 1 && dirid != ROOT_ID)
            return dirid;
        if (!dirid && default_vref == vref)
            return default_dir;
        return m->root_id;
    }
    if (hfs && dirid)
        return dirid == 1 ? ROOT_ID : dirid;
    if (vref == 0)
        return default_dir;
    if (vref <= -32000 && vref > -32000 - MAX_WDS) {
        int i = -32000 - vref;
        return wds[i].used ? wds[i].dirid : 0;
    }
    if (vref == VREF || vref == BOOT_DRIVE)
        return ROOT_ID;
    return 0;
}

/* Resolve a Mac name relative to a directory into a host path.
 * Returns noErr, with *is_dir set if it names a directory. */
static int16_t resolve(int16_t vref, int32_t dirid, gaddr namep, bool hfs, char *out, size_t outsize)
{
    /* A full pathname ("Volume:...") names its own place: the refnum and
     * directory are ignored, whatever they hold. */
    bool full = false;
    if (namep && rd8(namep) && rd8(namep + 1) != ':') {
        uint8_t nm[256];
        int nn = rd8(namep);
        gget(nm, namep + 1, (uint32_t)nn);
        full = memchr(nm, ':', (size_t)nn) != NULL;
    }
    int32_t dir = full ? ROOT_ID : base_dir(vref, dirid, hfs);
    if (!dir)
        return nsvErr;
    char path[PATH_MAX];
    if (!host_of_dir(dir, path, sizeof path))
        return dirNFErr;
    if (!namep || rd8(namep) == 0) {
        snprintf(out, outsize, "%s", path);
        return noErr;
    }
    uint8_t name[256];
    int n = rd8(namep);
    gget(name, namep + 1, (uint32_t)n);
    int i = 0;
    /* A full path "Volume:..." starts at the root. */
    bool has_colon = memchr(name, ':', (size_t)n) != NULL;
    /* So does a volume's name in the root's parent (fsRtParID), as
     * FSMakeFSSpec gives a volume. */
    bool volume = false;
    if (hfs && dirid == 1 && !has_colon) {
        volume = vol_name[0] == n && !mac_char_cmp(name, (const uint8_t *)vol_name + 1, n);
        for (int k = 0; k < nmounts && !volume; k++)
            volume = mounts[k].name[0] == n && !mac_char_cmp(name, (const uint8_t *)mounts[k].name + 1, n);
    }
    if ((has_colon || volume) && name[0] != ':') {
        while (i < n && name[i] != ':')
            i++;
        snprintf(path, sizeof path, "%s", root_path);
        for (int k = 0; k < nmounts; k++) /* a mounted volume's name */
            if (mounts[k].name[0] == i && !mac_char_cmp(name, (const uint8_t *)mounts[k].name + 1, i))
                snprintf(path, sizeof path, "%s", mounts[k].root);
        i++;
    } else if (name[0] == ':') {
        i = 1;
    }
    while (i < n) {
        int start = i;
        while (i < n && name[i] != ':')
            i++;
        int len = i - start;
        if (len == 0) { /* "::" goes up, no further than the volume's root */
            if (at_root(path)) {
                snprintf(path, sizeof path, "%s", root_path);
            } else if (strcmp(path, root_path) && !(mount_of_path(path) && !strcmp(mount_of_path(path)->root, path))) {
                char *slash = strrchr(path, '/');
                if (slash && slash != path)
                    *slash = 0;
                else if (slash)
                    slash[1] = 0;
            }
        } else if (!strcmp(path, root_path) && len == (int)strlen(host_folder) &&
                   !mac_char_cmp(name + start, (const uint8_t *)host_folder, len)) {
            snprintf(path, sizeof path, "/");
        } else if (!strcmp(path, root_path) && home_path[0] && len == (int)strlen(home_folder) &&
                   !mac_char_cmp(name + start, (const uint8_t *)home_folder, len)) {
            snprintf(path, sizeof path, "%s", home_path);
        } else if (!strcmp(path, root_path) && names_app_root(name + start, len)) {
            snprintf(path, sizeof path, "%s", app_root);
        } else {
            char comp[256];
            host_component(path, name + start, len, comp, sizeof comp);
            size_t pl = strlen(path);
            if (pl && path[pl - 1] == '/')
                pl--;
            snprintf(path + pl, sizeof path - pl, "/%s", comp);
        }
        if (i < n)
            i++;
    }
    snprintf(out, outsize, "%s", path);
    LOGF(LOG_TRAPS, "  name %.*s (vref %d, dir %d) -> %s\n", n, (const char *)name, vref, dirid, path);
    if (!visible(path)) {
        LOGF(LOG_TRAPS, "  (outside the volume and not granted)\n");
        return fnfErrF;
    }
    return noErr;
}

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* A file exists if its data fork does, or only its AppleDouble sidecar
 * (files with an empty data fork are often stored that way). */
bool fm_host_exists(const char *p)
{
    struct stat st;
    if (stat(p, &st) == 0)
        return true;
    char *side = appledouble_sidecar_path(p);
    bool ok = side && stat(side, &st) == 0;
    bb_free(side);
    return ok;
}

static bool exists(const char *p) { return fm_host_exists(p); }

static bool hidden_name(const char *n)
{
    return n[0] == '.' || !strcmp(n, "Icon\r");
}

/* The Mac-visible name for a directory entry, or NULL: sidecars stand for
 * their file when the data fork itself is missing. */
static const char *entry_name(const char *dir, const char *n)
{
    if (n[0] == '.' && n[1] == '_' && n[2]) {
        char full[PATH_MAX];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", dir, n + 2);
        return stat(full, &st) == 0 ? NULL : n + 2;
    }
    return hidden_name(n) ? NULL : n;
}

/* The n-th (1-based) visible entry of a directory; dirs and files mixed, in
 * catalog order.  HFS keys the catalog by the Macintosh collating order of
 * the Mac name (case-insensitive, accents beside their base letter), so we
 * compare the names as the guest sees them, in MacRoman, not the host's
 * UTF-8 bytes.  The host spelling breaks a tie so the order stays stable. */
static int cmp_names(const void *a, const void *b)
{
    const char *x = *(char *const *)a, *y = *(char *const *)b;
    uint8_t mx[32], my[32];
    mx[0] = (uint8_t)host_to_mac(x, mx + 1);
    my[0] = (uint8_t)host_to_mac(y, my + 1);
    int r = hfs_name_compare(mx, my);
    return r ? r : strcmp(x, y);
}

/* The visible entries of a directory, sorted; the volume's root also lists
 * the Host folder (as "/"). */
static char *host_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = bb_host_malloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

/* The folder's entries, sorted, in the host's memory (list_entries keeps
 * them past the call). */
static int list_entries_now(const char *dir, bool files_only, char ***out)
{
    char **names = NULL;
    int count = 0, cap = 0;
    bool root = !strcmp(dir, root_path), host_root = !strcmp(dir, "/");
    as_ensure_dir(dir);
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        const char *name = entry_name(dir, e->d_name);
        if (!name)
            continue;
        char full[PATH_MAX];
        snprintf(full, sizeof full, "%s/%s", host_root ? "" : dir, name);
        if (files_only && is_dir(full))
            continue;
        if (!on_volume(full) && !visible(full))
            continue;
        /* The volume's own folder is the volume, not a folder inside Host:
         * listed in its host folder too (when a granted folder beside it,
         * such as the library's, makes that one visible) it closed a loop,
         * Macintosh HD:Host:Users:...:Blue Box:Macintosh HD.  Greg's Browser
         * adds up a folder's size by walking it, and went round the loop
         * until its thread's stack ran down over its code. */
        if (!strcmp(full, root_path) && !on_volume(dir))
            continue;
        /* So is a mounted volume's (the application's folder): its root
         * is directory 2 of that volume, and listed in Host as well it
         * made Macintosh HD's root its own descendant.  Fastback Plus
         * walked the volume to back it up and went round until it gave
         * up deeper than 111 folders. */
        mount *m = mount_of_path(full);
        if (m && !strcmp(m->root, full) && mount_of_path(dir) != m)
            continue;
        if (root && (!strcmp(name, host_folder) || !strcmp(name, home_folder) ||
                     (app_root[0] && !strcmp(name, app_root_base()))))
            continue; /* the Host, ~ and application's folders' names are taken */
        /* The home folder is ~, at the root, and nowhere else: listed in
         * Host:Users too, its files had two paths and two parents.  So is
         * the application's folder, when at the root. */
        if (is_home(full) || is_app_root(full))
            continue;
        if (count == cap) {
            cap = cap ? cap * 2 : 32;
            names = bb_host_realloc(names, (size_t)cap * sizeof *names);
        }
        names[count++] = host_strdup(name);
    }
    if (d)
        closedir(d);
    for (int k = 0; root && !files_only && k < 3; k++) {
        if (!(k == 2 ? app_root[0] != 0 : k ? home_listed() : host_listed()))
            continue;
        if (count == cap)
            names = bb_host_realloc(names, (size_t)(cap = cap ? cap * 2 : 32) * sizeof *names);
        names[count++] = host_strdup(k == 2 ? app_root_base() : k ? home_folder : host_folder);
    }
    if (count)
        qsort(names, (size_t)count, sizeof *names, cmp_names);
    *out = names;
    return count;
}

/* The last few listings of folders on the volume, kept while the folder's
 * own times say no entry has come, gone or been renamed since: a program
 * going through a folder by index (PBGetFInfo with ioFDirIndex 1, 2, 3 ...)
 * had it read and every entry looked at again for each one; Final Draft's
 * look through a folder of a few hundred files took minutes.  What a
 * folder off the volume, and the root's own folders (Host, ~, the
 * application's), follow the run's grants and mounts, so a change to them
 * forgets them all.  (Final Draft goes through the root by index without
 * end: hundreds of thousands of listings of it a minute.  The Host folder,
 * the whole host's root, is listed each time.)  The host's memory: tracked
 * blocks here were freed by a restore under these pointers, and freed
 * again by the next listing. */
enum { NLISTINGS = 4 };
/* A stat's times to the nanosecond: Darwin's names and POSIX 2008's. */
#ifdef __APPLE__
#define ST_MTIM(st) ((st).st_mtimespec)
#define ST_CTIM(st) ((st).st_ctimespec)
#else
#define ST_MTIM(st) ((st).st_mtim)
#define ST_CTIM(st) ((st).st_ctim)
#endif
BB_HOST static struct {
    char *dir;
    bool files_only;
    dev_t dev;
    ino_t ino;
    struct timespec mtime, ctime;
    int count;
    char **names;
} listings[NLISTINGS];
BB_HOST static unsigned listings_next;

/* The volume's counts (volume_counts) are to be made again: something was
 * created or removed through the File Manager or by Blue Box itself. */
BB_HOST static bool counts_stale;

void fm_volume_changed(void) { counts_stale = true; }

static void names_free(char **names, int count)
{
    for (int i = 0; i < count; i++)
        bb_host_free(names[i]);
    bb_host_free(names);
}

static void listings_forget(void)
{
    for (int k = 0; k < NLISTINGS; k++) {
        names_free(listings[k].names, listings[k].count);
        bb_host_free(listings[k].dir);
        listings[k].names = NULL;
        listings[k].dir = NULL;
        listings[k].count = 0;
    }
}

static int list_entries(const char *dir, bool files_only, char ***out)
{
    struct stat st;
    as_ensure_dir(dir);
    bool keep = strcmp(dir, "/") && stat(dir, &st) == 0;
    int k = -1;
    for (int i = 0; keep && i < NLISTINGS && k < 0; i++)
        if (listings[i].dir && listings[i].files_only == files_only && !strcmp(listings[i].dir, dir))
            k = i;
    if (k >= 0 && (listings[k].dev != st.st_dev || listings[k].ino != st.st_ino ||
                   memcmp(&listings[k].mtime, &ST_MTIM(st), sizeof ST_MTIM(st)) ||
                   memcmp(&listings[k].ctime, &ST_CTIM(st), sizeof ST_CTIM(st))))
        k = -1; /* changed: listed again below, over the old one */
    if (k < 0) {
        char **names;
        int count = list_entries_now(dir, files_only, &names);
        if (!keep) {
            *out = count ? bb_malloc((size_t)count * sizeof **out, BB_TAG(char *)) : NULL;
            for (int i = 0; i < count; i++)
                (*out)[i] = bb_strdup(names[i]);
            names_free(names, count);
            return count;
        }
        for (int i = 0; i < NLISTINGS && k < 0; i++)
            if (listings[i].dir && listings[i].files_only == files_only && !strcmp(listings[i].dir, dir))
                k = i;
        if (k < 0)
            k = (int)(listings_next++ % NLISTINGS);
        names_free(listings[k].names, listings[k].count);
        bb_host_free(listings[k].dir);
        listings[k].dir = host_strdup(dir);
        listings[k].files_only = files_only;
        listings[k].dev = st.st_dev;
        listings[k].ino = st.st_ino;
        listings[k].mtime = ST_MTIM(st);
        listings[k].ctime = ST_CTIM(st);
        listings[k].count = count;
        listings[k].names = names;
    }
    int count = listings[k].count;
    char **names = count ? bb_malloc((size_t)count * sizeof *names, BB_TAG(char *)) : NULL;
    for (int i = 0; i < count; i++)
        names[i] = bb_strdup(listings[k].names[i]);
    *out = names;
    return count;
}

/* The host path of a name list_entries gave: at the root, Host is "/"
 * and ~ the home folder. */
static void entry_path(const char *dir, const char *name, char *out, size_t outsize)
{
    if (!strcmp(dir, root_path) && !strcmp(name, host_folder))
        snprintf(out, outsize, "/");
    else if (!strcmp(dir, root_path) && !strcmp(name, home_folder) && home_path[0])
        snprintf(out, outsize, "%s", home_path);
    else if (!strcmp(dir, root_path) && app_root[0] && !strcmp(name, app_root_base()))
        snprintf(out, outsize, "%s", app_root);
    else
        snprintf(out, outsize, "%s/%s", strcmp(dir, "/") ? dir : "", name);
}

static bool nth_entry(const char *dir, int n, bool files_only, char *out, size_t outsize)
{
    char **names;
    if (n == 1)
        as_refresh_dir(dir); /* an enumeration starting: an AppleShare folder's listing brought up to date */
    int count = list_entries(dir, files_only, &names);
    bool ok = n >= 1 && n <= count;
    if (ok)
        entry_path(dir, names[n - 1], out, outsize);
    for (int i = 0; i < count; i++)
        bb_free(names[i]);
    bb_free(names);
    return ok;
}

static int count_entries(const char *dir)
{
    char **names;
    int count = list_entries(dir, false, &names);
    for (int i = 0; i < count; i++)
        bb_free(names[i]);
    bb_free(names);
    return count;
}

/* A host path's Mac name as a Pascal string (host memory, Str31). */
static void host_pname(uint8_t out[32], const char *host)
{
    out[0] = (uint8_t)host_to_mac(mac_base(host), out + 1);
}

void fm_mac_name(const char *host, uint8_t out[32]) { host_pname(out, host); }

static void put_name(gaddr namep, const char *host)
{
    if (!namep)
        return;
    uint8_t mac[32];
    int n = host_to_mac(mac_base(host), mac);
    wr8(namep, (uint8_t)n);
    gput(namep + 1, mac, (uint32_t)n);
}

/* ---------------------------------------------------------------------- */
/* Setup */

/* ---------------------------------------------------------------------- */
/* The FCB table and the volume's control block, as applications read them
 * directly (FCBSPtr, FSFCBLen, VCBQHdr).  An access path's refnum is its
 * FCB's offset in the table; the Resource Manager's files are included. */

static gaddr fcb_table, the_vcb;

/* A mounted volume's control block, at the end of the queue: a folder's
 * is locked, as a CD is; a disk's says what its master directory block
 * does. */
static void add_vcb(const mount *m)
{
    gaddr mv = mm_new_ptr_in(rd32(LM_SysZone), VCB_SIZEOF, true);
    if (!mv || !the_vcb)
        return;
    gmemcpy(mv, the_vcb, VCB_SIZEOF);
    wr32(mv, 0);
    uint32_t vc, vm;
    host_times(m->root, &vc, &vm);
    wr32(mv + VCB_vcbCrDate_off, vc);
    wr32(mv + VCB_vcbLsMod_off, vm);
    wr16(mv + VCB_vcbAtrb_off, 0x8080); /* locked */
    if (m->disk) {
        const fm_disk_info *in = &m->info;
        wr16(mv + VCB_vcbSigWord_off, in->signature);
        wr32(mv + VCB_vcbCrDate_off, in->create_date);
        wr32(mv + VCB_vcbLsMod_off, in->modify_date);
        wr16(mv + VCB_vcbAtrb_off, (uint16_t)(in->locked ? 0x8080 : 0));
        wr16(mv + VCB_vcbNmAlBlks_off, (uint16_t)in->total_blocks);
        wr32(mv + VCB_vcbAlBlkSiz_off, in->block_size);
        wr32(mv + VCB_vcbClpSiz_off, in->clump_size);
        wr16(mv + VCB_vcbFreeBks_off, (uint16_t)in->free_blocks);
        gput(mv + VCB_vcbFndrInfo_off, in->finder_info, 32);
    } else {
        gmemset(mv + VCB_vcbFndrInfo_off, 0, 32);
    }
    gput(mv + VCB_vcbVN_off, m->name, (uint32_t)m->name[0] + 1);
    wr16(mv + VCB_vcbDrvNum_off, (uint16_t)m->drive);
    wr16(mv + VCB_vcbDRefNum_off, (uint16_t)m->dref);
    wr16(mv + VCB_vcbVRefNum_off, (uint16_t)m->vref);
    gaddr last = rd32(LM_VCBQHdr + 6);
    if (last)
        wr32(last, mv); /* qLink */
    else
        wr32(LM_VCBQHdr + 2, mv);
    wr32(LM_VCBQHdr + 6, mv);
}

static void volume_finder_info(const mount *m, uint8_t out[32]);

static void guest_tables_init(void)
{
    gaddr zone = rd32(LM_SysZone);
    uint32_t size = 2 + FCB_SLOTS * FCB_LEN;
    fcb_table = mm_new_ptr_in(zone, size, true);
    wr16(fcb_table, (uint16_t)size);
    wr32(LM_FCBSPtr, fcb_table);
    wr16(LM_FSFCBLen, FCB_LEN);
    gaddr v = the_vcb = mm_new_ptr_in(zone, VCB_SIZEOF, true);
    wr16(v + VCB_vcbSigWord_off, 0x4244);
    uint32_t vc, vm;
    host_times(root_path, &vc, &vm);
    wr32(v + VCB_vcbCrDate_off, vc);
    wr32(v + VCB_vcbLsMod_off, vm);
    wr16(v + VCB_vcbNmAlBlks_off, 0xFFFF);
    wr32(v + VCB_vcbAlBlkSiz_off, 32768);
    wr32(v + VCB_vcbClpSiz_off, 32768);
    wr16(v + VCB_vcbFreeBks_off, HOST_FREE_BLOCKS);
    gput(v + VCB_vcbVN_off, vol_name, (uint32_t)vol_name[0] + 1);
    /* The Finders read the volume's Finder information from here: the
     * blessed folder (Mac OS 8's badges it, and makes the volume's objects
     * once the System file is found in it: finder.c) and the folders open
     * at Shut Down, chained. */
    uint8_t fi[32];
    volume_finder_info(NULL, fi);
    gput(v + VCB_vcbFndrInfo_off, fi, 32);
    wr16(v + VCB_vcbDrvNum_off, BOOT_DRIVE);
    wr16(v + VCB_vcbDRefNum_off, (uint16_t)(-1 - DISK_DRIVER_UNIT));
    wr16(v + VCB_vcbVRefNum_off, (uint16_t)VREF);
    wr16(LM_VCBQHdr, 0);
    wr32(LM_VCBQHdr + 2, v);
    wr32(LM_VCBQHdr + 6, v);
    /* The mounted volumes follow, each its own VCB on its own drive. */
    for (int i = 0; i < nmounts; i++)
        add_vcb(&mounts[i]);
    wr32(LM_DefVCBPtr, v);
    /* The drive queue: drive 1 is the internal floppy drive, empty unless
     * a floppy image was given (backup programs and disk tools look for it
     * and wait for a disk there); the volume is on its SCSI disk's drive,
     * and each mounted volume has its drive too, on the CD driver
     * (programs look up the drive a volume reports and its driver, as
     * Prince of Persia 2's Mohawk engine does for its CD).  Four flag bytes
     * precede an element: write-protected, a disk in place (fixed, or
     * ejectable for a mounted one), installed, one side. */
    wr16(LM_DrvQHdr, 0);
    wr32(LM_DrvQHdr + 2, 0);
    wr32(LM_DrvQHdr + 6, 0);
    sony_install_drive(zone);
    for (int i = -1; i < nmounts; i++) {
        gaddr dq = mm_new_ptr_in(zone, 4 + DrvQEl_SIZEOF, true);
        if (!dq)
            break;
        wr8(dq, i < 0 ? 0 : 0x80);
        wr8(dq + 1, i < 0 ? 8 : 1);
        wr8(dq + 2, 1);
        gaddr e = dq + 4;
        wr16(e + DrvQEl_qType_off, 1); /* dQDrvSz2 is valid */
        wr16(e + DrvQEl_dQDrive_off, (uint16_t)(i < 0 ? BOOT_DRIVE : mounts[i].drive));
        wr16(e + DrvQEl_dQRefNum_off, (uint16_t)(i < 0 ? -1 - DISK_DRIVER_UNIT : mounts[i].dref));
        wr16(e + DrvQEl_dQDrvSz_off, 0); /* 2 GB in 512-byte blocks */
        wr16(e + DrvQEl_dQDrvSz2_off, 0x40);
        if (rd32(LM_DrvQHdr + 6))
            wr32(rd32(LM_DrvQHdr + 6), e); /* qLink */
        else
            wr32(LM_DrvQHdr + 2, e);
        wr32(LM_DrvQHdr + 6, e);
    }
}

static void canonical_path(const char *path, char *full, size_t size);

void fm_fcb_record(int16_t rn, const char *given, bool rsrc, bool write, uint32_t eof, uint32_t pos)
{
    if (!fcb_table || rn < 2 || (rn - 2) % FCB_LEN || rn >= 2 + FCB_SLOTS * FCB_LEN)
        return;
    /* The folder's ID by the path's canonical form, as the catalog has it:
     * a program opened by a path through a symbolic link (/tmp, /var) had
     * its file's parent counted as another folder. */
    char path[PATH_MAX];
    canonical_path(given, path, sizeof path);
    gaddr f = fcb_table + (uint32_t)rn;
    gmemset(f, 0, FCB_LEN);
    wr32(f, (uint32_t)dir_id_for(rel_of(path)) + 0x10000); /* fcbFlNum: never 0 while open */
    wr8(f + 4, (uint8_t)((write ? 0x01 : 0) | (rsrc ? 0x02 : 0)));
    wr32(f + 8, eof);
    wr32(f + 12, (eof + 511) & ~511u);
    wr32(f + 16, pos);
    wr32(f + 20, the_vcb);
    wr32(f + 58, (uint32_t)parent_id_of(path));
    uint8_t name[32];
    host_pname(name, path);
    gput(f + 62, name, (uint32_t)name[0] + 1);
}

void fm_fcb_forget(int16_t rn)
{
    if (fcb_table && rn >= 2 && (rn - 2) % FCB_LEN == 0 && rn < 2 + FCB_SLOTS * FCB_LEN)
        gmemset(fcb_table + (uint32_t)rn, 0, FCB_LEN);
}

void fm_fcb_eof(int16_t rn, uint32_t eof)
{
    if (fcb_table && rn >= 2 && (rn - 2) % FCB_LEN == 0 && rn < 2 + FCB_SLOTS * FCB_LEN) {
        wr32(fcb_table + (uint32_t)rn + 8, eof);
        wr32(fcb_table + (uint32_t)rn + 12, (eof + 511) & ~511u);
    }
}

static gaddr spec_pb_block;
void fm_reset(void) { fcb_table = the_vcb = spec_pb_block = 0; }

static void fcb_sync(int16_t rn)
{
    fcb *f = fcb_for(rn);
    if (f && fcb_table) {
        fm_fcb_eof(rn, f->len);
        wr32(fcb_table + (uint32_t)rn + 16, f->pos);
    }
}

static const char *disk_path(void);
static const char *system_folder_path(void);
static void dt_reset(void);

/* Whether a host name, as a Mac name, is one the volume's root has
 * already: Host, ~, or an entry of its own. */
static bool root_name_taken(const char *name)
{
    uint8_t m[32];
    int n = host_to_mac(name, m);
    if ((n == (int)strlen(host_folder) && !mac_char_cmp(m, (const uint8_t *)host_folder, n)) ||
        (n == (int)strlen(home_folder) && !mac_char_cmp(m, (const uint8_t *)home_folder, n)))
        return true;
    DIR *d = opendir(root_path);
    struct dirent *e;
    bool taken = false;
    while (d && !taken && (e = readdir(d))) {
        const char *en = entry_name(root_path, e->d_name);
        uint8_t em[32];
        int el = en ? host_to_mac(en, em) : 0;
        taken = en && el == n && !mac_char_cmp(em, m, n);
    }
    if (d)
        closedir(d);
    return taken;
}

void fm_init(const char *app_dir)
{
    /* The volume is its own folder; the application's folder (on it or
     * granted on the host) is the default directory. */
    char disk[PATH_MAX];
    if (!realpath(disk_path(), disk))
        snprintf(disk, sizeof disk, "%s", disk_path());
    snprintf(root_path, sizeof root_path, "%s", disk);
    /* The home folder, as ~ (machine_set_home_folder, else $HOME); none
     * when it is the host's root or inside the volume's folder. */
    const char *home = home_override[0] ? home_override : getenv("HOME");
    if (!home || !*home || !realpath(home, home_path) || !strcmp(home_path, "/") || on_volume(home_path) ||
        !is_dir(home_path))
        home_path[0] = 0;
    for (int i = 0; i < ngrants; i++) {
        bb_free(grants[i].path);
        grants[i].path = NULL;
    }
    ngrants = 0;
    listings_forget();
    for (int i = 0; i < ndirs; i++) {
        bb_free(dirs[i]);
        dirs[i] = NULL;
    }
    ndirs = ROOT_ID;
    bb_free(dir_hash);
    dir_hash = NULL;
    /* The catalog beside the Macintosh HD folder, with the IDs it keeps. */
    char cat[PATH_MAX + 32];
    snprintf(cat, sizeof cat, "%s", disk);
    char *cut = strrchr(cat, '/');
    if (cut)
        snprintf(cut, sizeof cat - (size_t)(cut - cat), "/Catalog.sqlite");
    catalog_set_path(cat);
    place_dir(ROOT_ID, ""); /* the root, 2 */
    catalog_nodes(load_kept_id, NULL);
    memset(wds, 0, sizeof wds);
    memset(wd_held, 0, sizeof wd_held);
    memset(wd_proc, 0, sizeof wd_proc);
    for (int i = 0; i < MAX_FCBS; i++)
        bb_free(fcbs[i].buf);
    memset(fcbs, 0, sizeof fcbs);
    dt_reset();
    block_maps_reset();
    range_locks_reset();
    char app[PATH_MAX];
    if (!realpath(app_dir, app))
        snprintf(app, sizeof app, "%s", app_dir);
    fm_grant(app, true);
    char sys[PATH_MAX];
    if (realpath(system_folder_path(), sys) && !on_volume(sys))
        fm_grant(sys, true); /* set elsewhere (machine_set_system_folder) */
    /* Folders mounted as volumes of their own (machine_mount_folder). */
    drivevol_reset();
    nmounts = 0;
    listings_forget();
    for (int i = 0; i < npending && nmounts < MAX_MOUNTS; i++) {
        mount *m = &mounts[nmounts];
        if (!realpath(pending_mount[i], m->root))
            continue;
        fm_grant(m->root, true);
        m->vref = (int16_t)(-2 - nmounts);
        m->drive = (int16_t)(BOOT_DRIVE + 1 + nmounts);
        m->dref = (int16_t)(-1 - CD_UNIT);
        if (pending_floppy[i]) {
            m->drive = FLOPPY_DRIVE;
            m->dref = -5; /* .Sony */
        }
        m->disk = false;
        m->root_id = dir_id_for(rel_of(m->root));
        uint8_t mac[64];
        size_t n = utf8_to_macroman(pending_name[i][0] ? pending_name[i] : strrchr(m->root, '/') + 1, mac, 27);
        m->name[0] = (char)n;
        memcpy(m->name + 1, mac, n);
        nmounts++;
    }
    npending = 0; /* for this launch */
    hfsplus_reset();
    folders_reset();
    app_root[0] = 0;
    if (!on_volume(app) && strcmp(app, "/") && !(home_path[0] && under(app, home_path)) && !mount_of_path(app) &&
        !root_name_taken(strrchr(app, '/') + 1))
        snprintf(app_root, sizeof app_root, "%s", app);
    default_dir = dir_id_for(rel_of(app));
    mount *am = mount_of_path(app);
    default_vref = am ? am->vref : VREF;
    listings_forget(); /* the root's own folders are set */
    static const char name[] = "Macintosh HD";
    vol_name[0] = (char)(sizeof name - 1);
    memcpy(vol_name + 1, name, sizeof name - 1);
    wr16(LM_DefVRefNum, (uint16_t)VREF);
    wr16(LM_SFSaveDisk, (uint16_t)(-VREF));
    wr32(LM_CurDirStore, (uint32_t)default_dir);
    wr16(LM_BootDrive, (uint16_t)fm_system_vref());
    guest_tables_init();
    /* The System file's resource fork is open at SysMap's refnum, and the
     * FCB says so: the System file in the System Folder (CoolType walks
     * the resource chain and asks PBGetFCBInfo where each map is from). */
    const uint8_t *sysfork;
    uint32_t syslen;
    int16_t sysrn = (int16_t)rd16(LM_SysMap);
    if (rm_fork_of(sysrn, &sysfork, &syslen)) {
        char sysfile[PATH_MAX];
        snprintf(sysfile, sizeof sysfile, "%s/System", sys[0] ? sys : system_folder_path());
        fm_fcb_record(sysrn, sysfile, true, false, syslen, 0);
    }
}

/* The canonical form of a host path that need not exist yet: its folder
 * resolved (symbolic links and all), then its name. */
static void canonical_path(const char *path, char *full, size_t size)
{
    if (realpath(path, full))
        return;
    char dir[PATH_MAX], rdir[PATH_MAX];
    parent_of(path, dir, sizeof dir);
    const char *base = strrchr(path, '/');
    if (base && realpath(dir, rdir))
        snprintf(full, size, "%s%s", strcmp(rdir, "/") ? rdir : "", base);
    else
        snprintf(full, size, "%s", path);
}

/* An FSSpec for a host path (the file need not exist). */
void fm_spec_for_path(const char *path, gaddr spec)
{
    char full[PATH_MAX];
    canonical_path(path, full, sizeof full);
    wr16(spec + FSSpec_vRefNum_off, (uint16_t)vref_of_path(full));
    wr32(spec + FSSpec_parID_off, (uint32_t)out_id(parent_id_of(full))); /* ~'s is the root */
    put_name_fwd(spec + FSSpec_name_off, full);
    /* A volume is named in the root's parent, fsRtParID, as FSMakeFSSpec
     * gives it: an alias to the startup disk resolved to a file of the
     * disk's name in its own root (AppleScript's path to startup disk). */
    if (fm_is_volume_root(full))
        wr32(spec + FSSpec_parID_off, 1);
}

/* Host path for an (vRefNum, dirID, name) triple; used by the Resource Manager. */
bool fm_host_path(int16_t vref, int32_t dirid, gaddr name, bool hfs, char *out, size_t outsize)
{
    return resolve(vref, dirid, name, hfs, out, outsize) == noErr;
}

/* ---------------------------------------------------------------------- */
/* Plain host files */

/* Classic type and creator of a host file without a sidecar, by its
 * extension; text is converted on the way in and out. */
static const struct {
    const char *ext;
    const char *type, *creator;
    bool text;
} implied_map[] = {
    { "txt", "TEXT", "ttxt", true }, { "text", "TEXT", "ttxt", true }, { "md", "TEXT", "ttxt", true },
    { "c", "TEXT", "ttxt", true },   { "h", "TEXT", "ttxt", true },    { "s", "TEXT", "ttxt", true },
    { "html", "TEXT", "ttxt", true }, { "csv", "TEXT", "ttxt", true }, { "log", "TEXT", "ttxt", true },
    { "pict", "PICT", "ttxt", false }, { "pct", "PICT", "ttxt", false },
    /* The rest as Internet Config's standard mappings give them. */
    { "mod", "STrk", "SNPL", false }, { "xm", "XM  ", "SNPL", false }, { "s3m", "S3M ", "SNPL", false },
    { "mid", "Midi", "TVOD", false }, { "midi", "Midi", "TVOD", false },
    { "aif", "AIFF", "TVOD", false }, { "aiff", "AIFF", "TVOD", false }, { "aifc", "AIFC", "TVOD", false },
    { "wav", "WAVE", "TVOD", false }, { "au", "ULAW", "TVOD", false }, { "snd", "ULAW", "TVOD", false },
    { "mp3", "MPG3", "TVOD", false }, { "mov", "MooV", "TVOD", false }, { "qt", "MooV", "TVOD", false },
    { "mpg", "MPEG", "TVOD", false }, { "mpeg", "MPEG", "TVOD", false },
    { "gif", "GIFf", "ogle", false }, { "jpg", "JPEG", "ogle", false }, { "jpeg", "JPEG", "ogle", false },
    { "png", "PNGf", "ogle", false }, { "tif", "TIFF", "ogle", false }, { "tiff", "TIFF", "ogle", false },
    { "bmp", "BMPp", "ogle", false },
    /* Word processors' documents, as Word and Easy Open's translators
     * know them (the Translation Manager's host translators read them). */
    { "rtf", "RTF ", "MSWD", false }, { "doc", "W8BN", "MSWD", false }, { "docx", "WXBN", "MSWD", false },
    { "odt", "ODT ", "????", false },
    /* ICC profiles: ColorSync's (a host's .icc file in the ColorSync
     * Profiles folder is one of its profiles). */
    { "icc", "prof", "sync", false }, { "icm", "prof", "sync", false },
};

/* A host file's type and creator by its extension (implied_map): 2 for
 * text, 1 for another, 0 for none. */
static int implied_type(const char *path, uint8_t finfo[16])
{
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    if (!dot || (slash && dot < slash))
        return 0;
    for (size_t i = 0; i < sizeof implied_map / sizeof implied_map[0]; i++) {
        if (strcasecmp(dot + 1, implied_map[i].ext))
            continue;
        memset(finfo, 0, 16);
        memcpy(finfo, implied_map[i].type, 4);
        memcpy(finfo + 4, implied_map[i].creator, 4);
        return implied_map[i].text ? 2 : 1;
    }
    return 0;
}

int machine_file_type_extensions(uint32_t type, const char **out, int max)
{
    int n = 0;
    for (size_t i = 0; i < sizeof implied_map / sizeof implied_map[0] && n < max; i++) {
        const char *t = implied_map[i].type;
        if (((uint32_t)(uint8_t)t[0] << 24 | (uint32_t)(uint8_t)t[1] << 16 | (uint32_t)(uint8_t)t[2] << 8 |
             (uint8_t)t[3]) == type)
            out[n++] = implied_map[i].ext;
    }
    return n;
}

/* A sidecar adds nothing to a host text file whose type its extension
 * already gives, with no resource fork and no Finder flags that matter. */
static bool sidecar_redundant(const char *path, const mac_file *mf)
{
    uint8_t implied[16];
    if (implied_type(path, implied) != 2 || mf->rsrc_len || mf->comment_len)
        return false;
#ifndef UF_IMMUTABLE
    if (fm_locked(path)) /* the sidecar holds its lock */
        return false;
#endif
    if (!mf->has_finder_info)
        return true;
    bool untyped = !memcmp(mf->finder_info, "\0\0\0\0", 4);
    uint16_t flags = (uint16_t)(mf->finder_info[8] << 8 | mf->finder_info[9]);
    return (untyped || !memcmp(mf->finder_info, implied, 4)) && !(flags & ~0x0100u);
}

/* Where a Finder put plain host text (a file kept without a sidecar): its
 * icon's place, its Finder flags (has been inited) and folder, and its
 * extended Finder information, in the catalog by its path.  Dropped with
 * the sidecar, the place was lost, and Mac OS 8.1's Finder, finding the
 * file unplaced again each time it looked, placed it again and again;
 * meanwhile its icon was drawn at (-1, -1), under the menu bar. */
static void keep_host_text_layout(const char *path, const uint8_t finder_info[32])
{
    uint8_t none[32] = { 0 };
    if (memcmp(finder_info + 8, none, 8) || memcmp(finder_info + 16, none, 16))
        catalog_set_dirinfo(path, finder_info, finder_info + 16);
    else
        catalog_moved(path, NULL);
}

static void host_text_layout(const char *path, uint8_t finder_info[32])
{
    uint8_t fi[16], fx[16];
    if (!catalog_get_dirinfo(path, fi, fx))
        return;
    memcpy(finder_info + 8, fi + 8, 8);
    memcpy(finder_info + 16, fx, 16);
}

/* Classic type and creator for a host file without a meaningful sidecar,
 * from its extension (or from its sidecar's Finder info).  Returns true for
 * text kept as host text (UTF-8, host line ends): a text extension, no
 * resource fork, and a text type (TEXT or ttro), with or without a sidecar
 * holding Finder info such as the stationery flag. */
static bool host_file_type(const char *path, uint8_t finfo[16])
{
    uint8_t implied[16];
    int kind = implied_type(path, implied);
    char *side = appledouble_sidecar_path(path);
    bool has_side = (side && exists(side)) || appledouble_has_native(path);
    bb_free(side);
    if (!has_side) {
        if (kind)
            memcpy(finfo, implied, 16);
        return kind == 2;
    }
    mac_file mf;
    char err[256];
    if (!appledouble_read(path, &mf, err, sizeof err))
        return false;
#ifndef UF_IMMUTABLE
    if (!mf.has_finder_info && !mf.rsrc_len) { /* a sidecar holding only the lock (fork_set_locked) */
        mac_file_free(&mf);
        if (kind)
            memcpy(finfo, implied, 16);
        return kind == 2;
    }
#endif
    bool typed = mf.has_finder_info && memcmp(mf.finder_info, "\0\0\0\0", 4);
    bool text_type = !typed || !memcmp(mf.finder_info, "TEXT", 4) || !memcmp(mf.finder_info, "ttro", 4);
    bool text = kind == 2 && mf.rsrc_len == 0 && text_type;
    if (text) {
        if (typed)
            memcpy(finfo, mf.finder_info, 16);
        else
            memcpy(finfo, implied, 16);
    }
    mac_file_free(&mf);
    return text;
}

/* Host text (UTF-8, LF or CRLF) to classic text (MacRoman, CR). */
static uint8_t *text_in(const uint8_t *b, size_t n, size_t *out_n)
{
    char *z = bb_malloc(n + 1, BB_BYTES);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (b[i] == '\r' && i + 1 < n && b[i + 1] == '\n')
            continue;
        z[k++] = b[i] == '\n' ? '\r' : (char)b[i];
    }
    z[k] = 0;
    uint8_t *out = bb_malloc(k + 1, BB_BYTES);
    *out_n = utf8_to_macroman(z, out, k);
    bb_free(z);
    return out;
}

/* Classic text back to host text. */
static uint8_t *text_out(const uint8_t *b, size_t n, size_t *out_n)
{
    char *out = bb_malloc(n * 3 + 1, BB_BYTES);
    size_t k = macroman_to_utf8(b, n, out, n * 3 + 1);
    for (size_t i = 0; i < k; i++)
        if (out[i] == '\r')
            out[i] = '\n';
    *out_n = k;
    return (uint8_t *)out;
}

/* ---------------------------------------------------------------------- */
/* Forks in memory */

/* What a fork's file on disk is: the file's size and modification time (ns),
 * and its AppleDouble sidecar's (zero when it has none).  A hibernated
 * program's forks are checked against it when it resumes. */
#if defined(__APPLE__)
#define MTIME_NS(st) ((int64_t)(st).st_mtimespec.tv_sec * 1000000000 + (st).st_mtimespec.tv_nsec)
#else
#define MTIME_NS(st) ((int64_t)(st).st_mtim.tv_sec * 1000000000 + (st).st_mtim.tv_nsec)
#endif

void fm_disk_stamp(const char *path, int64_t out[4])
{
    struct stat st;
    memset(out, 0, 4 * sizeof *out);
    if (stat(path, &st) == 0) {
        out[0] = (int64_t)st.st_size;
        out[1] = MTIME_NS(st);
    } else {
        out[0] = -1;
    }
    char *side = appledouble_sidecar_path(path);
    if (side && stat(side, &st) == 0) {
        out[2] = (int64_t)st.st_size;
        out[3] = MTIME_NS(st);
    }
    bb_free(side);
}

static int16_t load_fork(fcb *f)
{
    mac_file mf;
    char err[256];
    /* An AppleShare placeholder: its forks from the server (a file gone
     * from there is not found). */
    if (!as_ensure_file(f->path) || !appledouble_read(f->path, &mf, err, sizeof err))
        return fnfErrF;
    uint8_t *src = f->rsrc ? mf.rsrc : mf.data;
    size_t n = f->rsrc ? mf.rsrc_len : mf.data_len;
    uint8_t finfo[16] = { 0 };
    uint8_t *conv = NULL;
    f->host_text = !f->rsrc && host_file_type(f->path, finfo);
    if (f->host_text) {
        conv = text_in(src, n, &n);
        src = conv;
    }
    f->cap = (uint32_t)n + 1024;
    f->buf = bb_malloc(f->cap, BB_BYTES);
    memcpy(f->buf, src, n);
    f->len = (uint32_t)n;
    bb_free(conv);
    mac_file_free(&mf);
    fm_disk_stamp(f->path, f->disk);
    return noErr;
}

static int16_t save_fork(fcb *f)
{
    if (f->gone)
        return ioErrF; /* never over a file that changed while hibernated */
    if (!f->dirty)
        return noErr;
    mac_file mf;
    char err[256];
    if (!appledouble_read(f->path, &mf, err, sizeof err))
        memset(&mf, 0, sizeof mf);
    if (f->rsrc) {
        bb_free(mf.rsrc);
        mf.rsrc = bb_malloc(f->len ? f->len : 1, BB_BYTES);
        memcpy(mf.rsrc, f->buf, f->len);
        mf.rsrc_len = f->len;
    } else if (f->host_text) {
        /* Plain host text stays plain: no sidecar, host line endings. */
        size_t n;
        uint8_t *out = text_out(f->buf, f->len, &n);
        mac_file_free(&mf);
        FILE *fp = fopen(f->path, "wb");
        bool ok = fp && fwrite(out, 1, n, fp) == n;
        if (fp)
            ok = (fclose(fp) == 0) && ok;
        bb_free(out);
        f->dirty = false;
        fm_disk_stamp(f->path, f->disk);
        return ok ? noErr : ioErrF;
    } else {
        bb_free(mf.data);
        mf.data = bb_malloc(f->len ? f->len : 1, BB_BYTES);
        memcpy(mf.data, f->buf, f->len);
        mf.data_len = f->len;
    }
    mf.modify_date = mac_now();
    bool ok = appledouble_write(f->path, &mf, err, sizeof err);
    mac_file_free(&mf);
    f->dirty = false;
    if (ok)
        as_file_changed(f->path); /* to the server, on an AppleShare volume */
    fm_disk_stamp(f->path, f->disk);
    /* The other forks of the file open in memory: the file changed under
     * them only by this write. */
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && &fcbs[i] != f && !strcmp(fcbs[i].path, f->path))
            memcpy(fcbs[i].disk, f->disk, sizeof f->disk);
    return ok ? noErr : ioErrF;
}


/* Open forks written out: what a program wrote is on disk by the time it
 * waits for its next event, as the Mac's disk cache had it there soon
 * after (a document saved and kept open, as SimpleText keeps it, isn't
 * lost if the run ends without the program closing it). */
static bool any_dirty;

void fm_flush_dirty(void)
{
    if (!any_dirty)
        return;
    any_dirty = false;
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && fcbs[i].dirty)
            save_fork(&fcbs[i]);
}

/* Hibernating: forks still to write are written first, as at any wait;
 * then each open file is as it is on disk now, what a resumed program's
 * files are checked against. */
void files_before_hibernate(void)
{
    any_dirty = true;
    fm_flush_dirty();
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && !fcbs[i].claimed && fcbs[i].path[0] && !fcbs[i].gone)
            fm_disk_stamp(fcbs[i].path, fcbs[i].disk);
    rm_files_before_hibernate();
}

/* Resumed in another process: each open fork whose file changed or went
 * meanwhile is gone, an I/O error on its next use, and closing it writes
 * nothing.  Returns how many. */
int files_after_resume(void)
{
    int n = 0;
    for (int i = 0; i < MAX_FCBS; i++) {
        fcb *f = &fcbs[i];
        if (!f->used || f->claimed || !f->path[0])
            continue;
        int64_t now[4];
        fm_disk_stamp(f->path, now);
        if (memcmp(now, f->disk, sizeof now)) {
            f->gone = true;
            n++;
            LOGF(LOG_IDLE, "resume: %s (%s fork) changed while hibernated: I/O errors from now on\n", f->path,
                 f->rsrc ? "resource" : "data");
        }
    }
    return n + rm_files_after_resume();
}

/* A save point put back in the process that made it (reattach.c): a file
 * the program had open for writing then and that changed since (the
 * program wrote it, or closed and changed it another way) goes back to
 * what the save point holds, so that the program's own view of it (and
 * the Resource Manager's map of it) is true again.  One open read-only is
 * left; the program reads the save point's copy.  Returns how many went
 * back. */
int files_after_savepoint_restore(void)
{
    int n = 0;
    for (int i = 0; i < MAX_FCBS; i++) {
        fcb *f = &fcbs[i];
        if (!f->used || f->claimed || !f->path[0] || f->gone || !f->write)
            continue;
        int64_t now[4];
        fm_disk_stamp(f->path, now);
        if (!memcmp(now, f->disk, sizeof now))
            continue;
        f->dirty = true;
        save_fork(f);
        n++;
        LOGF(LOG_IDLE, "restore: %s (%s fork) changed since the save point: written back as it was\n", f->path,
             f->rsrc ? "resource" : "data");
    }
    return n + rm_files_after_savepoint_restore();
}


/* ---------------------------------------------------------------------- */
/* Opening and closing */

static bool hfs_call(void) { return (trap_current_word() & 0x0200) != 0; }

/* The data fork opened last (QuickTime takes a movie with no resource
 * fork from it). */
static char last_data_open[PATH_MAX];

bool fm_last_data_fork(char *out, size_t outsize)
{
    if (!last_data_open[0] || strlen(last_data_open) >= outsize)
        return false;
    strcpy(out, last_data_open);
    return true;
}

/* Open a file's fork: its refnum, or one already open for writing with
 * opWrErr. */
static int16_t open_path(const char *path, bool rsrc, uint8_t perm, int16_t *rn)
{
    if (!exists(path) || is_dir(path))
        return fnfErrF;
    bool write = perm != fsRdPerm;
    if (write && (!writable(path) || fm_locked(path))) {
        if (perm == fsWrPerm)
            return permErr;
        write = false; /* read-write (or current) permission: read-only here */
    }
    for (int i = 0; i < MAX_FCBS; i++) {
        if (fcbs[i].used && fcbs[i].rsrc == rsrc && fcbs[i].write && write && !strcmp(fcbs[i].path, path)) {
            *rn = fcb_refnum(i);
            return opWrErr;
        }
    }
    for (int i = 0; i < MAX_FCBS; i++) {
        if (fcbs[i].used)
            continue;
        fcb *f = &fcbs[i];
        memset(f, 0, sizeof *f);
        range_locks_drop(fcb_refnum(i)); /* a path closed some other way */
        f->used = true;
        f->rsrc = rsrc;
        f->write = write;
        snprintf(f->path, sizeof f->path, "%s", path);
        int16_t err = load_fork(f);
        if (err) {
            f->used = false;
            return err;
        }
        f->parid = parent_id_of(path);
        host_pname(f->name, path);
        *rn = fcb_refnum(i);
        fm_fcb_record(fcb_refnum(i), path, rsrc, write, f->len, 0);
        if (!rsrc)
            snprintf(last_data_open, sizeof last_data_open, "%s", path);
        return noErr;
    }
    return tmfoErr;
}

static int16_t open_fork(gaddr pb, bool rsrc, bool hfs)
{
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    /* Driver names start with '.': our own drivers, or none. */
    if (!rsrc && namep && rd8(namep) && rd8(namep + 1) == '.') {
        int16_t derr;
        return driver_open(pb, &derr) ? derr : fnfErrF;
    }
    char path[PATH_MAX];
    int16_t err = resolve((int16_t)rd16(pb + IOParam_ioVRefNum_off), hfs ? (int32_t)rd32(pb + HFileParam_ioDirID_off) : 0,
                          namep, hfs, path, sizeof path);
    LOGF(LOG_TRAPS, "  open %s fork (trap %04X): vref %d dir %d -> %s (%d)\n", rsrc ? "resource" : "data", trap_current_word(),
         (int16_t)rd16(pb + IOParam_ioVRefNum_off), hfs ? (int32_t)rd32(pb + HFileParam_ioDirID_off) : 0,
         err ? "?" : path, err);
    if (err)
        return err;
    int16_t rn = 0;
    err = open_path(path, rsrc, rd8(pb + IOParam_ioPermssn_off), &rn);
    if (rn)
        wr16(pb + IOParam_ioRefNum_off, (uint16_t)rn);
    return err;
}

int16_t tb_PBOpen(gaddr pb, bool async) { return open_fork(pb, false, hfs_call()); }
int16_t tb_PBHOpen(gaddr pb, bool async) { return open_fork(pb, false, true); }
int16_t tb_PBOpenRF(gaddr pb, bool async) { return open_fork(pb, true, hfs_call()); }
int16_t tb_PBHOpenRF(gaddr pb, bool async) { return open_fork(pb, true, true); }
int16_t tb_PBHOpenDF(gaddr pb, bool async) { return open_fork(pb, false, true); }

int16_t tb_PBClose(gaddr pb, bool async)
{
    if (driver_refnum((int16_t)rd16(pb + IOParam_ioRefNum_off)))
        return driver_call(pb, async, DRIVER_CLOSE);
    return fm_close_fork((int16_t)rd16(pb + IOParam_ioRefNum_off));
}

int16_t fm_close_fork(int16_t rn)
{
    fcb *f = fcb_for(rn);
    if (!f)
        return rfNumErr;
    int16_t err = f->gone ? noErr : save_fork(f);
    bb_free(f->buf);
    memset(f, 0, sizeof *f);
    fm_fcb_forget(rn);
    range_locks_drop(rn);
    return err;
}

/* ---------------------------------------------------------------------- */
/* Reading and writing */

static int16_t set_mark(fcb *f, int mode, int32_t off)
{
    int64_t pos;
    switch (mode & 3) {
    case fsFromStart: pos = off; break;
    case fsFromLEOF: pos = (int64_t)f->len + off; break;
    case fsFromMark: pos = (int64_t)f->pos + off; break;
    default: pos = f->pos; break;
    }
    if (pos < 0)
        return posErr;
    if (pos > f->len) {
        f->pos = f->len;
        return eofErr;
    }
    f->pos = (uint32_t)pos;
    return noErr;
}

static int16_t pb_read(gaddr pb, bool async)
{
    fcb *f = fcb_readable((int16_t)rd16(pb + IOParam_ioRefNum_off));
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    wr32(pb + IOParam_ioActCount_off, 0);
    if (!f)
        return rfNumErr;
    uint16_t mode = rd16(pb + IOParam_ioPosMode_off);
    int16_t err = set_mark(f, mode, (int32_t)rd32(pb + IOParam_ioPosOffset_off));
    if (err && err != eofErr)
        return err;
    uint32_t want = rd32(pb + IOParam_ioReqCount_off);
    uint32_t avail = f->len - f->pos;
    uint32_t n = want < avail ? want : avail;
    if (mode & 0x80) { /* newline mode: stop after the newline character */
        uint8_t nl = (uint8_t)(mode >> 8);
        for (uint32_t i = 0; i < n; i++)
            if (f->buf[f->pos + i] == nl) {
                n = i + 1;
                want = n;
                break;
            }
    }
    gput(rd32(pb + IOParam_ioBuffer_off), f->buf + f->pos, n);
    f->pos += n;
    wr32(pb + IOParam_ioActCount_off, n);
    wr32(pb + IOParam_ioPosOffset_off, f->pos);
    return n < want ? eofErr : noErr;
}

/* Room for need bytes: no more than an HFS fork holds (2 GB), so a
 * length past it is a full disk, not a doubling that wraps to 0 and goes
 * round for ever (ResKnife writes its preferences with a count of
 * $F0800000). */
static bool reserve(fcb *f, uint64_t need)
{
    if (need <= f->cap)
        return true;
    if (need > 0x7FFFFFFFu)
        return false;
    uint32_t cap = f->cap ? f->cap : 1024;
    while (cap < need)
        cap *= 2;
    uint8_t *nb = bb_realloc(f->buf, cap, BB_BYTES);
    if (!nb)
        return false;
    f->buf = nb;
    f->cap = cap;
    return true;
}

static int16_t pb_write(gaddr pb, bool async)
{
    int16_t rn = (int16_t)rd16(pb + IOParam_ioRefNum_off);
    fcb *f = fcb_for(rn);
    bool view = !f && (f = fcb_readable(rn)) != NULL;
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    wr32(pb + IOParam_ioActCount_off, 0);
    if (!f)
        return rfNumErr;
    if (!f->write && !view)
        return wrPermErr;
    uint16_t mode = rd16(pb + IOParam_ioPosMode_off);
    /* Resolve the mark without clamping it to the end: a write positioned
     * past the logical end-of-file extends the file, as the File Manager
     * does (set_mark returns eofErr and clamps to the end, which suits a
     * read, not a write).  R Mover (MCUS #76) builds a resource file by
     * writing its 16-byte header at offset 0 and its map 240 bytes past
     * the end, then reads the map back; clamping dropped the map right
     * after the header, so the read for it hit the end-of-file and the
     * program stopped with SysError -1. */
    int32_t off = (int32_t)rd32(pb + IOParam_ioPosOffset_off);
    int64_t mark;
    switch (mode & 3) {
    case fsFromStart: mark = off; break;
    case fsFromLEOF: mark = (int64_t)f->len + off; break;
    case fsFromMark: mark = (int64_t)f->pos + off; break;
    default: mark = f->pos; break;
    }
    if (mark < 0)
        return posErr;
    f->pos = (uint32_t)mark;
    uint32_t n = rd32(pb + IOParam_ioReqCount_off);
    if (view) {
        int16_t err = rsrc_view_write(rn, f, f->pos, rd32(pb + IOParam_ioBuffer_off), n, false);
        if (err)
            return err;
        wr32(pb + IOParam_ioActCount_off, n);
        wr32(pb + IOParam_ioPosOffset_off, f->pos);
        return noErr;
    }
    if (!reserve(f, (uint64_t)f->pos + n))
        return dskFulErr;
    if (f->pos > f->len) /* fill the gap a write past the end leaves */
        memset(f->buf + f->len, 0, (size_t)(f->pos - f->len));
    gget(f->buf + f->pos, rd32(pb + IOParam_ioBuffer_off), n);
    f->pos += n;
    if (f->pos > f->len)
        f->len = f->pos;
    f->dirty = any_dirty = true;
    wr32(pb + IOParam_ioActCount_off, n);
    wr32(pb + IOParam_ioPosOffset_off, f->pos);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Files as disk blocks.  jLg2Phys (MapFBlock with the volume's offset)
 * tells where a file's bytes lie on its volume's disk: disk image drivers
 * (Disk Copy's .HDI, which the self-mounting images carry too) map the
 * image file so and then read its blocks from the volume's driver.  The
 * volumes here are host folders, so a file asked about is given a run of
 * blocks of its own on the drive, contiguous, past the 512 MB the volume
 * itself might use, and the disk drivers read and write those blocks in
 * the file. */

enum { MAX_BLOCK_MAPS = 32, BLOCK_MAP_BASE = 0x100000, BLOCK_MAP_END = 0x400000 /* the 2 GB drive */,
       BLOCK_MAP_ALIGN = 2048 };
static struct {
    char path[PATH_MAX];
    bool rsrc;
    uint32_t first, count; /* in 512-byte blocks */
} block_maps[MAX_BLOCK_MAPS];
static int nblock_maps;

static bool file_open(const char *path, bool rsrc)
{
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && !fcbs[i].claimed && fcbs[i].rsrc == rsrc && !strcmp(fcbs[i].path, path))
            return true;
    return false;
}

static bool block_range_free(uint32_t first, uint32_t count)
{
    for (int i = 0; i < nblock_maps; i++)
        if (first < block_maps[i].first + block_maps[i].count && block_maps[i].first < first + count)
            return false;
    return true;
}

/* The blocks of a file's fork, at least `blocks` of them: its run, or a new
 * one (a fork that grew past its run moves). */
static int block_map_for(const char *path, bool rsrc, uint32_t blocks)
{
    int found = -1;
    for (int i = 0; i < nblock_maps; i++)
        if (block_maps[i].rsrc == rsrc && !strcmp(block_maps[i].path, path))
            found = i;
    if (found >= 0 && block_maps[found].count >= blocks)
        return found;
    if (found >= 0)
        block_maps[found] = block_maps[--nblock_maps];
    uint32_t count = (blocks + BLOCK_MAP_ALIGN - 1) / BLOCK_MAP_ALIGN * BLOCK_MAP_ALIGN;
    if (!count)
        count = BLOCK_MAP_ALIGN;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) /* full: let go of the runs of files no longer open */
            for (int i = nblock_maps - 1; i >= 0; i--)
                if (!file_open(block_maps[i].path, block_maps[i].rsrc))
                    block_maps[i] = block_maps[--nblock_maps];
        if (nblock_maps >= MAX_BLOCK_MAPS)
            continue;
        /* the first gap that holds it: at the start, or after a run */
        for (int i = -1; i < nblock_maps; i++) {
            uint32_t first = i < 0 ? BLOCK_MAP_BASE : block_maps[i].first + block_maps[i].count;
            if ((uint64_t)first + count > BLOCK_MAP_END || !block_range_free(first, count))
                continue;
            int m = nblock_maps++;
            snprintf(block_maps[m].path, sizeof block_maps[m].path, "%s", path);
            block_maps[m].rsrc = rsrc;
            block_maps[m].first = first;
            block_maps[m].count = count;
            return m;
        }
    }
    return -1;
}

/* jLg2Phys: (A1,D1.W) the FCB, A2 the VCB, D5 the position in the fork, D4
 * the bytes wanted.  Out: D0 the result, D3 the first block, D6 the bytes
 * that follow it on the disk (up to D4); other registers kept. */
void fm_lg2phys_native(cpu68k *c, uint16_t tw)
{
    (void)tw;
    int16_t rn = (int16_t)c->d[1];
    uint32_t pos = c->d[5], want = c->d[4];
    fcb *f = fcb_for(rn);
    int16_t err = noErr;
    if (!f || f->claimed) {
        err = rfNumErr;
    } else {
        uint32_t peof = (f->len + 511) & ~511u; /* the fork's physical length */
        int m = pos < peof ? block_map_for(f->path, f->rsrc, peof / 512) : -1;
        if (pos >= peof)
            err = eofErr;
        else if (m < 0)
            err = dskFulErr;
        else {
            c->d[3] = block_maps[m].first + pos / 512;
            c->d[6] = want < peof - pos ? want : peof - pos;
            LOGF(LOG_TRAPS, "  Lg2Phys refnum %d position %u: block %u, %u bytes\n", rn, pos, c->d[3], c->d[6]);
        }
    }
    c->d[0] = (uint32_t)(int32_t)err;
    c->sr = (uint16_t)((c->sr & ~0x0Fu) | (err ? 0x08 : 0x04)); /* as TST.W D0 */
}

/* A read or write of a volume's drive (its driver's Prime): the blocks of
 * the file mapped there.  Blocks no file was mapped to are not ours to
 * give. */
static uint32_t block_mark;

static void block_maps_reset(void)
{
    nblock_maps = 0;
    block_mark = 0;
}

/* The volume's first blocks as an HFS disk has them: boot blocks (0 and 1,
 * their header: what a System 7 disk's names and sizes are) and the master
 * directory block (2, from the volume's VCB).  Installers read them to
 * look the disk over (ClarisWorks 5's VISE installer reads block 0 and
 * stops with "An error occurred" when it can't).  The VCB is the one on
 * the drive the read names, else the startup volume's. */
static bool volume_head_read(gaddr pb, gaddr buf, uint32_t block, uint32_t n)
{
    int16_t drive = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    int16_t dref = (int16_t)rd16(pb + IOParam_ioRefNum_off);
    gaddr v = 0;
    for (gaddr q = rd32(LM_VCBQHdr + 2); q && !v; q = rd32(q))
        if ((int16_t)rd16(q + VCB_vcbDrvNum_off) == drive && (int16_t)rd16(q + VCB_vcbDRefNum_off) == dref)
            v = q;
    if (!v && dref == -1 - DISK_DRIVER_UNIT)
        v = the_vcb;
    if (!v)
        return false;
    uint8_t head[3 * 512];
    memset(head, 0, sizeof head);
    static const uint8_t boot[] = {
        'L', 'K', 0x60, 0x00, 0x00, 0x86, 0x44, 0x18, 0x00, 0x00, /* bbID, bbEntry, bbVersion, bbPageFlags */
    };
    memcpy(head, boot, sizeof boot);
    static const char *const names[] = { "System", "Finder", "MacsBug", "Disassembler", "StartUpScreen", "Finder",
                                         "Clipboard File" };
    for (int i = 0; i < 7; i++) {
        size_t len = strlen(names[i]);
        head[10 + 16 * i] = (uint8_t)len;
        memcpy(head + 11 + 16 * i, names[i], len);
    }
    static const uint8_t sizes[] = { 0x00, 0x0A, 0x00, 0x14, 0x00, 0x00, 0x43, 0x00, /* FCBs, events, 128K heap */
                                     0x00, 0x00, 0x80, 0x00, 0x00, 0x02, 0x00, 0x00 }; /* 256K heap, system heap */
    memcpy(head + 122, sizes, sizeof sizes);
    /* The MDB's fields are the VCB's from vcbSigWord to vcbVN, and from
     * vcbVolBkUp to vcbFndrInfo. */
    gget(head + 1024, v + VCB_vcbSigWord_off, 64);
    gget(head + 1024 + 64, v + VCB_vcbVolBkUp_off, 60);
    gput(buf, head + block * 512, n * 512);
    LOGF(LOG_TRAPS, "  block read %u bytes at block %u: the volume's boot blocks and MDB\n", n * 512, block);
    return true;
}

int16_t fm_block_io(gaddr pb, bool write)
{
    gaddr buf = rd32(pb + IOParam_ioBuffer_off);
    uint32_t count = rd32(pb + IOParam_ioReqCount_off);
    int mode = rd16(pb + IOParam_ioPosMode_off) & 3;
    uint32_t off = mode == 0 ? block_mark : rd32(pb + IOParam_ioPosOffset_off);
    if (mode == 3)
        off = BLOCK_MAP_END * 512u + rd32(pb + IOParam_ioPosOffset_off); /* from the drive's end */
    wr32(pb + IOParam_ioActCount_off, 0);
    if (count % 512 || off % 512)
        return paramErr;
    uint32_t block = off / 512, n = count / 512;
    int m = -1;
    for (int i = 0; i < nblock_maps; i++)
        if (block >= block_maps[i].first && block + n <= block_maps[i].first + block_maps[i].count)
            m = i;
    if (m < 0 && !write && block + n <= 3 && volume_head_read(pb, buf, block, n)) {
        block_mark = off + count;
        wr32(pb + IOParam_ioActCount_off, count);
        wr32(pb + IOParam_ioPosOffset_off, block_mark);
        return noErr;
    }
    if (m < 0) {
        LOGF(LOG_TRAPS, "  block %s %u bytes at block %u: no file there\n", write ? "write" : "read", count, block);
        return ioErrF;
    }
    uint32_t at = (block - block_maps[m].first) * 512;
    fcb *f = NULL, tmp;
    for (int i = 0; i < MAX_FCBS && !f; i++)
        if (fcbs[i].used && !fcbs[i].claimed && fcbs[i].rsrc == block_maps[m].rsrc &&
            !strcmp(fcbs[i].path, block_maps[m].path))
            f = &fcbs[i];
    if (!f) { /* closed since: the fork from the disk */
        memset(&tmp, 0, sizeof tmp);
        snprintf(tmp.path, sizeof tmp.path, "%s", block_maps[m].path);
        tmp.rsrc = block_maps[m].rsrc;
        if (load_fork(&tmp))
            return ioErrF;
        f = &tmp;
    }
    LOGF(LOG_TRAPS, "  block %s %u bytes at block %u: %s offset %u\n", write ? "write" : "read", count, block,
         block_maps[m].path, at);
    /* Bytes past the end of the fork: zeros read, writes dropped (the
     * disk's blocks past the logical end of file). */
    uint32_t have = at < f->len ? f->len - at : 0;
    if (have > count)
        have = count;
    if (write) {
        gget(f->buf + at, buf, have);
        if (have)
            f->dirty = any_dirty = true;
    } else {
        gput(buf, f->buf + at, have);
        gmemset(buf + have, 0, count - have);
    }
    int16_t err = noErr;
    if (f == &tmp) {
        err = save_fork(&tmp);
        bb_free(tmp.buf);
    }
    block_mark = off + count;
    wr32(pb + IOParam_ioActCount_off, count);
    wr32(pb + IOParam_ioPosOffset_off, block_mark);
    return err;
}

int16_t tb_PBGetEOF(gaddr pb, bool async)
{
    fcb *f = fcb_readable((int16_t)rd16(pb + IOParam_ioRefNum_off));
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    if (!f)
        return rfNumErr;
    wr32(pb + IOParam_ioMisc_off, f->len);
    return noErr;
}

static int16_t pb_set_eof(gaddr pb, bool async)
{
    int16_t rn = (int16_t)rd16(pb + IOParam_ioRefNum_off);
    fcb *f = fcb_for(rn);
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    uint32_t n = rd32(pb + IOParam_ioMisc_off);
    if (!f && (f = fcb_readable(rn)) != NULL)
        return rsrc_view_write(rn, f, n, 0, 0, true);
    if (!f)
        return rfNumErr;
    if (!f->write)
        return wrPermErr;
    if (!reserve(f, n))
        return dskFulErr;
    if (n > f->len)
        memset(f->buf + f->len, 0, n - f->len);
    f->len = n;
    if (f->pos > n)
        f->pos = n;
    f->dirty = any_dirty = true;
    return noErr;
}

int16_t tb_PBGetFPos(gaddr pb, bool async)
{
    fcb *f = fcb_readable((int16_t)rd16(pb + IOParam_ioRefNum_off));
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    if (!f)
        return rfNumErr;
    wr32(pb + IOParam_ioReqCount_off, 0);
    wr32(pb + IOParam_ioActCount_off, 0);
    wr16(pb + IOParam_ioPosMode_off, 0);
    wr32(pb + IOParam_ioPosOffset_off, f->pos);
    return noErr;
}

static int16_t pb_set_fpos(gaddr pb, bool async)
{
    fcb *f = fcb_readable((int16_t)rd16(pb + IOParam_ioRefNum_off));
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    if (!f)
        return rfNumErr;
    int16_t err = set_mark(f, rd16(pb + IOParam_ioPosMode_off), (int32_t)rd32(pb + IOParam_ioPosOffset_off));
    wr32(pb + IOParam_ioPosOffset_off, f->pos);
    return err;
}

/* Byte-range locks (PBLockRange, PBUnlockRange: _HFSDispatch $10, $11),
 * which a program sharing a file between its access paths takes, as
 * File Sharing or AppleShare kept them: a range locked through one path
 * can't be locked again through another that has the same fork open
 * (fLckdErr), and only its own path unlocks it, by the same start.  A
 * path's locks go when it is closed. */
enum { MAX_RANGE_LOCKS = 64, afpRangeNotLocked = -5020 };
static struct {
    bool used;
    int16_t rn;
    uint32_t start, end; /* end exclusive; UINT32_MAX: to the end of the file, whatever its size */
} range_locks[MAX_RANGE_LOCKS];

static void range_locks_reset(void) { memset(range_locks, 0, sizeof range_locks); }

static void range_locks_drop(int16_t rn)
{
    for (int i = 0; i < MAX_RANGE_LOCKS; i++)
        if (range_locks[i].rn == rn)
            range_locks[i].used = false;
}

/* The range a PB asks for: from ioPosMode and ioPosOffset, as a read's
 * start, ioReqCount bytes (-1: to the end of the file). */
static int16_t lock_range_of(gaddr pb, fcb *f, uint32_t *start, uint32_t *end)
{
    int32_t off = (int32_t)rd32(pb + IOParam_ioPosOffset_off);
    int64_t pos;
    switch (rd16(pb + IOParam_ioPosMode_off) & 3) {
    case fsFromStart: pos = off; break;
    case fsFromLEOF: pos = (int64_t)f->len + off; break;
    case fsFromMark: pos = (int64_t)f->pos + off; break;
    default: pos = f->pos; break;
    }
    if (pos < 0)
        return posErr;
    int32_t count = (int32_t)rd32(pb + IOParam_ioReqCount_off);
    *start = (uint32_t)pos;
    *end = count == -1 ? UINT32_MAX : (uint32_t)((int64_t)pos + (count > 0 ? count : 0));
    wr32(pb + IOParam_ioPosOffset_off, *start);
    return noErr;
}

int16_t tb_PBLockRange(gaddr pb, bool async)
{
    int16_t rn = (int16_t)rd16(pb + IOParam_ioRefNum_off);
    fcb *f = fcb_for(rn);
    if (f && f->gone)
        return ioErrF;
    if (!f)
        return rfNumErr;
    uint32_t start, end;
    int16_t err = lock_range_of(pb, f, &start, &end);
    if (err)
        return err;
    int slot = -1;
    for (int i = 0; i < MAX_RANGE_LOCKS; i++) {
        fcb *g = range_locks[i].used ? fcb_for(range_locks[i].rn) : NULL;
        if (!g) {
            if (slot < 0)
                slot = i;
            continue;
        }
        if (g->rsrc != f->rsrc || strcmp(g->path, f->path) != 0)
            continue;
        if (start < range_locks[i].end && range_locks[i].start < end)
            return range_locks[i].rn == rn && range_locks[i].start == start ? noErr : fLckdErr;
    }
    if (slot < 0)
        return tmfoErr;
    range_locks[slot].used = true;
    range_locks[slot].rn = rn;
    range_locks[slot].start = start;
    range_locks[slot].end = end;
    return noErr;
}

int16_t tb_PBUnlockRange(gaddr pb, bool async)
{
    int16_t rn = (int16_t)rd16(pb + IOParam_ioRefNum_off);
    fcb *f = fcb_for(rn);
    if (f && f->gone)
        return ioErrF;
    if (!f)
        return rfNumErr;
    uint32_t start, end;
    int16_t err = lock_range_of(pb, f, &start, &end);
    if (err)
        return err;
    for (int i = 0; i < MAX_RANGE_LOCKS; i++)
        if (range_locks[i].used && range_locks[i].rn == rn && range_locks[i].start == start) {
            range_locks[i].used = false;
            return noErr;
        }
    return afpRangeNotLocked;
}

static int16_t pb_allocate(gaddr pb, bool async)
{
    wr32(pb + IOParam_ioActCount_off, rd32(pb + IOParam_ioReqCount_off));
    return noErr;
}

int16_t tb_PBFlushFile(gaddr pb, bool async)
{
    int16_t rn = (int16_t)rd16(pb + IOParam_ioRefNum_off);
    fcb *f = fcb_for(rn);
    if (f)
        return save_fork(f);
    /* A resource file: the Resource Manager writes it (UpdateResFile). */
    const uint8_t *data;
    uint32_t len;
    return rm_fork_of(rn, &data, &len) ? noErr : rfNumErr;
}

static bool vinfo_volume(int16_t idx, int16_t vref, gaddr namep, mount **m);

/* FlushVol: open files written out, and a program's disk written back
 * through its driver. */
int16_t tb_PBFlushVol(gaddr pb, bool async)
{
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used)
            save_fork(&fcbs[i]);
    mount *m;
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    if (vinfo_volume(namep && rd8(namep) ? -1 : 0, (int16_t)rd16(pb + IOParam_ioVRefNum_off), namep, &m) && m &&
        m->disk)
        return drivevol_write_back(m->vref);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Creating, deleting, renaming */

static bool rel_under(const char *rel, const char *top, size_t n)
{
    return !strncmp(rel, top, n) && (rel[n] == 0 || rel[n] == '/');
}

/* Drop the node numbers of a path and what was inside it. */
static void forget_nodes(const char *path)
{
    char r[PATH_MAX + 2];
    snprintf(r, sizeof r, "%s", rel_of(path));
    size_t n = strlen(r);
    if (!n)
        return; /* the root stays */
    for (int i = ROOT_ID + 1; i < ndirs; i++)
        if (dirs[i] && rel_under(dirs[i], r, n)) {
            bb_free(dirs[i]);
            dirs[i] = NULL;
        }
    hash_rebuild();
    catalog_nodes_moved(r, NULL);
}

/* A renamed or moved object keeps its directory ID or file number, as
 * does everything inside it, and its open forks follow it, as on HFS. */
static void retarget(const char *from, const char *to)
{
    if (!strcmp(from, to))
        return;
    forget_nodes(to); /* an earlier object's, gone */
    char f[PATH_MAX + 2], t[PATH_MAX + 2];
    snprintf(f, sizeof f, "%s", rel_of(from));
    snprintf(t, sizeof t, "%s", rel_of(to));
    size_t fl = strlen(f);
    if (!fl)
        return;
    for (int i = ROOT_ID + 1; i < ndirs; i++) {
        if (!dirs[i] || !rel_under(dirs[i], f, fl))
            continue;
        char nr[PATH_MAX + 2];
        snprintf(nr, sizeof nr, "%s%s", t, dirs[i] + fl);
        bb_free(dirs[i]);
        dirs[i] = bb_strdup(nr);
    }
    hash_rebuild();
    catalog_nodes_moved(f, t);
    size_t pl = strlen(from);
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && under(fcbs[i].path, from)) {
            char np[PATH_MAX];
            snprintf(np, sizeof np, "%s%s", to, fcbs[i].path + pl);
            snprintf(fcbs[i].path, sizeof fcbs[i].path, "%s", np);
            fcbs[i].parid = parent_id_of(np);
            host_pname(fcbs[i].name, np);
        }
    rm_paths_moved(from, to);
}

/* ---- Changes underneath: an AppleShare volume's server (appleshare.c) ---- */

void fm_host_moved(const char *from, const char *to)
{
    retarget(from, to);
    catalog_moved(from, to);
}

void fm_host_deleted(const char *path)
{
    forget_nodes(path);
    catalog_moved(path, NULL);
}

bool fm_path_in_use(const char *path)
{
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && fcbs[i].path[0] && under(fcbs[i].path, path))
            return true;
    return rm_open_under(path);
}

/* The volume changed: its folder's date (which GetVInfo reports) and its
 * control block's, later than before, by the machine's clock. */
void fm_volume_touched(const char *root)
{
    struct stat st;
    if (stat(root, &st) != 0)
        return;
    time_t t = (time_t)machine_unix_now();
    if (t <= st.st_mtime)
        t = st.st_mtime + 1;
    struct timeval tv[2] = { { st.st_atime, 0 }, { t, 0 } };
    utimes(root, tv);
    mount *m = mount_of_path(root);
    if (!m || strcmp(m->root, root))
        return;
    uint32_t vc, vm;
    host_times(root, &vc, &vm);
    for (gaddr v = rd32(LM_VCBQHdr + 2); v; v = rd32(v))
        if ((int16_t)rd16(v + VCB_vcbVRefNum_off) == m->vref)
            wr32(v + VCB_vcbLsMod_off, vm);
}

static int16_t create_file(const char *path)
{
    if (exists(path))
        return dupFNErr;
    if (!writable(path))
        return wPrErr;
    mac_file mf;
    memset(&mf, 0, sizeof mf);
    uint8_t empty = 0;
    mf.data = &empty;
    mf.rsrc = &empty;
    mf.create_date = mf.modify_date = mac_now();
    counts_stale = true;
    if (sidecar_redundant(path, &mf)) {
        FILE *fp = fopen(path, "wb");
        return fp && fclose(fp) == 0 ? noErr : ioErrF;
    }
    char err[256];
    if (!appledouble_write(path, &mf, err, sizeof err))
        return ioErrF;
    as_file_changed(path);
    return noErr;
}

static int16_t pb_path(gaddr pb, bool hfs, char *path, size_t n)
{
    return resolve((int16_t)rd16(pb + IOParam_ioVRefNum_off), hfs ? (int32_t)rd32(pb + HFileParam_ioDirID_off) : 0,
                   rd32(pb + IOParam_ioNamePtr_off), hfs, path, n);
}

int16_t tb_PBCreate(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int16_t err = pb_path(pb, hfs_call(), path, sizeof path);
    return err ? err : create_file(path);
}

int16_t tb_PBHCreate(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int16_t err = pb_path(pb, true, path, sizeof path);
    return err ? err : create_file(path);
}

static bool is_open(const char *path)
{
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && !strcmp(fcbs[i].path, path))
            return true;
    return false;
}

static int16_t delete_path(const char *path)
{
    if (!exists(path))
        return fnfErrF;
    if (!writable(path) || at_root(path))
        return wPrErr;
    if (fm_locked(path))
        return fLckdErr;
    if (is_open(path))
        return fBsyErr;
    if (is_dir(path)) {
        if (rmdir(path) != 0)
            return fBsyErr;
        as_deleted(path);
        forget_nodes(path);
        catalog_moved(path, NULL);
        counts_stale = true;
        return noErr;
    }
    char *side = appledouble_sidecar_path(path);
    unlink(side);
    bb_free(side);
    if (unlink(path) != 0 && errno != ENOENT) /* ENOENT: only its sidecar was there */
        return ioErrF;
    as_deleted(path);
    forget_nodes(path);
    counts_stale = true;
    return noErr;
}

int16_t tb_PBDelete(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int16_t err = pb_path(pb, hfs_call(), path, sizeof path);
    return err ? err : delete_path(path);
}

int16_t tb_PBHDelete(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int16_t err = pb_path(pb, true, path, sizeof path);
    return err ? err : delete_path(path);
}

static bool set_locked(const char *path, bool lock);

/* Rename or move a host object, its sidecar with it. */
static int16_t rename_host(const char *from, const char *to)
{
    if (!exists(from))
        return fnfErrF;
    /* A change of case alone renames the object to itself (on a host
     * that ignores case, as HFS does). */
    struct stat sf, st;
    bool there = lstat(from, &sf) == 0;
    bool same = there && lstat(to, &st) == 0 && sf.st_dev == st.st_dev && sf.st_ino == st.st_ino;
    if (exists(to) && !same)
        return dupFNErr;
    if (!writable(from) || !writable(to) || at_root(from))
        return wPrErr;
    /* A locked file keeps its name, but may move (its lock with it). */
    bool locked = fm_locked(from);
    const char *b1 = strrchr(from, '/'), *b2 = strrchr(to, '/');
    if (locked && strcmp(b1 ? b1 + 1 : from, b2 ? b2 + 1 : to))
        return fLckdErr;
    if (locked)
        set_locked(from, false);
    if (there && rename(from, to) != 0) { /* not there: only its sidecar is */
        if (locked)
            set_locked(from, true);
        return ioErrF;
    }
    counts_stale = true; /* moved out of the volume, into Host, or back */
    char *s1 = appledouble_sidecar_path(from), *s2 = appledouble_sidecar_path(to);
    rename(s1, s2);
    bb_free(s1);
    bb_free(s2);
    if (locked) /* after the sidecar, where a host without the flag keeps it */
        set_locked(to, true);
    as_moved(from, to);
    retarget(from, to);
    catalog_moved(from, to);
    return noErr;
}

static int16_t rename_path(const char *from, gaddr newname)
{
    char to[PATH_MAX], comp[256];
    uint8_t nm[256];
    int n = rd8(newname);
    gget(nm, newname + 1, (uint32_t)n);
    mac_to_host(nm, n, comp, sizeof comp);
    snprintf(to, sizeof to, "%s", from);
    char *slash = strrchr(to, '/');
    snprintf(slash + 1, sizeof to - (size_t)(slash + 1 - to), "%s", comp);
    return rename_host(from, to);
}

int16_t tb_PBRename(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int16_t err = pb_path(pb, hfs_call(), path, sizeof path);
    return err ? err : rename_path(path, rd32(pb + IOParam_ioMisc_off));
}

int16_t tb_PBHRename(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int16_t err = pb_path(pb, true, path, sizeof path);
    return err ? err : rename_path(path, rd32(pb + IOParam_ioMisc_off));
}

/* A file's lock (SetFLock, Get Info's Locked): the host file's own locked
 * flag, macOS's uchg, which its Finder shows as Locked too; on a host
 * without the flag (Linux), a bit in the file's sidecar (fork_locked).  A
 * locked file opens for reading only and can't be renamed or deleted
 * (fLckdErr), but can be moved, as on HFS. */
bool fm_locked(const char *path) { return fork_locked(path); }

static bool set_locked(const char *path, bool lock) { return fork_set_locked(path, lock); }

int16_t fm_set_locked(const char *path, bool lock)
{
    if (!exists(path))
        return fnfErrF;
    if (is_dir(path))
        return noErr; /* folders keep no lock here */
    if (!writable(path))
        return wPrErr;
    struct stat st;
    if (stat(path, &st) != 0)
        return noErr; /* only its sidecar is there: nothing to lock */
    return set_locked(path, lock) ? noErr : ioErrF;
}

static int16_t lock_file(gaddr pb, bool hfs, bool lock)
{
    char path[PATH_MAX];
    int16_t err = pb_path(pb, hfs, path, sizeof path);
    return err ? err : fm_set_locked(path, lock);
}

int16_t tb_PBSetFLock(gaddr pb, bool async) { return lock_file(pb, hfs_call(), true); }
int16_t tb_PBRstFLock(gaddr pb, bool async) { return lock_file(pb, hfs_call(), false); }

/* SetFLock / RstFLock(fileName, vRefNum): the glue's parameter block. */
static int16_t lock_by_name(gaddr name, int16_t vrn, bool lock)
{
    gaddr pb = tb_NewPtr(IOParam_SIZEOF, false, true);
    if (!pb)
        return memFullErr;
    wr32(pb + IOParam_ioNamePtr_off, name);
    wr16(pb + IOParam_ioVRefNum_off, (uint16_t)vrn);
    int16_t err = lock_file(pb, false, lock);
    tb_DisposePtr(pb);
    return err;
}

int16_t tb_SetFLock(gaddr filen, int16_t vrn) { return lock_by_name(filen, vrn, true); }
int16_t tb_RstFLock(gaddr filen, int16_t vrn) { return lock_by_name(filen, vrn, false); }

/* ---------------------------------------------------------------------- */
/* File information */

/* A file's or folder's catalog information, from the host. */
bool fm_info_of(const char *path, fm_info *o)
{
    memset(o, 0, sizeof *o);
    if (!exists(path))
        return false;
    host_times(path, &o->created, &o->modified);
    if (is_dir(path)) {
        o->dir = true;
        o->valence = (uint32_t)count_entries(path);
        return true;
    }
    mac_file mf;
    char err[256];
    if (appledouble_read(path, &mf, err, sizeof err)) {
        o->data_len = (uint32_t)mf.data_len;
        o->rsrc_len = (uint32_t)mf.rsrc_len;
        uint8_t finfo[16] = { 0 };
        bool host_text = host_file_type(path, finfo);
        if (host_text || finfo[0]) {
            /* Plain host file: type from the extension; text length as seen inside. */
            memcpy(o->finder_info, finfo, 16);
            if (host_text) {
                size_t n;
                bb_free(text_in(mf.data, mf.data_len, &n));
                o->data_len = (uint32_t)n;
            }
        } else {
            memcpy(o->finder_info, mf.finder_info, 16);
        }
        memcpy(o->finder_info + 16, mf.finder_info + 16, 16);
        if (host_text && !mf.has_finder_info)
            host_text_layout(path, o->finder_info);
        if (mf.create_date)
            o->created = mf.create_date;
        if (mf.modify_date)
            o->modified = mf.modify_date;
        mac_file_free(&mf);
    }
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && !strcmp(fcbs[i].path, path)) {
            if (fcbs[i].rsrc)
                o->rsrc_open = true;
            else
                o->data_open = true;
        }
    if (rm_path_open(path, NULL, NULL))
        o->rsrc_open = true;
    return true;
}

static void fill_file_info(gaddr pb, const char *path, bool cat)
{
    fm_info in;
    fm_info_of(path, &in);
    wr8(pb + FileParam_ioFlAttrib_off, (is_open(path) ? 0x80 : 0) | (fm_locked(path) ? 0x01 : 0));
    if (cat)
        wr8(pb + HFileInfo_ioACUser_off, 0);
    gput(pb + FileParam_ioFlFndrInfo_off, in.finder_info, 16);
    if (cat)
        gput(pb + HFileInfo_ioFlXFndrInfo_off, in.finder_info + 16, 16);
    uint32_t dl = in.data_len, rl = in.rsrc_len;
    wr32(pb + FileParam_ioFlNum_off, (uint32_t)dir_id_for(rel_of(path)) + 0x10000); /* file IDs */
    wr16(pb + FileParam_ioFlStBlk_off, 0);
    wr32(pb + FileParam_ioFlLgLen_off, dl);
    wr32(pb + FileParam_ioFlPyLen_off, (dl + 511) & ~511u);
    wr16(pb + FileParam_ioFlRStBlk_off, 0);
    wr32(pb + FileParam_ioFlRLgLen_off, rl);
    wr32(pb + FileParam_ioFlRPyLen_off, (rl + 511) & ~511u);
    wr32(pb + FileParam_ioFlCrDat_off, in.created);
    wr32(pb + FileParam_ioFlMdDat_off, in.modified);
    if (cat) {
        wr32(pb + HFileInfo_ioFlBkDat_off, 0);
        wr32(pb + HFileInfo_ioFlParID_off, (uint32_t)out_id(parent_id_of(path)));
        wr32(pb + HFileInfo_ioFlClpSiz_off, 0);
    }
}

static int16_t get_finfo(gaddr pb, bool hfs)
{
    char path[PATH_MAX];
    int16_t idx = (int16_t)rd16(pb + FileParam_ioFDirIndex_off);
    if (idx > 0) {
        char dir[PATH_MAX];
        int32_t d = base_dir((int16_t)rd16(pb + IOParam_ioVRefNum_off), hfs ? (int32_t)rd32(pb + HFileParam_ioDirID_off) : 0, hfs);
        if (!d || !host_of_dir(d, dir, sizeof dir))
            return nsvErr;
        if (!nth_entry(dir, idx, true, path, sizeof path))
            return fnfErrF;
        put_name(rd32(pb + IOParam_ioNamePtr_off), path);
    } else {
        int16_t err = pb_path(pb, hfs, path, sizeof path);
        if (err)
            return err;
        if (!exists(path) || is_dir(path))
            return fnfErrF;
    }
    fill_file_info(pb, path, false);
    if (hfs)
        wr32(pb + HFileParam_ioDirID_off, rd32(pb + FileParam_ioFlNum_off));
    return noErr;
}

int16_t tb_PBGetFInfo(gaddr pb, bool async) { return get_finfo(pb, hfs_call()); }
int16_t tb_PBHGetFInfo(gaddr pb, bool async) { return get_finfo(pb, true); }

/* Change a file's Finder information (either half may be NULL) and dates
 * (NULL: left alone); a folder keeps none. */
static int16_t set_file_info(const char *path, const uint8_t *finfo, const uint8_t *fxinfo, const uint32_t *created,
                             const uint32_t *modified)
{
    if (!exists(path))
        return fnfErrF;
    if (!writable(path))
        return wPrErr;
    if (is_dir(path)) /* a folder's Finder information is the catalog's */
        return finfo || fxinfo ? (catalog_set_dirinfo(path, finfo, fxinfo) ? noErr : ioErrF) : noErr;
    mac_file mf;
    char e[256];
    if (!appledouble_read(path, &mf, e, sizeof e))
        return ioErrF;
    if (finfo || fxinfo) {
        if (!mf.has_finder_info) {
            /* A plain host file's type comes from its extension. */
            uint8_t implied[16] = { 0 };
            if (host_file_type(path, implied) || implied[0])
                memcpy(mf.finder_info, implied, 16);
        }
        if (finfo)
            memcpy(mf.finder_info, finfo, 16);
        if (fxinfo)
            memcpy(mf.finder_info + 16, fxinfo, 16);
        mf.has_finder_info = true;
    }
    if (created)
        mf.create_date = *created;
    if (modified)
        mf.modify_date = *modified;
    if (sidecar_redundant(path, &mf)) {
        /* Plain host text: the extension says it all; drop any sidecar,
         * keeping where the Finder put it. */
        keep_host_text_layout(path, mf.finder_info);
        mac_file_free(&mf);
        char *side = appledouble_sidecar_path(path);
        if (side)
            unlink(side);
        bb_free(side);
        return noErr;
    }
    bool ok = appledouble_write(path, &mf, e, sizeof e);
    mac_file_free(&mf);
    if (ok)
        as_file_changed(path);
    return ok ? noErr : ioErrF;
}

static int16_t set_finfo(gaddr pb, bool hfs, bool cat)
{
    char path[PATH_MAX];
    int16_t err = pb_path(pb, hfs, path, sizeof path);
    if (err)
        return err;
    uint8_t fi[16], fx[16];
    gget(fi, pb + FileParam_ioFlFndrInfo_off, 16);
    if (cat)
        gget(fx, pb + HFileInfo_ioFlXFndrInfo_off, 16);
    uint32_t cr = rd32(pb + FileParam_ioFlCrDat_off), md = rd32(pb + FileParam_ioFlMdDat_off);
    return set_file_info(path, fi, cat ? fx : NULL, &cr, &md);
}

int16_t tb_PBSetFInfo(gaddr pb, bool async) { return set_finfo(pb, hfs_call(), false); }
int16_t tb_PBHSetFInfo(gaddr pb, bool async) { return set_finfo(pb, true, false); }

/* ---------------------------------------------------------------------- */
/* Volumes */

static mount *default_mount(void);

/* Which volume a GetVInfo call names: by index (1 the main volume, then
 * the mounted ones), by name (index < 0, "Name:" or "Name"), or by refnum
 * (0 the default, a working directory its folder's).  *m is NULL for the
 * main volume; false if there is no such volume. */
static bool vinfo_volume(int16_t idx, int16_t vref, gaddr namep, mount **m)
{
    *m = NULL;
    if (idx > 0) {
        if (idx == 1)
            return true;
        if (idx - 2 < nmounts) {
            *m = &mounts[idx - 2];
            return true;
        }
        return false;
    }
    if (idx < 0 && namep && rd8(namep)) {
        uint8_t name[256];
        int n = rd8(namep);
        gget(name, namep + 1, (uint32_t)n);
        const uint8_t *colon = memchr(name, ':', (size_t)n);
        if (colon)
            n = (int)(colon - name);
        if (n) {
            if (vol_name[0] == n && !mac_char_cmp(name, (const uint8_t *)vol_name + 1, n))
                return true;
            for (int k = 0; k < nmounts; k++)
                if (mounts[k].name[0] == n && !mac_char_cmp(name, (const uint8_t *)mounts[k].name + 1, n)) {
                    *m = &mounts[k];
                    return true;
                }
            /* A name with no colon is no volume's: the volume is then
             * ioVRefNum's, as the File Manager has it.  PowerMail asks
             * so with its key file's parameter block (the file's name
             * still in it), and took nsvErr for a volume it can't write. */
            if (colon)
                return false;
        }
    }
    if (vref == 0) {
        *m = default_mount();
        return true;
    }
    if (vref == VREF || vref == BOOT_DRIVE)
        return true;
    if ((*m = mount_of_vref(vref)) || (*m = mount_of_drive(vref)))
        return true;
    if (vref <= -32000 && vref > -32000 - MAX_WDS) {
        int32_t d = base_dir(vref, 0, false);
        char dpath[PATH_MAX];
        if (!d || !host_of_dir(d, dpath, sizeof dpath))
            return false;
        *m = mount_of_path(dpath);
        return true;
    }
    return false;
}

/* The files and folders on a volume (the root and the Host folder not
 * counted), as its catalog kept them: programs show a search's progress
 * as a share of their sum (CatFinder divided by it).  The application's
 * folder and the home folder (~) at the root are counted with what is in
 * them, as the catalog lists them: Disk Librarian makes a table of as
 * many folders as the volume says and walks them all into it, and with ~
 * left out it wrote its records past the table's end.  Counted up to a
 * limit, and kept for a few seconds for programs that ask often. */
static void count_tree(const char *dir, bool root, uint32_t *files, uint32_t *dirs, uint32_t *budget)
{
    char **names;
    int n = list_entries(dir, false, &names);
    for (int i = 0; i < n; i++) {
        bool app = root && app_root[0] && !strcmp(names[i], app_root_base());
        bool home = root && home_path[0] && !strcmp(names[i], home_folder);
        if (*budget && !(root && !strcmp(names[i], host_folder))) {
            char full[PATH_MAX];
            if (app)
                snprintf(full, sizeof full, "%s", app_root);
            else if (home)
                snprintf(full, sizeof full, "%s", home_path);
            else
                snprintf(full, sizeof full, "%s/%s", dir, names[i]);
            (*budget)--;
            if (is_dir(full)) {
                (*dirs)++;
                count_tree(full, false, files, dirs, budget);
            } else {
                (*files)++;
            }
        }
        bb_free(names[i]);
    }
    bb_free(names);
}

static void volume_counts(const char *root, uint32_t *files, uint32_t *dirs)
{
    /* A cache of the host's folders for a few seconds, by the machine's
     * clock: headless, the counts a program reads after its own changes
     * are the same each run, however fast the host ran it.  (A clock
     * that went back, a host attaching, counts again.)  One for each of
     * a few volumes: Apple's Installer asks of the startup disk and its
     * own disk in turn, many times a second, while it waits. */
    enum { KEPT = 4 };
    BB_HOST static struct {
        char root[PATH_MAX], app[PATH_MAX];
        uint32_t files, dirs;
        time_t when;
    } kept[KEPT];
    BB_HOST static unsigned next_slot;
    time_t now = machine_wall_clock() ? time(NULL) : (time_t)(machine_time_ns() / 1000000000u);
    if (counts_stale) {
        for (int i = 0; i < KEPT; i++)
            kept[i].root[0] = 0;
        counts_stale = false;
    }
    int k = -1;
    for (int i = 0; i < KEPT && k < 0; i++)
        if (kept[i].root[0] && !strcmp(kept[i].root, root))
            k = i;
    /* another application's folder: count again */
    if (k < 0 || strcmp(kept[k].app, app_root) || now - kept[k].when > 5 || now < kept[k].when) {
        if (k < 0)
            k = (int)(next_slot++ % KEPT);
        uint32_t budget = 20000;
        kept[k].files = kept[k].dirs = 0;
        count_tree(root, !strcmp(root, root_path), &kept[k].files, &kept[k].dirs, &budget);
        snprintf(kept[k].root, sizeof kept[k].root, "%s", root);
        snprintf(kept[k].app, sizeof kept[k].app, "%s", app_root);
        kept[k].when = now;
    }
    *files = kept[k].files;
    *dirs = kept[k].dirs;
}

/* A disk's volume information, from its master directory block as it was
 * mounted; its free space follows its files when it can be written. */
static void disk_vinfo(gaddr pb, const mount *m, bool hfs)
{
    const fm_disk_info *in = &m->info;
    uint32_t free_blocks = in->locked ? in->free_blocks : drivevol_free_blocks(m->vref);
    wr32(pb + VolumeParam_ioVCrDate_off, in->create_date);
    wr32(pb + HVolumeParam_ioVLsMod_off, in->modify_date);
    wr16(pb + VolumeParam_ioVAtrb_off, (uint16_t)((in->attributes & ~0x8080) | (in->locked ? 0x8080 : 0)));
    wr16(pb + VolumeParam_ioVNmFls_off, (uint16_t)count_entries(m->root));
    wr16(pb + HVolumeParam_ioVBitMap_off, in->signature == 0xD2D7 ? 0 : 3);
    wr16(pb + HVolumeParam_ioVAllocPtr_off, 0);
    /* An HFS Plus disk's blocks, counted in bigger ones (as Mac OS 8.1 on
     * reports them to calls made for HFS). */
    uint32_t bs = in->block_size, total = in->total_blocks;
    while (total > 0xFFFF) {
        total = (total + 1) / 2;
        free_blocks /= 2;
        bs *= 2;
    }
    wr16(pb + VolumeParam_ioVNmAlBlks_off, (uint16_t)total);
    wr32(pb + VolumeParam_ioVAlBlkSiz_off, bs);
    wr32(pb + VolumeParam_ioVClpSiz_off, in->clump_size);
    wr16(pb + VolumeParam_ioAlBlSt_off, (uint16_t)in->first_block);
    wr32(pb + HVolumeParam_ioVNxtCNID_off, (uint32_t)ndirs + 0x20000);
    wr16(pb + VolumeParam_ioVFrBlk_off, (uint16_t)(free_blocks > total ? total : free_blocks));
    if (hfs) {
        wr16(pb + HVolumeParam_ioVSigWord_off, in->signature);
        wr16(pb + HVolumeParam_ioVDrvInfo_off, (uint16_t)m->drive);
        wr16(pb + HVolumeParam_ioVDRefNum_off, (uint16_t)m->dref);
        wr16(pb + HVolumeParam_ioVFSID_off, 0);
        wr32(pb + HVolumeParam_ioVBkUp_off, in->backup_date);
        wr16(pb + HVolumeParam_ioVSeqNum_off, 0);
        wr32(pb + HVolumeParam_ioVWrCnt_off, in->write_count);
        uint32_t files, dirs;
        volume_counts(m->root, &files, &dirs);
        wr32(pb + HVolumeParam_ioVFilCnt_off, files);
        wr32(pb + HVolumeParam_ioVDirCnt_off, dirs);
        gput(pb + HVolumeParam_ioVFndrInfo_off, in->finder_info, 32);
    }
}

static int16_t get_vinfo(gaddr pb, bool hfs)
{
    int16_t idx = (int16_t)rd16(pb + VolumeParam_ioVolIndex_off);
    int16_t vref = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    mount *m;
    if (!vinfo_volume(idx, vref, namep, &m)) {
        LOGF(LOG_TRAPS, "  GetVInfo index %d vref %d -> nsvErr\n", idx, vref);
        return nsvErr;
    }
    const char *root = m ? m->root : root_path;
    LOGF(LOG_TRAPS, "  GetVInfo index %d vref %d -> %s\n", idx, vref, m ? m->root : root_path);
    if (namep)
        gput(namep, m ? m->name : vol_name, (uint32_t)(m ? m->name[0] : vol_name[0]) + 1);
    wr16(pb + IOParam_ioVRefNum_off, (uint16_t)(m ? m->vref : VREF));
    uint32_t vc, vm;
    host_times(root, &vc, &vm);
    wr32(pb + VolumeParam_ioVCrDate_off, vc);
    wr32(pb + HVolumeParam_ioVLsMod_off, vm);
    wr16(pb + VolumeParam_ioVAtrb_off, m ? 0x8080 : 0); /* mounted: locked, as a CD is */
    if (m && m->disk) {
        disk_vinfo(pb, m, hfs);
        return noErr;
    }
    wr16(pb + VolumeParam_ioVNmFls_off, (uint16_t)count_entries(root));
    wr16(pb + HVolumeParam_ioVBitMap_off, 0);
    wr16(pb + HVolumeParam_ioVAllocPtr_off, 0);
    /* 65535 blocks of 32K: about 2 GB, the largest an HFS volume reports. */
    wr16(pb + VolumeParam_ioVNmAlBlks_off, 0xFFFF);
    wr32(pb + VolumeParam_ioVAlBlkSiz_off, 32768);
    wr32(pb + VolumeParam_ioVClpSiz_off, 32768);
    wr16(pb + VolumeParam_ioAlBlSt_off, 0);
    wr32(pb + HVolumeParam_ioVNxtCNID_off, (uint32_t)ndirs + 0x20000);
    wr16(pb + VolumeParam_ioVFrBlk_off, HOST_FREE_BLOCKS);
    if (hfs) {
        wr16(pb + HVolumeParam_ioVSigWord_off, 0x4244);
        wr16(pb + HVolumeParam_ioVDrvInfo_off, (uint16_t)(m ? m->drive : BOOT_DRIVE));
        wr16(pb + HVolumeParam_ioVDRefNum_off, (uint16_t)(m ? m->dref : -1 - DISK_DRIVER_UNIT));
        wr16(pb + HVolumeParam_ioVFSID_off, 0);
        wr32(pb + HVolumeParam_ioVBkUp_off, 0);
        wr16(pb + HVolumeParam_ioVSeqNum_off, 0);
        wr32(pb + HVolumeParam_ioVWrCnt_off, 0);
        uint32_t files, dirs;
        volume_counts(root, &files, &dirs);
        wr32(pb + HVolumeParam_ioVFilCnt_off, files);
        wr32(pb + HVolumeParam_ioVDirCnt_off, dirs);
        uint8_t fi[32];
        volume_finder_info(m, fi);
        gput(pb + HVolumeParam_ioVFndrInfo_off, fi, 32);
    }
    return noErr;
}

/* A volume's Finder information (ioVFndrInfo; FSVolumeInfo's finderInfo):
 * a disk's from its master directory block, as changed since; a mounted
 * folder has none; the startup volume's is kept in the catalog, as the
 * Finder writes it at Shut Down (its third long the first folder whose
 * window was open, the rest chained through their frOpenChain).  Its
 * first long, the blessed folder, is always the System Folder: programs
 * from before FindFolder look for it there. */
static void volume_finder_info(const mount *m, uint8_t out[32])
{
    memset(out, 0, 32);
    if (m) {
        if (m->disk)
            memcpy(out, m->info.finder_info, 32);
        return;
    }
    catalog_get_volinfo(root_path, out);
    char full[PATH_MAX];
    if (realpath(system_folder_path(), full)) {
        uint32_t id = (uint32_t)out_id(dir_id_for(rel_of(full)));
        out[0] = (uint8_t)(id >> 24), out[1] = (uint8_t)(id >> 16), out[2] = (uint8_t)(id >> 8), out[3] = (uint8_t)id;
    }
}

void fm_volume_finder_info(int16_t vref, uint8_t out[32])
{
    mount *m;
    memset(out, 0, 32);
    if (vinfo_volume(0, vref, 0, &m))
        volume_finder_info(m, out);
}

/* PBSetVInfo's and FSSetVolumeInfo's Finder information: the startup
 * volume's kept, a disk's for as long as it is mounted; a mounted folder
 * keeps nothing (it is locked), as before. */
int16_t fm_set_volume_finder_info(int16_t vref, const uint8_t info[32])
{
    mount *m;
    if (!vinfo_volume(0, vref, 0, &m))
        return nsvErr;
    if (m && !m->disk)
        return noErr;
    if (m)
        memcpy(m->info.finder_info, info, 32);
    bool kept = m || catalog_set_volinfo(root_path, info);
    uint8_t now[32];
    if (!m)
        volume_finder_info(NULL, now); /* the blessed folder stays Blue Box's System Folder */
    for (gaddr v = rd32(LM_VCBQHdr + 2); v; v = rd32(v))
        if ((int16_t)rd16(v + VCB_vcbVRefNum_off) == (m ? m->vref : VREF))
            gput(v + VCB_vcbFndrInfo_off, m ? info : now, 32);
    return kept ? noErr : ioErr;
}

int16_t tb_PBGetVInfo(gaddr pb, bool async) { return get_vinfo(pb, false); }
int16_t tb_PBHGetVInfo(gaddr pb, bool async) { return get_vinfo(pb, true); }

static int16_t wd_for(int32_t id);

/* Working directory wd (any refnum) as one the system holds open. */
static void wd_hold(int16_t wd)
{
    if (wd <= -32000 && wd > -32000 - MAX_WDS)
        wd_held[-32000 - wd] = true;
}

/* The default directory as a working directory, as the Finder left it at
 * launch: apps open files next to themselves with GetVol's refnum. */
static int16_t default_wd(void)
{
    int16_t wd = default_dir == ROOT_ID ? VREF : wd_for(default_dir);
    wd_hold(wd);
    return wd ? wd : default_vref;
}

bool machine_default_folder(char *out, size_t outsize) { return host_of_dir(default_dir, out, outsize); }

/* The volume the default directory is on (NULL: the main one). */
static mount *default_mount(void)
{
    char dpath[PATH_MAX];
    return host_of_dir(default_dir, dpath, sizeof dpath) ? mount_of_path(dpath) : NULL;
}

int16_t tb_PBGetVol(gaddr pb, bool async)
{
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    mount *dm = default_mount();
    if (namep)
        gput(namep, dm ? dm->name : vol_name, (uint32_t)(dm ? dm->name[0] : vol_name[0]) + 1);
    wr16(pb + IOParam_ioVRefNum_off, (uint16_t)default_wd());
    return noErr;
}

int16_t tb_PBHGetVol(gaddr pb, bool async)
{
    tb_PBGetVol(pb, async);
    mount *dm = default_mount();
    wr16(pb + WDPBRec_ioWDVRefNum_off, (uint16_t)(dm ? dm->vref : VREF));
    wr32(pb + WDPBRec_ioWDDirID_off, (uint32_t)out_id(default_dir));
    wr32(pb + WDPBRec_ioWDProcID_off, 0);
    return noErr;
}

static int16_t set_vol(gaddr pb, bool hfs)
{
    int16_t vref = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    int32_t d = base_dir(vref, hfs ? (int32_t)rd32(pb + WDPBRec_ioWDDirID_off) : 0, hfs);
    if (!d)
        return nsvErr;
    default_vref = vref ? vref : default_vref;
    default_dir = d;
    wr32(LM_CurDirStore, (uint32_t)d);
    return noErr;
}

int16_t tb_PBSetVol(gaddr pb, bool async) { return set_vol(pb, false); }
int16_t tb_PBHSetVol(gaddr pb, bool async) { return set_vol(pb, true); }

/* ---------------------------------------------------------------------- */
/* Working directories and the catalog (FSDispatch) */

/* The working directory refnum for a directory ID (the volume for the root);
 * 0 when every working directory is in use. */
static int16_t wd_for(int32_t id)
{
    if (id == ROOT_ID)
        return VREF;
    if (mount_of_id(id))
        return mount_of_id(id)->vref;
    for (int i = 0; i < MAX_WDS; i++)
        if (wds[i].used && wds[i].dirid == id)
            return (int16_t)(-32000 - i);
    for (int i = 0; i < MAX_WDS; i++)
        if (!wds[i].used) {
            wds[i].used = true;
            wds[i].dirid = id;
            wd_proc[i] = 0;
            return (int16_t)(-32000 - i);
        }
    return 0;
}

int16_t tb_PBOpenWD(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int32_t dirid = (int32_t)rd32(pb + WDPBRec_ioWDDirID_off);
    int16_t err = resolve((int16_t)rd16(pb + IOParam_ioVRefNum_off), dirid, rd32(pb + IOParam_ioNamePtr_off), true, path,
                          sizeof path);
    if (err)
        return err;
    if (!is_dir(path))
        return dirNFErr;
    int32_t id = dir_id_for(rel_of(path));
    bool fresh = true;
    for (int i = 0; i < MAX_WDS; i++)
        if (wds[i].used && wds[i].dirid == id)
            fresh = false;
    int16_t wd = wd_for(id);
    if (!wd)
        return tmwdoErr;
    if (fresh && wd <= -32000 && wd > -32000 - MAX_WDS)
        wd_proc[-32000 - wd] = (int32_t)rd32(pb + WDPBRec_ioWDProcID_off);
    wr16(pb + IOParam_ioVRefNum_off, (uint16_t)wd);
    return noErr;
}

int16_t tb_PBCloseWD(gaddr pb, bool async)
{
    int16_t v = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    if (v <= -32000 && v > -32000 - MAX_WDS && !wd_held[-32000 - v])
        wds[-32000 - v].used = false;
    return noErr;
}

/* The volume (its refnum) a volume or working directory refnum is on. */
static int16_t volume_of(int16_t v)
{
    int32_t d = base_dir(v, 0, false);
    char dpath[PATH_MAX];
    mount *dm = d && host_of_dir(d, dpath, sizeof dpath) ? mount_of_path(dpath) : NULL;
    return d ? (dm ? dm->vref : VREF) : 0;
}

int16_t tb_PBGetWDInfo(gaddr pb, bool async)
{
    int16_t v = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    /* An index counts through the working directories (those on the
     * volume ioVRefNum names, if it names one), and says each one's
     * refnum; past the last, nsvErr.  (FuturePaint counts them so, and
     * went on for ever when every index answered.) */
    int16_t index = (int16_t)rd16(pb + WDPBRec_ioWDIndex_off);
    if (index > 0) {
        int16_t vol = v ? volume_of(v) : 0, n = 0, wd = 0;
        int32_t owner = (int32_t)rd32(pb + WDPBRec_ioWDProcID_off);
        for (int i = 0; i < MAX_WDS && !wd; i++)
            if (wds[i].used && (!vol || volume_of((int16_t)(-32000 - i)) == vol) && (!owner || wd_proc[i] == owner) &&
                ++n == index)
                wd = (int16_t)(-32000 - i);
        if (!wd)
            return nsvErr;
        v = wd;
        wr16(pb + IOParam_ioVRefNum_off, (uint16_t)wd);
    }
    int32_t d = base_dir(v, 0, false);
    if (!d)
        return nsvErr;
    char dpath[PATH_MAX];
    mount *dm = host_of_dir(d, dpath, sizeof dpath) ? mount_of_path(dpath) : NULL;
    wr16(pb + WDPBRec_ioWDVRefNum_off, (uint16_t)(dm ? dm->vref : VREF));
    wr32(pb + WDPBRec_ioWDDirID_off, (uint32_t)out_id(d));
    wr32(pb + WDPBRec_ioWDProcID_off, v <= -32000 && v > -32000 - MAX_WDS ? (uint32_t)wd_proc[-32000 - v] : 0);
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    if (namep)
        gput(namep, dm ? dm->name : vol_name, (uint32_t)(dm ? dm->name[0] : vol_name[0]) + 1);
    return noErr;
}

static void cat_info_of_path(gaddr pb, const char *path);

static int16_t get_cat_info(gaddr pb, char *path)
{
    int16_t idx = (int16_t)rd16(pb + FileParam_ioFDirIndex_off);
    int32_t dirid = (int32_t)rd32(pb + HFileInfo_ioDirID_off);
    int16_t vref = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    if (idx > 0) {
        char dir[PATH_MAX];
        int32_t d = base_dir(vref, dirid, true);
        if (!d || !host_of_dir(d, dir, sizeof dir))
            return dirNFErr;
        if (!nth_entry(dir, idx, false, path, PATH_MAX))
            return fnfErrF;
        put_name(namep, path);
    } else if (idx < 0) {
        if (dirid == 1)
            return fnfErrF; /* the root's parent has no record of its own */
        int32_t d = base_dir(vref, dirid, true);
        if (!d || !host_of_dir(d, path, PATH_MAX))
            return dirNFErr;
        /* On an AppleShare volume: still there, and where (its folder's
         * listing brought up to date when old)? */
        as_refresh_parent(path);
        if (!host_of_dir(d, path, PATH_MAX) || !exists(path))
            return dirNFErr;
        if (namep) {
            if (d == ROOT_ID)
                gput(namep, vol_name, (uint32_t)vol_name[0] + 1);
            else if (mount_of_id(d))
                gput(namep, mount_of_id(d)->name, (uint32_t)mount_of_id(d)->name[0] + 1);
            else
                put_name(namep, path);
        }
    } else {
        int16_t err = resolve(vref, dirid, namep, true, path, PATH_MAX);
        if (err)
            return err;
        as_refresh_parent(path); /* on an AppleShare volume: as the server has it now */
        if (!exists(path))
            return fnfErrF;
    }
    cat_info_of_path(pb, path);
    return noErr;
}

/* A catalog record (CInfoPBRec) for a host path. */
/* A folder's Finder information, from the catalog.  The Trash and the
 * Desktop Folder at a volume's root are invisible, as the Finder makes
 * them, until the Finder says otherwise. */
static void dir_finder_info(const char *path, uint8_t di[16], uint8_t dx[16])
{
    memset(di, 0, 16);
    memset(dx, 0, 16);
    if (catalog_get_dirinfo(path, di, dx))
        return;
    char parent[PATH_MAX];
    parent_of(path, parent, sizeof parent);
    const char *base = strrchr(path, '/');
    if (base && (!strcmp(base + 1, "Trash") || !strcmp(base + 1, "Desktop Folder")) && fm_is_volume_root(parent))
        di[8] = 0x40; /* fInvisible */
}

static void cat_info_of_path(gaddr pb, const char *path)
{
    if (is_dir(path)) {
        int32_t id = dir_id_for(rel_of(path));
        wr8(pb + DirInfo_ioFlAttrib_off, 0x10);
        /* The user's access (the Finder checks it before putting things
         * in a folder): all of it, or no changes where Blue Box may not
         * write. */
        wr8(pb + DirInfo_ioACUser_off, writable(path) ? 0 : 0x04);
        gmemset(pb + DirInfo_ioDrUsrWds_off, 0, 16);
        wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)out_id(id));
        wr16(pb + DirInfo_ioDrNmFls_off, (uint16_t)count_entries(path));
        uint32_t dc, dm;
        host_times(path, &dc, &dm);
        wr32(pb + DirInfo_ioDrCrDat_off, dc);
        wr32(pb + DirInfo_ioDrMdDat_off, dm);
        wr32(pb + DirInfo_ioDrBkDat_off, 0);
        uint8_t di[16], dx[16];
        dir_finder_info(path, di, dx);
        gput(pb + DirInfo_ioDrUsrWds_off, di, 16);
        gput(pb + DirInfo_ioDrFndrInfo_off, dx, 16);
        wr32(pb + DirInfo_ioDrParID_off, is_root_id(id) ? 1 : (uint32_t)out_id(parent_id_of(path)));
    } else {
        fill_file_info(pb, path, true);
        wr32(pb + HFileInfo_ioDirID_off, rd32(pb + FileParam_ioFlNum_off));
    }
}

int16_t tb_PBGetCatInfo(gaddr pb, bool async)
{
    char path[PATH_MAX] = "";
    int16_t idx = (int16_t)rd16(pb + FileParam_ioFDirIndex_off);
    int32_t dirid = (int32_t)rd32(pb + HFileInfo_ioDirID_off);
    int16_t vref = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    int16_t err = get_cat_info(pb, path);
    LOGF(LOG_TRAPS, "  PBGetCatInfo vref %d dir %d index %d -> %d %s\n", vref, dirid, idx, err, path);
    return err;
}

int16_t tb_PBSetCatInfo(gaddr pb, bool async) { return set_finfo(pb, true, true); }

int16_t tb_PBDirCreate(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int16_t err = resolve((int16_t)rd16(pb + IOParam_ioVRefNum_off), (int32_t)rd32(pb + HFileParam_ioDirID_off),
                          rd32(pb + IOParam_ioNamePtr_off), true, path, sizeof path);
    if (err)
        return err;
    if (exists(path))
        return dupFNErr;
    if (!writable(path))
        return wPrErr;
    if (mkdir(path, 0755) != 0)
        return ioErrF;
    as_dir_created(path);
    counts_stale = true;
    wr32(pb + HFileParam_ioDirID_off, (uint32_t)dir_id_for(rel_of(path)));
    return noErr;
}

/* Move an object into a folder (dest: where it went); not into itself. */
static int16_t move_host(const char *from, const char *dir, char *dest, size_t destsize)
{
    if (!is_dir(dir) || under(dir, from))
        return badMovErr;
    const char *base = strrchr(from, '/');
    snprintf(dest, destsize, "%s%s", strcmp(dir, "/") ? dir : "", base);
    if (at_root(from))
        return wPrErr;
    return rename_host(from, dest);
}

int16_t tb_PBCatMove(gaddr pb, bool async)
{
    char from[PATH_MAX], to[PATH_MAX];
    int16_t err = resolve((int16_t)rd16(pb + IOParam_ioVRefNum_off), (int32_t)rd32(pb + HFileParam_ioDirID_off),
                          rd32(pb + IOParam_ioNamePtr_off), true, from, sizeof from);
    if (err)
        return err;
    err = resolve((int16_t)rd16(pb + IOParam_ioVRefNum_off), (int32_t)rd32(pb + 36) /* ioNewDirID */,
                  rd32(pb + 28) /* ioNewName */, true, to, sizeof to);
    if (err)
        return err;
    char dest[PATH_MAX];
    return move_host(from, to, dest, sizeof dest);
}

/* Move a file or folder into the folder the destination FSSpec names. */
/* PBHCopyFile and PBHMoveRename (CopyParam: ioDstVRefNum at 24, ioNewName
 * 28, ioCopyName 32, ioNewDirID 36, the source's ioDirID 48): a file
 * copied, or moved and renamed, into a folder named by the destination
 * volume, directory and name; the copy's name is ioCopyName, or the
 * source's when that is nil.  The Finder uses them on volumes that say
 * they have them (PBHGetVolParms). */
static int16_t copy_param_paths(gaddr pb, char *from, char *dir, char *dest, size_t size)
{
    int16_t err = resolve((int16_t)rd16(pb + IOParam_ioVRefNum_off), (int32_t)rd32(pb + HFileParam_ioDirID_off),
                          rd32(pb + IOParam_ioNamePtr_off), true, from, size);
    if (err)
        return err;
    if (!exists(from))
        return fnfErrF;
    err = resolve((int16_t)rd16(pb + 24), (int32_t)rd32(pb + 36), rd32(pb + 28), true, dir, size);
    if (err)
        return err;
    if (!is_dir(dir))
        return dirNFErr;
    gaddr copy_name = rd32(pb + 32);
    if (copy_name && rd8(copy_name)) {
        char host[256];
        mac_to_host(gptr(copy_name + 1), rd8(copy_name), host, sizeof host);
        snprintf(dest, size, "%s/%s", dir, host);
    } else {
        const char *base = strrchr(from, '/');
        snprintf(dest, size, "%s%s", dir, base ? base : "/");
    }
    return noErr;
}

/* A file and its forks and Finder information, at a new path. */
int16_t fm_copy_file(const char *from, const char *dest)
{
    if (is_dir(from))
        return -1302; /* notAFileErr */
    if (exists(dest))
        return dupFNErr;
    char parent[PATH_MAX];
    parent_of(dest, parent, sizeof parent);
    if (!writable(parent))
        return wPrErr;
    mac_file mf;
    char msg[256];
    if (!appledouble_read(from, &mf, msg, sizeof msg))
        return ioErrF;
    bool ok = appledouble_write(dest, &mf, msg, sizeof msg);
    mac_file_free(&mf);
    if (!ok)
        return dskFulErr;
    as_file_changed(dest);
    return noErr;
}

int16_t tb_PBHCopyFile(gaddr pb, bool async)
{
    char from[PATH_MAX], dir[PATH_MAX], dest[PATH_MAX];
    int16_t err = copy_param_paths(pb, from, dir, dest, sizeof from);
    return err ? err : fm_copy_file(from, dest);
}

int16_t tb_PBHMoveRename(gaddr pb, bool async)
{
    char from[PATH_MAX], dir[PATH_MAX], dest[PATH_MAX];
    int16_t err = copy_param_paths(pb, from, dir, dest, sizeof from);
    if (err)
        return err;
    if (vref_of_path(from) != vref_of_path(dir))
        return badMovErr;
    if (under(dir, from))
        return badMovErr;
    if (exists(dest) && strcmp(from, dest))
        return dupFNErr;
    return rename_host(from, dest);
}

/* PBExchangeFiles (FIDParam: ioDestNamePtr at 28, ioDestDirID 36,
 * ioSrcDirID 48): two files on a volume trade contents. */
int16_t tb_PBExchangeFiles(gaddr pb, bool async)
{
    char a[PATH_MAX], b[PATH_MAX];
    int16_t vref = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    int16_t err = resolve(vref, (int32_t)rd32(pb + 48), rd32(pb + IOParam_ioNamePtr_off), true, a, sizeof a);
    if (!err)
        err = resolve(vref, (int32_t)rd32(pb + 36), rd32(pb + 28), true, b, sizeof b);
    if (err)
        return err;
    if (!exists(a) || !exists(b))
        return fnfErrF;
    return fm_exchange(a, b);
}

int16_t tb_FSpCatMove(gaddr src, gaddr dst)
{
    if (rd16(src + FSSpec_vRefNum_off) != rd16(dst + FSSpec_vRefNum_off))
        return badMovErr; /* only within a volume, as PBCatMove */
    gaddr pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true);
    wr32(pb + IOParam_ioNamePtr_off, src + FSSpec_name_off);
    wr16(pb + IOParam_ioVRefNum_off, rd16(src + FSSpec_vRefNum_off));
    wr32(pb + HFileParam_ioDirID_off, rd32(src + FSSpec_parID_off));
    wr32(pb + 28, dst + FSSpec_name_off);         /* ioNewName */
    wr32(pb + 36, rd32(dst + FSSpec_parID_off)); /* ioNewDirID */
    int16_t err = tb_PBCatMove(pb, false);
    tb_DisposePtr(pb);
    return err;
}

int16_t tb_PBGetFCBInfo(gaddr pb, bool async)
{
    /* Every open access path, resource files included, from the FCB table. */
    int16_t idx = (int16_t)rd16(pb + FCBPBRec_ioFCBIndx_off);
    int16_t rn = 0;
    if (idx > 0) {
        int n = 0;
        for (int i = 0; i < FCB_SLOTS && !rn; i++)
            if (rd32(fcb_table + 2 + (uint32_t)i * FCB_LEN) && ++n == idx)
                rn = (int16_t)(2 + i * FCB_LEN);
        if (!rn)
            return fnOpnErr;
    } else {
        rn = (int16_t)rd16(pb + IOParam_ioRefNum_off);
        if (rn < 2 || (rn - 2) % FCB_LEN || rn >= 2 + FCB_SLOTS * FCB_LEN || !rd32(fcb_table + (uint32_t)rn))
            return rfNumErr;
    }
    gaddr f = fcb_table + (uint32_t)rn;
    wr16(pb + IOParam_ioRefNum_off, (uint16_t)rn);
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    if (namep)
        gmemcpy(namep, f + 62, (uint32_t)rd8(f + 62) + 1);
    wr32(pb + FCBPBRec_ioFCBFlNm_off, rd32(f));
    wr16(pb + FCBPBRec_ioFCBFlags_off, (uint16_t)(rd8(f + 4) << 8));
    wr16(pb + FCBPBRec_ioFCBStBlk_off, 0);
    wr32(pb + FCBPBRec_ioFCBEOF_off, rd32(f + 8));
    wr32(pb + FCBPBRec_ioFCBPLen_off, rd32(f + 12));
    wr32(pb + FCBPBRec_ioFCBCrPs_off, rd32(f + 16));
    int32_t par = (int32_t)rd32(f + 58);
    char ppath[PATH_MAX];
    mount *fm_ = host_of_dir(par, ppath, sizeof ppath) ? mount_of_path(ppath) : NULL;
    wr16(pb + FCBPBRec_ioFCBVRefNum_off, (uint16_t)(fm_ ? fm_->vref : VREF));
    wr32(pb + FCBPBRec_ioFCBClpSiz_off, 0);
    wr32(pb + FCBPBRec_ioFCBParID_off, (uint32_t)out_id(par));
    LOGF(LOG_TRAPS, "  PBGetFCBInfo refnum %d -> vref %d parID %d name %.*s\n", rn, (int16_t)rd16(pb + FCBPBRec_ioFCBVRefNum_off),
         out_id(par), rd8(f + 62), (const char *)gptr(f + 63));
    return noErr;
}

/* Device Manager calls on files or absent drivers. */
int16_t tb_PBControl(gaddr pbp, bool a)
{
    return driver_refnum((int16_t)rd16(pbp + IOParam_ioRefNum_off)) ? driver_call(pbp, a, DRIVER_CONTROL) : controlErr;
}
int16_t tb_PBStatus(gaddr pbp, bool a)
{
    return driver_refnum((int16_t)rd16(pbp + IOParam_ioRefNum_off)) ? driver_call(pbp, a, DRIVER_STATUS) : statusErr;
}
int16_t tb_PBKillIO(gaddr pbp, bool a)
{
    return driver_refnum((int16_t)rd16(pbp + IOParam_ioRefNum_off)) ? driver_call(pbp, a, DRIVER_KILLIO) : noErr;
}

/* ---------------------------------------------------------------------- */
/* FSSpec calls (HighLevelFSDispatch) */

int16_t tb_FSMakeFSSpec(int16_t vRefNum, int32_t dir_id, gaddr file_name, gaddr spec)
{
    /* The root's parent (fsRtParID) is no directory of its own: only a
     * volume's name names something there.  Programs find their way up
     * to the root by this error (XContact's FSMakeFSSpec of each parent
     * in turn, which here went on for ever and ran its stack into its
     * code), or by the empty name the spec is left with, as given (HTML
     * Web Weaver's walk up, which went on for ever with the root's name
     * left there). */
    if (dir_id == 1 && (!file_name || !rd8(file_name))) {
        wr16(spec + FSSpec_vRefNum_off, (uint16_t)vRefNum);
        wr32(spec + FSSpec_parID_off, 1);
        wr8(spec + FSSpec_name_off, 0);
        return dirNFErr;
    }
    char path[PATH_MAX];
    int16_t err = resolve(vRefNum, dir_id, file_name, true, path, sizeof path);
    if (err)
        return err;
    fm_spec_of_path(path, spec);
    return exists(path) ? noErr : fnfErrF;
}

/* The FSSpec of a host path: a volume's root is its name in the root's
 * parent (1); the Host folder is in the root. */
void fm_spec_of_path(const char *path, gaddr spec)
{
    mount *pm = mount_of_path(path);
    if (!strcmp(path, root_path) || (pm && !strcmp(pm->root, path))) {
        wr16(spec + FSSpec_vRefNum_off, (uint16_t)(pm ? pm->vref : VREF));
        wr32(spec + FSSpec_parID_off, 1);
        const char *n = pm ? pm->name : vol_name;
        gput(spec + FSSpec_name_off, n, (uint32_t)(uint8_t)n[0] + 1);
        return;
    }
    wr16(spec + FSSpec_vRefNum_off, (uint16_t)vref_of_path(path));
    wr32(spec + FSSpec_parID_off, (uint32_t)out_id(parent_id_of(path)));
    put_name(spec + FSSpec_name_off, path);
}

/* A parameter block for an FSSpec (in the system heap scratch area). */
static gaddr spec_pb(gaddr spec)
{
    gaddr pb = spec_pb_block;
    if (!pb)
        pb = spec_pb_block = tb_NewPtr(HFileInfo_SIZEOF, true, true);
    gmemset(pb, 0, HFileInfo_SIZEOF);
    wr32(pb + IOParam_ioNamePtr_off, spec + FSSpec_name_off);
    wr16(pb + IOParam_ioVRefNum_off, rd16(spec + FSSpec_vRefNum_off));
    wr32(pb + HFileParam_ioDirID_off, rd32(spec + FSSpec_parID_off));
    return pb;
}

int16_t tb_FSpOpenDF(gaddr spec, int8_t perms, gaddr refNum_out)
{
    gaddr pb = spec_pb(spec);
    wr8(pb + IOParam_ioPermssn_off, (uint8_t)perms);
    int16_t err = open_fork(pb, false, true);
    wr16(refNum_out, rd16(pb + IOParam_ioRefNum_off));
    return err;
}

int16_t tb_FSpOpenRF(gaddr spec, int8_t perms, gaddr refNum_out)
{
    gaddr pb = spec_pb(spec);
    wr8(pb + IOParam_ioPermssn_off, (uint8_t)perms);
    int16_t err = open_fork(pb, true, true);
    wr16(refNum_out, rd16(pb + IOParam_ioRefNum_off));
    return err;
}

int16_t tb_FSpCreate(gaddr spec, int32_t creator, int32_t file_type, int16_t script)
{
    gaddr pb = spec_pb(spec);
    char path[PATH_MAX];
    int16_t err = pb_path(pb, true, path, sizeof path);
    if (err)
        return err;
    if ((err = create_file(path)))
        return err;
    get_finfo(pb, true);
    wr32(pb + FileParam_ioFlFndrInfo_off, (uint32_t)file_type);
    wr32(pb + FileParam_ioFlFndrInfo_off + 4, (uint32_t)creator);
    wr32(pb + HFileParam_ioDirID_off, rd32(spec + FSSpec_parID_off));
    return set_finfo(pb, true, false);
}

int16_t tb_FSpDelete(gaddr spec) { return tb_PBHDelete(spec_pb(spec), false); }

int16_t tb_FSpGetFInfo(gaddr spec, gaddr fndr_info)
{
    gaddr pb = spec_pb(spec);
    int16_t err = get_finfo(pb, true);
    if (!err)
        gmemcpy(fndr_info, pb + FileParam_ioFlFndrInfo_off, 16);
    return err;
}

int16_t tb_FSpSetFInfo(gaddr spec, gaddr fndr_info)
{
    gaddr pb = spec_pb(spec);
    int16_t err = get_finfo(pb, true);
    if (err)
        return err;
    gmemcpy(pb + FileParam_ioFlFndrInfo_off, fndr_info, 16);
    wr32(pb + HFileParam_ioDirID_off, rd32(spec + FSSpec_parID_off));
    return set_finfo(pb, true, false);
}

int16_t tb_FSpRename(gaddr spec, gaddr new_name)
{
    gaddr pb = spec_pb(spec);
    char path[PATH_MAX];
    int16_t err = pb_path(pb, true, path, sizeof path);
    return err ? err : rename_path(path, new_name);
}

/* FSpExchangeFiles(src, dst): the two files trade contents, both forks and
 * the dates; each keeps its name and Finder info (programs save to a new
 * file and exchange it with the old: Internet Explorer). */
int16_t tb_FSpExchangeFiles(gaddr src, gaddr dst)
{
    char a[PATH_MAX], b[PATH_MAX];
    int16_t err = pb_path(spec_pb(src), true, a, sizeof a);
    if (!err)
        err = pb_path(spec_pb(dst), true, b, sizeof b);
    if (err)
        return err;
    return fm_exchange(a, b);
}

int16_t fm_exchange(const char *a, const char *b)
{
    if (is_dir(a) || is_dir(b))
        return -1302; /* notAFileErr */
    if (!writable(a) || !writable(b))
        return wPrErr;
    mac_file fa, fb;
    char msg[256];
    if (!appledouble_read(a, &fa, msg, sizeof msg))
        return fnfErr;
    if (!appledouble_read(b, &fb, msg, sizeof msg)) {
        mac_file_free(&fa);
        return fnfErr;
    }
    mac_file na = fb, nb = fa; /* contents and dates traded */
    memcpy(na.finder_info, fa.finder_info, sizeof na.finder_info);
    na.has_finder_info = fa.has_finder_info;
    memcpy(nb.finder_info, fb.finder_info, sizeof nb.finder_info);
    nb.has_finder_info = fb.has_finder_info;
    /* Comments too: the desktop database has them by name. */
    memcpy(na.comment, fa.comment, sizeof na.comment);
    na.comment_len = fa.comment_len;
    memcpy(nb.comment, fb.comment, sizeof nb.comment);
    nb.comment_len = fb.comment_len;
    bool ok = appledouble_write(a, &na, msg, sizeof msg) && appledouble_write(b, &nb, msg, sizeof msg);
    mac_file_free(&fa);
    mac_file_free(&fb);
    if (ok) {
        as_file_changed(a);
        as_file_changed(b);
    }
    return ok ? noErr : ioErr;
}

int16_t tb_FSpDirCreate(gaddr spec, int16_t script, gaddr created_dir_id)
{
    gaddr pb = spec_pb(spec);
    int16_t err = tb_PBDirCreate(pb, false);
    if (!err && created_dir_id)
        wr32(created_dir_id, rd32(pb + HFileParam_ioDirID_off));
    return err;
}

/* Old-style (vRefNum, name) for a host file: a working directory for its folder. */
int16_t fm_wd_for_path(const char *path, gaddr name_out)
{
    char full[PATH_MAX];
    canonical_path(path, full, sizeof full);
    int32_t id = parent_id_of(full);
    put_name(name_out, full);
    for (int i = 0; i < MAX_WDS; i++)
        if (wds[i].used && wds[i].dirid == id) {
            wd_held[i] = true;
            return (int16_t)(-32000 - i);
        }
    for (int i = 0; i < MAX_WDS; i++)
        if (!wds[i].used) {
            wds[i].used = true;
            wds[i].dirid = id;
            wd_held[i] = true;
            return (int16_t)(-32000 - i);
        }
    return VREF;
}

/* Classic file type of a host file (from its sidecar or extension). */
uint32_t fm_type_of_path(const char *path)
{
    uint8_t finfo[16] = { 0 };
    if (host_file_type(path, finfo) || finfo[0])
        return ((uint32_t)finfo[0] << 24) | ((uint32_t)finfo[1] << 16) | ((uint32_t)finfo[2] << 8) | finfo[3];
    mac_file mf;
    char err[256];
    if (!appledouble_read(path, &mf, err, sizeof err))
        return 0;
    uint32_t t = mac_file_type(&mf);
    mac_file_free(&mf);
    return t;
}

/* ---------------------------------------------------------------------- */
/* Full pathnames, for the Alias Manager */

/* The Mac full path ("Macintosh HD:Users:me:file", MacRoman) of a host path.
 * Returns its length, or 0 if it does not fit. */
size_t fm_mac_path_of_host(const char *host, uint8_t *out, size_t outsize)
{
    char full[PATH_MAX];
    if (!realpath(host, full))
        snprintf(full, sizeof full, "%s", host);
    size_t n = strlen(vol_name);
    if (n >= outsize)
        return 0;
    memcpy(out, vol_name + 1, n = (size_t)vol_name[0]);
    char rel[PATH_MAX + 16];
    snprintf(rel, sizeof rel, "%s", rel_of(full));
    if (rel[0] == HOST_MARK && app_root[0] && under(full, app_root)) /* the application's folder:... */
        snprintf(rel, sizeof rel, "%s%s", app_root_base(), full + strlen(app_root));
    else if (rel[0] == HOST_MARK && home_path[0] && under(full, home_path)) /* ~:... */
        snprintf(rel, sizeof rel, "%s%s", home_folder, full + strlen(home_path));
    else if (rel[0] == HOST_MARK) /* Host:... */
        snprintf(rel, sizeof rel, "%s%s", host_folder, strcmp(full, "/") ? full : "");
    const char *p = rel;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        char comp[NAME_MAX + 1];
        snprintf(comp, sizeof comp, "%.*s", (int)len, p);
        uint8_t mac[32];
        int ml = host_to_mac(comp, mac);
        if (n + 1 + (size_t)ml > outsize)
            return 0;
        out[n++] = ':';
        memcpy(out + n, mac, (size_t)ml);
        n += (size_t)ml;
        p += len;
        if (*p == '/')
            p++;
    }
    if (n == (size_t)vol_name[0]) { /* the volume itself */
        if (n + 1 > outsize)
            return 0;
        out[n++] = ':';
    }
    return n;
}

/* The host path of a Mac full path; the volume name is not checked. */
bool fm_host_of_mac_path(const uint8_t *mac, size_t n, char *out, size_t outsize)
{
    size_t i = 0;
    while (i < n && mac[i] != ':')
        i++;
    if (i == n)
        return false;
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s", root_path);
    for (i++; i < n;) {
        size_t start = i;
        while (i < n && mac[i] != ':')
            i++;
        if (i > start && !strcmp(path, root_path) && i - start == strlen(host_folder) &&
            !mac_char_cmp(mac + start, (const uint8_t *)host_folder, (int)(i - start))) {
            snprintf(path, sizeof path, "/");
        } else if (i > start && !strcmp(path, root_path) && home_path[0] && i - start == strlen(home_folder) &&
                   !mac_char_cmp(mac + start, (const uint8_t *)home_folder, (int)(i - start))) {
            snprintf(path, sizeof path, "%s", home_path);
        } else if (i > start && !strcmp(path, root_path) && names_app_root(mac + start, (int)(i - start))) {
            snprintf(path, sizeof path, "%s", app_root);
        } else if (i > start) {
            char comp[256];
            host_component(path, mac + start, (int)(i - start), comp, sizeof comp);
            size_t pl = strlen(path);
            if (pl && path[pl - 1] == '/')
                pl--;
            snprintf(path + pl, sizeof path - pl, "/%s", comp);
        }
        i++;
    }
    snprintf(out, outsize, "%s", path[0] ? path : "/");
    return true;
}

/* ---------------------------------------------------------------------- */
/* The System Folder and FindFolder
 *
 * A per-user host folder stands in for the System Folder, so preferences
 * and other files apps keep there persist between runs. */

static char sys_folder[PATH_MAX];

void machine_set_system_folder(const char *path)
{
    snprintf(sys_folder, sizeof sys_folder, "%s", path ? path : "");
}

static bool make_dirs(const char *path)
{
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0755);
            *s = '/';
        }
    return mkdir(p, 0755) == 0 || is_dir(p);
}

/* Our folder in the user's data: Application Support/Blue Box on macOS. */
static void data_folder(char *out, size_t outsize)
{
    const char *home = getenv("HOME");
#ifdef __APPLE__
    snprintf(out, outsize, "%s/Library/Application Support/Blue Box", home ? home : "/tmp");
#else
    const char *data = getenv("XDG_DATA_HOME");
    if (data && *data)
        snprintf(out, outsize, "%s/bluebox", data);
    else
        snprintf(out, outsize, "%s/.local/share/bluebox", home ? home : "/tmp");
#endif
}

static char disk_folder[PATH_MAX];

void machine_set_disk(const char *path) { snprintf(disk_folder, sizeof disk_folder, "%s", path ? path : ""); }

/* The volume's folder ("Macintosh HD"), made on first use. */
static const char *disk_path(void)
{
    if (!disk_folder[0]) {
        char base[PATH_MAX];
        data_folder(base, sizeof base);
        snprintf(disk_folder, sizeof disk_folder, "%s/Macintosh HD", base);
    }
    make_dirs(disk_folder);
    return disk_folder;
}

const char *machine_disk(void) { return disk_path(); }

/* The System Folder is on the volume.  One kept beside it by earlier
 * versions moves in. */
const char *fm_system_folder_host(void);

static const char *system_folder_path(void)
{
    if (!sys_folder[0]) {
        snprintf(sys_folder, sizeof sys_folder, "%s/System Folder", disk_path());
        char base[PATH_MAX], old[PATH_MAX], disk[PATH_MAX];
        data_folder(base, sizeof base);
        snprintf(old, sizeof old, "%s/System Folder", base);
        /* Only into Blue Box's own disk, never an exported application's. */
        snprintf(disk, sizeof disk, "%s/Macintosh HD", base);
        if (!strcmp(disk_path(), disk) && !is_dir(sys_folder) && is_dir(old))
            rename(old, sys_folder);
    }
    make_dirs(sys_folder);
    return sys_folder;
}

/* The System Folder's working directory, as SysEnvirons and BootDrive give it. */
int16_t fm_system_vref(void)
{
    char full[PATH_MAX];
    if (!realpath(system_folder_path(), full))
        return VREF;
    int16_t wd = wd_for(dir_id_for(rel_of(full)));
    wd_hold(wd);
    return wd ? wd : VREF;
}

static const struct {
    char type[5];
    const char *name; /* inside the System Folder; NULL for the System Folder itself */
} folders[] = {
    { "macs", NULL },
    { "pref", "Preferences" },
    { "extn", "Extensions" },
    { "ctrl", "Control Panels" },
    { "font", "Fonts" },
    { "strt", "Startup Items" },
    { "shdf", "Shutdown Items" },
    { "amnu", "Apple Menu Items" },
    { "prnt", "PrintMonitor Documents" },
    { "ppdf", "Extensions/Printer Descriptions" }, /* LaserWriter 8's PPDs */
    { "prdr", "Extensions" },                      /* printer drivers */
    { "temp", "Temporary Items" },
    { "flnt", "Temporary Items" }, /* kChewableItemsFolderType */
    { "asup", "Application Support" },
    { "appr", "Appearance" },
    { "cmnu", "Contextual Menu Items" },
    { "sdev", "Control Strip Modules" }, /* kControlStripModulesFolderType */
    { "ctrb", "Control Strip Modules" },
    { "lang", "Language & Region Support" },
    { "\xC4hlp", "Help" }, /* kHelpFolderType */
    { "info", "Help" },
    { "laun", "Launcher Items" },
    { "\xC4tex", "Text Encodings" },
    /* the Extensions Manager's, for what it turns off */
    { "extD", "Extensions (Disabled)" },
    { "ctrD", "Control Panels (Disabled)" },
    { "macD", "System Extensions (Disabled)" },
    { "strD", "Startup Items (Disabled)" },
    { "shdD", "Shutdown Items (Disabled)" },
    { "\xC4" "scr", "Scripting Additions" }, /* 'ƒscr', kScriptingAdditionsFolderType */
    { "scr" "\xC4", "Scripts" },             /* 'scrƒ', kScriptsFolderType */
    { "fasf", "Scripts/Folder Action Scripts" },
    { "prof", "ColorSync Profiles" }, /* Mac OS 8.5's, ColorSync's (colorsync.c) */
};

/* The standard folders, by index: the Desktop Folder (name NULL) and
 * the System Folder's ('macs', name NULL) and those in it. */
bool fm_standard_folder(int i, uint32_t *type, const char **name)
{
    if (i == 0) {
        *type = 0x6465736B; /* 'desk' */
        *name = NULL;
        return true;
    }
    if (i - 1 >= (int)(sizeof folders / sizeof folders[0]))
        return false;
    const uint8_t *t = (const uint8_t *)folders[i - 1].type;
    *type = (uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3];
    *name = folders[i - 1].name;
    return true;
}

/* The standard folder type of a folder (vRefNum and dirID), or 0: the
 * System Folder ('macs') or one of the folders in it, as FindFolder would
 * find them, but nothing is made. */
uint32_t fm_standard_folder_type(int16_t vref, int32_t dirid)
{
    char path[PATH_MAX], full[PATH_MAX], want[PATH_MAX], wfull[PATH_MAX];
    if (!fm_host_path(vref, dirid, 0, true, path, sizeof path) || !realpath(path, full))
        return 0;
    for (size_t i = 0; i < sizeof folders / sizeof folders[0]; i++) {
        if (folders[i].name)
            snprintf(want, sizeof want, "%s/%s", system_folder_path(), folders[i].name);
        else
            snprintf(want, sizeof want, "%s", system_folder_path());
        if (!realpath(want, wfull) || strcmp(full, wfull))
            continue;
        const uint8_t *t = (const uint8_t *)folders[i].type;
        return (uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3];
    }
    return 0;
}

/* A volume's own folders, at its root as System 7 has them: the Desktop
 * Folder and the Trash (where to empty it, too), each volume's own. */
static const char *volume_folder(uint32_t type)
{
    switch (type) {
    case 0x6465736B: return "Desktop Folder"; /* 'desk' */
    case 0x74727368: return "Trash";          /* 'trsh' */
    case 0x656D7074: return "Trash";          /* 'empt' */
    }
    return NULL;
}

/* A folder type's host folder on a volume (vref 0, or one not mounted:
 * the main volume, where the System Folder is); the standard folders
 * always exist on a volume Blue Box can write, as on a working System, so
 * they are made when missing.  Others are those a program described
 * (folders.c). */
int16_t fm_find_folder_on(int16_t vref, uint32_t type, bool create, char *out, size_t outsize)
{
    char path[PATH_MAX];
    bool found = false;
    const char *own = volume_folder(type);
    if (own) {
        mount *m = mount_of_vref(vref);
        snprintf(path, sizeof path, "%s/%s", m ? m->root : disk_path(), own);
        if (m && !is_dir(path))
            return fnfErrF; /* a mounted volume is read-only */
        found = true;
    }
    for (size_t i = 0; i < sizeof folders / sizeof folders[0] && !found; i++) {
        const uint8_t *t = (const uint8_t *)folders[i].type;
        uint32_t code = (uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3];
        if (code != type)
            continue;
        if (folders[i].name)
            snprintf(path, sizeof path, "%s/%s", system_folder_path(), folders[i].name);
        else
            snprintf(path, sizeof path, "%s", system_folder_path());
        found = true;
    }
    if (!found)
        return folders_find_added(type, create, out, outsize);
    if (!is_dir(path) && !make_dirs(path))
        return fnfErrF;
    return realpath(path, out) && strlen(out) < outsize ? noErr : fnfErrF;
}

int16_t fm_find_folder(uint32_t type, bool create, char *out, size_t outsize)
{
    return fm_find_folder_on(VREF, type, create, out, outsize);
}

int16_t tb_FindFolder(int16_t vRefNum, int32_t folderType, int8_t createFolder, gaddr foundVRefNum,
                      gaddr foundDirID)
{
    char full[PATH_MAX];
    int16_t err = fm_find_folder_on(vRefNum, (uint32_t)folderType, createFolder, full, sizeof full);
    if (err)
        return err;
    if (foundVRefNum)
        wr16(foundVRefNum, (uint16_t)vref_of_path(full));
    if (foundDirID)
        wr32(foundDirID, (uint32_t)out_id(dir_id_for(rel_of(full))));
    return noErr;
}

/* The name an 'fld#' resource gives a folder type: its entries are the
 * type, a version word, the name's length (a word) and the name, padded to
 * a word. */
static bool fld_name(gaddr names, uint32_t type, char *out, size_t outsize)
{
    if (!names || !rd32(names))
        return false;
    gaddr p = rd32(names);
    uint32_t size = (uint32_t)tb_GetHandleSize(names), at = 0;
    while (at + 8 <= size) {
        uint32_t t = rd32(p + at);
        uint32_t len = rd16(p + at + 6);
        if (at + 8 + len > size)
            break;
        if (t == type && len > 0 && len < outsize && len < 32) {
            for (uint32_t i = 0; i < len; i++) {
                char ch = (char)rd8(p + at + 8 + i);
                out[i] = ch == '/' ? ':' : ch; /* a Mac name's slash, as the host keeps it */
            }
            out[len] = 0;
            return true;
        }
        at += 8 + ((len + 1) & ~1u);
    }
    return false;
}

/* FindFolder, a type no Folder Manager here knows found (or made) in the
 * System Folder under the name the program's 'fld#' gives it. */
int16_t tb_FindFolderWithNames(int16_t vRefNum, int32_t folderType, int8_t createFolder, gaddr foundVRefNum,
                               gaddr foundDirID, gaddr folderNames)
{
    int16_t err = tb_FindFolder(vRefNum, folderType, createFolder, foundVRefNum, foundDirID);
    char name[64], path[PATH_MAX], full[PATH_MAX];
    if (err != fnfErrF || !fld_name(folderNames, (uint32_t)folderType, name, sizeof name))
        return err;
    snprintf(path, sizeof path, "%s/%s", system_folder_path(), name);
    if (!is_dir(path) && (!createFolder || mkdir(path, 0755) != 0))
        return fnfErrF;
    counts_stale = true;
    if (!realpath(path, full))
        return fnfErrF;
    if (foundVRefNum)
        wr16(foundVRefNum, (uint16_t)vref_of_path(full));
    if (foundDirID)
        wr32(foundDirID, (uint32_t)out_id(dir_id_for(rel_of(full))));
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Volume parameters: an HFS volume with no optional features. */

int16_t tb_PBHGetVolParms(gaddr pb, bool async)
{
    int16_t vref = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    if (vref != 0 && vref != VREF && vref != 1 && !(vref <= -32000 && vref > -32000 - MAX_WDS) && !mount_of_vref(vref))
        return nsvErr;
    gaddr buf = rd32(pb + HIoParam_ioBuffer_off);
    int32_t want = (int32_t)rd32(pb + HIoParam_ioReqCount_off);
    /* vMVersion 2; vMAttrib: a desktop database (the Finder keeps its icons
     * and comments there rather than in a Desktop file), PBCatSearch, file
     * IDs, deny modes, PBHCopyFile and PBHMoveRename; no local handle or
     * server. */
    uint8_t info[20] = { 0, 2, 0, 0, 0xF0, 0xC0 };
    int32_t n = want < (int32_t)sizeof info ? want : (int32_t)sizeof info;
    if (n < 0)
        n = 0;
    if (buf)
        gput(buf, info, (uint32_t)n);
    wr32(pb + HIoParam_ioActCount_off, (uint32_t)n);
    return noErr;
}

int16_t tb_PBOpenDF(gaddr pb, bool async) { return open_fork(pb, false, hfs_call()); }

int16_t tb_PBRead(gaddr pb, bool async)
{
    if (driver_refnum((int16_t)rd16(pb + IOParam_ioRefNum_off)))
        return driver_call(pb, async, DRIVER_READ);
    int16_t err = pb_read(pb, async);
    fcb_sync((int16_t)rd16(pb + IOParam_ioRefNum_off));
    return err;
}

int16_t tb_PBWrite(gaddr pb, bool async)
{
    if (driver_refnum((int16_t)rd16(pb + IOParam_ioRefNum_off)))
        return driver_call(pb, async, DRIVER_WRITE);
    int16_t err = pb_write(pb, async);
    fcb_sync((int16_t)rd16(pb + IOParam_ioRefNum_off));
    return err;
}

int16_t tb_PBSetEOF(gaddr pb, bool async)
{
    int16_t err = pb_set_eof(pb, async);
    fcb_sync((int16_t)rd16(pb + IOParam_ioRefNum_off));
    return err;
}

int16_t tb_PBSetFPos(gaddr pb, bool async)
{
    int16_t err = pb_set_fpos(pb, async);
    fcb_sync((int16_t)rd16(pb + IOParam_ioRefNum_off));
    return err;
}

int16_t tb_PBAllocate(gaddr pb, bool async)
{
    int16_t err = pb_allocate(pb, async);
    fcb_sync((int16_t)rd16(pb + IOParam_ioRefNum_off));
    return err;
}

/* MountVol: the disk in a drive mounted.  The startup disk and the
 * folders Blue Box mounts are mounted already; a disk on a drive a program
 * serves (a disk image's driver, as Disk Copy and self-mounting images
 * install) is read through its driver (drivevol.c). */
int16_t tb_PBMountVol(gaddr pb)
{
    int16_t drive = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    if (drive == BOOT_DRIVE)
        return volOnLinErr;
    for (int i = 0; i < nmounts; i++)
        if (mounts[i].drive == drive)
            return volOnLinErr;
    return drivevol_mount(drive, pb);
}

static int16_t new_vref(void)
{
    for (int16_t v = -2;; v--)
        if (!mount_of_vref(v))
            return v;
}

int16_t fm_mount_disk(const char *root, const uint8_t *name, int16_t drive, int16_t dref, const fm_disk_info *info,
                      int16_t *vref)
{
    if (nmounts >= MAX_MOUNTS)
        return memFullErr;
    mount *m = &mounts[nmounts];
    memset(m, 0, sizeof *m);
    if (!realpath(root, m->root))
        return ioErrF;
    fm_grant(m->root, true);
    m->vref = new_vref();
    m->root_id = dir_id_for(rel_of(m->root));
    int n = name[0] > 27 ? 27 : name[0];
    m->name[0] = (char)n;
    memcpy(m->name + 1, name + 1, (size_t)n);
    m->drive = drive;
    m->dref = dref;
    m->disk = true;
    m->info = *info;
    nmounts++;
    listings_forget();
    add_vcb(m);
    *vref = m->vref;
    LOGF(LOG_TRAPS, "  mounted %.*s (vRefNum %d) on drive %d from %s\n", n, m->name + 1, m->vref, drive, m->root);
    finder_volume_notice(VN_MOUNTED, *vref, noErr);
    return noErr;
}

/* A folder mounted as a volume while the program runs (an AppleShare
 * volume the Chooser connected): its vRefNum, or 0. */
int16_t fm_mount_folder_now(const char *root, const char *name, int16_t *drive_out)
{
    if (nmounts >= MAX_MOUNTS)
        return 0;
    mount *m = &mounts[nmounts];
    memset(m, 0, sizeof *m);
    if (!realpath(root, m->root))
        return 0;
    fm_grant(m->root, true);
    m->vref = new_vref();
    int16_t drive = BOOT_DRIVE + 1;
    for (int i = 0; i < nmounts; i++)
        if (mounts[i].drive >= drive)
            drive = (int16_t)(mounts[i].drive + 1);
    m->drive = drive;
    *drive_out = drive;
    m->dref = (int16_t)(-1 - CD_UNIT);
    m->root_id = dir_id_for(rel_of(m->root));
    uint8_t mac[64];
    size_t n = utf8_to_macroman(name && name[0] ? name : strrchr(m->root, '/') + 1, mac, 27);
    m->name[0] = (char)n;
    memcpy(m->name + 1, mac, n);
    nmounts++;
    listings_forget();
    add_vcb(m);
    LOGF(LOG_TRAPS, "  mounted %.*s (vRefNum %d) from %s\n", (int)n, m->name + 1, m->vref, m->root);
    finder_volume_notice(VN_MOUNTED, m->vref, noErr);
    return m->vref;
}

const char *fm_volume_root(void) { return root_path[0] ? root_path : disk_path(); }

bool fm_disk_info_of(int16_t vref, fm_disk_info *out)
{
    mount *m = mount_of_vref(vref);
    if (!m || !m->disk)
        return false;
    *out = m->info;
    return true;
}

/* Open forks on a volume written out (all of them for the startup disk's). */
static bool flush_forks_under(const char *root)
{
    bool open = false;
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && !fcbs[i].claimed && (!root || under(fcbs[i].path, root))) {
            save_fork(&fcbs[i]);
            open = true;
        }
    return open;
}

int16_t fm_flush_disks(void)
{
    int16_t err = noErr;
    for (int i = 0; i < nmounts; i++)
        if (mounts[i].disk && !mounts[i].info.locked) {
            flush_forks_under(mounts[i].root);
            int16_t r = drivevol_write_back(mounts[i].vref);
            if (r && !err)
                err = r;
        }
    return err;
}

/* A mounted volume (a folder mounted as one: a CD's or disk image's
 * contents) can be put away: its VCB leaves the queue, its drive has no
 * disk in it any more, and its refnum names nothing (the Finder's Eject
 * and Put Away).  The main volume, the startup disk, cannot, and nor can a
 * volume with files open on it.  A program's disk is written back through
 * its driver first; ejected, its driver is told to eject it; put offline
 * (or ejected with files open) it stays mounted, its files all here. */
enum { UNMOUNT, EJECT, OFFLINE };

static int16_t unmount_volume(mount *m, int kind);

static int16_t unmount(gaddr pb, int kind)
{
    int16_t vref = (int16_t)rd16(pb + IOParam_ioVRefNum_off);
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    mount *m = NULL;
    /* A drive number names the volume on that drive (the main one's is
     * BOOT_DRIVE, each mounted one's its own); the floppy drive's disk
     * leaves its drive. */
    if (vref == FLOPPY_DRIVE && !(namep && rd8(namep)))
        return sony_eject();
    if (vref > 1 && !(namep && rd8(namep))) {
        int16_t drive = vref;
        for (gaddr v = rd32(LM_VCBQHdr + 2); v; v = rd32(v))
            if ((int16_t)rd16(v + VCB_vcbDrvNum_off) == drive)
                vref = (int16_t)rd16(v + VCB_vcbVRefNum_off);
        if (vref > 1) {
            /* No volume on the drive (unmounted already): the drive is
             * ejected, which a mounted volume's may be. */
            for (gaddr e = rd32(LM_DrvQHdr + 2); e; e = rd32(e))
                if ((int16_t)rd16(e + DrvQEl_dQDrive_off) == drive) {
                    if (kind == EJECT && !driver_is_native((int16_t)rd16(e + DrvQEl_dQRefNum_off)))
                        return drivevol_eject(drive);
                    wr8(e - 3, 0);
                    return drive == BOOT_DRIVE ? fBsyErr : noErr;
                }
            return -56; /* nsDrvErr */
        }
    }
    if (!vinfo_volume(namep && rd8(namep) ? -1 : 0, vref, namep, &m))
        return nsvErr;
    if (!m)
        return kind == UNMOUNT ? fBsyErr : noErr; /* the startup disk */
    int16_t gone = m->vref;
    int16_t err = unmount_volume(m, kind);
    if (err)
        finder_volume_notice(kind == UNMOUNT ? VN_ABOUT_TO_UNMOUNT : VN_ABOUT_TO_GO_OFFLINE, gone, err);
    return err;
}

/* The Finder is told first, as the Process Manager told it (it flushes its
 * desktop database and, for an unmount, closes it); a routine that answers
 * an error keeps the volume, and is told of the failure as the others are. */
static int16_t unmount_volume(mount *m, int kind)
{
    int16_t notice = kind == UNMOUNT ? VN_ABOUT_TO_UNMOUNT : VN_ABOUT_TO_GO_OFFLINE;
    int16_t refused = finder_volume_notice(notice, m->vref, noErr);
    if (refused)
        return refused;
    bool open = false;
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && under(fcbs[i].path, m->root))
            open = true;
    if (open && kind == UNMOUNT)
        return fBsyErr;
    int16_t drive = m->drive;
    if (m->disk) {
        flush_forks_under(m->root);
        int16_t err = drivevol_write_back(m->vref);
        if (err)
            LOGF(LOG_TRAPS, "  writing volume %d back: %d\n", m->vref, err);
        if (kind == OFFLINE || (open && kind == EJECT)) {
            if (kind == EJECT)
                drivevol_eject(drive);
            finder_volume_notice(VN_OFFLINE, m->vref, noErr);
            return noErr;
        }
    } else if (open) {
        return fBsyErr;
    }
    gaddr prev = 0;
    for (gaddr v = rd32(LM_VCBQHdr + 2); v; prev = v, v = rd32(v)) {
        if ((int16_t)rd16(v + VCB_vcbVRefNum_off) != m->vref)
            continue;
        if (prev)
            wr32(prev, rd32(v));
        else
            wr32(LM_VCBQHdr + 2, rd32(v));
        if (rd32(LM_VCBQHdr + 6) == v)
            wr32(LM_VCBQHdr + 6, prev);
        if (rd32(LM_DefVCBPtr) == v)
            wr32(LM_DefVCBPtr, rd32(LM_VCBQHdr + 2));
        if (!m->disk)
            for (gaddr e = rd32(LM_DrvQHdr + 2); e; e = rd32(e))
                if ((int16_t)rd16(e + DrvQEl_dQDrive_off) == drive)
                    wr8(e - 3, 0); /* no disk in place */
        break;
    }
    if (default_vref == m->vref) {
        default_vref = VREF;
        default_dir = ROOT_ID;
    }
    bool disk = m->disk;
    int16_t gone = m->vref;
    int i = (int)(m - mounts);
    memmove(&mounts[i], &mounts[i + 1], (size_t)(nmounts - i - 1) * sizeof *mounts);
    nmounts--;
    listings_forget();
    if (disk) {
        drivevol_forget(gone);
        if (kind == EJECT)
            drivevol_eject(drive);
    }
    return noErr;
}

bool fm_volume_ejectable(int16_t vref)
{
    mount *m = NULL;
    if (!vinfo_volume(0, vref, 0, &m) || !m)
        return false; /* the startup disk stays */
    return !as_is_share_path(m->root);
}

int16_t fm_eject_volume(int16_t vref)
{
    mount *m = NULL;
    if (!vinfo_volume(0, vref, 0, &m))
        return nsvErr;
    if (!m)
        return fBsyErr;
    int16_t gone = m->vref;
    int16_t err = unmount_volume(m, EJECT);
    if (err)
        finder_volume_notice(VN_ABOUT_TO_GO_OFFLINE, gone, err);
    return err;
}

int16_t tb_PBUnmountVol(gaddr pb) { return unmount(pb, UNMOUNT); }
int16_t tb_PBEject(gaddr pb) { return unmount(pb, EJECT); }
int16_t tb_PBOffLine(gaddr pb) { return unmount(pb, OFFLINE); }

/* DiskEject(drive): the floppy drive ejects its disk; Blue Box's other
 * drives are fixed disks, which don't eject; a program's driver is asked to
 * eject its disk. */
int16_t tb_DiskEject(int16_t rn)
{
    if (rn == FLOPPY_DRIVE)
        return sony_eject();
    for (gaddr e = rd32(LM_DrvQHdr + 2); e; e = rd32(e + DrvQEl_qLink_off))
        if ((int16_t)rd16(e + DrvQEl_dQDrive_off) == rn)
            return driver_is_native((int16_t)rd16(e + DrvQEl_dQRefNum_off)) ? -17 /* controlErr */
                                                                             : drivevol_eject(rn);
    return -56; /* nsDrvErr */
}

/* Opening with deny modes (AppleShare): the read and write access bits
 * become the permission; there is no one else to deny. */
static int16_t open_deny(gaddr pb, bool rsrc)
{
    uint16_t deny = rd16(pb + 26); /* ioDenyModes */
    uint8_t saved = rd8(pb + IOParam_ioPermssn_off);
    wr8(pb + IOParam_ioPermssn_off, (uint8_t)((deny & 3) ? (deny & 3) : fsRdPerm));
    int16_t err = open_fork(pb, rsrc, true);
    wr8(pb + IOParam_ioPermssn_off, saved);
    return err;
}

int16_t tb_PBHOpenDeny(gaddr pb, bool async) { return open_deny(pb, false); }
int16_t tb_PBHOpenRFDeny(gaddr pb, bool async) { return open_deny(pb, true); }

/* Access privileges are an AppleShare matter; the local volume has none. */
int16_t tb_PBHGetDirAccess(gaddr pb, bool async) { return paramErr; }

/* Volume dates and attributes: the volume's are its folder's, and are
 * not kept; its Finder information is (fm_set_volume_finder_info), when
 * the volume is one PBHGetVInfo would answer for. */
int16_t tb_PBSetVInfo(gaddr pb, bool async)
{
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    mount *m;
    if (!vinfo_volume(namep && rd8(namep) ? -1 : 0, (int16_t)rd16(pb + IOParam_ioVRefNum_off), namep, &m))
        return nsvErr;
    uint8_t fi[32];
    gget(fi, pb + HVolumeParam_ioVFndrInfo_off, 32);
    return fm_set_volume_finder_info(m ? m->vref : VREF, fi);
}

/* ---------------------------------------------------------------------- */
/* The Desktop Manager (PBDT calls).  Each volume has a desktop database,
 * its refnum the volume's negated: the applications on it by creator, for
 * opening documents (those programs add, kept in the catalog, then those
 * found on the volume); the icons of their bundles (BNDL, FREF and the
 * icon resources they name), read from an application when its creator is
 * first asked about, with the icons programs add kept beside them in the
 * catalog; and comments, a file's in its AppleDouble sidecar as the
 * Finder's comment entry, a folder's (which has no sidecar) in the
 * catalog.  The first time a volume's database is opened it is new, and
 * the Finder builds it. */

enum { afpItemNotFound = -5012, afpIconTypeError = -5030 };

/* The Finder information in a file's AppleDouble sidecar, read without
 * loading the forks. */
static bool sidecar_finfo(const char *path, uint8_t out[16])
{
    char *side = appledouble_sidecar_path(path);
    FILE *fp = side ? fopen(side, "rb") : NULL;
    bb_free(side);
    if (!fp) { /* none: the file's own (macOS) */
        uint8_t fi[32];
        if (!appledouble_native_finder_info(path, fi) || !memcmp(fi, "\0\0\0\0", 4))
            return false;
        memcpy(out, fi, 16);
        return true;
    }
    uint8_t h[26 + 12 * 16];
    size_t n = fread(h, 1, sizeof h, fp);
    bool ok = false;
    if (n >= 26) {
        int count = h[24] << 8 | h[25];
        for (int i = 0; i < count && 26 + 12 * (size_t)i + 12 <= n; i++) {
            const uint8_t *e = h + 26 + 12 * i;
            uint32_t id = (uint32_t)e[0] << 24 | (uint32_t)e[1] << 16 | (uint32_t)e[2] << 8 | e[3];
            uint32_t off = (uint32_t)e[4] << 24 | (uint32_t)e[5] << 16 | (uint32_t)e[6] << 8 | e[7];
            if (id == 9 && fseek(fp, (long)off, SEEK_SET) == 0 && fread(out, 1, 16, fp) == 16)
                ok = true;
        }
    }
    fclose(fp);
    return ok;
}

static struct appl_path {
    uint32_t creator;
    char *path;
} *appls;
static int nappls;
static bool appls_scanned;

static void scan_appls(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char full[PATH_MAX];
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (is_dir(full)) {
            if (depth < 5)
                scan_appls(full, depth + 1);
            continue;
        }
        uint8_t fi[16];
        if (!sidecar_finfo(full, fi) || memcmp(fi, "APPL", 4))
            continue;
        appls = bb_realloc(appls, (size_t)(nappls + 1) * sizeof *appls, BB_TAG(struct appl_path));
        appls[nappls].creator = (uint32_t)fi[4] << 24 | (uint32_t)fi[5] << 16 | (uint32_t)fi[6] << 8 | fi[7];
        appls[nappls].path = bb_strdup(full);
        nappls++;
    }
    closedir(d);
}

/* Mounted volumes' roots are granted trees, so their applications are
 * found with the host's. */
static void find_appls(void)
{
    if (appls_scanned)
        return;
    appls_scanned = true;
    scan_appls(root_path, 0);
    for (int i = 0; i < ngrants; i++)
        if (grants[i].kind == GRANT_TREE)
            scan_appls(grants[i].path, 0);
}

/* A desktop database's volume.  A refnum that names none is taken for the
 * main volume's, as every database was one before. */
static int16_t dt_vref(gaddr dtp)
{
    int16_t vref = (int16_t)-(int16_t)rd16(dtp + DTPBRec_ioDTRefNum_off);
    return mount_of_vref(vref) ? vref : VREF;
}

/* The host folder of a database's volume, its key in the catalog. */
static const char *dt_root(int16_t vref)
{
    mount *m = mount_of_vref(vref);
    return m ? m->root : root_path;
}

static void dt_load_icons(int16_t vref);

/* Whether an application was added for its creator (and so listed first). */
static bool added_appl(const char *root, uint32_t creator, const char *path)
{
    char added[PATH_MAX];
    for (int i = 0; catalog_dt_appl(root, creator, i, added, sizeof added, NULL); i++)
        if (!strcmp(added, path))
            return true;
    return false;
}

int16_t tb_PBDTGetPath(gaddr dtp)
{
    gaddr namep = rd32(dtp + DTPBRec_ioNamePtr_off);
    int16_t vref = (int16_t)rd16(dtp + DTPBRec_ioVRefNum_off);
    mount *m;
    if (!(namep && rd8(namep) && vinfo_volume(-1, vref, namep, &m)) && !vinfo_volume(0, vref, 0, &m))
        return nsvErr;
    wr16(dtp + DTPBRec_ioDTRefNum_off, (uint16_t)-(m ? m->vref : VREF));
    return noErr;
}

int16_t tb_PBDTOpenInform(gaddr dtp)
{
    int16_t err = tb_PBDTGetPath(dtp);
    /* Newly created (1) the first time a volume's database is opened: the
     * Finder then builds it, as its rebuild does, adding each
     * application and its bundle's icons. */
    if (!err)
        wr32(dtp + DTPBRec_ioTagInfo_off, catalog_dt_open(dt_root(dt_vref(dtp))) ? 0 : 1);
    return err;
}

int16_t tb_PBDTCloseDown(gaddr dtp) { return noErr; }

/* The index-th (1-based; 0 the first) application with a creator on the
 * database's volume. */
int16_t tb_PBDTGetAPPL(gaddr dtp, bool async)
{
    find_appls();
    uint32_t creator = rd32(dtp + DTPBRec_ioFileCreator_off);
    int16_t vref = dt_vref(dtp);
    int want = (int16_t)rd16(dtp + DTPBRec_ioIndex_off);
    if (want < 1)
        want = 1;
    LOGF(LOG_TRAPS, "  PBDTGetAPPL '%.4s' index %d on %d\n", (const char *)&(uint32_t){ __builtin_bswap32(creator) }, want, vref);
    /* Those added (the most recent first), then those found on the
     * volume, each once. */
    char added[PATH_MAX];
    uint32_t tag;
    int k = 0;
    for (int i = 0; catalog_dt_appl(dt_root(vref), creator, i, added, sizeof added, &tag); i++) {
        if (!exists(added) || ++k != want)
            continue;
        put_name(rd32(dtp + DTPBRec_ioNamePtr_off), added);
        wr32(dtp + DTPBRec_ioAPPLParID_off, (uint32_t)parent_id_of(added));
        wr32(dtp + DTPBRec_ioTagInfo_off, tag);
        return noErr;
    }
    for (int i = 0; i < nappls; i++) {
        if (appls[i].creator == creator && added_appl(dt_root(vref), creator, appls[i].path))
            continue;
        if (appls[i].creator != creator || vref_of_path(appls[i].path) != vref || ++k != want)
            continue;
        if (!exists(appls[i].path))
            break;
        put_name(rd32(dtp + DTPBRec_ioNamePtr_off), appls[i].path);
        wr32(dtp + DTPBRec_ioAPPLParID_off, (uint32_t)parent_id_of(appls[i].path));
        wr32(dtp + DTPBRec_ioTagInfo_off, 0);
        return noErr;
    }
    return afpItemNotFound;
}

static int ndt_read;

/* The applications looked for again next time, and their bundles read
 * again (adding only the icons not there). */
static void forget_appls(void)
{
    appls_scanned = false;
    for (int i = 0; i < nappls; i++)
        bb_free(appls[i].path);
    nappls = 0;
    ndt_read = 0;
}

/* PBDTAddAPPL: the application named by ioNamePtr and ioDirID, for its
 * creator, kept in the catalog. */
int16_t tb_PBDTAddAPPL(gaddr dtp, bool async)
{
    char path[PATH_MAX];
    int16_t vref = dt_vref(dtp);
    int16_t err = resolve(vref, (int32_t)rd32(dtp + DTPBRec_ioDirID_off), rd32(dtp + DTPBRec_ioNamePtr_off), true,
                          path, sizeof path);
    if (err)
        return err;
    if (!exists(path))
        return fnfErr;
    forget_appls();
    catalog_dt_add_appl(dt_root(vref), rd32(dtp + DTPBRec_ioFileCreator_off), path,
                        rd32(dtp + DTPBRec_ioTagInfo_off));
    return noErr;
}

bool fm_app_for_document(const char *doc, char *app, size_t appsize)
{
    uint8_t fi[16] = { 0 };
    if (!sidecar_finfo(doc, fi) && !host_file_type(doc, fi))
        return false;
    uint32_t creator = (uint32_t)fi[4] << 24 | (uint32_t)fi[5] << 16 | (uint32_t)fi[6] << 8 | fi[7];
    return fm_app_for_creator(creator, app, appsize);
}

bool fm_app_for_creator(uint32_t creator, char *app, size_t appsize)
{
    if (!creator)
        return false;
    find_appls();
    for (int i = 0; i < nappls; i++)
        if (appls[i].creator == creator && exists(appls[i].path) && strlen(appls[i].path) < appsize) {
            strcpy(app, appls[i].path);
            return true;
        }
    return false;
}

/* The applications the File Manager knows of, as fm_app_for_creator looks
 * through them (the Translation Manager's choice of an application for a
 * document whose own is missing): the i'th one's path and creator, false
 * past the last. */
bool fm_appl_at(int i, char *path, size_t pathsize, uint32_t *creator)
{
    find_appls();
    if (i < 0 || i >= nappls || strlen(appls[i].path) >= pathsize)
        return false;
    strcpy(path, appls[i].path);
    if (creator)
        *creator = appls[i].creator;
    return true;
}

/* ---------------------------------------------------------------------- */
/* PBCatSearch: the volume's files and folders matching ioSearchInfo1 (values)
 * and ioSearchInfo2 (masks and upper bounds) under ioSearchBits, up to
 * ioReqMatchCount at a time; ioCatPosition says where the next call goes on,
 * and eofErr ends the search.  The Host folder (the whole host disk) is
 * not searched. */

enum {
    fsSBPartialName = 1, fsSBFullName = 2, fsSBFlAttrib = 4, fsSBFlFndrInfo = 8, fsSBFlLgLen = 32,
    fsSBFlPyLen = 64, fsSBFlRLgLen = 128, fsSBFlRPyLen = 256, fsSBFlCrDat = 512, fsSBFlMdDat = 1024,
    fsSBFlBkDat = 2048, fsSBFlXFndrInfo = 4096, fsSBFlParID = 8192, fsSBNegate = 16384,
    fsSBDrNmFls = 16, fsSBDrUsrWds = 8,
};
enum { CS_MatchPtr = 24, CS_ReqCount = 28, CS_ActCount = 32, CS_Bits = 36, CS_Info1 = 40, CS_Info2 = 44,
       CS_Position = 52 };
enum { CI_Attrib = 30, CI_FndrInfo = 32, CI_LgLen = 54, CI_PyLen = 58, CI_RLgLen = 64, CI_RPyLen = 68,
       CI_CrDat = 72, CI_MdDat = 76, CI_BkDat = 80, CI_XFndrInfo = 84, CI_ParID = 100, CI_DrNmFls = 52 };

static bool in_range(gaddr rec, gaddr lo, gaddr hi, uint32_t off)
{
    uint32_t v = rd32(rec + off);
    return v >= rd32(lo + off) && v <= rd32(hi + off);
}

static bool masked_equal(gaddr rec, gaddr val, gaddr mask, uint32_t off, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if ((rd8(rec + off + i) ^ rd8(val + off + i)) & rd8(mask + off + i))
            return false;
    return true;
}

static bool cat_matches(gaddr rec, const uint8_t *name, int nlen, gaddr i1, gaddr i2, uint32_t bits)
{
    bool folder = rd8(rec + CI_Attrib) & 0x10;
    bool ok = true;
    if (bits & (fsSBPartialName | fsSBFullName)) {
        gaddr np = rd32(i1 + IOParam_ioNamePtr_off);
        int want = np ? rd8(np) : 0;
        uint8_t w[256];
        if (np)
            gget(w, np + 1, (uint32_t)want);
        if (bits & fsSBFullName) {
            ok = want == nlen && !mac_char_cmp(w, name, nlen);
        } else {
            ok = false;
            for (int k = 0; k + want <= nlen && !ok; k++)
                ok = !mac_char_cmp(w, name + k, want);
        }
    }
    if (ok && (bits & fsSBFlAttrib))
        ok = !((rd8(rec + CI_Attrib) ^ rd8(i1 + CI_Attrib)) & rd8(i2 + CI_Attrib));
    if (ok && (bits & fsSBFlFndrInfo))
        ok = masked_equal(rec, i1, i2, CI_FndrInfo, 16);
    if (ok && (bits & fsSBFlXFndrInfo))
        ok = masked_equal(rec, i1, i2, CI_XFndrInfo, 16);
    if (!folder) {
        if (ok && (bits & fsSBFlLgLen))
            ok = in_range(rec, i1, i2, CI_LgLen);
        if (ok && (bits & fsSBFlPyLen))
            ok = in_range(rec, i1, i2, CI_PyLen);
        if (ok && (bits & fsSBFlRLgLen))
            ok = in_range(rec, i1, i2, CI_RLgLen);
        if (ok && (bits & fsSBFlRPyLen))
            ok = in_range(rec, i1, i2, CI_RPyLen);
    } else if (ok && (bits & fsSBDrNmFls)) {
        uint16_t v = rd16(rec + CI_DrNmFls);
        ok = v >= rd16(i1 + CI_DrNmFls) && v <= rd16(i2 + CI_DrNmFls);
    }
    if (ok && (bits & fsSBFlCrDat))
        ok = in_range(rec, i1, i2, CI_CrDat);
    if (ok && (bits & fsSBFlMdDat))
        ok = in_range(rec, i1, i2, CI_MdDat);
    if (ok && (bits & fsSBFlBkDat))
        ok = in_range(rec, i1, i2, CI_BkDat);
    if (ok && (bits & fsSBFlParID))
        ok = in_range(rec, i1, i2, CI_ParID);
    return (bits & fsSBNegate) ? !ok : ok;
}

typedef struct {
    gaddr pb, rec, i1, i2, matches, name;
    uint32_t bits, want, found, skip, seen;
} cat_search;

/* A path looked at in a search: once past where the last call left off
 * (ioCatPosition), matched against the criteria and added to the results.
 * False once enough matches are found (the caller stops). */
static bool cat_consider(cat_search *cs, const char *path)
{
    if (cs->seen++ < cs->skip)
        return true;
    gmemset(cs->rec, 0, 108);
    cat_info_of_path(cs->rec, path);
    put_name(cs->name, path);
    uint8_t name[256];
    int n = rd8(cs->name);
    gget(name, cs->name + 1, (uint32_t)n);
    if (cat_matches(cs->rec, name, n, cs->i1, cs->i2, cs->bits)) {
        fm_spec_for_path(path, cs->matches + cs->found * FSSpec_SIZEOF);
        cs->found++;
        if (cs->found >= cs->want)
            return false;
    }
    return true;
}

/* Depth first over a folder: false once enough matches are found. */
static bool search_dir(cat_search *cs, const char *dir, int depth)
{
    as_refresh_dir(dir);
    DIR *d = opendir(dir);
    if (!d || depth > 64) {
        if (d)
            closedir(d);
        return true;
    }
    struct dirent *e;
    bool go_on = true;
    while (go_on && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue; /* dot files and AppleDouble sidecars */
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        go_on = cat_consider(cs, path);
        if (go_on && is_dir(path))
            go_on = search_dir(cs, path, depth + 1);
    }
    closedir(d);
    return go_on;
}

int16_t tb_PBCatSearch(gaddr pb, bool async)
{
    gaddr matches = rd32(pb + CS_MatchPtr), i1 = rd32(pb + CS_Info1), i2 = rd32(pb + CS_Info2);
    uint32_t want = rd32(pb + CS_ReqCount);
    wr32(pb + CS_ActCount, 0);
    if (!matches || !i1 || !i2 || !want)
        return paramErr;
    /* The volume ioVRefNum names: none is nsvErr (VISE installers search
     * vRefNum -1, -2 ... until one isn't there). */
    mount *m;
    if (!vinfo_volume(0, (int16_t)rd16(pb + IOParam_ioVRefNum_off), 0, &m))
        return nsvErr;
    cat_search cs = { .pb = pb, .rec = tb_NewPtr(108, false, true), .i1 = i1, .i2 = i2, .matches = matches,
                      .name = tb_NewPtr(256, false, true), .bits = rd32(pb + CS_Bits), .want = want,
                      .skip = rd32(pb + CS_Position) };
    const char *vroot = m ? m->root : root_path;
    /* On an AppleShare volume a search by name is done by the server's own
     * FPCatSearch, which brings the matches into the cache and gives their
     * paths back; the matches are considered in turn (the full criteria
     * applied) rather than by walking and listing every folder. */
    char **matched = NULL;
    int nmatched = 0;
    bool share_search = false;
    if ((cs.bits & (fsSBPartialName | fsSBFullName)) && as_is_share_path(vroot)) {
        gaddr np = rd32(i1 + IOParam_ioNamePtr_off);
        int nlen = np ? rd8(np) : 0;
        if (nlen > 0) {
            uint8_t nm[256];
            gget(nm, np + 1, (uint32_t)nlen);
            share_search = as_catsearch(vroot, nm, nlen, cs.bits & fsSBPartialName, &matched, &nmatched);
        }
    }
    bool done;
    if (share_search) {
        done = true;
        for (int i = 0; i < nmatched && done; i++)
            done = cat_consider(&cs, matched[i]) || i + 1 == nmatched;
        for (int i = 0; i < nmatched; i++)
            bb_free(matched[i]);
        bb_free(matched);
    } else {
        done = search_dir(&cs, vroot, 0);
    }
    tb_DisposePtr(cs.rec);
    tb_DisposePtr(cs.name);
    wr32(pb + CS_ActCount, cs.found);
    wr32(pb + CS_Position, cs.seen); /* entries looked at: where the next call starts */
    return done ? eofErr : noErr;
}

/* ---------------------------------------------------------------------- */
/* File IDs: a file's ID is its file number (ioFlNum), which lasts as long
 * as the file keeps its path. */

enum { fidNotFound = -1300, notAFileErr = -1302 };
enum { FIDParam_ioSrcDirID = 48, FIDParam_ioFileID = 54 };

int16_t tb_PBCreateFileIDRef(gaddr pb, bool async)
{
    char path[PATH_MAX];
    int16_t err = resolve((int16_t)rd16(pb + IOParam_ioVRefNum_off), (int32_t)rd32(pb + FIDParam_ioSrcDirID),
                          rd32(pb + IOParam_ioNamePtr_off), true, path, sizeof path);
    if (err)
        return err;
    struct stat st;
    if (stat(path, &st))
        return fnfErr;
    if (S_ISDIR(st.st_mode))
        return notAFileErr;
    wr32(pb + FIDParam_ioFileID, (uint32_t)dir_id_for(rel_of(path)) + 0x10000);
    return noErr;
}

/* The host path of a file ID, if the file is still there. */
static bool file_of_id(int32_t id, char *path, size_t size)
{
    struct stat st;
    if (id >= 0x10000 && host_of_dir(id - 0x10000, path, size))
        as_refresh_parent(path); /* an AppleShare file renamed, moved or deleted on the server */
    return id >= 0x10000 && host_of_dir(id - 0x10000, path, size) && !stat(path, &st) && !S_ISDIR(st.st_mode) &&
           visible(path);
}

int16_t tb_PBResolveFileIDRef(gaddr pb, bool async)
{
    char path[PATH_MAX];
    if (!file_of_id((int32_t)rd32(pb + FIDParam_ioFileID), path, sizeof path))
        return fidNotFound;
    gaddr namep = rd32(pb + IOParam_ioNamePtr_off);
    if (namep)
        put_name(namep, path);
    wr32(pb + FIDParam_ioSrcDirID, (uint32_t)out_id(parent_id_of(path))); /* a mounted volume's root is 2 */
    return noErr;
}

int16_t tb_PBDeleteFileIDRef(gaddr pb, bool async)
{
    char path[PATH_MAX];
    return file_of_id((int32_t)rd32(pb + FIDParam_ioFileID), path, sizeof path) ? noErr : fidNotFound;
}

int16_t tb_PBDTRemoveAPPL(gaddr dtp, bool async)
{
    char path[PATH_MAX];
    int16_t vref = dt_vref(dtp);
    int16_t err = resolve(vref, (int32_t)rd32(dtp + DTPBRec_ioDirID_off), rd32(dtp + DTPBRec_ioNamePtr_off), true,
                          path, sizeof path);
    if (err)
        return err;
    return catalog_dt_remove_appl(dt_root(vref), rd32(dtp + DTPBRec_ioFileCreator_off), path) ? noErr
                                                                                           : afpItemNotFound;
}

/* ---------------------------------------------------------------------- */
/* Desktop database icons: for each volume and creator, the icons of the
 * file types it owns, by kind (ioIconType). */

enum { kLargeIcon = 1, kLarge4BitIcon, kLarge8BitIcon, kSmallIcon, kSmall4BitIcon, kSmall8BitIcon };

static const struct {
    const char *type;
    uint32_t size; /* the icon with its mask, for ICN# and ics# */
} dt_kinds[] = {
    [kLargeIcon] = { "ICN#", 256 }, [kLarge4BitIcon] = { "icl4", 512 }, [kLarge8BitIcon] = { "icl8", 1024 },
    [kSmallIcon] = { "ics#", 64 },  [kSmall4BitIcon] = { "ics4", 128 }, [kSmall8BitIcon] = { "ics8", 256 },
};

typedef struct {
    int16_t vref;
    uint32_t creator, type, tag;
    uint8_t kind;
    uint8_t *data; /* dt_kinds[kind].size bytes */
} dt_icon;
static dt_icon *dt_icons;
static int ndt_icons;

/* The volumes and creators whose applications' bundles have been read. */
static struct {
    int16_t vref;
    uint32_t creator;
} *dt_read;

static dt_icon *dt_find_icon(int16_t vref, uint32_t creator, uint32_t type, int kind)
{
    for (int i = 0; i < ndt_icons; i++)
        if (dt_icons[i].vref == vref && dt_icons[i].creator == creator && dt_icons[i].type == type &&
            dt_icons[i].kind == kind)
            return &dt_icons[i];
    return NULL;
}

/* An icon kept, replacing one of its kind for the type when `replace` is
 * set (PBDTAddIcon) and otherwise leaving it (an earlier application's,
 * or one a program added). */
static void dt_put_icon(int16_t vref, uint32_t creator, uint32_t type, int kind, uint32_t tag, const uint8_t *d,
                        bool replace)
{
    dt_icon *e = dt_find_icon(vref, creator, type, kind);
    if (e && !replace)
        return;
    if (!e) {
        dt_icons = bb_realloc(dt_icons, (size_t)(ndt_icons + 1) * sizeof *dt_icons, BB_TAG(dt_icon));
        e = &dt_icons[ndt_icons++];
        *e = (dt_icon){ .vref = vref, .creator = creator, .type = type, .kind = (uint8_t)kind,
                        .data = bb_malloc(dt_kinds[kind].size, BB_BYTES) };
    }
    e->tag = tag;
    memcpy(e->data, d, dt_kinds[kind].size);
}

static uint32_t be32_at(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int16_t be16_at(const uint8_t *p) { return (int16_t)(p[0] << 8 | p[1]); }

/* A resource's data, decompressed if it is compressed; malloc'd. */
static uint8_t *fork_resource(const uint8_t *fork, const rsrc_index *idx, uint32_t type, int16_t id, uint32_t *len)
{
    for (size_t i = 0; i < idx->count; i++) {
        const rsrc_entry *e = &idx->entries[i];
        if (e->type != type || e->id != id)
            continue;
        const uint8_t *d = rsrc_data(fork, idx, e);
        if (!d)
            return NULL;
        uint8_t *out;
        size_t n;
        char err[64];
        if (rsrc_is_compressed(d, e->data_len)) {
            if (!rsrc_decompress(d, e->data_len, &out, &n, err, sizeof err))
                return NULL;
            *len = (uint32_t)n;
            return out;
        }
        out = bb_malloc(e->data_len ? e->data_len : 1, BB_BYTES);
        memcpy(out, d, e->data_len);
        *len = e->data_len;
        return out;
    }
    return NULL;
}

/* An application's bundle, as the Finder copied it into the desktop
 * database: its BNDL (the one its creator owns, else the first) maps the
 * local IDs its FREFs give each file type to the ID of the type's icons. */
static void dt_read_bundle(const char *path, int16_t vref, uint32_t creator)
{
    mac_file mf;
    if (!appledouble_read_meta(path, &mf))
        return;
    rsrc_index idx;
    char err[64];
    if (!mf.rsrc_len || !rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        mac_file_free(&mf);
        return;
    }
    uint8_t *bndl = NULL;
    uint32_t blen = 0;
    for (size_t i = 0; i < idx.count; i++) {
        if (idx.entries[i].type != fourcc("BNDL"))
            continue;
        uint32_t n;
        uint8_t *d = fork_resource(mf.rsrc, &idx, fourcc("BNDL"), idx.entries[i].id, &n);
        if (!d || n < 8 || (bndl && be32_at(bndl) == creator)) {
            bb_free(d);
            continue;
        }
        bb_free(bndl);
        bndl = d;
        blen = n;
    }
    if (bndl) {
        /* Owner, owner ID, type count - 1; then each type, its count - 1
         * and (local ID, resource ID) pairs. */
        int ntypes = be16_at(bndl + 6) + 1;
        uint32_t icn_off = 0, fref_off = 0;
        int icn_n = 0, fref_n = 0;
        uint32_t off = 8;
        for (int t = 0; t < ntypes && off + 6 <= blen; t++) {
            uint32_t type = be32_at(bndl + off);
            int count = be16_at(bndl + off + 4) + 1;
            off += 6;
            if (type == fourcc("ICN#")) {
                icn_off = off;
                icn_n = count;
            } else if (type == fourcc("FREF")) {
                fref_off = off;
                fref_n = count;
            }
            off += 4 * (uint32_t)count;
        }
        for (int f = 0; f < fref_n && fref_off + 4 * (uint32_t)f + 4 <= blen; f++) {
            uint32_t n;
            uint8_t *fref = fork_resource(mf.rsrc, &idx, fourcc("FREF"), be16_at(bndl + fref_off + 4 * f + 2), &n);
            if (!fref || n < 6) {
                bb_free(fref);
                continue;
            }
            uint32_t ftype = be32_at(fref);
            int16_t local = be16_at(fref + 4);
            bb_free(fref);
            for (int k = 0; k < icn_n && icn_off + 4 * (uint32_t)k + 4 <= blen; k++) {
                if (be16_at(bndl + icn_off + 4 * k) != local)
                    continue;
                int16_t id = be16_at(bndl + icn_off + 4 * k + 2);
                for (int kind = kLargeIcon; kind <= kSmall8BitIcon; kind++) {
                    uint8_t *d = fork_resource(mf.rsrc, &idx, fourcc(dt_kinds[kind].type), id, &n);
                    if (d && n >= dt_kinds[kind].size)
                        dt_put_icon(vref, creator, ftype, kind, 0, d, false);
                    bb_free(d);
                }
                break;
            }
        }
        bb_free(bndl);
    }
    rsrc_index_free(&idx);
    mac_file_free(&mf);
}

/* System 6's Desktop file, at the root of each volume: the bundles of
 * the volume's applications, as the Finder copied them there (each one's
 * BNDL, the FREFs and icons it names and its signature resource, given IDs
 * of their own and the BNDL renumbered to match).  System 7 keeps a
 * desktop database instead (the DT calls above); a program of System 6's
 * day opens the file by name for the icons (ICONS!, an After Dark module).
 * The fork for path when that is a volume's Desktop the host has none of,
 * read-only. */
typedef struct {
    rsrc_spec *v;
    uint8_t **data;
    size_t n, cap;
    int16_t next[3]; /* the next ID for ICN#, FREF and the rest */
} dt_build;

static void dt_add(dt_build *b, uint32_t type, int16_t id, uint8_t *data, uint32_t len)
{
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 64;
        b->v = bb_realloc(b->v, b->cap * sizeof *b->v, BB_BYTES);
        b->data = bb_realloc(b->data, b->cap * sizeof *b->data, BB_BYTES);
    }
    b->v[b->n] = (rsrc_spec){ .type = type, .id = id, .data = data, .len = len };
    b->data[b->n++] = data;
}

static void dt_copy_bundle(dt_build *b, const char *path)
{
    mac_file mf;
    if (!appledouble_read_meta(path, &mf))
        return;
    rsrc_index idx;
    char err[64];
    if (!mf.rsrc_len || !rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        mac_file_free(&mf);
        return;
    }
    uint32_t creator = mac_file_creator(&mf), blen = 0;
    uint8_t *bndl = NULL;
    for (size_t i = 0; i < idx.count; i++) {
        uint32_t n;
        if (idx.entries[i].type != fourcc("BNDL"))
            continue;
        uint8_t *d = fork_resource(mf.rsrc, &idx, fourcc("BNDL"), idx.entries[i].id, &n);
        if (!d || n < 8 || (bndl && be32_at(bndl) == creator)) {
            bb_free(d);
            continue;
        }
        bb_free(bndl);
        bndl = d;
        blen = n;
    }
    if (bndl) {
        uint32_t owner = be32_at(bndl), n;
        uint8_t *sig = fork_resource(mf.rsrc, &idx, owner, be16_at(bndl + 4), &n);
        if (sig) {
            dt_add(b, owner, 0, sig, n);
            bndl[4] = bndl[5] = 0;
        }
        int ntypes = be16_at(bndl + 6) + 1;
        uint32_t off = 8;
        for (int t = 0; t < ntypes && off + 6 <= blen; t++) {
            uint32_t type = be32_at(bndl + off);
            int count = be16_at(bndl + off + 4) + 1;
            int k = type == fourcc("ICN#") ? 0 : type == fourcc("FREF") ? 1 : 2;
            off += 6;
            for (int i = 0; i < count && off + 4 <= blen; i++, off += 4) {
                uint8_t *d = fork_resource(mf.rsrc, &idx, type, be16_at(bndl + off + 2), &n);
                if (!d)
                    continue;
                int16_t id = b->next[k]++;
                dt_add(b, type, id, d, n);
                bndl[off + 2] = (uint8_t)((uint16_t)id >> 8);
                bndl[off + 3] = (uint8_t)id;
            }
        }
        dt_add(b, fourcc("BNDL"), b->next[2]++, bndl, blen);
    }
    rsrc_index_free(&idx);
    mac_file_free(&mf);
}

bool fm_desktop_file(const char *path, uint8_t **fork, size_t *len)
{
    const char *slash = strrchr(path, '/');
    if (!slash || strcmp(slash + 1, "Desktop") || exists(path))
        return false;
    int16_t vref = vref_of_path(path);
    const char *root = dt_root(vref);
    size_t rl = strlen(root);
    while (rl > 1 && root[rl - 1] == '/')
        rl--;
    if ((size_t)(slash - path) != rl || strncmp(path, root, rl))
        return false;
    forget_appls(); /* the volume as it is now */
    find_appls();
    dt_build b = { .next = { 128, 128, 128 } };
    uint32_t *seen = bb_malloc(sizeof *seen * (size_t)(nappls + 1), BB_BYTES);
    int nseen = 0;
    for (int i = 0; i < nappls; i++) {
        bool dup = false;
        for (int j = 0; j < nseen && !dup; j++)
            dup = seen[j] == appls[i].creator;
        if (dup || vref_of_path(appls[i].path) != vref || !exists(appls[i].path))
            continue;
        seen[nseen++] = appls[i].creator;
        dt_copy_bundle(&b, appls[i].path);
    }
    bb_free(seen);
    bool ok = rsrc_build(b.v, b.n, fork, len);
    for (size_t i = 0; i < b.n; i++)
        bb_free(b.data[i]);
    bb_free(b.v);
    bb_free(b.data);
    LOGF(LOG_TRAPS, "  %s: System 6's Desktop file, %zu resources from %d applications\n", path, b.n, nseen);
    return ok;
}

/* The files of the system's libraries that are ours, as Mac OS 8.6 has
 * them installed: programs read their 'vers' before relying on them
 * (iArchive opens Extensions:HTMLRenderingLib and refuses to run without
 * it).  Only where no file of that name is there. */
static const struct {
    const char *name;
    uint8_t vers[4]; /* NumVersion */
    const char *version;
} library_files[] = {
    { "HTMLRenderingLib", { 0x01, 0x04, 0x80, 0x00 }, "1.0.4" }, /* os9left_html.c */
};

static uint8_t *vers_resource(const uint8_t v[4], const char *shortv, const char *longv, uint32_t *n)
{
    size_t sl = strlen(shortv), ll = strlen(longv);
    *n = (uint32_t)(6 + 1 + sl + 1 + ll);
    uint8_t *d = bb_calloc(1, *n, BB_BYTES);
    if (!d)
        return NULL;
    memcpy(d, v, 4); /* region 0, the US */
    d[6] = (uint8_t)sl;
    memcpy(d + 7, shortv, sl);
    d[7 + sl] = (uint8_t)ll;
    memcpy(d + 8 + sl, longv, ll);
    return d;
}

bool fm_library_file(const char *path, uint8_t **fork, size_t *len)
{
    const char *slash = strrchr(path, '/');
    if (!slash || exists(path))
        return false;
    int k = -1;
    for (int i = 0; i < (int)(sizeof library_files / sizeof library_files[0]); i++)
        if (!strcmp(slash + 1, library_files[i].name))
            k = i;
    char dir[PATH_MAX], want[PATH_MAX], full[PATH_MAX], wfull[PATH_MAX];
    snprintf(dir, sizeof dir, "%.*s", (int)(slash - path), path);
    snprintf(want, sizeof want, "%s/Extensions", system_folder_path());
    if (k < 0 || !realpath(dir, full) || !realpath(want, wfull) || strcmp(full, wfull))
        return false;
    char longv[64];
    snprintf(longv, sizeof longv, "%s, %s", library_files[k].version, library_files[k].name);
    uint32_t n1, n2;
    uint8_t *v1 = vers_resource(library_files[k].vers, library_files[k].version, longv, &n1);
    uint8_t *v2 = vers_resource((const uint8_t[]){ 0x08, 0x60, 0x80, 0x00 }, "8.6", "Mac OS 8.6", &n2);
    rsrc_spec specs[2] = {
        { .type = fourcc("vers"), .id = 1, .data = v1, .len = n1 },
        { .type = fourcc("vers"), .id = 2, .data = v2, .len = n2 },
    };
    bool ok = v1 && v2 && rsrc_build(specs, 2, fork, len);
    bb_free(v1);
    bb_free(v2);
    LOGF(LOG_TRAPS, "  %s: the system's %s, ours\n", path, library_files[k].name);
    return ok;
}

/* The bundles of a creator's applications on a volume, read once. */
static void dt_read_creator(int16_t vref, uint32_t creator)
{
    for (int i = 0; i < ndt_read; i++)
        if (dt_read[i].vref == vref && dt_read[i].creator == creator)
            return;
    dt_read = bb_realloc(dt_read, (size_t)(ndt_read + 1) * sizeof *dt_read, BB_BYTES);
    dt_read[ndt_read].vref = vref;
    dt_read[ndt_read].creator = creator;
    ndt_read++;
    find_appls();
    for (int i = 0; i < nappls; i++)
        if (appls[i].creator == creator && vref_of_path(appls[i].path) == vref)
            dt_read_bundle(appls[i].path, vref, creator);
}

/* The icon of a kind for a creator and type: as much of it as the buffer
 * holds, and its tag. */
/* The icons the catalog keeps for a volume, into the run's list once. */
static int16_t dt_loaded[MAX_MOUNTS + 1];
static int ndt_loaded;

static void dt_load_one(uint32_t creator, uint32_t type, int kind, uint32_t tag, const uint8_t *data, int len,
                        void *ctx)
{
    if (kind >= kLargeIcon && kind <= kSmall8BitIcon && (uint32_t)len == dt_kinds[kind].size)
        dt_put_icon(*(int16_t *)ctx, creator, type, kind, tag, data, true);
}

static void dt_load_icons(int16_t vref)
{
    for (int i = 0; i < ndt_loaded; i++)
        if (dt_loaded[i] == vref)
            return;
    if (ndt_loaded <= MAX_MOUNTS)
        dt_loaded[ndt_loaded++] = vref;
    catalog_dt_icons(dt_root(vref), dt_load_one, &vref);
}

int16_t tb_PBDTGetIcon(gaddr dtp, bool async)
{
    int16_t vref = dt_vref(dtp);
    dt_load_icons(vref);
    uint32_t creator = rd32(dtp + DTPBRec_ioFileCreator_off);
    int kind = rd8(dtp + DTPBRec_ioIconType_off);
    wr32(dtp + DTPBRec_ioDTActCount_off, 0);
    if (kind < kLargeIcon || kind > kSmall8BitIcon)
        return afpItemNotFound;
    dt_read_creator(vref, creator);
    dt_icon *e = dt_find_icon(vref, creator, rd32(dtp + DTPBRec_ioFileType_off), kind);
    if (!e)
        return afpItemNotFound;
    int32_t want = (int32_t)rd32(dtp + DTPBRec_ioDTReqCount_off);
    uint32_t n = want < 0 ? 0 : (uint32_t)want < dt_kinds[kind].size ? (uint32_t)want : dt_kinds[kind].size;
    gaddr buf = rd32(dtp + DTPBRec_ioDTBuffer_off);
    if (buf && n)
        gput(buf, e->data, n);
    wr32(dtp + DTPBRec_ioDTActCount_off, buf ? n : 0);
    wr32(dtp + DTPBRec_ioTagInfo_off, e->tag);
    return noErr;
}

/* The index-th (1-based) icon a creator has: its type, kind, size and tag. */
int16_t tb_PBDTGetIconInfo(gaddr dtp, bool async)
{
    int16_t vref = dt_vref(dtp);
    dt_load_icons(vref);
    uint32_t creator = rd32(dtp + DTPBRec_ioFileCreator_off);
    int want = (int16_t)rd16(dtp + DTPBRec_ioIndex_off);
    dt_read_creator(vref, creator);
    for (int i = 0, k = 0; i < ndt_icons && want >= 1; i++) {
        dt_icon *e = &dt_icons[i];
        if (e->vref != vref || e->creator != creator || ++k != want)
            continue;
        wr32(dtp + DTPBRec_ioFileType_off, e->type);
        wr8(dtp + DTPBRec_ioIconType_off, e->kind);
        wr32(dtp + DTPBRec_ioDTActCount_off, dt_kinds[e->kind].size);
        wr32(dtp + DTPBRec_ioTagInfo_off, e->tag);
        return noErr;
    }
    return afpItemNotFound;
}

/* An icon for a creator and type, in place of the one of its kind there
 * was; its size must be its kind's. */
int16_t tb_PBDTAddIcon(gaddr dtp, bool async)
{
    int16_t vref = dt_vref(dtp);
    uint32_t creator = rd32(dtp + DTPBRec_ioFileCreator_off);
    int kind = rd8(dtp + DTPBRec_ioIconType_off);
    gaddr buf = rd32(dtp + DTPBRec_ioDTBuffer_off);
    if (kind < kLargeIcon || kind > kSmall8BitIcon || rd32(dtp + DTPBRec_ioDTReqCount_off) != dt_kinds[kind].size)
        return afpIconTypeError;
    if (!buf)
        return paramErr;
    dt_read_creator(vref, creator); /* so its bundle's icon doesn't come back over this one */
    uint8_t d[1024];
    gget(d, buf, dt_kinds[kind].size);
    dt_put_icon(vref, creator, rd32(dtp + DTPBRec_ioFileType_off), kind, rd32(dtp + DTPBRec_ioTagInfo_off), d, true);
    catalog_dt_add_icon(dt_root(vref), creator, rd32(dtp + DTPBRec_ioFileType_off), kind,
                        rd32(dtp + DTPBRec_ioTagInfo_off), d, (int)dt_kinds[kind].size);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Desktop database comments: at most 200 characters, as the Finder's; a
 * file's in its sidecar, a folder's in the catalog. */

enum { kMaxCommentLength = 200 };

/* The file or folder a comment call names: ioDirID and ioNamePtr on the
 * database's volume. */
static int16_t dt_item(gaddr dtp, char *path, size_t size)
{
    int16_t err = resolve(dt_vref(dtp), (int32_t)rd32(dtp + DTPBRec_ioDirID_off), rd32(dtp + DTPBRec_ioNamePtr_off),
                          true, path, size);
    if (!err && !exists(path))
        err = fnfErr;
    return err;
}

/* A file's comment into its sidecar (none to remove it); the sidecar goes
 * when nothing else needs it. */
static int16_t set_file_comment(const char *path, const uint8_t *text, uint8_t len)
{
    if (!writable(path))
        return wPrErr;
    as_ensure_file(path);
    mac_file mf;
    char e[256];
    if (!appledouble_read(path, &mf, e, sizeof e))
        return ioErrF;
    if (mf.comment_len == len && !memcmp(mf.comment, text, len)) {
        mac_file_free(&mf);
        return noErr;
    }
    memcpy(mf.comment, text, len);
    mf.comment_len = len;
    if (sidecar_redundant(path, &mf)) {
        mac_file_free(&mf);
        char *side = appledouble_sidecar_path(path);
        if (side)
            unlink(side);
        bb_free(side);
        return noErr;
    }
    bool ok = appledouble_write(path, &mf, e, sizeof e);
    mac_file_free(&mf);
    if (ok)
        as_file_changed(path);
    return ok ? noErr : ioErrF;
}

static int16_t set_comment(gaddr dtp, const uint8_t *text, uint8_t len)
{
    char path[PATH_MAX];
    int16_t err = dt_item(dtp, path, sizeof path);
    if (err)
        return err;
    if (!is_dir(path))
        return set_file_comment(path, text, len);
    if (!writable(path))
        return wPrErr;
    return catalog_set_comment(path, text, len) ? noErr : ioErrF; /* a folder's is the catalog's */
}

int16_t tb_PBDTGetComment(gaddr dtp, bool async)
{
    wr32(dtp + DTPBRec_ioDTActCount_off, 0);
    char path[PATH_MAX];
    int16_t err = dt_item(dtp, path, sizeof path);
    if (err)
        return err;
    uint8_t text[kMaxCommentLength];
    uint8_t len = 0;
    if (is_dir(path)) {
        len = (uint8_t)catalog_get_comment(path, text, kMaxCommentLength);
    } else {
        mac_file mf;
        if (appledouble_read_meta(path, &mf)) {
            len = mf.comment_len;
            memcpy(text, mf.comment, len);
            mac_file_free(&mf);
        }
    }
    if (!len)
        return afpItemNotFound;
    int32_t want = (int32_t)rd32(dtp + DTPBRec_ioDTReqCount_off);
    uint32_t n = want < 0 ? 0 : (uint32_t)want < len ? (uint32_t)want : len;
    gaddr buf = rd32(dtp + DTPBRec_ioDTBuffer_off);
    if (!buf)
        n = 0;
    if (n)
        gput(buf, text, n);
    wr32(dtp + DTPBRec_ioDTActCount_off, n);
    return noErr;
}

/* Longer comments are cut to the Finder's 200 characters. */
int16_t tb_PBDTSetComment(gaddr dtp, bool async)
{
    int32_t want = (int32_t)rd32(dtp + DTPBRec_ioDTReqCount_off);
    gaddr buf = rd32(dtp + DTPBRec_ioDTBuffer_off);
    uint8_t len = want < 0 || !buf ? 0 : want > kMaxCommentLength ? kMaxCommentLength : (uint8_t)want;
    uint8_t text[kMaxCommentLength];
    if (len)
        gget(text, buf, len);
    return set_comment(dtp, text, len);
}

int16_t tb_PBDTRemoveComment(gaddr dtp, bool async)
{
    static const uint8_t none[1];
    return set_comment(dtp, none, 0);
}

/* What the desktop databases hold for the run, forgotten for the next. */
static void dt_reset(void)
{
    forget_appls();
    for (int i = 0; i < ndt_icons; i++)
        bb_free(dt_icons[i].data);
    bb_free(dt_icons);
    dt_icons = NULL;
    ndt_icons = 0;
    bb_free(dt_read);
    dt_read = NULL;
    ndt_read = 0;
    ndt_loaded = 0;
}

int16_t tb_PBDTFlush(gaddr dtp, bool async) { return noErr; }

/* PBDTReset: the volume's applications and icons gone (its comments
 * stay), to be built again; PBDTDelete: the whole database. */
static int16_t dt_clear(gaddr dtp, bool all)
{
    int16_t vref = dt_vref(dtp);
    catalog_dt_reset(dt_root(vref), all);
    for (int i = 0; i < ndt_icons;)
        if (dt_icons[i].vref == vref) {
            bb_free(dt_icons[i].data);
            dt_icons[i] = dt_icons[--ndt_icons];
        } else {
            i++;
        }
    for (int i = 0; i < ndt_read;)
        if (dt_read[i].vref == vref)
            dt_read[i] = dt_read[--ndt_read];
        else
            i++;
    return noErr;
}

int16_t tb_PBDTReset(gaddr dtp, bool async) { return dt_clear(dtp, false); }
int16_t tb_PBDTDelete(gaddr dtp, bool async) { return dt_clear(dtp, true); }

int16_t tb_PBDTGetInfo(gaddr dtp, bool async)
{
    /* The database's size: what the catalog keeps for the volume. */
    int appls_n, icons_n;
    int bytes = catalog_dt_counts(dt_root(dt_vref(dtp)), &appls_n, &icons_n);
    uint32_t len = (uint32_t)bytes + (uint32_t)(appls_n + icons_n) * 64u;
    wr32(dtp + DTPBRec_ioDTLgLen_off, len);
    wr32(dtp + DTPBRec_ioDTPyLen_off, (len + 511) & ~511u);
    return noErr;
}

/* The host file behind an open access path (QuickTime reads movie files
 * through their refnums). */
bool fm_refnum_host_path(int16_t refnum, char *out, size_t outsize)
{
    fcb *f = fcb_for(refnum);
    if (!f)
        return false;
    snprintf(out, outsize, "%s", f->path);
    return true;
}

/* ---------------------------------------------------------------------- */
/* The Apple Menu Items folder, for the Apple menu (AppendResMenu 'DRVR')
 * and OpenDeskAcc */

/* Its items' Mac names (MacRoman, C strings), sorted; returns the count. */
int fm_apple_menu_items(char (*names)[256], int max)
{
    char given[PATH_MAX], dir[PATH_MAX];
    /* Our desk accessories, put there for the first Apple menu a process makes. */
    static BB_HOST bool installed;
    if (!installed) {
        installed = true;
        da_install_into(system_folder_path());
        counts_stale = true; /* its folders and files may be new */
    }
    snprintf(given, sizeof given, "%s/Apple Menu Items", system_folder_path());
    if (!realpath(given, dir)) /* grants are by real path */
        return 0;
    char **entries = NULL;
    int n = list_entries(dir, false, &entries), count = 0;
    for (int i = 0; i < n; i++) {
        if (count < max) {
            uint8_t mac[64];
            int len = host_to_mac(entries[i], mac);
            memcpy(names[count], mac, (size_t)len);
            names[count][len] = 0;
            count++;
        }
        bb_free(entries[i]);
    }
    bb_free(entries);
    return count;
}

/* A folder's visible items for a menu (Apple Menu Options' submenus):
 * their Mac names (MacRoman), host paths and whether each is a folder,
 * in the order the host lists them; the count. */
int fm_menu_folder(const char *dir, fm_menu_entry *out, int max)
{
    char **entries = NULL;
    int n = list_entries(dir, false, &entries), count = 0;
    for (int i = 0; i < n; i++) {
        if (count < max) {
            fm_menu_entry *e = &out[count];
            uint8_t mac[64];
            int len = host_to_mac(entries[i], mac);
            memcpy(e->name, mac, (size_t)len);
            e->name[len] = 0;
            entry_path(dir, entries[i], e->path, sizeof e->path);
            e->folder = is_dir(e->path);
            if (e->name[0])
                count++;
        }
        bb_free(entries[i]);
    }
    bb_free(entries);
    return count;
}

/* The Apple Menu Items folder's real path. */
bool fm_apple_menu_dir(char *out, size_t size)
{
    char given[PATH_MAX], real[PATH_MAX];
    snprintf(given, sizeof given, "%s/Apple Menu Items", system_folder_path());
    if (!realpath(given, real))
        return false;
    snprintf(out, size, "%s", real);
    return true;
}

uint32_t fm_type_of_path(const char *path);
bool process_launch(const char *app, const char *const *docs, int ndocs);

/* Whether a file of this type runs as a program of its own when opened:
 * an application, a control panel ('cdev' files run in the Control
 * Panel's host, 'APPC' ones are applications), a background-only
 * application ('appe'). */
bool fm_type_runs_alone(uint32_t type)
{
    return type == 0x4150504Cu /* APPL */ || type == 0x41505043u /* APPC */ || type == 0x61707065u /* appe */ ||
           type == 0x63646576u /* cdev */;
}

/* Open an Apple Menu Items entry by its Mac name: an application, control
 * panel or background application is launched, in a run of its own.
 * False if it is not there or is a document. */
bool fm_open_apple_menu_item(const uint8_t *name, int n)
{
    char dir[PATH_MAX], path[PATH_MAX];
    snprintf(dir, sizeof dir, "%s/Apple Menu Items", system_folder_path());
    host_component(dir, name, n, path, sizeof path);
    char full[PATH_MAX];
    snprintf(full, sizeof full, "%s/%s", dir, path);
    if (!exists(full))
        return false;
    /* dfil: a desk accessory file, opened in this program's run (as
     * before System 7's DA Handler, so it can work on the program's
     * windows); from the Finder, a run of its own (the DA host). */
    if (fm_type_of_path(full) == 0x6466696Cu)
        return g_is_finder ? process_launch(full, NULL, 0) : drv68k_open_da_path(full);
    if (!fm_type_runs_alone(fm_type_of_path(full)))
        return false;
    return process_launch(full, NULL, 0);
}

/* The host folder of the System Folder (for the Code Fragment Manager's
 * search of its Extensions). */
const char *fm_system_folder_host(void) { return system_folder_path(); }
const char *machine_system_folder(void) { return system_folder_path(); }

/* ---------------------------------------------------------------------- */
/* The host side of the HFS Plus calls (hfsplus.c) */

int32_t fm_node_of_path(const char *host) { return dir_id_for(rel_of(host)); }
bool fm_path_of_node(int32_t node, char *out, size_t outsize) { return host_of_dir(node, out, outsize); }
int16_t fm_vref_of_path(const char *host) { return vref_of_path(host); }
bool fm_is_dir(const char *host) { return is_dir(host); }
bool fm_visible(const char *host) { return visible(host); }
bool fm_writable(const char *host) { return writable(host); }

bool fm_is_volume_root(const char *host)
{
    mount *m = mount_of_path(host);
    return !strcmp(host, root_path) || (m && !strcmp(m->root, host));
}

uint32_t fm_cat_id(const char *host)
{
    int32_t node = dir_id_for(rel_of(host));
    return is_dir(host) ? (uint32_t)out_id(node) : (uint32_t)node + 0x10000;
}

uint32_t fm_parent_cat_id(const char *host)
{
    return fm_is_volume_root(host) ? 1 : (uint32_t)out_id(parent_id_of(host));
}

int16_t fm_resolve(int16_t vref, int32_t dirid, gaddr name, char *out, size_t outsize)
{
    return resolve(vref, dirid, name, true, out, outsize);
}

void fm_display_name(const char *host, char *out, size_t outsize)
{
    mount *m = mount_of_path(host);
    if (!strcmp(host, root_path) || (m && !strcmp(m->root, host))) {
        const char *n = m ? m->name : vol_name;
        macroman_to_utf8((const uint8_t *)n + 1, (uint8_t)n[0], out, outsize);
    } else {
        snprintf(out, outsize, "%s", mac_base(host));
    }
}

/* Whether a host path is one of the folders at the main volume's root
 * standing for the host's (Host, ~): fixed, and their parent the root. */
bool fm_is_host_root(const char *host) { return at_root(host); }

int fm_list_dir(const char *dir, char ***paths)
{
    char **names;
    as_refresh_dir(dir);
    int count = list_entries(dir, false, &names);
    for (int i = 0; i < count; i++) {
        char full[PATH_MAX];
        entry_path(dir, names[i], full, sizeof full);
        bb_free(names[i]);
        names[i] = bb_strdup(full);
    }
    *paths = names;
    return count;
}

void fm_child_path(const char *dir, const char *name, char *out, size_t outsize)
{
    if (!strcmp(dir, root_path) && ngrants && !strcasecmp(name, host_folder)) {
        snprintf(out, outsize, "/");
        return;
    }
    if (!strcmp(dir, root_path) && home_path[0] && !strcmp(name, home_folder)) {
        snprintf(out, outsize, "%s", home_path);
        return;
    }
    if (!strcmp(dir, root_path) && app_root[0] && !strcmp(name, app_root_base())) {
        snprintf(out, outsize, "%s", app_root);
        return;
    }
    /* The entry's own spelling, so that one object has one node. */
    snprintf(out, outsize, "%s/%s", strcmp(dir, "/") ? dir : "", name);
    as_ensure_dir(dir);
    struct stat st;
    if (lstat(out, &st) == 0) {
        char n[NAME_MAX * 3 + 1];
        snprintf(n, sizeof n, "%s", name);
        disk_name(out, n, sizeof n);
        snprintf(out, outsize, "%s/%s", strcmp(dir, "/") ? dir : "", n);
        return;
    }
    if (exists(out))
        return; /* only a sidecar */
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        const char *n = entry_name(dir, e->d_name);
        if (n && !strcasecmp(n, name)) {
            snprintf(out, outsize, "%s/%s", strcmp(dir, "/") ? dir : "", n);
            break;
        }
    }
    if (d)
        closedir(d);
}

int16_t fm_create_file(const char *host) { return create_file(host); }

int16_t fm_create_dir(const char *host)
{
    if (exists(host))
        return dupFNErr;
    if (!writable(host))
        return wPrErr;
    if (mkdir(host, 0755) != 0)
        return ioErrF;
    as_dir_created(host);
    counts_stale = true;
    return noErr;
}

int16_t fm_delete(const char *host) { return delete_path(host); }
int16_t fm_rename(const char *from, const char *to) { return rename_host(from, to); }
int16_t fm_move(const char *from, const char *dir, char *dest, size_t destsize)
{
    return move_host(from, dir, dest, destsize);
}

int16_t fm_set_info(const char *host, const uint8_t *finfo, const uint8_t *fxinfo, uint32_t created,
                    uint32_t modified)
{
    return set_file_info(host, finfo, fxinfo, created ? &created : NULL, modified ? &modified : NULL);
}

int16_t fm_open_fork(const char *host, bool rsrc, uint8_t perm, int16_t *refnum)
{
    return open_path(host, rsrc, perm, refnum);
}

/* A file's whole data fork as a program reading it gets it (host text
 * converted), bb_malloc'd; and a data fork replaced whole: the
 * Translation Manager's host translators, which convert files too big for
 * a program's heap. */
int16_t fm_read_data(const char *host, uint8_t **out, size_t *len)
{
    int16_t rn;
    *out = NULL;
    *len = 0;
    int16_t err = open_path(host, false, 1 /* fsRdPerm */, &rn);
    if (err)
        return err;
    fcb *f = fcb_readable(rn);
    if (f) {
        *out = bb_malloc(f->len + 1, BB_BYTES);
        memcpy(*out, f->buf, f->len);
        *len = f->len;
    }
    fm_close_fork(rn);
    return f ? noErr : rfNumErr;
}

int16_t fm_write_data(const char *host, const uint8_t *data, size_t len)
{
    int16_t rn;
    int16_t err = open_path(host, false, 2 /* fsWrPerm */, &rn);
    if (err)
        return err;
    fcb *f = fcb_for(rn);
    if (!f || len > 0xFFFFFFF0u || !reserve(f, len)) {
        fm_close_fork(rn);
        return f ? dskFulErr : rfNumErr;
    }
    memcpy(f->buf, data, len);
    f->len = (uint32_t)len;
    f->pos = 0;
    f->dirty = any_dirty = true;
    fcb_sync(rn);
    return fm_close_fork(rn);
}

/* The refnum of a fork open for writing on this host file, or 0: what is
 * in it may not be on the disk yet (QuickTime's data handlers read and
 * write a movie's data through it). */
int16_t fm_write_refnum(const char *host, bool rsrc)
{
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used && fcbs[i].rsrc == rsrc && fcbs[i].write && !strcmp(fcbs[i].path, host))
            return fcb_refnum(i);
    return 0;
}

int16_t fm_flush_fork(int16_t refnum)
{
    fcb *f = fcb_for(refnum);
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    if (f)
        return save_fork(f);
    const uint8_t *data;
    uint32_t len;
    return rm_fork_of(refnum, &data, &len) ? noErr : rfNumErr;
}

bool fm_fork_state(int16_t refnum, char *path, size_t pathsize, bool *rsrc, bool *write, uint32_t *pos,
                   uint32_t *len)
{
    fcb *f = fcb_readable(refnum);
    if (!f)
        return false;
    if (path && f->path[0])
        snprintf(path, pathsize, "%s", f->path);
    else if (path && !rm_host_path(refnum, path, pathsize))
        path[0] = 0;
    *rsrc = f->rsrc;
    *write = f->write;
    *pos = f->pos;
    *len = f->len;
    return true;
}

/* A position from a mode and offset, or -1 if before the start. */
static int64_t fork_position(const fcb *f, uint16_t mode, int64_t off)
{
    int64_t base = (mode & 3) == fsFromStart ? 0 : (mode & 3) == fsFromLEOF ? (int64_t)f->len : (int64_t)f->pos;
    int64_t pos = base + off;
    return pos < 0 ? -1 : pos;
}

int16_t fm_fork_io(int16_t refnum, bool write, uint16_t mode, int64_t off, uint32_t count, gaddr buf,
                   uint32_t *actual)
{
    *actual = 0;
    fcb *f = fcb_for(refnum);
    bool view = !f && (f = fcb_readable(refnum)) != NULL;
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    if (!f)
        return rfNumErr;
    if (write && !f->write && !view)
        return wrPermErr;
    int64_t pos = fork_position(f, mode, (mode & 3) == fsAtMark ? 0 : off);
    if (pos < 0)
        return posErr;
    if (write && view) {
        int16_t err = pos > 0xFFFFFFF0u ? dskFulErr : rsrc_view_write(refnum, f, (uint32_t)pos, buf, count, false);
        if (!err)
            *actual = count;
        return err;
    }
    if (!write) {
        if (pos > f->len) {
            f->pos = f->len;
            fcb_sync(refnum);
            return eofErr;
        }
        uint32_t n = f->len - (uint32_t)pos < count ? f->len - (uint32_t)pos : count;
        gput(buf, f->buf + pos, n);
        f->pos = (uint32_t)pos + n;
        *actual = n;
        fcb_sync(refnum);
        return n < count ? eofErr : noErr;
    }
    /* Writing past the end extends the fork, the gap zeros. */
    if (pos + count > 0xFFFFFFF0u || !reserve(f, (uint32_t)pos + count))
        return dskFulErr;
    if (pos > f->len)
        memset(f->buf + f->len, 0, (size_t)(pos - f->len));
    gget(f->buf + pos, buf, count);
    f->pos = (uint32_t)pos + count;
    if (f->pos > f->len)
        f->len = f->pos;
    f->dirty = any_dirty = true;
    *actual = count;
    fcb_sync(refnum);
    return noErr;
}

int16_t fm_fork_seek(int16_t refnum, uint16_t mode, int64_t off)
{
    fcb *f = fcb_readable(refnum);
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    if (!f)
        return rfNumErr;
    int64_t pos = fork_position(f, mode, off);
    if (pos < 0)
        return posErr;
    int16_t err = noErr;
    if (pos > f->len) {
        pos = f->len;
        err = eofErr;
    }
    f->pos = (uint32_t)pos;
    fcb_sync(refnum);
    return err;
}

int16_t fm_fork_set_eof(int16_t refnum, uint16_t mode, int64_t off)
{
    fcb *f = fcb_for(refnum);
    if (f && f->gone) /* changed or gone while the program hibernated */
        return ioErrF;
    if (!f && (f = fcb_readable(refnum)) != NULL) {
        int64_t n = fork_position(f, mode, off);
        return n < 0 ? posErr : n > 0xFFFFFFF0u ? dskFulErr : rsrc_view_write(refnum, f, (uint32_t)n, 0, 0, true);
    }
    if (!f)
        return rfNumErr;
    if (!f->write)
        return wrPermErr;
    int64_t n = fork_position(f, mode, off);
    if (n < 0)
        return posErr;
    if (n > 0xFFFFFFF0u || !reserve(f, (uint32_t)n))
        return dskFulErr;
    if (n > f->len)
        memset(f->buf + f->len, 0, (size_t)(n - f->len));
    f->len = (uint32_t)n;
    if (f->pos > f->len)
        f->pos = f->len;
    f->dirty = any_dirty = true;
    fcb_sync(refnum);
    return noErr;
}

int16_t fm_next_fork(int16_t after)
{
    int start = after >= 2 ? (after - 2) / FCB_LEN + 1 : 0;
    for (int i = start; i < FCB_SLOTS; i++) {
        int16_t rn = (int16_t)(2 + i * FCB_LEN);
        const uint8_t *data;
        uint32_t len;
        if (fcb_for(rn) || rm_fork_of(rn, &data, &len))
            return rn;
    }
    return 0;
}

bool fm_volume(uint32_t index, int16_t vref, int16_t *vref_out, char *root, size_t rootsize, uint8_t name[32],
               int16_t *drive, int16_t *driver)
{
    mount *m;
    if (index > 0x7FFF || !vinfo_volume((int16_t)index, vref, 0, &m))
        return false;
    *vref_out = m ? m->vref : VREF;
    snprintf(root, rootsize, "%s", m ? m->root : root_path);
    const char *n = m ? m->name : vol_name;
    memcpy(name, n, (size_t)(uint8_t)n[0] + 1);
    *drive = (int16_t)(m ? m->drive : BOOT_DRIVE);
    *driver = (int16_t)(m ? m->dref : -1 - DISK_DRIVER_UNIT);
    return true;
}

void fm_flush_volume(void)
{
    for (int i = 0; i < MAX_FCBS; i++)
        if (fcbs[i].used)
            save_fork(&fcbs[i]);
}

/* ---------------------------------------------------------------------- */
/* The File System Manager's utilities (os9rest_fsm.c) */

/* UTAllocateFCB: a free slot, reserved for the plug-in that asked. */
int16_t fm_fcb_claim(int16_t *refnum)
{
    for (int i = 0; i < MAX_FCBS; i++) {
        int16_t rn = fcb_refnum(i);
        if (fcbs[i].used || (fcb_table && rd32(fcb_table + (uint32_t)rn)))
            continue;
        memset(&fcbs[i], 0, sizeof fcbs[i]);
        fcbs[i].used = fcbs[i].claimed = true;
        if (fcb_table)
            gmemset(fcb_table + (uint32_t)rn, 0, FCB_LEN);
        *refnum = rn;
        return noErr;
    }
    return tmfoErr;
}

/* UTReleaseFCB: a claimed slot is free again; an open fork is closed. */
int16_t fm_fcb_release(int16_t refnum)
{
    fcb *f = fcb_for(refnum);
    if (!f)
        return rfNumErr;
    if (!f->claimed)
        return fm_close_fork(refnum);
    f->used = f->claimed = false;
    fm_fcb_forget(refnum);
    return noErr;
}

/* The guest FCB of a refnum that is a slot of the table, 0 if it is not. */
gaddr fm_fcb_addr(int16_t refnum)
{
    if (!fcb_table || refnum < 2 || (refnum - 2) % FCB_LEN || refnum >= 2 + FCB_SLOTS * FCB_LEN)
        return 0;
    return fcb_table + (uint32_t)refnum;
}

/* The refnum of the FCB at an address, 0 if it is none. */
int16_t fm_fcb_refnum_at(gaddr f)
{
    if (!fcb_table || f < fcb_table + 2 || f >= fcb_table + 2 + FCB_SLOTS * FCB_LEN || (f - fcb_table - 2) % FCB_LEN)
        return 0;
    return (int16_t)(f - fcb_table);
}

int fm_fcb_slots(void) { return FCB_SLOTS; }

bool fm_fcb_is_claimed(int16_t refnum)
{
    fcb *f = fcb_for(refnum);
    return f && f->claimed;
}

/* Whether the slot of a refnum is in use: an open fork, a resource file or
 * a slot a plug-in claimed. */
bool fm_fcb_in_use(int16_t refnum)
{
    const uint8_t *data;
    uint32_t len;
    gaddr f = fm_fcb_addr(refnum);
    return f && (fcb_for(refnum) || rm_fork_of(refnum, &data, &len) || rd32(f) != 0);
}

/* The volume and directory a working directory reference (or a volume's)
 * leads to. */
bool fm_wd_resolve(int16_t ref, int16_t *vref, int32_t *dirid)
{
    int32_t d = base_dir(ref, 0, false);
    if (!d)
        return false;
    char dpath[PATH_MAX];
    mount *dm = host_of_dir(d, dpath, sizeof dpath) ? mount_of_path(dpath) : NULL;
    *vref = dm ? dm->vref : VREF;
    *dirid = out_id(d);
    return true;
}

/* A working directory slot in use, and its number (-1 if the reference is none). */
int fm_wd_index(int16_t ref)
{
    if (ref <= -32000 && ref > -32000 - MAX_WDS && wds[-32000 - ref].used)
        return -32000 - ref;
    return -1;
}
