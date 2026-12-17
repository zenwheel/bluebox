/*
 * The Finder's own Process Manager calls (M21).  System 7.1's Finder runs
 * as the system's Finder process (bluebox run on its 'FNDR' file); the
 * private OSDispatch selectors it uses are found from its code
 * (Generators/defs/finder.yaml) and carried out on Blue Box's own records.
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "filemgr_internal.h"
#include "forks.h"
#include "tb_internal.h"

/* ---- Volume notification ----
 * The Finder asks to be told when volumes come and go: its routine (a
 * Pascal function of the notice) and reference constant.  The volumes
 * that come and go in a run are the ones it ejects or puts away itself,
 * and the host's disks mounted while it runs. */

#define MAX_VN 8
static struct {
    gaddr proc;
    int32_t refcon;
} vn[MAX_VN];

int16_t tb_RequestVolumeNotification(gaddr proc, int32_t refcon)
{
    for (int i = 0; i < MAX_VN; i++)
        if (!vn[i].proc) {
            vn[i].proc = proc;
            vn[i].refcon = refcon;
            return noErr;
        }
    return -108; /* memFullErr */
}

int16_t tb_DeclineVolumeNotification(gaddr proc, int32_t refcon)
{
    for (int i = 0; i < MAX_VN; i++)
        if (vn[i].proc == proc && vn[i].refcon == refcon) {
            vn[i].proc = 0;
            return noErr;
        }
    return paramErr;
}

/* Each routine is called with the notice and answers an OSErr (System
 * 7.1's Finder's: a Pascal function of the notice's address). */
int16_t finder_volume_notice(int16_t event, int16_t vref, int16_t result)
{
    BB_HOST static int depth;
    bool any = false;
    for (int i = 0; i < MAX_VN; i++)
        any |= vn[i].proc != 0;
    if (!any || depth > 2)
        return noErr;
    gaddr n = tb_NewPtr(VN_SIZE, true, true);
    if (!n)
        return noErr;
    depth++;
    int16_t answer = noErr;
    for (int i = 0; i < MAX_VN; i++) {
        if (!vn[i].proc)
            continue;
        wr32(n + VN_LENGTH, VN_SIZE);
        wr16(n + VN_EVENT, (uint16_t)event);
        wr16(n + VN_VREFNUM, (uint16_t)vref);
        wr32(n + VN_REFCON, (uint32_t)vn[i].refcon);
        wr16(n + VN_RESULT, (uint16_t)result);
        uint32_t arg = n;
        int16_t r = (int16_t)aem_call_proc(vn[i].proc, 0xE0 /* pascal OSErr (Ptr) */, &arg, 1);
        LOGF(LOG_TRAPS, "  volume notice %d for %d (result %d) to %08X: %d\n", event, vref, result, vn[i].proc, r);
        if (r && !answer)
            answer = r;
    }
    depth--;
    tb_DisposePtr(n);
    return answer;
}

/* ---- Whose window ----
 * The token is the process's serial number's low long: every window in
 * the machine is this run's. */

int32_t tb_CurrentProcessToken(void)
{
    gaddr psn = tb_NewPtr(8, false, true);
    int32_t t = psn && tb_GetCurrentProcess(psn) == noErr ? (int32_t)rd32(psn + 4) : 1;
    if (psn)
        tb_DisposePtr(psn);
    return t;
}

int32_t tb_ProcessTokenAt(uint32_t where) { return wm_window_at(where) ? tb_CurrentProcessToken() : 0; }

/* LClipAbove ($08): the Layer Manager's clip of what sits above a layer
 * (finder.yaml).  Blue Box's Window Manager has no separate layers and
 * keeps each window's own clip, so there is nothing to do; the Finder
 * ignores the answer. */
int32_t tb_LClipAbove(int32_t layer, int32_t port)
{
    (void)layer;
    (void)port;
    return 0;
}

/* TWFGSwitch ($11): the old call to bring a process to the front
 * (finder.yaml).  Blue Box's one program is always frontmost, so the
 * switch is already done; the Finder ignores the answer. */
int32_t tb_TWFGSwitch(int16_t layer)
{
    (void)layer;
    return 0;
}

