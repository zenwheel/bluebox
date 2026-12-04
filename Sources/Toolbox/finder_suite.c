/*
 * The Finder's suite on the guest's files, for a run with no Finder: the
 * core Apple Events a script (or a program) sends `application "Finder"`
 * are carried out here on the File Manager's volumes, as the Finder of
 * System 7.5 carried them out.  Its object model: the application's
 * startup disk, desktop and trash (and System Folder) properties, disks
 * by name, and in a container its items, files (application files,
 * document files, alias files) and folders, by name, by index, every one
 * or some one; an item's properties (name, kind, size, physical size,
 * creation and modification dates, file type, creator type, label index,
 * locked, container, disk).  The events: get and set data, count, exists,
 * make (a new folder or file at a container, with properties), move,
 * duplicate, delete (to the Trash), empty the trash, open, reveal and
 * select.  An item comes back as the Finder's own specifier ("document
 * file "a" of folder "b" of startup disk of application "Finder").
 * The processes, as the Finder Scripting Extension's and Finder 8's
 * process class had them: the Process Manager's (the Finder itself left
 * out), by name, index, every one or whose, as application processes
 * (desk accessory processes for 'dfil'), with their name, file, file
 * type, creator type, visible, frontmost, partition size and partition
 * space used; visible and frontmost can be set.  `properties` (pALL, and
 * Finder 9's qpro) of an item or a process is a record of them all, and
 * a run of Apple's Finder that has no answer for it (8.1's for a
 * process) is given this one (finder_suite_properties).
 *
 * A run of Apple's Finder, when there is one, takes these events instead
 * (aem.c): the Finder runs in its own run.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "filemgr_internal.h"
#include "forks.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

enum { errAEEventNotHandled = -1708, errAENoSuchObject = -1728, errAEWrongDataType = -1703, errAENotModifiable = -10003,
       errAEBadKeyForm = -10002, errAECantHandleClass = -10010, dupFNErr = -48 };

typedef struct {
    char **paths;
    int n, cap;
} items;

static void add(items *it, const char *path)
{
    if (it->n == it->cap) {
        int cap = it->cap ? it->cap * 2 : 8;
        char **g = bb_realloc(it->paths, sizeof *g * (size_t)cap, BB_TAG(char *));
        if (!g)
            return;
        it->paths = g;
        it->cap = cap;
    }
    it->paths[it->n++] = bb_strdup(path);
}

static void clear(items *it)
{
    for (int i = 0; i < it->n; i++)
        bb_free(it->paths[i]);
    bb_free(it->paths);
    memset(it, 0, sizeof *it);
}

/* ---- Descriptors ---- */

static gaddr desc(void) { return tb_NewPtr(AEDesc_SIZEOF, false, true); }
static void drop(gaddr d)
{
    if (d) {
        tb_AEDisposeDesc(d);
        tb_DisposePtr(d);
    }
}
static uint32_t dtype(gaddr d) { return rd32(d + AEDesc_descriptorType_off); }

static bool get_key(gaddr rec, uint32_t key, gaddr out)
{
    return tb_AEGetParamDesc(rec, (int32_t)key, (int32_t)T("****"), out) == noErr;
}

/* A descriptor's data (up to max bytes); its length. */
static uint32_t data_of(gaddr d, void *out, uint32_t max)
{
    gaddr h = rd32(d + AEDesc_dataHandle_off);
    if (!h || !rd32(h))
        return 0;
    uint32_t n = (uint32_t)tb_GetHandleSize(h);
    gget(out, rd32(h), n < max ? n : max);
    return n;
}

static uint32_t code_of(gaddr d)
{
    uint8_t b[4] = { 0 };
    if (data_of(d, b, 4) < 4)
        return 0;
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static bool make(uint32_t type, const void *data, uint32_t n, gaddr out)
{
    gaddr p = n ? tb_NewPtr((int32_t)n, false, true) : 0;
    if (n && !p)
        return false;
    if (n)
        gput(p, data, n);
    bool ok = tb_AECreateDesc((int32_t)type, p, (int32_t)n, out) == noErr;
    if (p)
        tb_DisposePtr(p);
    return ok;
}

static bool make_code(uint32_t type, uint32_t v, gaddr out)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    return make(type, b, 4, out);
}

static bool put(gaddr rec, uint32_t key, gaddr d)
{
    bool ok = tb_AEPutParamDesc(rec, (int32_t)key, d) == noErr;
    tb_AEDisposeDesc(d);
    return ok;
}

/* ---- The folders the Finder knows ---- */

static void root(char *out, size_t size) { snprintf(out, size, "%s", fm_volume_root()); }

static bool special(uint32_t prop, char *out, size_t size)
{
    switch (prop) {
    case 0x7364736B: /* 'sdsk': the startup disk */
        root(out, size);
        return true;
    case 0x6465736B: /* 'desk' */
        return fm_find_folder(T("desk"), true, out, size) == noErr;
    case 0x74727368: /* 'trsh' */
        return fm_find_folder(T("trsh"), true, out, size) == noErr;
    case 0x6D616373: /* 'macs': the System Folder */
        snprintf(out, size, "%s", fm_system_folder_host());
        return true;
    case 0x616D6E75: /* 'amnu' apple menu items folder */
    case 0x6374726C: /* 'ctrl' control panels folder */
    case 0x6578746E: /* 'extn' extensions folder */
    case 0x666F6E74: /* 'font' fonts folder */
    case 0x70726566: /* 'pref' preferences folder */
    case 0x73686466: /* 'shdf' shutdown items folder */
    case 0x73747274: /* 'strt' startup items folder */
    case 0x74656D70: /* 'temp' temporary items folder */
        return fm_find_folder(prop, true, out, size) == noErr;
    }
    return false;
}

static bool is_alias(const fm_info *i) { return !i->dir && (i->finder_info[8] & 0x80); }
static uint32_t ftype(const fm_info *i)
{
    return (uint32_t)i->finder_info[0] << 24 | (uint32_t)i->finder_info[1] << 16 | (uint32_t)i->finder_info[2] << 8 |
           i->finder_info[3];
}
static bool is_app(const fm_info *i)
{
    uint32_t t = ftype(i);
    return !i->dir && (t == T("APPL") || t == T("APPC") || t == T("APPD") || t == T("appe"));
}

/* ---- Processes ----
 * A process is kept among the items as "\001P" and its serial number in
 * hex, so specifiers, filters and lists treat it as they treat items. */

#define FINDER_PSN_LO 0x1001u /* process.c's: the Finder's own, left out */

static bool is_proc(const char *path) { return path[0] == 1 && path[1] == 'P'; }

static bool proc_psn(const char *path, uint32_t *hi, uint32_t *lo)
{
    unsigned a, b;
    if (!is_proc(path) || sscanf(path + 2, "%8x:%8x", &a, &b) != 2)
        return false;
    *hi = a, *lo = b;
    return true;
}

static bool is_proc_class(uint32_t cls)
{
    return cls == T("prcs") || cls == T("pcap") || cls == T("pcda");
}

typedef struct {
    char name[64];
    uint32_t type, creator, size, free;
    char file[1024];  /* its application's host path, or "" */
    bool visible, front;
} proc_info;

