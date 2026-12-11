/*
 * The Apple menu as System 7.5's Apple Menu Options made it: each item
 * with its small icon beside it, and each folder in Apple Menu Items a
 * submenu of what is in it (folders in folders too, five deep), whose
 * items are opened when chosen, the program none the wiser (MenuSelect
 * answers it 0, as the patched MenuSelect did).
 *
 * The Scripts menu: System 7.5 to Mac OS 9 had an alias of the System
 * Folder's Scripts folder in Apple Menu Items (AppleScript's), so its
 * scripts were a submenu of the Apple menu.  Ours is a link there to the
 * System Folder's Scripts, put there with a script of our own the first
 * time a program's Apple menu is made (thrown away, it stays away).  A
 * compiled script chosen there ('osas', its 'scpt' 128) runs through the
 * AppleScript component's runtime in the program's own run, as an
 * OSALoadExecute; a script's text (a SimpleText or Script Editor text
 * file, or a host .applescript file) is compiled and run; an applet or
 * any other application is launched; a desk accessory opens.  A script's
 * error is shown as Script Editor showed it.
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "applescript.h"
#include "deskacc_internal.h"
#include "lw.h"
#include "tb_internal.h"

enum { kMenuIconSuiteType = 5, FIRST_SUB_ID = 235, MAX_SUBS = 32, MAX_DEPTH = 5, MAX_ITEMS = 64, MAX_ICONS = 96 };

/* The submenus made, by menu ID, with the folders they list. */
static struct {
    int16_t id;
    gaddr mh;
    char dir[PATH_MAX];
} subs[MAX_SUBS];
static int nsubs;

/* The icon suites made, by a hash of the path they are for (or of the
 * System file's resource ID): in the system heap, kept for the run as
 * Apple Menu Options kept them, so each program's Apple menu reuses them. */
static struct {
    uint64_t key;
    gaddr suite;
} icons[MAX_ICONS];
static int nicons;

void amenu_reset(void)
{
    memset(subs, 0, sizeof subs);
    nsubs = 0;
    memset(icons, 0, sizeof icons);
    nicons = 0;
}

uint32_t fm_type_of_path(const char *path);
bool process_launch(const char *app, const char *const *docs, int ndocs);
bool drv68k_open_da_path(const char *path);

/* ---- Icons ---- */

/* A file's or folder's icons as a suite (small ones and large; Icon
 * Services' answer for it), or 0. */
static gaddr make_suite_for_path(const char *path)
{
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true), ref = tb_NewPtr(4, false, true),
          label = tb_NewPtr(2, false, true), fam = tb_NewPtr(4, false, true), suite = tb_NewPtr(4, false, true);
    gaddr out = 0;
    fm_spec_for_path(path, spec);
    if (tb_GetIconRefFromFile(spec, ref, label) == noErr && rd32(ref)) {
        wr32(fam, 0);
        if (tb_IconRefToIconFamily(rd32(ref), 0xFFFFFFFFu, fam) == noErr && rd32(fam)) {
            wr32(suite, 0);
            if (tb_IconFamilyToIconSuite(rd32(fam), 0xFFFFFFFFu, suite) == noErr)
                out = rd32(suite);
            tb_DisposeHandle(rd32(fam));
        }
        tb_ReleaseIconRef(rd32(ref));
    }
    tb_DisposePtr(spec);
    tb_DisposePtr(ref);
    tb_DisposePtr(label);
    tb_DisposePtr(fam);
    tb_DisposePtr(suite);
    return out;
}

/* A desk accessory of the System file's own (the Chooser): its icon. */
static gaddr make_suite_for_resource(int16_t id)
{
    gaddr p = tb_NewPtr(4, false, true);
    wr32(p, 0);
    int16_t cur = tb_CurResFile();
    tb_UseResFile((int16_t)rd16(LM_SysMap));
    gaddr out = tb_GetIconSuite(p, id, 0xFFFFFFFFu) == noErr ? rd32(p) : 0;
    tb_UseResFile(cur);
    tb_DisposePtr(p);
    return out;
}

static gaddr cached_suite(const char *path, int16_t id)
{
    uint64_t key = 0xcbf29ce484222325u; /* FNV-1a */
    for (const char *p = path; *p; p++)
        key = (key ^ (uint8_t)*p) * 0x100000001b3u;
    key = (key ^ (uint16_t)id) * 0x100000001b3u;
    for (int i = 0; i < nicons; i++)
        if (icons[i].key == key)
            return icons[i].suite;
    gaddr suite = path[0] ? make_suite_for_path(path) : make_suite_for_resource(id);
    if (suite && nicons < MAX_ICONS) {
        icons[nicons].key = key;
        icons[nicons++].suite = suite;
    }
    return suite;
}