/* The Process Manager's entry for a process: this run's is a block of its
 * own, all zero, so nothing it is asked about (a heap, a handle) is found
 * to be a process's own; another run's has none (nil). */
#define PENTRY_SIZE 0x200
static gaddr pentry;

gaddr tb_PEntryFromProcessSerialNumber(gaddr psn)
{
    if (!psn || !process_is_us(rd32(psn), rd32(psn + 4)))
        return 0;
    if (!pentry)
        pentry = mm_new_ptr_in(rd32(LM_SysZone), PENTRY_SIZE, true);
    return pentry;
}

/* ---- The desktop ---- */

/* The desktop window (wm.c): outside the window list, so FindWindow still
 * answers inDesk on the desktop, but with the uncovered desktop as its
 * visible region and the Finder's update events for what is exposed. */
int16_t tb_NewDesktopWindow(gaddr out)
{
    gaddr w = wm_new_desk_window();
    if (out)
        wr32(out, w);
    return w ? noErr : -108;
}

/* ---- The Apple menu ----
 * The Finder lists the Apple Menu Items folder for the Apple menu.  Blue
 * Box's Apple menu is built from that folder already (menu.c), and opens
 * its items itself, so the Finder's list is counted and nothing more. */

static int apple_items;

int16_t tb_ClearAppleMenuItems(int32_t reserved)
{
    apple_items = 0;
    return noErr;
}

int16_t tb_AddAppleMenuItem(gaddr name, int16_t key, int16_t a, gaddr icon_suite, int16_t b, int32_t ref1, int32_t ref2)
{
    apple_items++;
    return noErr;
}

int finder_apple_menu_items(void) { return apple_items; }

/* MenuDispatch -5: taken (see finder.yaml). */
int16_t tb_MenuDispatchFB(gaddr name, int16_t script, int16_t flag) { return noErr; }

/* ---- Command-period ----
 * DialogDispatch 7 and 8: whether an event is Escape or Command-period,
 * and whether one waits in the event queue (taken, with the mouse and
 * keyboard events before it). */

bool ev_take_user_cancel(void);

int8_t tb_IsUserCancelEvent(gaddr ev)
{
    if (!ev)
        return 0;
    int16_t what = (int16_t)rd16(ev);
    uint8_t ch = (uint8_t)rd32(ev + 2);
    return (what == 3 || what == 5) && (ch == 0x1B || ((rd16(ev + 14) & 0x0100) && ch == '.'));
}

int8_t tb_CheckEventQueueForUserCancel(int32_t reserved) { return ev_take_user_cancel(); }

/* DialogDispatch 1 and 2: a window's modal class, as System 7's Dialog
 * Manager answered it: the variant of a dBoxProc or movableDBoxProc window
 * the system WDEF draws, else 0; paramErr for no window.  (It also marked
 * a dBoxProc dialog modal in its flags, which changed no later answer.) */
enum { dBoxProc = 1, movableDBoxProc = 5 };

int16_t tb_GetWindowModalClass(gaddr w, gaddr modal_class)
{
    if (!w)
        return paramErr;
    int16_t var = tb_GetWVariant(w);
    wr16(modal_class, 0);
    if (var != dBoxProc && var != movableDBoxProc)
        return noErr;
    gaddr wdef = WindowRecord_windowDefProc(w);
    gaddr id = tb_NewPtr(8, false, true);
    if (!id || !wdef) {
        if (id)
            tb_DisposePtr(id);
        return noErr;
    }
    tb_GetResInfo(wdef, id, id + 2, 0);
    if (!tb_ResError() && rd32(id + 2) == fourcc("WDEF") && rd16(id) == 0)
        wr16(modal_class, (uint16_t)var);
    tb_DisposePtr(id);
    return noErr;
}

int16_t tb_GetFrontWindowModalClass(gaddr modal_class) { return tb_GetWindowModalClass(tb_FrontWindow(), modal_class); }

/* ---- The system heap ---- */

/* What is free in the system heap now (FreeMem counts the room it can
 * still grow into, so nothing more is reported as growth). */
int16_t tb_SystemHeapRoom(gaddr grow_room, gaddr free_room)
{
    if (free_room)
        wr32(free_room, (uint32_t)tb_FreeMem(true));
    if (grow_room)
        wr32(grow_room, 0);
    return noErr;
}