/* What the Process Manager says of a process; false if it has gone. */
static bool proc_get(const char *path, proc_info *pi)
{
    uint32_t hi, lo;
    if (!proc_psn(path, &hi, &lo))
        return false;
    memset(pi, 0, sizeof *pi);
    gaddr psn = tb_NewPtr(8, false, true), front = tb_NewPtr(8, false, true), same = tb_NewPtr(2, false, true);
    gaddr info = tb_NewPtr(ProcessInfoRec_SIZEOF, false, true), name = tb_NewPtr(64, false, true);
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    bool ok = psn && info && name && spec;
    if (ok) {
        wr32(psn, hi);
        wr32(psn + 4, lo);
        wr32(info + ProcessInfoRec_processInfoLength_off, ProcessInfoRec_SIZEOF);
        wr32(info + ProcessInfoRec_processName_off, name);
        wr32(info + ProcessInfoRec_processAppSpec_off, spec);
        ok = tb_GetProcessInformation(psn, info) == noErr;
    }
    if (ok) {
        uint8_t n[64];
        gget(n, name, 64);
        size_t len = n[0] < 63 ? n[0] : 63;
        memcpy(pi->name, n + 1, len);
        pi->name[len] = 0;
        pi->type = ProcessInfoRec_processType(info);
        pi->creator = (uint32_t)ProcessInfoRec_processSignature(info);
        pi->size = ProcessInfoRec_processSize(info);
        pi->free = ProcessInfoRec_processFreeMem(info);
        int16_t vref = (int16_t)rd16(spec);
        int32_t dirid = (int32_t)rd32(spec + 2);
        if (rd8(spec + 6) && fm_resolve(vref, dirid, spec + 6, pi->file, sizeof pi->file) != noErr)
            pi->file[0] = 0;
        pi->visible = tb_IsProcessVisible(psn) != 0;
        if (tb_GetFrontProcess(front, 0) == noErr && tb_SameProcess(psn, front, same) == noErr)
            pi->front = rd8(same) != 0;
    }
    tb_DisposePtr(psn);
    tb_DisposePtr(front);
    tb_DisposePtr(same);
    tb_DisposePtr(info);
    tb_DisposePtr(name);
    tb_DisposePtr(spec);
    return ok;
}

/* The class a process is shown as. */
static uint32_t proc_class(const proc_info *pi) { return pi->type == T("dfil") ? T("pcda") : T("pcap"); }

/* The processes of a class, in the Process Manager's order. */
static void processes(uint32_t cls, items *out)
{
    gaddr psn = tb_NewPtr(8, false, true);
    if (!psn)
        return;
    wr32(psn, 0);
    wr32(psn + 4, 0);
    for (int k = 0; k < 64 && tb_GetNextProcess(psn) == noErr; k++) {
        uint32_t hi = rd32(psn), lo = rd32(psn + 4);
        if (hi == 0 && lo == FINDER_PSN_LO)
            continue;
        char path[32];
        snprintf(path, sizeof path, "\001P%08X:%08X", hi, lo);
        proc_info pi;
        if (!proc_get(path, &pi))
            continue;
        if (cls == T("prcs") || cls == proc_class(&pi))
            add(out, path);
    }
    tb_DisposePtr(psn);
}

/* Whether an item is of a class. */
static bool of_class(const char *path, uint32_t cls)
{
    fm_info i;
    if (!fm_info_of(path, &i))
        return false;
    bool disk = fm_is_volume_root(path);
    switch (cls) {
    case 0x636F626A: /* 'cobj' item */
    case 0x6974656D: /* 'item' */
        return true;
    case 0x66696C65: /* 'file' */
        return !i.dir;
    case 0x63666F6C: /* 'cfol' folder */
        return i.dir && !disk;
    case 0x63746E72: /* 'ctnr' container */
        return i.dir;
    case 0x63646973: /* 'cdis' disk */
        return disk;
    case 0x646F6366: /* 'docf' document file */
        return !i.dir && !is_app(&i) && !is_alias(&i);
    case 0x61707066: /* 'appf' application file */
        return is_app(&i);
    case 0x616C6961: /* 'alia' alias file */
        return is_alias(&i);
    }
    return false;
}

/* The class an item is shown as. */
static uint32_t class_of(const char *path)
{
    fm_info i;
    proc_info pi;
    if (is_proc(path))
        return proc_get(path, &pi) ? proc_class(&pi) : T("pcap");
    if (fm_is_volume_root(path))
        return T("cdis");
    if (!fm_info_of(path, &i))
        return T("cobj");
    return i.dir ? T("cfol") : is_alias(&i) ? T("alia") : is_app(&i) ? T("appf") : T("docf");
}

/* The children of a container of a class, in the order the Finder lists
 * them (by name). */
static void children(const char *dir, uint32_t cls, items *out)
{
    char **paths = NULL;
    int n = fm_list_dir(dir, &paths);
    for (int i = 0; i < n; i++) {
        if (strcmp(paths[i], "/") && of_class(paths[i], cls))
            add(out, paths[i]);
        bb_free(paths[i]);
    }
    bb_free(paths);
}

/* The volumes, as the application's disks. */
static void disks(items *out)
{
    char rootp[1024];
    uint8_t name[32];
    int16_t v, drive, driver;
    for (uint32_t k = 1; fm_volume(k, 0, &v, rootp, sizeof rootp, name, &drive, &driver); k++)
        add(out, rootp);
}

static void mac_name(const char *path, char *out, size_t size)
{
    if (is_proc(path)) {
        proc_info pi;
        snprintf(out, size, "%s", proc_get(path, &pi) ? pi.name : "");
        return;
    }
    uint8_t n[32];
    fm_mac_name(path, n);
    size_t len = n[0] < size - 1 ? n[0] : size - 1;
    memcpy(out, n + 1, len);
    out[len] = 0;
}

static bool same_name(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (mac_upper((uint8_t)*a) != mac_upper((uint8_t)*b))
            return false;
    return !*a && !*b;
}

/* ---- Resolving a specifier ---- */

typedef struct {
    items it;
    bool app;       /* the application itself */
    bool prop;      /* a property of the items */
    uint32_t code;  /* that property */
    bool many;      /* every one, whose: a list, however many */
} target;

static int16_t resolve(gaddr d, target *t, int depth);

/* The containers a specifier's 'from' names: the application (whose
 * items are the desktop's, its disks the volumes) or items. */
static int16_t elements(gaddr from, uint32_t cls, items *out, int depth)
{
    target c;
    memset(&c, 0, sizeof c);
    int16_t err = from ? resolve(from, &c, depth + 1) : noErr;
    if (!from)
        c.app = true;
    if (err)
        return err;
    if (c.prop) {
        clear(&c.it);
        return errAECantHandleClass;
    }
    if (c.app) {
        if (cls == T("cdis"))
            disks(out);
        else if (is_proc_class(cls))
            processes(cls, out);
        else {
            char desk[1024];
            if (special(T("desk"), desk, sizeof desk))
                children(desk, cls, out);
        }
    } else {
        for (int i = 0; i < c.it.n; i++)
            children(c.it.paths[i], cls, out);
    }
    clear(&c.it);
    return noErr;
}

/* An item's folder (false for a disk), and its disk. */
static bool parent_of_item(const char *path, char *out, size_t size)
{
    if (fm_is_volume_root(path))
        return false;
    snprintf(out, size, "%s", path);
    char *slash = strrchr(out, '/');
    if (!slash || slash == out)
        return false;
    *slash = 0;
    return true;
}

static bool disk_of_item(const char *path, char *out, size_t size)
{
    char volroot[1024];
    uint8_t name[32];
    int16_t v, drive, driver;
    for (uint32_t k = 1; fm_volume(k, 0, &v, volroot, sizeof volroot, name, &drive, &driver); k++) {
        size_t n = strlen(volroot);
        if (!strncmp(path, volroot, n) && (path[n] == '/' || !path[n])) {
            snprintf(out, size, "%s", volroot);
            return true;
        }
    }
    return false;
}

/* A filter's test on one item: name, file type, creator, kind compared. */
static bool passes(const char *path, gaddr test, int depth);