static gaddr suite_for_path(const char *path) { return cached_suite(path, 0); }
static gaddr suite_for_resource(int16_t id) { return cached_suite("", id); }

/* ---- Submenus ---- */

static int16_t free_id(void)
{
    for (int16_t id = FIRST_SUB_ID; id > 100; id--) {
        bool ours = false;
        for (int i = 0; i < nsubs && !ours; i++)
            ours = subs[i].id == id && subs[i].mh;
        if (!ours && !tb_GetMenuHandle(id))
            return id;
    }
    return 0;
}

static gaddr pstr(const char *mac)
{
    gaddr p = mm_scratch_ptr(256, false);
    size_t n = strlen(mac) > 255 ? 255 : strlen(mac);
    wr8(p, (uint8_t)n);
    gput(p + 1, mac, (uint32_t)n);
    return p;
}

static void item_name(gaddr mh, int i, char *out, size_t size)
{
    gaddr s = tb_NewPtr(256, false, true);
    tb_GetMenuItemText(mh, (int16_t)i, s);
    pstr_to_c(s, out, size);
    tb_DisposePtr(s);
}

static void fill_folder(gaddr mh, const char *dir, int depth);

/* A folder's item: a submenu of what is in it. */
static void make_submenu(gaddr parent, int item, const char *dir, const char *name, int depth)
{
    if (depth >= MAX_DEPTH || nsubs >= MAX_SUBS)
        return;
    int16_t id = free_id();
    if (!id)
        return;
    gaddr title = tb_NewPtr(256, false, true);
    size_t n = strlen(name) > 255 ? 255 : strlen(name);
    wr8(title, (uint8_t)n);
    gput(title + 1, name, (uint32_t)n);
    gaddr sub = tb_NewMenu(id, title);
    tb_DisposePtr(title);
    if (!sub)
        return;
    subs[nsubs].id = id;
    subs[nsubs].mh = sub;
    snprintf(subs[nsubs].dir, sizeof subs[nsubs].dir, "%s", dir);
    nsubs++;
    fill_folder(sub, dir, depth + 1);
    tb_InsertMenu(sub, -1);
    tb_SetItemCmd(parent, (int16_t)item, 0x1B);
    tb_SetItemMark(parent, (int16_t)item, (int16_t)id);
}

/* A submenu's items: the folder's, each with its icon, folders as
 * submenus of their own; "(empty)" dimmed for none. */
static void fill_folder(gaddr mh, const char *dir, int depth)
{
    fm_menu_entry *list = bb_malloc(sizeof(fm_menu_entry) * MAX_ITEMS, BB_BYTES);
    if (!list)
        return;
    int n = fm_menu_folder(dir, list, MAX_ITEMS);
    if (!n) {
        gaddr s = pstr("(empty)");
        tb_AppendMenu(mh, s);
        tb_DisposePtr(s);
        tb_DisableItem(mh, 1);
    }
    for (int i = 0; i < n; i++) {
        /* literally, as AppendResMenu inserts: no metacharacters */
        gaddr s = pstr(" ");
        tb_AppendMenu(mh, s);
        tb_DisposePtr(s);
        int item = tb_CountMItems(mh);
        s = pstr(list[i].name);
        tb_SetMenuItemText(mh, (int16_t)item, s);
        tb_DisposePtr(s);
        gaddr suite = suite_for_path(list[i].path);
        if (suite)
            tb_SetMenuItemIconHandle(mh, (int16_t)item, kMenuIconSuiteType, suite);
        if (list[i].folder)
            make_submenu(mh, item, list[i].path, list[i].name, depth);
    }
    bb_free(list);
}

static void decorate(gaddr mh, const char *dir);

/* The icons, submenus and the blocks made on the way are the system's, in
 * the system heap as Apple Menu Options' were: none of the program's
 * memory goes to them, so its heap is laid out as with a plain Apple menu
 * (the icons, a dozen 'ics#'/'ics4'/'ics8' handles and the pointers made
 * for each, took 9K of Pax Imperia's heap, which moved its code and
 * blocks and changed what its reads through a stale handle found). */
void amenu_decorate(gaddr mh)
{
    char dir[PATH_MAX];
    if (!mh || !rd32(mh) || !fm_apple_menu_dir(dir, sizeof dir))
        return;
    gaddr zone = tb_GetZone();
    if (rd32(LM_SysZone))
        tb_SetZone(rd32(LM_SysZone));
    decorate(mh, dir);
    tb_SetZone(zone);
}