/* ExpandMem: the record of system globals added after the low-memory
 * area was full, pointed to by $2B6.  Its version word and size come
 * first; the Finder reads the system heap's reserve at $1AE (the free
 * space it leaves in the system heap whatever it allocates there). */
#define LM_EXPAND_MEM 0x02B6
#define EXPANDMEM_SIZE 0x300
#define EM_SYS_HEAP_RESERVE 0x1AE

void finder_reset(void)
{
    memset(vn, 0, sizeof vn);
    apple_items = 0;
    pentry = 0;
    gaddr em = rd32(LM_EXPAND_MEM);
    if (!em || (uint32_t)tb_GetPtrSize(em) < EXPANDMEM_SIZE) {
        gaddr grown = mm_new_ptr_in(rd32(LM_SysZone), EXPANDMEM_SIZE, true);
        if (!grown)
            return;
        if (em)
            gmemcpy(grown, em, (uint32_t)tb_GetPtrSize(em));
        else
            wr16(grown, 0x0107); /* emVersion, as System 7.1's */
        wr32(grown + 2, EXPANDMEM_SIZE);
        wr32(LM_EXPAND_MEM, grown);
        em = grown;
    }
    if (!rd32(em + EM_SYS_HEAP_RESERVE))
        wr32(em + EM_SYS_HEAP_RESERVE, 0x4000);
    sm_note_kchr_cache(); /* emKeyCache: the keyboard layout */
}

/* ScriptUtil -82: taken (see finder.yaml). */
void tb_ScriptUtilAE(int16_t verb, gaddr param) {}

/* DisplayDispatch -10: no click is the Display Manager's (finder.yaml). */
int8_t tb_DMDesktopClick(gaddr event) { return 0; }

/* OSDispatch $75 (finder.yaml): a process's partition and what of it is
 * in use: this run's application zone as far as it may grow, another
 * run's as it told it (process_memory_use). */
int16_t tb_GetProcessMemoryUse(gaddr psn, gaddr partition, gaddr used)
{
    uint32_t p = 0, u = 0;
    if (!psn)
        return -600; /* procNotFound */
    int16_t err = process_memory_use(psn, &p, &u, (uint32_t)tb_TempMaxMem(0));
    LOGF(LOG_TRAPS, "  GetProcessMemoryUse {%u, %u}: %d, partition %u, used %u\n", rd32(psn), rd32(psn + 4), err, p, u);
    if (err)
        return err;
    if (partition)
        wr32(partition, p);
    if (used)
        wr32(used, u);
    return noErr;
}

/* OSDispatch $74 (finder.yaml): the largest block a program launched
 * now could have, which Mac OS 9's About This Computer shows as its
 * Largest Unused Block (less the default stack, as it shows each
 * process's partition): temporary memory's largest block, which in a
 * Finder's run leaves out the other runs' partitions too. */
int32_t tb_LargestUnusedBlock(void)
{
    uint32_t unused = (uint32_t)tb_TempMaxMem(0), stack = rd32(LM_DefltStack);
    return (int32_t)(unused < 0x7FFFFFFFu - stack ? unused + stack : 0x7FFFFFFFu);
}

/* ---- The System Folder the Finder checks ----
 * Mac OS 8's and 9's Finders check at Shut Down and Restart that the
 * System Folder holds the Finder and the files their 'oktb' resources list
 * (the Appearance Extension, and from 8.1 the Text Encoding Converter),
 * and ask before going on when one is missing ("The startup
 * disk no longer has a valid System Folder ... Do you want to continue?").
 * Blue Box has those built in, so a Finder's run gets the System Folder a
 * Mac had: the Finder in it (a symbolic link to the Finder being run, and
 * to its sidecar) and a stand-in file, typed as the list says, for each
 * listed one not there, and for the System file.  A Finder kept in the
 * System Folder, or a file of the user's under the name, is left alone. */