static int16_t resolve_obj(gaddr d, target *t, int depth)
{
    gaddr rec = desc(), want = desc(), form = desc(), seld = desc(), from = desc();
    int16_t err = noErr;
    if (tb_AECoerceDesc(d, (int32_t)T("reco"), rec) != noErr || !get_key(rec, T("want"), want) ||
        !get_key(rec, T("form"), form) || !get_key(rec, T("seld"), seld)) {
        err = errAEBadKeyForm;
        goto done;
    }
    bool has_from = get_key(rec, T("from"), from) && dtype(from) != T("null");
    uint32_t cls = code_of(want), f = code_of(form);
    if (f == T("prop")) {
        uint32_t prop = code_of(seld);
        char sp[1024];
        if (!has_from && special(prop, sp, sizeof sp)) {
            add(&t->it, sp);
            goto done;
        }
        if (has_from) {
            err = resolve(from, t, depth + 1);
            if (!err && t->prop) {
                /* a property that is an item (the container, the disk) of
                 * items: those items */
                if (t->code != T("ctnr") && t->code != T("cdis")) {
                    err = errAECantHandleClass;
                } else {
                    items up;
                    memset(&up, 0, sizeof up);
                    for (int i = 0; i < t->it.n; i++) {
                        char p2[1024];
                        if (t->code == T("ctnr") ? parent_of_item(t->it.paths[i], p2, sizeof p2)
                                                 : disk_of_item(t->it.paths[i], p2, sizeof p2))
                            add(&up, p2);
                    }
                    clear(&t->it);
                    t->it = up;
                    t->prop = false;
                }
            }
            if (!err && !t->prop) {
                t->prop = true;
                t->code = prop;
            }
        } else {
            t->app = true;
            t->prop = true;
            t->code = prop;
        }
        goto done;
    }
    if (f == T("test") && has_from) {
        /* whose on a property of elements (name of every file whose ...):
         * the elements filtered, the property kept */
        target c;
        memset(&c, 0, sizeof c);
        if (resolve(from, &c, depth + 1) == noErr && c.prop && !c.app) {
            for (int i = 0; i < c.it.n; i++)
                if (passes(c.it.paths[i], seld, depth))
                    add(&t->it, c.it.paths[i]);
            t->prop = true;
            t->code = c.code;
            t->many = true;
            clear(&c.it);
            goto done;
        }
        clear(&c.it);
    }
    uint32_t st = dtype(seld);
    /* folder (an alias), which AppleScript sends by name or by index: the
     * item the alias or file specification names, of that class; and
     * AppleScript's alias "Disk:Folder:File" by its whole path (Synchronize
     * Folders duplicates alias (folder1 as text & x) to folder folder2) */
    if (((f == T("name") || f == T("indx")) && (st == T("alis") || st == T("fss "))) ||
        (f == T("name") && cls == T("alis") && !has_from)) {
        target k;
        memset(&k, 0, sizeof k);
        err = resolve(seld, &k, depth + 1);
        if (!err && k.it.n == 1 && (cls == T("alis") || of_class(k.it.paths[0], cls)))
            add(&t->it, k.it.paths[0]);
        else if (!err)
            err = errAENoSuchObject;
        clear(&k.it);
        goto done;
    }
    items all;
    memset(&all, 0, sizeof all);
    err = elements(has_from ? from : 0, cls, &all, depth);
    if (err)
        goto done;
    if (f == T("name")) {
        char want_name[256] = "";
        gaddr text = desc();
        if (tb_AECoerceDesc(seld, (int32_t)T("TEXT"), text) == noErr) {
            uint32_t n = data_of(text, want_name, sizeof want_name - 1);
            want_name[n < sizeof want_name - 1 ? n : sizeof want_name - 1] = 0;
        }
        drop(text);
        for (int i = 0; i < all.n; i++) {
            char nm[64];
            mac_name(all.paths[i], nm, sizeof nm);
            if (same_name(nm, want_name)) {
                add(&t->it, all.paths[i]);
                break;
            }
        }
        if (!t->it.n)
            err = errAENoSuchObject;
    } else if (f == T("indx") && st == T("abso")) {
        uint32_t a = code_of(seld);
        t->many = t->many || a == T("all ");
        if (a == T("all "))
            for (int i = 0; i < all.n; i++)
                add(&t->it, all.paths[i]);
        else if (all.n && (a == T("firs") || a == T("any ")))
            add(&t->it, all.paths[a == T("any ") ? rand() % all.n : 0]);
        else if (all.n && a == T("last"))
            add(&t->it, all.paths[all.n - 1]);
        else if (all.n && a == T("midd"))
            add(&t->it, all.paths[(all.n - 1) / 2]);
        else if (!all.n && a != T("all "))
            err = errAENoSuchObject;
    } else if (f == T("indx")) {
        int32_t k = 0;
        gaddr num = desc();
        if (tb_AECoerceDesc(seld, (int32_t)T("long"), num) == noErr)
            k = (int32_t)code_of(num);
        drop(num);
        if (k < 0)
            k = all.n + 1 + k;
        if (k >= 1 && k <= all.n)
            add(&t->it, all.paths[k - 1]);
        else
            err = errAENoSuchObject;
    } else if (f == T("test")) {
        t->many = true;
        for (int i = 0; i < all.n; i++)
            if (passes(all.paths[i], seld, depth))
                add(&t->it, all.paths[i]);
    } else {
        err = errAEBadKeyForm;
    }
    clear(&all);
done:
    drop(rec);
    drop(want);
    drop(form);
    drop(seld);
    drop(from);
    return err;
}

bool alias_host_of_record(gaddr rec, uint32_t len, char *host, size_t hostsize); /* aem.c */

/* An HFS path ("Macintosh HD:Folder:File") on the volumes. */
static bool hfs_path(const char *mac, char *out, size_t size)
{
    char volroot[1024];
    uint8_t name[32];
    int16_t v, drive, driver;
    const char *colon = strchr(mac, ':');
    size_t vn = colon ? (size_t)(colon - mac) : strlen(mac);
    bool found = false;
    for (uint32_t k = 1; !found && fm_volume(k, 0, &v, volroot, sizeof volroot, name, &drive, &driver); k++)
        if (name[0] == vn && !memcmp(name + 1, mac, vn))
            found = true;
    if (!found)
        return false;
    snprintf(out, size, "%s", volroot);
    for (const char *s = colon ? colon + 1 : NULL; s && *s;) {
        const char *e = strchr(s, ':');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        char part[256], host[512];
        snprintf(part, sizeof part, "%.*s", (int)n, s);
        macroman_to_utf8((const uint8_t *)part, strlen(part), host, sizeof host);
        for (char *c = host; *c; c++)
            if (*c == '/')
                *c = ':';
        char next[1024];
        fm_child_path(out, host, next, sizeof next);
        snprintf(out, size, "%s", next);
        s = e ? e + 1 : NULL;
    }
    return fm_info_of(out, &(fm_info){ 0 });
}

static int16_t resolve(gaddr d, target *t, int depth)
{
    if (depth > 32)
        return errAENoSuchObject;
    uint32_t type = dtype(d);
    char host[1024];
    if (type == T("obj "))
        return resolve_obj(d, t, depth);
    if (type == T("null")) {
        t->app = true;
        return noErr;
    }
    if (type == T("list")) {
        gaddr cnt = tb_NewPtr(4, false, true), item = desc();
        tb_AECountItems(d, cnt);
        int32_t n = (int32_t)rd32(cnt);
        int16_t err = noErr;
        for (int32_t i = 1; i <= n && !err; i++) {
            if (tb_AEGetNthDesc(d, i, (int32_t)T("****"), 0, item) != noErr)
                break;
            target one;
            memset(&one, 0, sizeof one);
            err = resolve(item, &one, depth + 1);
            tb_AEDisposeDesc(item);
            for (int k = 0; k < one.it.n; k++)
                add(&t->it, one.it.paths[k]);
            clear(&one.it);
        }
        tb_DisposePtr(cnt);
        drop(item);
        return err;
    }
    if (type == T("insl")) {
        /* a location: the container it is in */
        gaddr rec = desc(), obj = desc();
        int16_t err = errAENoSuchObject;
        if (tb_AECoerceDesc(d, (int32_t)T("reco"), rec) == noErr && get_key(rec, T("kobj"), obj))
            err = resolve(obj, t, depth + 1);
        drop(rec);
        drop(obj);
        return err;
    }
    if (type == T("fss ")) {
        uint8_t b[70];
        if (data_of(d, b, sizeof b) >= 70) {
            gaddr n = tb_NewPtr(64, false, true);
            gput(n, b + 6, 64);
            int16_t err = fm_resolve((int16_t)(b[0] << 8 | b[1]),
                                     (int32_t)((uint32_t)b[2] << 24 | (uint32_t)b[3] << 16 | (uint32_t)b[4] << 8 | b[5]), n,
                                     host, sizeof host);
            tb_DisposePtr(n);
            if (!err && fm_info_of(host, &(fm_info){ 0 })) {
                add(&t->it, host);
                return noErr;
            }
        }
        return fnfErr;
    }
    if (type == T("alis")) {
        gaddr h = rd32(d + AEDesc_dataHandle_off);
        if (h && rd32(h)) {
            tb_HLock(h);
            bool ok = alias_host_of_record(rd32(h), (uint32_t)tb_GetHandleSize(h), host, sizeof host);
            tb_HUnlock(h);
            if (ok) {
                add(&t->it, host);
                return noErr;
            }
        }
        return fnfErr;
    }
    gaddr text = desc();
    int16_t err = errAEWrongDataType;
    if (tb_AECoerceDesc(d, (int32_t)T("TEXT"), text) == noErr) {
        char mac[512];
        uint32_t n = data_of(text, mac, sizeof mac - 1);
        mac[n < sizeof mac - 1 ? n : sizeof mac - 1] = 0;
        err = hfs_path(mac, host, sizeof host) ? (add(&t->it, host), noErr) : fnfErr;
    }
    drop(text);
    return err;
}