static void decorate(gaddr mh, const char *dir)
{
    fm_menu_entry *list = bb_malloc(sizeof(fm_menu_entry) * MAX_ITEMS, BB_BYTES);
    if (!list)
        return;
    int n = fm_menu_folder(dir, list, MAX_ITEMS);
    int items = tb_CountMItems(mh);
    for (int i = 1; i <= items; i++) {
        char name[256];
        item_name(mh, i, name, sizeof name);
        gaddr kind = tb_NewPtr(2, false, true), key = tb_NewPtr(2, false, true);
        tb_GetMenuItemIconHandle(mh, (int16_t)i, kind, 0);
        tb_GetItemCmd(mh, (int16_t)i, key);
        bool has_icon = rd8(kind) != 0, has_sub = rd16(key) == 0x1B;
        tb_DisposePtr(kind);
        tb_DisposePtr(key);
        if (has_icon)
            continue; /* made already */
        const fm_menu_entry *e = NULL;
        for (int k = 0; k < n && !e; k++)
            if (!strcmp(list[k].name, name))
                e = &list[k];
        gaddr suite = 0;
        if (e)
            suite = suite_for_path(e->path);
        else if (!strcmp(name, "Chooser"))
            suite = suite_for_resource(chooser_menu_icon());
        if (suite)
            tb_SetMenuItemIconHandle(mh, (int16_t)i, kMenuIconSuiteType, suite);
        if (e && e->folder && !has_sub)
            make_submenu(mh, i, e->path, name, 0);
    }
    bb_free(list);
}

/* ---- Choosing ---- */

static void say_error(const char *script, const char *what)
{
    char msg[600];
    snprintf(msg, sizeof msg, "The script \xD2%s\xD3 could not be run: %s", script, what);
    kit_message(msg);
}

/* A compiled script's 'scpt' 128, or its source to compile (malloc'd). */
static bool script_of(const char *path, uint8_t **data, size_t *len, bool *source)
{
    *data = NULL;
    *source = false;
    uint8_t *fork = NULL;
    size_t flen = 0;
    if (da_read_fork(path, true, &fork, &flen) && fork) {
        rsrc_index idx;
        char err[128];
        if (rsrc_parse(fork, flen, &idx, err, sizeof err)) {
            for (size_t i = 0; i < idx.count && !*data; i++)
                if (idx.entries[i].type == fourcc("scpt") && idx.entries[i].id == 128) {
                    *len = idx.entries[i].data_len;
                    *data = bb_malloc(*len ? *len : 1, BB_BYTES);
                    if (*data)
                        memcpy(*data, rsrc_data(fork, &idx, &idx.entries[i]), *len);
                }
            rsrc_index_free(&idx);
        }
        bb_free(fork);
        if (*data)
            return true;
    }
    uint32_t type = fm_type_of_path(path);
    size_t pl = strlen(path);
    bool text = type == fourcc("TEXT") || (pl > 12 && !strcmp(path + pl - 12, ".applescript"));
    if (!text || !da_read_fork(path, false, data, len) || !*data)
        return false;
    if (pl > 12 && !strcmp(path + pl - 12, ".applescript")) { /* the host's: UTF-8, LF */
        uint8_t *mac = bb_malloc(*len + 1, BB_BYTES);
        char *utf = bb_malloc(*len + 1, BB_BYTES);
        if (mac && utf) {
            memcpy(utf, *data, *len);
            utf[*len] = 0;
            size_t n = utf8_to_macroman(utf, mac, *len + 1);
            for (size_t i = 0; i < n; i++)
                if (mac[i] == '\n')
                    mac[i] = '\r';
            bb_free(*data);
            *data = mac;
            *len = n;
            mac = NULL;
        }
        bb_free(mac);
        bb_free(utf);
    }
    *source = true;
    return true;
}

/* Run a script file as the Scripts menu ran it: 0 when it ran, else the
 * error it stopped with. */
int32_t amenu_run_script(const char *path)
{
    uint8_t *data;
    size_t len = 0;
    bool source;
    const char *slash = strrchr(path, '/');
    char shown[256];
    uint8_t m[256];
    size_t sn = utf8_to_macroman(slash ? slash + 1 : path, m, sizeof m - 1);
    memcpy(shown, m, sn);
    shown[sn] = 0;
    if (!script_of(path, &data, &len, &source)) {
        say_error(shown, "it has no script.");
        return -1;
    }
    uint32_t id = 0;
    int32_t err = source ? as_compile_script(data, len, &id) : as_load_script(data, len, &id);
    bb_free(data);
    if (!err) {
        uint32_t result = 0;
        err = as_run_script(id, &result);
        if (result)
            as_dispose(result);
    }
    if (id)
        as_dispose(id);
    LOGF(LOG_TRAPS, "  Scripts menu: \"%s\" %s %d\n", path, err ? "stopped with" : "ran", (int)err);
    if (err && err != -128) { /* userCanceledErr says nothing */
        const char *msg = as_error_message();
        say_error(shown, msg && msg[0] ? msg : "AppleScript stopped it.");
    }
    return err;
}