static void link_finder(const char *app_path)
{
    char app[PATH_MAX], sys[PATH_MAX], link[PATH_MAX + 64], name[64];
    if (!realpath(app_path, app) || !realpath(fm_system_folder_host(), sys))
        return;
    uint8_t n = rd8(LM_FinderName);
    if (!n || n > 15)
        return;
    uint8_t mac[16];
    gget(mac, LM_FinderName + 1, n);
    macroman_to_utf8(mac, n, name, sizeof name);
    snprintf(link, sizeof link, "%s/%s", sys, name);
    if (!strcmp(link, app))
        return; /* the Finder run is the System Folder's own */
    struct stat st;
    char target[PATH_MAX];
    if (lstat(link, &st) == 0) {
        if (!S_ISLNK(st.st_mode))
            return;
        ssize_t k = readlink(link, target, sizeof target - 1);
        if (k > 0 && (size_t)k < sizeof target) {
            target[k] = 0;
            if (!strcmp(target, app))
                return;
        }
        unlink(link);
    }
    if (symlink(app, link) != 0)
        return;
    char *side = appledouble_sidecar_path(app), *side_link = appledouble_sidecar_path(link);
    if (side && side_link && stat(side, &st) == 0) {
        if (lstat(side_link, &st) == 0 && S_ISLNK(st.st_mode))
            unlink(side_link);
        if (symlink(side, side_link) != 0) { /* a Finder without its forks: no use */
            unlink(link);
        }
    }
    bb_free(side);
    bb_free(side_link);
}

/* An empty resource fork: its header, the 240 bytes after it and a map of
 * no types. */
static void empty_resource_fork(uint8_t out[286])
{
    memset(out, 0, 286);
    static const uint8_t header[16] = { 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 30 };
    memcpy(out, header, 16);
    memcpy(out + 256, header, 16);
    out[256 + 25] = 28;                      /* the type list's offset */
    out[256 + 27] = 30;                      /* the name list's offset */
    out[256 + 28] = out[256 + 29] = 0xFF;    /* no types */
}

/* One 'oktb' entry: type, creator, the folder's FindFolder type, the name
 * (a Pascal string, the next entry at an even offset), and whether it
 * has a resource fork. */
static void stand_in(uint32_t type, uint32_t creator, uint32_t folder, const uint8_t *mac, uint8_t n, bool rsrc)
{
    char dir[PATH_MAX], name[256], path[PATH_MAX + 256];
    if (!n || fm_find_folder(folder, true, dir, sizeof dir) != noErr)
        return;
    macroman_to_utf8(mac, n, name, sizeof name);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    uint8_t fork[286];
    empty_resource_fork(fork);
    mac_file mf;
    memset(&mf, 0, sizeof mf);
    if (fm_host_exists(path)) {
        /* One an earlier Blue Box made without its resource fork gets it. */
        mac_file_summary sum;
        if (rsrc && appledouble_read_summary(path, true, &sum)) {
            bool bare = sum.rsrc_len == 0 && sum.has_finder_info &&
                        !memcmp(sum.finder_info, "zsysMACS", 8);
            mac_file_summary_free(&sum);
            struct stat st;
            char err[256];
            if (bare && stat(path, &st) == 0 && st.st_size == 0 && appledouble_read(path, &mf, err, sizeof err)) {
                bb_free(mf.rsrc);
                mf.rsrc = fork;
                mf.rsrc_len = sizeof fork;
                appledouble_write(path, &mf, err, sizeof err);
                mf.rsrc = NULL;
                mac_file_free(&mf);
            }
        }
        return;
    }
    mf.data = bb_malloc(1, BB_BYTES);
    if (!mf.data)
        return;
    if (rsrc) {
        mf.rsrc = fork;
        mf.rsrc_len = sizeof fork;
    }
    for (int i = 0; i < 4; i++) {
        mf.finder_info[i] = (uint8_t)(type >> (24 - 8 * i));
        mf.finder_info[4 + i] = (uint8_t)(creator >> (24 - 8 * i));
    }
    mf.has_finder_info = true;
    char err[256];
    appledouble_write(path, &mf, err, sizeof err);
    bb_free(mf.data);
}