/* ---- Items as the Finder's specifiers ---- */

static bool obj_spec(uint32_t cls, uint32_t form, gaddr seld, gaddr from, gaddr out)
{
    gaddr want = desc(), f = desc();
    bool ok = make_code(T("type"), cls, want) && make_code(T("enum"), form, f) &&
              tb_AECreateList(0, 0, 1, out) == noErr && put(out, T("want"), want) && put(out, T("form"), f) &&
              put(out, T("seld"), seld) && put(out, T("from"), from);
    drop(want);
    drop(f);
    if (ok)
        wr32(out + AEDesc_descriptorType_off, T("obj "));
    return ok;
}

static bool app_prop(uint32_t prop, gaddr out)
{
    gaddr seld = desc(), from = desc();
    bool ok = make_code(T("type"), prop, seld) && make(T("null"), NULL, 0, from) &&
              obj_spec(T("prop"), T("prop"), seld, from, out);
    drop(seld);
    drop(from);
    return ok;
}

/* The specifier of an item: its name in its container, up to a disk, the
 * desktop or the trash. */
static bool item_spec(const char *path, gaddr out, int depth)
{
    char sp[1024];
    if (is_proc(path)) {
        /* application process "name" of application "Finder" */
        char nm[64];
        mac_name(path, nm, sizeof nm);
        gaddr seld = desc(), from = desc();
        bool ok = make(T("TEXT"), nm, (uint32_t)strlen(nm), seld) && make(T("null"), NULL, 0, from) &&
                  obj_spec(class_of(path), T("name"), seld, from, out);
        drop(seld);
        drop(from);
        return ok;
    }
    static const uint32_t props[] = { 0x6465736B /* desk */, 0x74727368 /* trsh */, 0x7364736B /* sdsk */ };
    for (int i = 0; i < 3; i++)
        if (special(props[i], sp, sizeof sp) && !strcmp(sp, path))
            return app_prop(props[i], out);
    char nm[64];
    mac_name(path, nm, sizeof nm);
    gaddr seld = desc(), from = desc();
    bool ok = make(T("TEXT"), nm, (uint32_t)strlen(nm), seld);
    if (fm_is_volume_root(path)) {
        ok = ok && make(T("null"), NULL, 0, from) && obj_spec(T("cdis"), T("name"), seld, from, out);
    } else {
        char parent[1024];
        snprintf(parent, sizeof parent, "%s", path);
        char *slash = strrchr(parent, '/');
        if (slash && slash != parent)
            *slash = 0;
        ok = ok && depth < 40 && item_spec(parent, from, depth + 1) &&
             obj_spec(class_of(path), T("name"), seld, from, out);
    }
    drop(seld);
    drop(from);
    return ok;
}

/* The items as one specifier, or a list of them. */
static bool items_desc(const items *it, bool list, gaddr out)
{
    if (!list && it->n == 1)
        return item_spec(it->paths[0], out, 0);
    if (tb_AECreateList(0, 0, 0, out) != noErr)
        return false;
    gaddr one = desc();
    bool ok = true;
    for (int i = 0; i < it->n && ok; i++) {
        ok = item_spec(it->paths[i], one, 0) && tb_AEPutDesc(out, 0, one) == noErr;
        tb_AEDisposeDesc(one);
    }
    drop(one);
    return ok;
}

/* ---- Properties ---- */

static uint32_t size_of(const char *path, int depth)
{
    fm_info i;
    if (!fm_info_of(path, &i))
        return 0;
    if (!i.dir)
        return i.data_len + i.rsrc_len;
    uint32_t total = 0;
    char **paths = NULL;
    int n = depth < 16 ? fm_list_dir(path, &paths) : 0;
    for (int k = 0; k < n; k++) {
        if (strcmp(paths[k], "/"))
            total += size_of(paths[k], depth + 1);
        bb_free(paths[k]);
    }
    bb_free(paths);
    return total;
}

static bool long_date(uint32_t secs, gaddr out)
{
    uint8_t b[8] = { 0, 0, 0, 0, (uint8_t)(secs >> 24), (uint8_t)(secs >> 16), (uint8_t)(secs >> 8), (uint8_t)secs };
    return make(T("ldt "), b, 8, out);
}

static int16_t get_prop(const char *path, uint32_t prop, gaddr out);

/* properties (pALL, Finder 9's qpro): a record of the item's or the
 * process's properties, each as its own property gives it. */
static int16_t all_props(const char *path, gaddr out)
{
    static const uint32_t proc_props[] = { 0x70636C73 /* pcls */, 0x706E616D /* pnam */, 0x66696C65 /* file */,
                                           0x61737479 /* asty */, 0x66637274 /* fcrt */, 0x70766973 /* pvis */,
                                           0x70697366 /* pisf */, 0x61707074 /* appt */, 0x70757364 /* pusd */, 0 };
    static const uint32_t item_props[] = { 0x70636C73 /* pcls */, 0x706E616D /* pnam */, 0x6B696E64 /* kind */,
                                           0x63746E72 /* ctnr */, 0x63646973 /* cdis */, 0x7074737A /* ptsz */,
                                           0x70687973 /* phys */, 0x61736364 /* ascd */, 0x61736D6F /* asmo */,
                                           0x61737479 /* asty */, 0x66637274 /* fcrt */, 0x6C616269 /* labi */,
                                           0x61736C6B /* aslk */, 0x636F6D74 /* comt */, 0 };
    const uint32_t *props = is_proc(path) ? proc_props : item_props;
    if (tb_AECreateList(0, 0, 1, out) != noErr)
        return memFullErr;
    gaddr one = desc();
    int16_t err = noErr;
    for (int k = 0; props[k] && !err; k++) {
        int16_t e = get_prop(path, props[k], one);
        if (e == errAENoSuchObject || (!e && dtype(one) == T("null"))) {
            tb_AEDisposeDesc(one);
            continue; /* none for this one (a folder's file type, a disk's container) */
        }
        if (e)
            err = e;
        else if (!put(out, props[k], one))
            err = memFullErr;
    }
    drop(one);
    return err;
}