/* An item of a submenu opened, as the Finder opened it. */
static void open_item(const char *path)
{
    uint32_t type = fm_type_of_path(path);
    if (fm_type_runs_alone(type)) /* a control panel too, in a run of its own */
        process_launch(path, NULL, 0);
    else if (type == fourcc("dfil"))
        drv68k_open_da_path(path);
    else if (type == fourcc("osas") || type == fourcc("TEXT") || strstr(path, ".applescript"))
        amenu_run_script(path);
    else {
        uint8_t *d;
        size_t n;
        bool src;
        if (script_of(path, &d, &n, &src)) { /* a script by its resource, whatever its type */
            bb_free(d);
            amenu_run_script(path);
        } else {
            LOGF(LOG_UNIMPL, "Apple menu: \"%s\" can't be opened here\n", path);
            tb_SysBeep(1);
        }
    }
}

int32_t amenu_choice(int32_t r)
{
    int16_t id = (int16_t)(r >> 16), item = (int16_t)(r & 0xFFFF);
    for (int i = 0; r && i < nsubs; i++) {
        if (subs[i].id != id || !subs[i].mh || tb_GetMenuHandle(id) != subs[i].mh)
            continue;
        fm_menu_entry *list = bb_malloc(sizeof(fm_menu_entry) * MAX_ITEMS, BB_BYTES);
        int n = list ? fm_menu_folder(subs[i].dir, list, MAX_ITEMS) : 0;
        char name[256];
        item_name(subs[i].mh, item, name, sizeof name);
        tb_HiliteMenu(0);
        for (int k = 0; k < n; k++)
            if (!strcmp(list[k].name, name) && !list[k].folder) {
                open_item(list[k].path);
                break;
            }
        bb_free(list);
        return 0;
    }
    return r;
}

/* ---- The Scripts folder ---- */

/* Our own script for the Scripts menu. */
static const char sample_name[] = "Show the Date and Time";
static const char sample_source[] = "-- Blue Box's own script for the Scripts menu: it shows the date and time.\r"
                                    "display dialog \"It is \" & ((current date) as string) & \".\" "
                                    "buttons {\"OK\"} default button 1\r";

static void write_sample(const char *dir)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, sample_name);
    struct stat st;
    if (stat(path, &st) == 0)
        return;
    uint32_t id = 0;
    if (as_compile_script((const uint8_t *)sample_source, sizeof sample_source - 1, &id) || !id)
        return;
    uint8_t *data = NULL;
    size_t len = 0;
    bool changed;
    if (!as_store_script(id, &data, &len, &changed) && data) {
        rsrc_spec spec = { fourcc("scpt"), 128, NULL, 0, data, (uint32_t)len, 0 };
        uint8_t *fork;
        size_t flen;
        if (rsrc_build(&spec, 1, &fork, &flen)) {
            da_write_file(path, NULL, 0, fork, flen, fourcc("osas"), fourcc("ToyS"));
            bb_free(fork);
        }
    }
    bb_free(data);
    as_dispose(id);
}

/* The Control Panels folder and a link to it in Apple Menu Items, as
 * System 7.5's installer put an alias there: its control panels are a
 * submenu of the Apple menu, each opened in a run of its own. */
void amenu_install_control_panels(const char *sysfolder)
{
    char panels[PATH_MAX], link[PATH_MAX];
    snprintf(panels, sizeof panels, "%s/Control Panels", sysfolder);
    snprintf(link, sizeof link, "%s/Apple Menu Items/Control Panels", sysfolder);
    if (mkdir(panels, 0755) != 0 && errno != EEXIST)
        return;
    struct stat st;
    if (lstat(link, &st) != 0 && symlink("../Control Panels", link) != 0)
        LOGF(LOG_UNIMPL, "Apple menu: no Control Panels link: %s\n", strerror(errno));
}

void amenu_install(const char *sysfolder)
{
    char scripts[PATH_MAX], link[PATH_MAX];
    snprintf(scripts, sizeof scripts, "%s/Scripts", sysfolder);
    snprintf(link, sizeof link, "%s/Apple Menu Items/Scripts", sysfolder);
    if (mkdir(scripts, 0755) != 0 && errno != EEXIST)
        return;
    write_sample(scripts);
    struct stat st;
    if (lstat(link, &st) != 0 && symlink("../Scripts", link) != 0)
        LOGF(LOG_UNIMPL, "Apple menu: no Scripts link: %s\n", strerror(errno));
}