/* The System file in the System Folder, for every program: Mac OS 8.0's
 * Finder looks for it in the blessed folder before it makes the startup
 * volume's objects, and without it left the Trash and the desktop's items
 * with no volume to belong to (closing a window of one, it walked a nil
 * folder's list for ever); VISE installers (ClarisWorks 5's) look it up by
 * the boot blocks' name and stop with "An error occurred" when it isn't
 * there.  An empty one: the Resource Manager opens Blue Box's own System
 * file by its place (rsrcmgr.c).  It has an empty resource fork, as a
 * System file has one: Apple's Installer (MacLinkPlus 9's, on Mac OS 8.1's
 * CD) takes a volume whose System file has none for one without an active
 * System Folder. */
void finder_system_file(void)
{
    stand_in(fourcc("zsys"), fourcc("MACS"), fourcc("macs"), (const uint8_t *)"System", 6, true);
}

/* Mac OS 8's and 9's Finders keep their views font ('fvl8' 128: the
 * family at 24, the size at 28) in Finder Preferences.  Their defaults say
 * applFont, which they take by name (GetFontName, then GetFNum); Blue Box's
 * GetFontName once answered nothing for applFont, so a Finder that ran then
 * saved family 0, the system font, and drew its icons' names in Charcoal 10
 * scaled from 12.  Such a saved setting (family 0 at the default size 10,
 * in the layout of this Finder's own defaults) goes back to applFont. */
static void views_font_repair(void)
{
    gaddr own = tb_Get1Resource((int32_t)fourcc("fvl8"), 128);
    if (!own || !rd32(own) || tb_GetHandleSize(own) < 32)
        return;
    uint32_t layout = rd32(rd32(own));
    char dir[PATH_MAX], path[PATH_MAX + 64];
    if (fm_find_folder(fourcc("pref"), false, dir, sizeof dir) != noErr)
        return;
    snprintf(path, sizeof path, "%s/Finder Preferences", dir);
    if (!fm_host_exists(path))
        return;
    int16_t cur = tb_CurResFile();
    uint16_t err = rd16(LM_ResErr);
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    fm_spec_for_path(path, spec);
    int16_t rn = tb_FSpOpenResFile(spec, 3 /* fsRdWrPerm */);
    if (rn > 0) {
        tb_UseResFile(rn);
        gaddr h = tb_Get1Resource((int32_t)fourcc("fvl8"), 128);
        gaddr p = h ? rd32(h) : 0;
        if (p && tb_GetHandleSize(h) >= 32 && rd32(p) == layout && rd32(p + 24) == 0 && rd32(p + 28) == 10) {
            wr32(p + 24, 1);
            tb_ChangedResource(h);
        }
        tb_CloseResFile(rn);
    }
    tb_DisposePtr(spec);
    tb_UseResFile(cur);
    wr16(LM_ResErr, err);
}

void finder_system_folder(const char *app_path)
{
    link_finder(app_path);
    finder_system_file();
    views_font_repair();
    /* 'oktb' 128, the list checked on every machine (Mac OS 9.1's 1406,
     * its Mac OS ROM, is a NewWorld machine's, which Blue Box is not). */
    gaddr h = tb_Get1Resource((int32_t)fourcc("oktb"), 128);
    gaddr p = h ? rd32(h) : 0;
    if (p) {
        uint32_t size = (uint32_t)tb_GetHandleSize(h), off = 2;
        uint16_t entries = rd16(p);
        for (uint16_t e = 0; e < entries && off + 13 <= size; e++) {
            uint8_t n = rd8(p + off + 12);
            if (off + 13 + n > size)
                break;
            uint8_t mac[256];
            gget(mac, p + off + 13, n);
            stand_in(rd32(p + off), rd32(p + off + 4), rd32(p + off + 8), mac, n, false);
            off = (off + 13 + n + 1) & ~1u;
        }
    }
}

/* ---- The System file's desk accessories, from the Finder ----
 * A desk accessory opened from the Finder is a run of its own (the DA
 * host), as a desk accessory file is (filemgr.c).  One of the System
 * file's DRVRs (put there by Font/DA Mover or an installer) has no file
 * to give that run, so it gets one: a desk accessory file in Temporary
 * Items holding the DRVR and the resources it owns (IDs $C000 | its ID
 * << 5 | 0-31), as Font/DA Mover would have copied them out. */

enum { MAX_OWNED = 256 };