/* A process's property, as the Finder gave it. */
static int16_t proc_prop(const char *path, uint32_t prop, gaddr out)
{
    proc_info pi;
    if (!proc_get(path, &pi))
        return errAENoSuchObject;
    uint8_t b;
    switch (prop) {
    case 0x706E616D: /* 'pnam' name */
        return make(T("TEXT"), pi.name, (uint32_t)strlen(pi.name), out) ? noErr : memFullErr;
    case 0x70636C73: /* 'pcls' class */
        return make_code(T("type"), proc_class(&pi), out) ? noErr : memFullErr;
    case 0x61737479: /* 'asty' file type, 'fcrt' creator type: as text */
    case 0x66697470:
    case 0x66637274: {
        uint32_t c = prop == T("fcrt") ? pi.creator : pi.type;
        uint8_t t[4] = { (uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c };
        return make(T("TEXT"), t, 4, out) ? noErr : memFullErr;
    }
    case 0x70766973: /* 'pvis' visible */
        b = pi.visible;
        return make(T("bool"), &b, 1, out) ? noErr : memFullErr;
    case 0x70697366: /* 'pisf' frontmost */
        b = pi.front;
        return make(T("bool"), &b, 1, out) ? noErr : memFullErr;
    case 0x61707074: /* 'appt' partition size */
        return make_code(T("long"), pi.size, out) ? noErr : memFullErr;
    case 0x70757364: /* 'pusd' partition space used */
        return make_code(T("long"), pi.size > pi.free ? pi.size - pi.free : 0, out) ? noErr : memFullErr;
    case 0x66696C65: /* 'file': its application file */
        /* (none for one not on the guest's disks) */
        return pi.file[0] && item_spec(pi.file, out, 0) ? noErr : errAENoSuchObject;
    case 0x70414C4C: /* 'pALL', 'qpro' properties */
    case 0x7170726F:
        return all_props(path, out);
    }
    return errAENoSuchObject;
}

static int16_t get_prop(const char *path, uint32_t prop, gaddr out)
{
    fm_info i;
    if (is_proc(path))
        return proc_prop(path, prop, out);
    if (prop == T("pALL") || prop == T("qpro"))
        return all_props(path, out);
    if (!fm_info_of(path, &i))
        return fnfErr;
    char text[256];
    switch (prop) {
    case 0x706E616D: /* 'pnam' name */
        mac_name(path, text, sizeof text);
        return make(T("TEXT"), text, (uint32_t)strlen(text), out) ? noErr : memFullErr;
    case 0x6B696E64: { /* 'kind' */
        const char *k = fm_is_volume_root(path) ? "disk" : i.dir ? "folder" : is_alias(&i) ? "alias"
                        : is_app(&i) ? "application program" : "document";
        return make(T("TEXT"), k, (uint32_t)strlen(k), out) ? noErr : memFullErr;
    }
    case 0x7074737A: /* 'ptsz' size */
        return make_code(T("long"), size_of(path, 0), out) ? noErr : memFullErr;
    case 0x70687973: { /* 'phys' physical size: in the volume's 4K blocks */
        uint32_t s = i.dir ? size_of(path, 0) : (i.data_len + 4095) / 4096 * 4096 + (i.rsrc_len + 4095) / 4096 * 4096;
        return make_code(T("long"), s, out) ? noErr : memFullErr;
    }
    case 0x61736364: /* 'ascd' creation date */
        return long_date(i.created, out) ? noErr : memFullErr;
    case 0x61736D6F: /* 'asmo' modification date */
        return long_date(i.modified, out) ? noErr : memFullErr;
    case 0x61737479: /* 'asty' file type ('fitp' too), 'fcrt' creator type: as text, as the Finder's */
    case 0x66697470:
    case 0x66637274:
        if (i.dir)
            return errAENoSuchObject;
        return make(T("TEXT"), i.finder_info + (prop == T("fcrt") ? 4 : 0), 4, out) ? noErr : memFullErr;
    case 0x6C616269: /* 'labi' label index: the colour bits of the flags */
        return make_code(T("long"), (uint32_t)(i.finder_info[9] >> 1) & 7, out) ? noErr : memFullErr;
    case 0x61736C6B: { /* 'aslk' locked */
        uint8_t b = !fm_writable(path);
        return make(T("bool"), &b, 1, out) ? noErr : memFullErr;
    }
    case 0x636F6D74: /* 'comt' comment: the Desktop's, not kept here */
        return make(T("TEXT"), "", 0, out) ? noErr : memFullErr;
    case 0x63746E72: { /* 'ctnr' container */
        if (fm_is_volume_root(path))
            return make(T("null"), NULL, 0, out) ? noErr : memFullErr;
        char parent[1024];
        snprintf(parent, sizeof parent, "%s", path);
        char *slash = strrchr(parent, '/');
        if (slash && slash != parent)
            *slash = 0;
        return item_spec(parent, out, 0) ? noErr : memFullErr;
    }
    case 0x63646973: { /* 'cdis' disk */
        char volroot[1024];
        uint8_t name[32];
        int16_t v, drive, driver;
        for (uint32_t k = 1; fm_volume(k, 0, &v, volroot, sizeof volroot, name, &drive, &driver); k++) {
            size_t n = strlen(volroot);
            if (!strncmp(path, volroot, n) && (path[n] == '/' || !path[n]))
                return item_spec(volroot, out, 0) ? noErr : memFullErr;
        }
        return errAENoSuchObject;
    }
    case 0x70636C73: /* 'pcls' class */
        return make_code(T("type"), class_of(path), out) ? noErr : memFullErr;
    }
    return errAENoSuchObject;
}

static int16_t set_prop(char *path, size_t size, uint32_t prop, gaddr value)
{
    fm_info i;
    uint32_t hi, lo;
    if (proc_psn(path, &hi, &lo)) {
        /* visible (ShowHideProcess), frontmost (SetFrontProcess) */
        gaddr b = desc();
        uint8_t v = 0;
        bool is_bool = tb_AECoerceDesc(value, (int32_t)T("bool"), b) == noErr && data_of(b, &v, 1) == 1;
        drop(b);
        if (!is_bool || (prop != T("pvis") && prop != T("pisf")))
            return errAENotModifiable;
        gaddr psn = tb_NewPtr(8, false, true);
        wr32(psn, hi);
        wr32(psn + 4, lo);
        int16_t err = prop == T("pvis") ? tb_ShowHideProcess(psn, (int8_t)(v != 0)) : v ? tb_SetFrontProcess(psn) : noErr;
        tb_DisposePtr(psn);
        return err;
    }
    if (!fm_info_of(path, &i))
        return fnfErr;
    switch (prop) {
    case 0x706E616D: { /* 'pnam': renamed in its folder */
        gaddr text = desc();
        char mac[256] = "", host[512], to[1024];
        if (tb_AECoerceDesc(value, (int32_t)T("TEXT"), text) == noErr) {
            uint32_t n = data_of(text, mac, sizeof mac - 1);
            mac[n < sizeof mac - 1 ? n : sizeof mac - 1] = 0;
        }
        drop(text);
        if (!mac[0] || strlen(mac) > 31 || strchr(mac, ':'))
            return -37; /* bdNamErr */
        if (fm_is_volume_root(path))
            return errAENotModifiable;
        macroman_to_utf8((const uint8_t *)mac, strlen(mac), host, sizeof host);
        for (char *c = host; *c; c++)
            if (*c == '/')
                *c = ':';
        char parent[1024];
        snprintf(parent, sizeof parent, "%s", path);
        char *slash = strrchr(parent, '/');
        if (slash)
            *slash = 0;
        snprintf(to, sizeof to, "%s/%s", parent, host);
        int16_t err = fm_rename(path, to);
        if (!err)
            snprintf(path, size, "%s", to);
        return err;
    }
    case 0x61737479: /* 'asty', 'fitp', 'fcrt' */
    case 0x66697470:
    case 0x66637274: {
        if (i.dir)
            return errAENotModifiable;
        gaddr t = desc();
        int16_t err = tb_AECoerceDesc(value, (int32_t)T("type"), t);
        if (!err) {
            uint32_t c = code_of(t);
            int at = prop == T("fcrt") ? 4 : 0;
            for (int k = 0; k < 4; k++)
                i.finder_info[at + k] = (uint8_t)(c >> (24 - 8 * k));
            err = fm_set_info(path, i.finder_info, NULL, 0, 0);
        }
        drop(t);
        return err;
    }
    case 0x6C616269: { /* 'labi' */
        if (i.dir)
            return errAENotModifiable;
        gaddr n = desc();
        int16_t err = tb_AECoerceDesc(value, (int32_t)T("long"), n);
        if (!err) {
            uint32_t v = code_of(n) & 7;
            i.finder_info[9] = (uint8_t)((i.finder_info[9] & ~0x0E) | (v << 1));
            err = fm_set_info(path, i.finder_info, NULL, 0, 0);
        }
        drop(n);
        return err;
    }
    }
    return errAENotModifiable;
}

/* A filter's term: a comparison ('cmpd': relo, obj1, obj2) of one of the
 * examined item's properties with a value, or a logical one ('logi':
 * logc, term). */
static bool passes(const char *path, gaddr test, int depth)
{
    if (depth > 32)
        return false;
    gaddr rec = desc(), a = desc(), b = desc(), op = desc();
    bool result = false;
    uint32_t type = dtype(test);
    if (tb_AECoerceDesc(test, (int32_t)T("reco"), rec) != noErr)
        goto done;
    if (type == T("logi")) {
        if (!get_key(rec, T("logc"), op) || !get_key(rec, T("term"), a))
            goto done;
        uint32_t lop = code_of(op);
        gaddr cnt = tb_NewPtr(4, false, true), one = desc();
        tb_AECountItems(a, cnt);
        int32_t n = (int32_t)rd32(cnt);
        result = lop == T("AND ");
        for (int32_t k = 1; k <= n; k++) {
            if (tb_AEGetNthDesc(a, k, (int32_t)T("****"), 0, one) != noErr)
                break;
            bool p = passes(path, one, depth + 1);
            tb_AEDisposeDesc(one);
            if (lop == T("AND "))
                result = result && p;
            else if (lop == T("OR  "))
                result = result || p;
            else
                result = !p;
        }
        tb_DisposePtr(cnt);
        drop(one);
        goto done;
    }
    if (!get_key(rec, T("relo"), op) || !get_key(rec, T("obj1"), a) || !get_key(rec, T("obj2"), b))
        goto done;
    /* obj1: a property of the examined object */
    uint32_t prop = 0;
    gaddr r1 = desc(), s1 = desc();
    if (dtype(a) == T("obj ") && tb_AECoerceDesc(a, (int32_t)T("reco"), r1) == noErr && get_key(r1, T("seld"), s1))
        prop = code_of(s1);
    drop(r1);
    drop(s1);
    gaddr v = desc();
    if (!prop || get_prop(path, prop, v) != noErr) {
        drop(v);
        goto done;
    }
    gaddr t1 = desc(), t2 = desc();
    uint32_t rel = code_of(op);
    if (tb_AECoerceDesc(v, (int32_t)T("TEXT"), t1) == noErr && tb_AECoerceDesc(b, (int32_t)T("TEXT"), t2) == noErr &&
        dtype(v) != T("long")) {
        char x[256] = "", y[256] = "";
        uint32_t nx = data_of(t1, x, 255), ny = data_of(t2, y, 255);
        x[nx < 255 ? nx : 255] = 0, y[ny < 255 ? ny : 255] = 0;
        for (char *c = x; *c; c++)
            *c = (char)mac_upper((uint8_t)*c);
        for (char *c = y; *c; c++)
            *c = (char)mac_upper((uint8_t)*c);
        size_t lx = strlen(x), ly = strlen(y);
        result = rel == T("=   ")   ? !strcmp(x, y)
                 : rel == T("cont") ? strstr(x, y) != NULL
                 : rel == T("bgwt") ? !strncmp(x, y, ly)
                 : rel == T("ends") ? lx >= ly && !strcmp(x + lx - ly, y)
                 : rel == T(">   ") ? strcmp(x, y) > 0
                 : rel == T("<   ") ? strcmp(x, y) < 0
                 : rel == T(">=  ") ? strcmp(x, y) >= 0
                 : rel == T("<=  ") ? strcmp(x, y) <= 0
                                    : false;
    } else {
        gaddr n1 = desc(), n2 = desc();
        if (tb_AECoerceDesc(v, (int32_t)T("long"), n1) == noErr && tb_AECoerceDesc(b, (int32_t)T("long"), n2) == noErr) {
            int32_t x = (int32_t)code_of(n1), y = (int32_t)code_of(n2);
            result = rel == T("=   ") ? x == y : rel == T(">   ") ? x > y : rel == T("<   ") ? x < y
                     : rel == T(">=  ") ? x >= y : rel == T("<=  ") ? x <= y : false;
        }
        drop(n1);
        drop(n2);
    }
    drop(t1);
    drop(t2);
    drop(v);
done:
    drop(rec);
    drop(a);
    drop(b);
    drop(op);
    return result;
}

/* ---- The events ---- */

/* A name not yet in a folder: the one given, then "name 2", "name 3" ... */
static void unique(const char *dir, const char *mac, char *out, size_t size)
{
    char host[512];
    macroman_to_utf8((const uint8_t *)mac, strlen(mac), host, sizeof host);
    for (char *c = host; *c; c++)
        if (*c == '/')
            *c = ':';
    snprintf(out, size, "%s/%s", dir, host);
    for (int k = 2; fm_info_of(out, &(fm_info){ 0 }) && k < 1000; k++)
        snprintf(out, size, "%s/%s %d", dir, host, k);
}

static int16_t copy_tree(const char *from, const char *to, int depth)
{
    fm_info i;
    if (!fm_info_of(from, &i))
        return fnfErr;
    if (!i.dir)
        return fm_copy_file(from, to);
    int16_t err = fm_create_dir(to);
    char **paths = NULL;
    int n = !err && depth < 32 ? fm_list_dir(from, &paths) : 0;
    for (int k = 0; k < n; k++) {
        if (!err && strcmp(paths[k], "/")) {
            const char *base = strrchr(paths[k], '/');
            char dest[1024];
            snprintf(dest, sizeof dest, "%s%s", to, base ? base : "/x");
            err = copy_tree(paths[k], dest, depth + 1);
        }
        bb_free(paths[k]);
    }
    bb_free(paths);
    return err;
}

static int16_t delete_tree(const char *path, int depth)
{
    fm_info i;
    if (!fm_info_of(path, &i))
        return fnfErr;
    if (i.dir && depth < 32) {
        char **paths = NULL;
        int n = fm_list_dir(path, &paths);
        for (int k = 0; k < n; k++) {
            if (strcmp(paths[k], "/"))
                delete_tree(paths[k], depth + 1);
            bb_free(paths[k]);
        }
        bb_free(paths);
    }
    return fm_delete(path);
}

/* An alias file in dir for the item at target, as the Finder's Make Alias
 * makes one: its 'alis' 0 resource the item's alias, the alias flag, and
 * the type and creator the Finder gives (a folder's 'fdrp', a disk's
 * 'hdsk', an application's 'adrp' with its creator, a document's own),
 * named for the item ("name alias" beside it); its path in out. */
static int16_t make_alias_file(const char *target, const char *dir, char *out, size_t size)
{
    fm_info ti;
    if (!fm_info_of(target, &ti))
        return fnfErr;
    char nm[64], here[1024], name[80];
    mac_name(target, nm, sizeof nm);
    snprintf(here, sizeof here, "%s", target);
    char *slash = strrchr(here, '/');
    if (slash)
        *slash = 0;
    snprintf(name, sizeof name, strcmp(here, dir) ? "%s" : "%.25s alias", nm);
    unique(dir, name, out, size);
    uint32_t type = ftype(&ti), creator = (uint32_t)ti.finder_info[4] << 24 | (uint32_t)ti.finder_info[5] << 16 |
                                          (uint32_t)ti.finder_info[6] << 8 | ti.finder_info[7];
    if (fm_is_volume_root(target))
        type = T("hdsk"), creator = T("MACS");
    else if (ti.dir)
        type = T("fdrp"), creator = T("MACS");
    else if (is_app(&ti))
        type = T("adrp");
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true), ah = tb_NewPtr(4, false, true);
    fm_spec_of_path(target, spec);
    int16_t err = tb_NewAlias(0, spec, ah);
    gaddr alias = err ? 0 : rd32(ah);
    if (!err)
        err = fm_create_file(out);
    if (!err) {
        int16_t cur = tb_CurResFile();
        fm_spec_of_path(out, spec);
        tb_FSpCreateResFile(spec, (int32_t)creator, (int32_t)type, 0);
        int16_t ref = tb_FSpOpenResFile(spec, 3 /* fsRdWrPerm */);
        if (ref > 0) {
            gaddr empty = tb_NewPtr(2, false, true);
            tb_AddResource(alias, (int32_t)T("alis"), 0, empty);
            alias = 0; /* the resource's now */
            tb_CloseResFile(ref);
            tb_DisposePtr(empty);
        } else {
            err = ioErr;
        }
        tb_UseResFile(cur);
    }
    if (!err) {
        uint8_t fi[16] = { 0 };
        fi[0] = (uint8_t)(type >> 24), fi[1] = (uint8_t)(type >> 16), fi[2] = (uint8_t)(type >> 8), fi[3] = (uint8_t)type;
        fi[4] = (uint8_t)(creator >> 24), fi[5] = (uint8_t)(creator >> 16), fi[6] = (uint8_t)(creator >> 8);
        fi[7] = (uint8_t)creator;
        fi[8] = 0x80; /* kIsAlias */
        err = fm_set_info(out, fi, NULL, 0, 0);
    }
    if (alias)
        tb_DisposeHandle(alias);
    tb_DisposePtr(spec);
    tb_DisposePtr(ah);
    return err;
}