bool finder_open_system_da(gaddr name)
{
    if (!g_is_finder || !name || !rd8(name))
        return false;
    int16_t cur = tb_CurResFile(), sys = (int16_t)rd16(LM_SysMap);
    tb_UseResFile(sys);
    bool loads = rd8(LM_ResLoad) != 0;
    tb_SetResLoad(true);
    gaddr drvr = tb_Get1NamedResource((int32_t)fourcc("DRVR"), name);
    bool ok = false;
    if (drvr) {
        gaddr idp = tb_NewPtr(8, false, true);
        tb_GetResInfo(drvr, idp, idp + 2, 0);
        int16_t id = (int16_t)rd16(idp);
        tb_DisposePtr(idp);
        rsrc_spec *specs = bb_calloc(MAX_OWNED, sizeof *specs, BB_BYTES);
        uint8_t dname[256];
        gget(dname, name, (uint32_t)rd8(name) + 1);
        size_t n = 0;
        if (specs && id >= 0 && id < 64) {
            specs[n++] = (rsrc_spec){ fourcc("DRVR"), id, (const char *)dname + 1, 0, NULL,
                                      (uint32_t)tb_GetHandleSize(drvr), dname[0] };
            int16_t lo = (int16_t)(0xC000 | id << 5), types = tb_Count1Types();
            for (int16_t t = 1; t <= types && n < MAX_OWNED; t++) {
                gaddr tp = tb_NewPtr(4, false, true);
                tb_Get1IndType(tp, t);
                uint32_t type = rd32(tp);
                tb_DisposePtr(tp);
                int16_t count = tb_Count1Resources((int32_t)type);
                for (int16_t i = 1; i <= count && n < MAX_OWNED; i++) {
                    gaddr h = tb_Get1IndResource((int32_t)type, i);
                    gaddr info = tb_NewPtr(8, false, true);
                    tb_GetResInfo(h, info, info + 2, 0);
                    int16_t rid = (int16_t)rd16(info);
                    tb_DisposePtr(info);
                    if (h && rid >= lo && rid <= lo + 31)
                        specs[n++] = (rsrc_spec){ type, rid, NULL, 0, (const uint8_t *)(uintptr_t)h,
                                                  (uint32_t)tb_GetHandleSize(h) };
                }
            }
            /* the data, copied out of the guest (h kept in data until now) */
            uint8_t **copies = bb_calloc(n, sizeof *copies, BB_BYTES);
            for (size_t k = 0; copies && k < n; k++) {
                gaddr h = k ? (gaddr)(uintptr_t)specs[k].data : drvr;
                copies[k] = bb_malloc(specs[k].len ? specs[k].len : 1, BB_BYTES);
                if (copies[k] && rd32(h))
                    gget(copies[k], rd32(h), specs[k].len);
                specs[k].data = copies[k];
            }
            uint8_t *fork = NULL;
            size_t len = 0;
            char dir[PATH_MAX], file[256], path[PATH_MAX + 256];
            if (copies && rsrc_build(specs, n, &fork, &len) && fm_find_folder(fourcc("temp"), true, dir, sizeof dir) == noErr) {
                macroman_to_utf8(dname + 2, dname[0] ? dname[0] - 1u : 0, file, sizeof file); /* past its NUL */
                for (char *c = file; *c; c++)
                    if (*c == '/')
                        *c = ':';
                snprintf(path, sizeof path, "%s/%s", dir, file[0] ? file : "Desk Accessory");
                mac_file mf;
                memset(&mf, 0, sizeof mf);
                mf.data = bb_malloc(1, BB_BYTES);
                mf.rsrc = fork;
                mf.rsrc_len = len;
                memcpy(mf.finder_info, "dfilDMOV", 8);
                mf.has_finder_info = true;
                char err[256];
                ok = mf.data && appledouble_write(path, &mf, err, sizeof err) && process_launch(path, NULL, 0);
                bb_free(mf.data);
                LOGF(LOG_TRAPS, "  the System file's desk accessory as its own run: %s\n", ok ? path : "(failed)");
            }
            bb_free(fork);
            for (size_t k = 0; copies && k < n; k++)
                bb_free(copies[k]);
            bb_free(copies);
        }
        bb_free(specs);
    }
    tb_SetResLoad(loads);
    tb_UseResFile(cur);
    return ok;
}