/* The one container a location names. */
static int16_t container_of(gaddr loc, char *out, size_t size)
{
    target t;
    memset(&t, 0, sizeof t);
    int16_t err = resolve(loc, &t, 0);
    if (!err && (t.prop || (t.app ? false : t.it.n != 1)))
        err = errAENoSuchObject;
    if (!err && t.app && !special(T("desk"), out, size))
        err = errAENoSuchObject;
    if (!err && !t.app) {
        fm_info i;
        if (!fm_info_of(t.it.paths[0], &i) || !i.dir)
            err = errAENoSuchObject;
        else
            snprintf(out, size, "%s", t.it.paths[0]);
    }
    clear(&t.it);
    return err;
}

static void error_text(gaddr reply, const char *msg)
{
    gaddr d = desc();
    if (make(T("TEXT"), msg, (uint32_t)strlen(msg), d))
        put(reply, T("errs"), d);
    drop(d);
}

int16_t finder_suite_event(gaddr evt, gaddr reply, int16_t (*open_one)(const char *path))
{
    gaddr type = tb_NewPtr(4, false, true), size = tb_NewPtr(4, false, true), b4 = tb_NewPtr(4, false, true);
    tb_AEGetAttributePtr(evt, (int32_t)T("evcl"), (int32_t)T("type"), type, b4, 4, size);
    uint32_t cls = rd32(b4);
    tb_AEGetAttributePtr(evt, (int32_t)T("evid"), (int32_t)T("type"), type, b4, 4, size);
    uint32_t id = rd32(b4);
    tb_DisposePtr(type);
    tb_DisposePtr(size);
    tb_DisposePtr(b4);
    bool known = (cls == T("core") && (id == T("getd") || id == T("setd") || id == T("cnte") || id == T("doex") ||
                                       id == T("crel") || id == T("move") || id == T("clon") || id == T("delo"))) ||
                 (cls == T("misc") && (id == T("mvis") || id == T("slct"))) || (cls == T("fndr") && id == T("empt")) ||
                 (cls == T("aevt") && id == T("odoc"));
    if (!known)
        return errAEEventNotHandled;
    gaddr direct = desc(), out = desc(), p = desc();
    bool has_direct = get_key(evt, T("----"), direct);
    target t;
    memset(&t, 0, sizeof t);
    int16_t err = noErr;
    bool answered = false;
    char msg[160] = "";
    if (has_direct && !(cls == T("core") && id == T("crel")))
        err = resolve(direct, &t, 0);
    if (cls == T("core") && id == T("doex") && (err == errAENoSuchObject || err == fnfErr)) {
        err = noErr; /* exists: no */
        clear(&t.it);
    }
    if (err) {
        snprintf(msg, sizeof msg, "Can't get the item.");
        goto done;
    }
    for (int i = 0; i < t.it.n && !t.prop; i++)
        if (is_proc(t.it.paths[i]) && !(cls == T("core") && (id == T("getd") || id == T("cnte") || id == T("doex")))) {
            err = errAECantHandleClass; /* a process isn't moved, copied, deleted or opened */
            snprintf(msg, sizeof msg, "The Finder can't do that to a process.");
            goto done;
        }
    if (cls == T("core") && id == T("getd")) {
        if (t.prop && t.app) {
            if (t.code == T("pnam")) {
                answered = make(T("TEXT"), "Finder", 6, out);
            } else if (t.code == T("sele")) {
                /* the selection: nothing, with no Finder window to select in */
                answered = tb_AECreateList(0, 0, 0, out) == noErr;
            } else {
                err = errAENoSuchObject;
            }
        } else if (t.prop) {
            if (t.it.n == 1 && !t.many) {
                err = get_prop(t.it.paths[0], t.code, out);
                answered = !err;
            } else if (tb_AECreateList(0, 0, 0, out) == noErr) {
                gaddr one = desc();
                for (int i = 0; i < t.it.n && !err; i++) {
                    err = get_prop(t.it.paths[i], t.code, one);
                    if (!err)
                        tb_AEPutDesc(out, 0, one);
                    tb_AEDisposeDesc(one);
                }
                drop(one);
                answered = !err;
            }
        } else if (t.app) {
            err = errAENoSuchObject;
        } else {
            /* every ... of, whose: always a list; one by name or index: itself */
            bool list = t.many || dtype(direct) == T("list");
            answered = items_desc(&t.it, list, out);
        }
    } else if (cls == T("core") && id == T("setd")) {
        if (!t.prop || t.app || !get_key(evt, T("data"), p)) {
            err = errAENotModifiable;
        } else {
            for (int i = 0; i < t.it.n && !err; i++) {
                char path[1024];
                snprintf(path, sizeof path, "%s", t.it.paths[i]);
                err = set_prop(path, sizeof path, t.code, p);
            }
        }
    } else if (cls == T("core") && id == T("cnte")) {
        uint32_t kocl = 0;
        if (get_key(evt, T("kocl"), p))
            kocl = code_of(p);
        int32_t n = 0;
        if (kocl && !t.prop) {
            items kids;
            memset(&kids, 0, sizeof kids);
            if (t.app || !has_direct)
                err = elements(0, kocl, &kids, 0);
            else
                for (int i = 0; i < t.it.n; i++)
                    children(t.it.paths[i], kocl, &kids);
            n = kids.n;
            clear(&kids);
        } else {
            n = t.it.n;
        }
        answered = !err && make_code(T("long"), (uint32_t)n, out);
    } else if (cls == T("core") && id == T("doex")) {
        uint8_t yes = (uint8_t)(t.it.n > 0 || t.app);
        answered = make(T("bool"), &yes, 1, out);
    } else if (cls == T("core") && id == T("crel")) {
        uint32_t kocl = get_key(evt, T("kocl"), p) ? code_of(p) : T("cfol");
        char dir[1024], name[256] = "", path[1024];
        tb_AEDisposeDesc(p);
        err = get_key(evt, T("insh"), p) ? container_of(p, dir, sizeof dir)
                                          : (special(T("desk"), dir, sizeof dir) ? noErr : errAENoSuchObject);
        tb_AEDisposeDesc(p);
        if (!err && get_key(evt, T("prdt"), p)) {
            gaddr nm = desc(), text = desc();
            if (get_key(p, T("pnam"), nm) && tb_AECoerceDesc(nm, (int32_t)T("TEXT"), text) == noErr) {
                uint32_t n = data_of(text, name, sizeof name - 1);
                name[n < sizeof name - 1 ? n : sizeof name - 1] = 0;
            }
            drop(nm);
            drop(text);
        }
        bool folder = kocl == T("cfol") || kocl == T("ctnr");
        if (!err && kocl == T("alia")) {
            /* make new alias file at a folder to an item (Mac OS 8's Add
             * Alias to Apple Menu) */
            target to;
            memset(&to, 0, sizeof to);
            err = get_key(evt, T("to  "), p) ? resolve(p, &to, 0) : errAENoSuchObject;
            if (!err && (to.it.n != 1 || to.prop))
                err = errAENoSuchObject;
            if (!err)
                err = make_alias_file(to.it.paths[0], dir, path, sizeof path);
            clear(&to.it);
        } else if (!err && !folder && kocl != T("file") && kocl != T("docf") && kocl != T("cobj"))
            err = errAECantHandleClass;
        else if (!err) {
            unique(dir, name[0] ? name : folder ? "untitled folder" : "untitled", path, sizeof path);
            err = folder ? fm_create_dir(path) : fm_create_file(path);
        }
        if (!err) {
            items one;
            memset(&one, 0, sizeof one);
            add(&one, path);
            answered = items_desc(&one, false, out);
            clear(&one);
        }
    } else if (cls == T("core") && (id == T("move") || id == T("clon") || id == T("delo"))) {
        char dir[1024];
        if (id == T("delo"))
            err = special(T("trsh"), dir, sizeof dir) ? noErr : errAENoSuchObject;
        else if (get_key(evt, T("insh"), p))
            err = container_of(p, dir, sizeof dir);
        else if (id == T("move"))
            err = errAENoSuchObject; /* (to: is wanted) */
        else
            dir[0] = 0; /* duplicated in its own folder */
        bool replacing = false;
        if (id == T("clon") && get_key(evt, T("alrp"), p)) {
            uint8_t b = 0;
            gaddr yes = desc();
            if (tb_AECoerceDesc(p, (int32_t)T("bool"), yes) == noErr)
                data_of(yes, &b, 1);
            drop(yes);
            replacing = b != 0;
        }
        items moved;
        memset(&moved, 0, sizeof moved);
        for (int i = 0; i < t.it.n && !err; i++) {
            const char *from = t.it.paths[i];
            if (fm_is_volume_root(from)) {
                err = errAENotModifiable;
                break;
            }
            char dest[1024];
            if (id == T("clon")) {
                char here[1024], nm[64], copy[80];
                snprintf(here, sizeof here, "%s", from);
                char *slash = strrchr(here, '/');
                if (slash)
                    *slash = 0;
                mac_name(from, nm, sizeof nm);
                snprintf(copy, sizeof copy, dir[0] && strcmp(dir, here) ? "%s" : "%.26s copy", nm);
                /* replacing: an item of the name there goes first */
                if (replacing && dir[0] && strcmp(dir, here)) {
                    char hn[512], existing[1024];
                    macroman_to_utf8((const uint8_t *)copy, strlen(copy), hn, sizeof hn);
                    for (char *c = hn; *c; c++)
                        if (*c == '/')
                            *c = ':';
                    fm_child_path(dir, hn, existing, sizeof existing);
                    if (fm_info_of(existing, &(fm_info){ 0 }))
                        err = delete_tree(existing, 0);
                }
                unique(dir[0] ? dir : here, copy, dest, sizeof dest);
                if (!err)
                    err = copy_tree(from, dest, 0);
            } else {
                /* (a name the destination has already: kept apart, as the
                 * Finder's Trash numbered its items) */
                char nm[64];
                mac_name(from, nm, sizeof nm);
                unique(dir, nm, dest, sizeof dest);
                char moved_to[1024];
                err = fm_move(from, dir, moved_to, sizeof moved_to);
                if (err == dupFNErr) {
                    char parent[1024], renamed[1024];
                    snprintf(parent, sizeof parent, "%s", from);
                    char *slash = strrchr(parent, '/');
                    if (slash)
                        *slash = 0;
                    const char *base = strrchr(dest, '/');
                    snprintf(renamed, sizeof renamed, "%s%s", parent, base ? base : "/x");
                    err = fm_rename(from, renamed);
                    if (!err)
                        err = fm_move(renamed, dir, moved_to, sizeof moved_to);
                }
                if (!err)
                    snprintf(dest, sizeof dest, "%s", moved_to);
            }
            if (!err)
                add(&moved, dest);
        }
        if (!err)
            answered = items_desc(&moved, t.many || t.it.n != 1, out);
        clear(&moved);
    } else if (cls == T("fndr") && id == T("empt")) {
        char trash[1024];
        if (special(T("trsh"), trash, sizeof trash)) {
            items in;
            memset(&in, 0, sizeof in);
            children(trash, T("cobj"), &in);
            for (int i = 0; i < in.n; i++)
                delete_tree(in.paths[i], 0);
            clear(&in);
        }
    } else if (cls == T("aevt") && id == T("odoc")) {
        for (int i = 0; i < t.it.n; i++) {
            int16_t e = open_one ? open_one(t.it.paths[i]) : noErr;
            if (e && !err)
                err = e;
        }
    } else {
        /* reveal, select: there is no Finder window to show them in; that
         * they are there is what is checked */
        if (!t.it.n && !t.app)
            err = errAENoSuchObject;
    }
    if (err && !msg[0])
        snprintf(msg, sizeof msg, err == errAENoSuchObject || err == fnfErr ? "Can't get the item." : "The Finder couldn't do that (%d).", err);
done:
    LOGF(LOG_TRAPS, "  the Finder's suite: %.4s/%.4s -> %d\n", (const char *)&(uint32_t){ __builtin_bswap32(cls) },
         (const char *)&(uint32_t){ __builtin_bswap32(id) }, err);
    fm_volume_changed();
    if (reply && rd32(reply + AEDesc_descriptorType_off) == T("aevt")) {
        if (answered)
            tb_AEPutParamDesc(reply, (int32_t)T("----"), out);
        if (err) {
            gaddr e = desc();
            if (make_code(T("long"), (uint32_t)(int32_t)err, e))
                put(reply, T("errn"), e);
            drop(e);
            error_text(reply, msg);
        }
    }
    clear(&t.it);
    drop(direct);
    drop(out);
    drop(p);
    return err && !(reply && rd32(reply + AEDesc_descriptorType_off) == T("aevt")) ? err : noErr;
}

/* A run of Apple's Finder that had no answer for properties of a
 * process or an item: Finder 8.1 has no such property (pALL, 9's qpro)
 * and takes `properties of x`, which AppleScript then compiles from its
 * own class of that plural name as every property of x, as asking for no
 * property, answering {} (as 9.1 answers qpro of a process).  The record
 * this suite gives, of the same objects found as the Finder lists them
 * (its processes without itself); a list of them for several.  The new
 * result, or the Finder's when it isn't that. */
int16_t finder_suite_properties(gaddr evt, gaddr reply, int16_t result)
{
    if (!reply || rd32(reply + AEDesc_descriptorType_off) != T("aevt"))
        return result;
    gaddr type = tb_NewPtr(4, false, true), size = tb_NewPtr(4, false, true), b4 = tb_NewPtr(4, false, true);
    tb_AEGetAttributePtr(evt, (int32_t)T("evcl"), (int32_t)T("type"), type, b4, 4, size);
    uint32_t cls = rd32(b4);
    tb_AEGetAttributePtr(evt, (int32_t)T("evid"), (int32_t)T("type"), type, b4, 4, size);
    uint32_t id = rd32(b4);
    int32_t errn = result;
    if (!errn && tb_AEGetParamPtr(reply, (int32_t)T("errn"), (int32_t)T("long"), type, b4, 4, size) == noErr)
        errn = (int32_t)rd32(b4);
    tb_DisposePtr(type);
    tb_DisposePtr(size);
    tb_DisposePtr(b4);
    if (cls != T("core") || id != T("getd"))
        return result;
    gaddr direct = desc(), rec = desc(), want = desc(), form = desc(), seld = desc(), from = desc(), ans = desc();
    bool props = false, nothing = errn != noErr;
    if (get_key(evt, T("----"), direct) && dtype(direct) == T("obj ") &&
        tb_AECoerceDesc(direct, (int32_t)T("reco"), rec) == noErr && get_key(rec, T("want"), want) &&
        get_key(rec, T("form"), form) && get_key(rec, T("seld"), seld) && get_key(rec, T("from"), from)) {
        uint32_t f = code_of(form), sl = code_of(seld);
        props = (f == T("prop") && (sl == T("pALL") || sl == T("qpro"))) ||
                (code_of(want) == T("prop") && f == T("indx") && dtype(seld) == T("abso") && sl == T("all "));
    }
    if (props && !nothing) {
        /* answered: only an empty list or record is no answer */
        gaddr cnt = tb_NewPtr(4, false, true);
        uint32_t at = get_key(reply, T("----"), ans) ? dtype(ans) : 0;
        nothing = !at || ((at == T("list") || at == T("reco")) && tb_AECountItems(ans, cnt) == noErr && rd32(cnt) == 0);
        tb_DisposePtr(cnt);
    }
    target t;
    memset(&t, 0, sizeof t);
    int16_t err = props && nothing && dtype(from) != T("null") ? resolve(from, &t, 0) : errAENoSuchObject;
    if (!err && !t.prop && !t.app && t.it.n) {
        gaddr out = desc(), one = desc();
        bool list = t.many || t.it.n > 1;
        if (list)
            err = tb_AECreateList(0, 0, 0, out) == noErr ? noErr : memFullErr;
        for (int i = 0; i < t.it.n && !err; i++) {
            err = all_props(t.it.paths[i], list ? one : out);
            if (!err && list)
                tb_AEPutDesc(out, 0, one);
            if (list)
                tb_AEDisposeDesc(one);
        }
        if (!err) {
            tb_AEDeleteParam(reply, (int32_t)T("errn"));
            tb_AEDeleteParam(reply, (int32_t)T("errs"));
            tb_AEPutParamDesc(reply, (int32_t)T("----"), out);
            result = noErr;
        }
        drop(out);
        drop(one);
    }
    clear(&t.it);
    drop(direct);
    drop(rec);
    drop(want);
    drop(form);
    drop(seld);
    drop(from);
    drop(ans);
    return result;
}
