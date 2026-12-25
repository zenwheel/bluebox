/*
 * The ColorSync Manager, 2.x as Mac OS 8.6 had it (2.6.1; 2.5 for 68k
 * programs): its calls for PowerPC programs (the ColorSync library) and
 * 68k ones (_CMDispatch), from Generators/defs/colorsync.yaml.
 *
 *  - Profiles are ICC profiles, from a file, a handle, a pointer, a
 *    buffer or the program's access procedure, or new in memory.  A
 *    profile reference is a block in the program's heap holding a copy of
 *    the profile's bytes (a handle) and where it came from; changes go
 *    back there on CMUpdateProfile.  Its elements (tags) are read and
 *    written in place, or the profile rebuilt around a changed one.
 *  - The ColorSync Profiles folder is in the System Folder (FindFolder's
 *    'prof').  Blue Box puts two profiles of its own there when a program
 *    first looks: "sRGB Profile", the system (display) profile, the screen
 *    being drawn as sRGB, and "Generic Gray Profile" (colorsync_xform.c
 *    makes both).  Searches and iterations read the folder, its folders
 *    too.  The system profile and the defaults by space, use and display
 *    that programs set are kept for the session, by file.
 *  - A color world keeps copies of its profiles' bytes and how each is
 *    used; each match builds the transform from them (matrix and tone
 *    curves, gray curves, lut8, lut16 and ICC 4's lutAtoB and lutBtoA
 *    tables, the PCS's conversions)
 *    and runs the colors, bitmaps or pixel maps through it.  A world
 *    between one profile and itself, or of profiles whose tables aren't
 *    read here, changes nothing (but a color's space, where the ends'
 *    differ).
 *  - QuickDraw matching (NCMBeginMatching, the matched pictures and
 *    their comments) matches the colours drawn into the port, from the
 *    source profile to the destination's (see "QuickDraw matching").
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "bbmem.h"
#include "colorsync.h"
#include "filemgr_internal.h"
#include "tb_internal.h"

#define SIG CS_SIG

enum {
    unimpErr = -4,
    userCanceledErr = -128,
    dupFNErr = -48,
    kCSVersionPPC = 0x0261, /* ColorSync 2.6.1, Mac OS 8.6's */
    kCSVersion68k = 0x0250, /* 2.5, the last for 68k Macs (Mac OS 8.1) */
    kDefaultCMM = 0x6170706C, /* 'appl', the default CMM's signature */
};

/* Profile locations (CMProfileLocation: a type, then the union). */
enum {
    cmNoProfileBase = 0,
    cmFileBasedProfile = 1,
    cmHandleBasedProfile = 2,
    cmPtrBasedProfile = 3,
    cmProcedureBasedProfile = 4,
    cmPathBasedProfile = 5,
    cmBufferBasedProfile = 6,
    LOC_ORIGINAL = 72,  /* cmOriginalProfileLocationSize: the type and an FSSpec */
    LOC_CURRENT = 258,  /* cmCurrentProfileLocationSize: with ColorSync 3's path */
};

/* A profile reference: a block in the heap. */
enum {
    PR_MAGIC = 0, /* 'cspr' */
    PR_REFS = 4,
    PR_DATA = 8,  /* the profile's bytes, a handle */
    PR_FLAGS = 12,
    PR_LOC = 16,  /* where it is (LOC_CURRENT bytes) */
    PR_SIZE = PR_LOC + LOC_CURRENT + 2,
    PR_MODIFIED = 1,
};

/* A color world. */
enum {
    CW_MAGIC = 0, /* 'cswd' */
    CW_NSTEPS = 4,
    CW_FLAGS = 8,
    CW_IN = 12,   /* the spaces of its colors in and out */
    CW_OUT = 16,
    CW_STEPS = 20, /* each its kind, intent and profile bytes (a handle) */
    CW_STEP_SIZE = 12,
    CW_SIZE = CW_STEPS + CS_MAX_STEPS * CW_STEP_SIZE,
    CW_NAMED = 1, /* the first step is a named color profile's colors */
    CS_STEP_NAMED = 6,
};

/* A profile search's result: its record and the files found. */
enum {
    SR_MAGIC = 0, /* 'cssr' */
    SR_COUNT = 4,
    SR_RECORD = 8, /* the CMSearchRecord (44 bytes), or an identifier's header */
    SR_REFCON = 52,
    SR_KIND = 56,  /* 0 a search record, 1 a profile identifier (in SR_IDENT) */
    SR_IDENT = 60, /* the identifier's bytes, a handle */
    SR_FILES = 64,
    SR_FILE_SIZE = 72,
};

enum {
    MAGIC_PROFILE = SIG('c', 's', 'p', 'r'),
    MAGIC_WORLD = SIG('c', 's', 'w', 'd'),
    MAGIC_SEARCH = SIG('c', 's', 's', 'r'),
    MAGIC_MATCH = SIG('c', 's', 'm', 'r'),
    SPACE_RGB = SIG('R', 'G', 'B', ' '),
    SPACE_GRAY = SIG('G', 'R', 'A', 'Y'),
    SPACE_CMYK = SIG('C', 'M', 'Y', 'K'),
    SPACE_XYZ = SIG('X', 'Y', 'Z', ' '),
    SPACE_LAB = SIG('L', 'a', 'b', ' '),
    SPACE_LUV = SIG('L', 'u', 'v', ' '),
    SPACE_YXY = SIG('Y', 'x', 'y', ' '),
    SPACE_HSV = SIG('H', 'S', 'V', ' '),
    SPACE_HLS = SIG('H', 'L', 'S', ' '),
    TAG_DESC = SIG('d', 'e', 's', 'c'),
    CLASS_LINK = SIG('l', 'i', 'n', 'k'),
    CLASS_ABSTRACT = SIG('a', 'b', 's', 't'),
    CLASS_NAMED = SIG('n', 'm', 'c', 'l'),
    FOLDER_PROFILES = SIG('p', 'r', 'o', 'f'), /* kColorSyncProfilesFolderType */
};

/* The profiles programs chose, by file: the system profile (none: Blue
 * Box's sRGB) and the defaults by space, use and display. */
enum { CS_PATH = 1024, CS_DEFAULTS = 16 };
enum { DEF_SPACE = 1, DEF_USE, DEF_AVID };
static char cs_system_path[CS_PATH];
static struct {
    uint32_t kind, key;
    char path[CS_PATH];
} cs_defaults[CS_DEFAULTS];
/* The chosen profiles are read from the ColorSync Preferences file once,
 * the first time one is wanted or set after a boot (cs_load_prefs). */
static bool cs_loaded;

static void matching_reset(void);

void colorsync_reset(void)
{
    cs_system_path[0] = 0;
    memset(cs_defaults, 0, sizeof cs_defaults);
    cs_loaded = false;
    matching_reset();
}

/* ---- Guest memory ---- */

static gaddr new_ptr(uint32_t n) { return tb_NewPtr((int32_t)n, false, true); }

static gaddr new_handle_with(const uint8_t *data, uint32_t n)
{
    gaddr h = tb_NewHandle((int32_t)n, false, false);
    if (h && n)
        gput(rd32(h), data, n);
    return h;
}

static gaddr copy_handle(gaddr h)
{
    uint32_t n = (uint32_t)tb_GetHandleSize(h);
    gaddr c = tb_NewHandle((int32_t)n, false, false);
    if (c && n)
        gmemcpy(rd32(c), rd32(h), n);
    return c;
}

static bool set_handle_bytes(gaddr h, const uint8_t *data, uint32_t n)
{
    tb_SetHandleSize(h, (int32_t)n);
    if ((uint32_t)tb_GetHandleSize(h) != n)
        return false;
    if (n)
        gput(rd32(h), data, n);
    return true;
}

static void put_bool(gaddr p, bool v)
{
    if (p)
        wr8(p, v ? 1 : 0);
}

static void put32_opt(gaddr p, uint32_t v)
{
    if (p)
        wr32(p, v);
}

/* A handle's bytes as a blob: valid until memory moves. */
static cs_blob handle_blob(gaddr h)
{
    cs_blob b = { NULL, 0 };
    if (h && rd32(h)) {
        b.p = gptr(rd32(h));
        b.n = (uint32_t)tb_GetHandleSize(h);
    }
    return b;
}

/* A routine of the program's: a routine descriptor, 68k code, or (from
 * PowerPC code) a transition vector. */
static uint32_t call_proc(gaddr proc, uint32_t procinfo, const uint32_t *args, int n)
{
    return aem_call_proc(proc, procinfo, args, n);
}

enum {
    uppCMFlattenProcInfo = 0x00003FE0,
    uppCMBitmapCallBackProcInfo = 0x000003D0,
    uppCMConcatCallBackProcInfo = 0x000003D0,
    uppCMProfileFilterProcInfo = 0x000003D0,
    uppCMProfileAccessProcInfo = 0x0000FFE0,
    uppCMProfileIterateProcInfo = 0x000003E0,
    uppCMMIterateProcInfo = 0x000003E0,
};

/* ---- Host files ---- */

static uint8_t *read_host_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *data = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long n = ftell(f);
        if (n > 0 && n < 64L * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0) {
            data = bb_host_malloc((size_t)n);
            if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
                bb_host_free(data);
                data = NULL;
            }
            *size = (uint32_t)n;
        }
    }
    fclose(f);
    return data;
}

/* A file made a ColorSync profile ('prof', 'sync') with these bytes. */
static int16_t write_host_profile(const char *path, const uint8_t *data, uint32_t n)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        int16_t err = fm_create_file(path);
        if (err)
            return err;
        uint8_t finfo[16] = { 'p', 'r', 'o', 'f', 's', 'y', 'n', 'c' };
        fm_set_info(path, finfo, NULL, 0, 0);
    }
    FILE *f = fopen(path, "wb");
    if (!f)
        return ioErr;
    bool ok = fwrite(data, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    return ok ? noErr : ioErr;
}

static bool spec_path(gaddr spec, char *out, size_t outsize)
{
    return spec && fm_resolve((int16_t)rd16(spec + FSSpec_vRefNum_off), (int32_t)rd32(spec + FSSpec_parID_off),
                              spec + FSSpec_name_off, out, outsize) == noErr;
}

/* The ColorSync Profiles folder (made when missing). */
static bool profiles_folder(char *out, size_t outsize)
{
    return fm_find_folder(FOLDER_PROFILES, true, out, outsize) == noErr;
}

/* Blue Box's own profiles in the folder, made when missing. */
enum { OWN_SRGB, OWN_GRAY };

static bool own_profile(int which, char *path, size_t pathsize)
{
    char dir[CS_PATH];
    if (!profiles_folder(dir, sizeof dir))
        return false;
    snprintf(path, pathsize, "%s/%s", dir, which == OWN_SRGB ? "sRGB Profile" : "Generic Gray Profile");
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > 0)
        return true;
    uint32_t n = 0;
    uint8_t *data = which == OWN_SRGB ? cs_make_srgb(&n) : cs_make_gray(&n);
    if (!data)
        return false;
    int16_t err = write_host_profile(path, data, n);
    bb_host_free(data);
    return err == noErr;
}

/* ---- Profile references ---- */

static gaddr profile_data(gaddr prof)
{
    if (!prof || !mm_pointer_valid(prof) || rd32(prof + PR_MAGIC) != MAGIC_PROFILE)
        return 0;
    return rd32(prof + PR_DATA);
}

/* A new reference to these bytes (the handle becomes the reference's). */
static gaddr profile_new(gaddr data, gaddr loc)
{
    gaddr prof = new_ptr(PR_SIZE);
    if (!prof) {
        tb_DisposeHandle(data);
        return 0;
    }
    wr32(prof + PR_MAGIC, MAGIC_PROFILE);
    wr32(prof + PR_REFS, 1);
    wr32(prof + PR_DATA, data);
    if (loc) {
        uint16_t type = rd16(loc);
        uint32_t n = type == cmPathBasedProfile ? LOC_CURRENT : LOC_ORIGINAL;
        gmemcpy(prof + PR_LOC, loc, n);
    }
    return prof;
}

gaddr cs_profile_handle(gaddr prof) { return profile_data(prof); }

gaddr cs_profile_from_bytes(const uint8_t *p, uint32_t n)
{
    gaddr h = new_handle_with(p, n);
    return h ? profile_new(h, 0) : 0;
}

static void profile_dispose(gaddr prof)
{
    tb_DisposeHandle(rd32(prof + PR_DATA));
    wr32(prof + PR_MAGIC, 0);
    tb_DisposePtr(prof);
}

static uint32_t profile_header32(gaddr prof, uint32_t off)
{
    cs_blob b = handle_blob(profile_data(prof));
    return b.n >= off + 4 ? cs_be32(b.p + off) : 0;
}

/* Bytes read through a program's access procedure. */
static int32_t read_procedure(gaddr loc, gaddr *out)
{
    gaddr proc = rd32(loc + 2), refcon = rd32(loc + 6);
    gaddr size = new_ptr(4), head = new_ptr(128);
    int32_t err = memFullErr;
    gaddr h = 0;
    if (!size || !head)
        goto done;
    uint32_t a[5] = { 8 /* cmBeginAccess */, 0, size, 0, refcon };
    err = (int16_t)call_proc(proc, uppCMProfileAccessProcInfo, a, 5);
    if (err)
        goto done;
    a[0] = 1; /* cmOpenReadAccess */
    err = (int16_t)call_proc(proc, uppCMProfileAccessProcInfo, a, 5);
    if (!err) {
        wr32(size, 128);
        uint32_t r[5] = { 3 /* cmReadAccess */, 0, size, head, refcon };
        err = (int16_t)call_proc(proc, uppCMProfileAccessProcInfo, r, 5);
        uint32_t total = rd32(head);
        if (!err && (total < 132 || total > 64u * 1024 * 1024))
            err = cmInvalidProfile;
        if (!err && !(h = tb_NewHandle((int32_t)total, false, false)))
            err = memFullErr;
        if (!err) {
            tb_HLock(h);
            wr32(size, total);
            uint32_t all[5] = { 3, 0, size, rd32(h), refcon };
            err = (int16_t)call_proc(proc, uppCMProfileAccessProcInfo, all, 5);
            tb_HUnlock(h);
        }
        uint32_t c[5] = { 5 /* cmCloseAccess */, 0, size, 0, refcon };
        call_proc(proc, uppCMProfileAccessProcInfo, c, 5);
    }
    uint32_t e[5] = { 9 /* cmEndAccess */, 0, size, 0, refcon };
    call_proc(proc, uppCMProfileAccessProcInfo, e, 5);
done:
    if (err && h) {
        tb_DisposeHandle(h);
        h = 0;
    }
    *out = h;
    tb_DisposePtr(size);
    tb_DisposePtr(head);
    return err;
}

/* A location's profile bytes, in a new handle. */
static int32_t read_location(gaddr loc, gaddr *out)
{
    *out = 0;
    if (!loc)
        return paramErr;
    switch (rd16(loc)) {
    case cmFileBasedProfile: {
        char path[CS_PATH];
        if (!spec_path(loc + 2, path, sizeof path))
            return fnfErr;
        uint32_t n = 0;
        uint8_t *data = read_host_file(path, &n);
        if (!data)
            return fnfErr;
        *out = new_handle_with(data, n);
        bb_host_free(data);
        return *out ? noErr : memFullErr;
    }
    case cmHandleBasedProfile: {
        gaddr h = rd32(loc + 2);
        if (!h || !rd32(h))
            return paramErr;
        *out = copy_handle(h);
        return *out ? noErr : memFullErr;
    }
    case cmPtrBasedProfile:
    case cmBufferBasedProfile: {
        gaddr p = rd32(loc + 2);
        if (!p)
            return paramErr;
        uint32_t n = rd16(loc) == cmBufferBasedProfile ? rd32(loc + 6) : rd32(p);
        if (n < 132 || n > 64u * 1024 * 1024)
            return cmInvalidProfile;
        *out = tb_NewHandle((int32_t)n, false, false);
        if (!*out)
            return memFullErr;
        gmemcpy(rd32(*out), p, n);
        return noErr;
    }
    case cmProcedureBasedProfile: return read_procedure(loc, out);
    }
    return cmInvalidProfileLocation;
}

/* A profile's bytes to a location. */
static int32_t write_location(gaddr loc, gaddr data)
{
    uint32_t n = (uint32_t)tb_GetHandleSize(data);
    switch (rd16(loc)) {
    case cmFileBasedProfile: {
        char path[CS_PATH];
        if (!spec_path(loc + 2, path, sizeof path))
            return fnfErr;
        uint8_t *copy = bb_host_malloc(n ? n : 1);
        if (!copy)
            return memFullErr;
        gget(copy, rd32(data), n);
        int16_t err = write_host_profile(path, copy, n);
        bb_host_free(copy);
        return err;
    }
    case cmHandleBasedProfile: {
        gaddr h = rd32(loc + 2);
        if (!h)
            return paramErr;
        tb_SetHandleSize(h, (int32_t)n);
        if ((uint32_t)tb_GetHandleSize(h) != n)
            return memFullErr;
        gmemcpy(rd32(h), rd32(data), n);
        return noErr;
    }
    case cmPtrBasedProfile:
        if (!rd32(loc + 2))
            return paramErr;
        gmemcpy(rd32(loc + 2), rd32(data), n);
        return noErr;
    case cmBufferBasedProfile:
        if (!rd32(loc + 2) || rd32(loc + 6) < n)
            return paramErr;
        gmemcpy(rd32(loc + 2), rd32(data), n);
        return noErr;
    case cmProcedureBasedProfile: {
        gaddr proc = rd32(loc + 2), refcon = rd32(loc + 6), size = new_ptr(4);
        if (!size)
            return memFullErr;
        wr32(size, n);
        uint32_t a[5] = { 8 /* cmBeginAccess */, 0, size, 0, refcon };
        int32_t err = (int16_t)call_proc(proc, uppCMProfileAccessProcInfo, a, 5);
        if (!err) {
            a[0] = 2; /* cmOpenWriteAccess */
            err = (int16_t)call_proc(proc, uppCMProfileAccessProcInfo, a, 5);
            if (!err) {
                int8_t state = tb_HGetState(data);
                tb_HLock(data);
                wr32(size, n);
                uint32_t w[5] = { 4 /* cmWriteAccess */, 0, size, rd32(data), refcon };
                err = (int16_t)call_proc(proc, uppCMProfileAccessProcInfo, w, 5);
                tb_HSetState(data, state);
                uint32_t c[5] = { err ? 7u /* cmAbortWriteAccess */ : 5u /* cmCloseAccess */, 0, size, 0, refcon };
                int32_t e2 = (int16_t)call_proc(proc, uppCMProfileAccessProcInfo, c, 5);
                if (!err)
                    err = e2;
            }
            uint32_t e[5] = { 9 /* cmEndAccess */, 0, size, 0, refcon };
            call_proc(proc, uppCMProfileAccessProcInfo, e, 5);
        }
        tb_DisposePtr(size);
        return err;
    }
    case cmNoProfileBase: return noErr;
    }
    return cmInvalidProfileLocation;
}

/* Whether bytes are a profile Blue Box can open: an ICC (ColorSync 2) one
 * or a ColorSync 1.0 one (opened as itself, for its 1.0 elements). */
static bool openable(cs_blob b) { return cs_blob_valid(b) || (b.p && cs_is_cs1(b.p, b.n)); }

/* A profile opened from its location. */
static int32_t open_location(gaddr loc, gaddr *prof)
{
    gaddr data;
    int32_t err = read_location(loc, &data);
    if (err)
        return err;
    if (!openable(handle_blob(data))) {
        tb_DisposeHandle(data);
        return cmInvalidProfile;
    }
    *prof = profile_new(data, loc);
    return *prof ? noErr : memFullErr;
}

static int32_t open_path(const char *path, gaddr *prof)
{
    gaddr loc = new_ptr(LOC_CURRENT);
    if (!loc)
        return memFullErr;
    wr16(loc, cmFileBasedProfile);
    fm_spec_of_path(path, loc + 2);
    int32_t err = open_location(loc, prof);
    tb_DisposePtr(loc);
    return err;
}

/* A file-based profile's host path. */
static bool profile_path(gaddr prof, char *out, size_t outsize)
{
    return profile_data(prof) && rd16(prof + PR_LOC) == cmFileBasedProfile && spec_path(prof + PR_LOC + 2, out, outsize);
}

static int32_t open_own(int which, gaddr *prof)
{
    char path[CS_PATH];
    if (!own_profile(which, path, sizeof path))
        return cmProfileNotFound;
    return open_path(path, prof);
}

/* ---- Persistence ----
 *
 * The chosen profiles survive a restart, as classic ColorSync kept them
 * in the System Folder: the system (display) profile and the defaults by
 * space, use and display.  They live in "ColorSync Preferences" in the
 * Preferences folder (the resource prefs store kit_prefs_put/get keep,
 * the same the LaserWriter and Chooser use), which is on Blue Box's disk
 * and so is there the next run.  The system profile is a 'csys' resource
 * holding its path; the defaults are one 'cdef' resource, each entry its
 * kind, its key and its path.  A profile inside the System Folder keeps a
 * "SF/" path in place of the host's, so the choice stays good if the
 * volume's folder moves. */
void kit_prefs_put(const char *file, uint32_t type, int16_t id, const char *name, const void *data, size_t len);
uint8_t *kit_prefs_get(const char *file, uint32_t type, int16_t id, const char *name, size_t *len);

static const char CS_PREFS[] = "ColorSync Preferences";
enum { CS_T_SYS = CS_SIG('c', 's', 'y', 's'), CS_T_DEF = CS_SIG('c', 'd', 'e', 'f'), CS_PREFS_ID = 128 };

/* A chosen path as it is stored: a profile under the System Folder keeps
 * a "SF/" prefix in place of its host path. */
static void cs_store_form(const char *path, char *out, size_t size)
{
    const char *sys = fm_system_folder_host();
    size_t n = sys ? strlen(sys) : 0;
    if (n && !strncmp(path, sys, n) && path[n] == '/')
        snprintf(out, size, "SF/%s", path + n + 1);
    else
        snprintf(out, size, "%s", path);
}

/* The host path of a stored one: a "SF/" path is read from the System
 * Folder as it is now.  False if nothing is there. */
static bool cs_load_form(const char *stored, char *out, size_t size)
{
    if (!strncmp(stored, "SF/", 3))
        snprintf(out, size, "%s/%s", fm_system_folder_host(), stored + 3);
    else
        snprintf(out, size, "%s", stored);
    struct stat st;
    return stat(out, &st) == 0 && S_ISREG(st.st_mode);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* Keep the defaults in the one 'cdef' resource. */
static void cs_save_defaults(void)
{
    uint8_t buf[CS_DEFAULTS * (10 + CS_PATH)];
    size_t at = 2;
    uint16_t count = 0;
    for (int i = 0; i < CS_DEFAULTS; i++) {
        if (!cs_defaults[i].kind || !cs_defaults[i].path[0])
            continue;
        char stored[CS_PATH];
        cs_store_form(cs_defaults[i].path, stored, sizeof stored);
        size_t len = strlen(stored);
        if (at + 10 + len > sizeof buf)
            break;
        put_be32(buf + at, cs_defaults[i].kind);
        put_be32(buf + at + 4, cs_defaults[i].key);
        buf[at + 8] = (uint8_t)(len >> 8);
        buf[at + 9] = (uint8_t)len;
        memcpy(buf + at + 10, stored, len);
        at += 10 + len;
        count++;
    }
    buf[0] = (uint8_t)(count >> 8);
    buf[1] = (uint8_t)count;
    kit_prefs_put(CS_PREFS, CS_T_DEF, CS_PREFS_ID, NULL, buf, at);
}

static void cs_save_system(void)
{
    if (!cs_system_path[0])
        return;
    char stored[CS_PATH];
    cs_store_form(cs_system_path, stored, sizeof stored);
    kit_prefs_put(CS_PREFS, CS_T_SYS, CS_PREFS_ID, NULL, stored, strlen(stored));
}

/* Read the chosen profiles once after a boot (missing or unreadable:
 * none, so the defaults by space hold). */
static void cs_load_prefs(void)
{
    if (cs_loaded)
        return;
    cs_loaded = true;

    size_t n = 0;
    uint8_t *b = kit_prefs_get(CS_PREFS, CS_T_SYS, CS_PREFS_ID, NULL, &n);
    if (b) {
        char stored[CS_PATH], path[CS_PATH];
        snprintf(stored, sizeof stored, "%.*s", (int)(n < CS_PATH ? n : CS_PATH - 1), (const char *)b);
        if (cs_load_form(stored, path, sizeof path))
            snprintf(cs_system_path, sizeof cs_system_path, "%s", path);
        bb_free(b);
    }

    b = kit_prefs_get(CS_PREFS, CS_T_DEF, CS_PREFS_ID, NULL, &n);
    if (b && n >= 2) {
        uint16_t count = (uint16_t)(b[0] << 8 | b[1]);
        size_t at = 2;
        int slot = 0;
        for (uint16_t i = 0; i < count && slot < CS_DEFAULTS; i++) {
            if (at + 10 > n)
                break;
            uint32_t kind = cs_be32(b + at), key = cs_be32(b + at + 4);
            size_t len = (size_t)(b[at + 8] << 8 | b[at + 9]);
            at += 10;
            if (at + len > n || len >= CS_PATH)
                break;
            char stored[CS_PATH], path[CS_PATH];
            snprintf(stored, sizeof stored, "%.*s", (int)len, (const char *)(b + at));
            at += len;
            if (!cs_load_form(stored, path, sizeof path))
                continue;
            cs_defaults[slot].kind = kind;
            cs_defaults[slot].key = key;
            snprintf(cs_defaults[slot].path, CS_PATH, "%s", path);
            slot++;
        }
    }
    bb_free(b);
}

static int32_t open_system(gaddr *prof)
{
    cs_load_prefs();
    if (cs_system_path[0] && open_path(cs_system_path, prof) == noErr)
        return noErr;
    return open_own(OWN_SRGB, prof);
}

/* A profile given or, for none, the system profile; *opened says to
 * close it after. */
static int32_t profile_or_system(gaddr prof, gaddr *out, bool *opened)
{
    *opened = false;
    if (prof) {
        *out = prof;
        return profile_data(prof) ? noErr : paramErr;
    }
    int32_t err = open_system(out);
    *opened = err == noErr;
    return err;
}

int32_t tb_CMOpenProfile(gaddr prof, gaddr theProfile)
{
    if (!prof)
        return paramErr;
    gaddr p = 0;
    int32_t err = open_location(theProfile, &p);
    wr32(prof, err ? 0 : p);
    return err;
}

/* An empty profile of ColorSync 2.1's header. */
int32_t tb_CMNewProfile(gaddr prof, gaddr theProfile)
{
    if (!prof)
        return paramErr;
    uint8_t head[132] = { 0 };
    head[3] = 132;
    head[8] = 0x02, head[9] = 0x10;
    memcpy(head + 36, "acspAPPL", 8);
    static const uint8_t d50[12] = { 0, 0, 0xF6, 0xD6, 0, 1, 0, 0, 0, 0, 0xD3, 0x2D };
    memcpy(head + 68, d50, 12);
    gaddr data = new_handle_with(head, sizeof head);
    if (!data)
        return memFullErr;
    gaddr loc = theProfile && rd16(theProfile) != cmNoProfileBase ? theProfile : 0;
    gaddr p = profile_new(data, loc);
    if (!p)
        return memFullErr;
    wr32(p + PR_FLAGS, PR_MODIFIED);
    wr32(prof, p);
    return noErr;
}

int32_t tb_CMCloseProfile(gaddr prof)
{
    if (!profile_data(prof))
        return paramErr;
    uint32_t refs = rd32(prof + PR_REFS);
    if (refs > 1)
        wr32(prof + PR_REFS, refs - 1);
    else
        profile_dispose(prof);
    return noErr;
}

int32_t tb_CMCloneProfileRef(gaddr prof)
{
    if (!profile_data(prof))
        return paramErr;
    wr32(prof + PR_REFS, rd32(prof + PR_REFS) + 1);
    return noErr;
}

int32_t tb_CMGetProfileRefCount(gaddr prof, gaddr count)
{
    if (!profile_data(prof) || !count)
        return paramErr;
    wr32(count, rd32(prof + PR_REFS));
    return noErr;
}

int32_t tb_CMProfileModified(gaddr prof, gaddr modified)
{
    if (!profile_data(prof))
        return paramErr;
    put_bool(modified, rd32(prof + PR_FLAGS) & PR_MODIFIED);
    return noErr;
}

int32_t tb_CMUpdateProfile(gaddr prof)
{
    gaddr data = profile_data(prof);
    if (!data)
        return paramErr;
    int32_t err = write_location(prof + PR_LOC, data);
    if (!err)
        wr32(prof + PR_FLAGS, rd32(prof + PR_FLAGS) & ~(uint32_t)PR_MODIFIED);
    return err;
}

int32_t tb_CMCopyProfile(gaddr targetProf, gaddr targetLocation, gaddr srcProf)
{
    gaddr data = profile_data(srcProf);
    if (!data)
        return paramErr;
    gaddr copy = copy_handle(data);
    if (!copy)
        return memFullErr;
    gaddr loc = targetLocation && rd16(targetLocation) != cmNoProfileBase ? targetLocation : 0;
    int32_t err = loc ? write_location(loc, copy) : noErr;
    if (err || !targetProf) {
        tb_DisposeHandle(copy);
        if (targetProf)
            wr32(targetProf, 0);
        return err;
    }
    gaddr p = profile_new(copy, loc);
    wr32(targetProf, p);
    return p ? noErr : memFullErr;
}

int32_t tb_CMGetProfileLocation(gaddr prof, gaddr theProfile)
{
    if (!profile_data(prof) || !theProfile)
        return paramErr;
    gmemcpy(theProfile, prof + PR_LOC, LOC_ORIGINAL);
    return noErr;
}

int32_t tb_NCMGetProfileLocation(gaddr prof, gaddr theProfile, gaddr locationSize)
{
    if (!profile_data(prof) || !locationSize)
        return paramErr;
    if (!theProfile) {
        wr32(locationSize, LOC_CURRENT);
        return noErr;
    }
    uint32_t n = rd32(locationSize);
    gmemcpy(theProfile, prof + PR_LOC, n < LOC_CURRENT ? n : LOC_CURRENT);
    return noErr;
}

/* A ColorSync 1.0 profile (CMProfile) opened as itself has four elements
 * its header points to, read with the 1.0 element tags.  Its header is a
 * CMHeader (64 bytes): the size, CMM and version (0x0100), then at 12 the
 * color space, 16 the device class, 36 and 40 the name's and custom data's
 * offsets, 52 and 58 the white and black, 64 the chromaticities, 100 the
 * response (nine counts, then the data).  ColorSync 2 profiles have none
 * of these (their elements are in the tag table instead). */
enum {
    CS1_CHROM = SIG('c', 'h', 'r', 'm'), /* cmCS1ChromTag: the chromaticities */
    CS1_TRC = SIG('t', 'r', 'c', ' '),   /* cmCS1TRCTag: the response */
    CS1_NAME = SIG('n', 'a', 'm', 'e'),  /* cmCS1NameTag: the name (a CMIString) */
    CS1_CUST = SIG('c', 'u', 's', 't'),  /* cmCS1CustTag: the custom data */
};

/* The bytes of a profile reference when it is a ColorSync 1.0 profile. */
static bool profile_cs1(gaddr prof, cs_blob *b)
{
    *b = handle_blob(profile_data(prof));
    return b->p && cs_is_cs1(b->p, b->n);
}

/* A 1.0 profile's element: its place in the bytes, or false when the
 * profile has no such element.  Chromaticities only for an RGB profile;
 * the name and custom data only where the header points to them. */
static bool cs1_element(cs_blob b, uint32_t sig, uint32_t *off, uint32_t *size)
{
    switch (sig) {
    case CS1_CHROM:
        if (cs_be32(b.p + 12) != SIG('R', 'G', 'B', ' ') || b.n < 100)
            return false;
        *off = 64, *size = 36;
        return true;
    case CS1_TRC: {
        if (b.n < 118)
            return false;
        uint32_t total = 0;
        for (int i = 0; i < 9; i++)
            total += cs_be16(b.p + 100 + 2 * i);
        uint32_t sz = 18 + 2 * total;
        if ((uint64_t)100 + sz > b.n)
            return false;
        *off = 100, *size = sz;
        return true;
    }
    case CS1_NAME: {
        uint32_t at = cs_be32(b.p + 36);
        if (!at || (uint64_t)at + 3 > b.n)
            return false;
        uint32_t len = b.p[at + 2];
        if ((uint64_t)at + 3 + len > b.n)
            return false;
        *off = at, *size = 3 + len; /* the script word, then a Pascal string */
        return true;
    }
    case CS1_CUST: {
        uint32_t at = cs_be32(b.p + 40);
        if (!at || at >= b.n)
            return false;
        *off = at, *size = b.n - at;
        return true;
    }
    }
    return false;
}

/* The four 1.0 element tags, in the order they are read. */
#define CS1_SIGS { CS1_CHROM, CS1_TRC, CS1_NAME, CS1_CUST }

static uint32_t cs1_count(cs_blob b)
{
    const uint32_t sigs[4] = CS1_SIGS;
    uint32_t n = 0, off, size;
    for (int i = 0; i < 4; i++)
        if (cs1_element(b, sigs[i], &off, &size))
            n++;
    return n;
}

/* The signature of the index-th (from 1) present element, with its place;
 * 0 past the last. */
static uint32_t cs1_nth(cs_blob b, uint32_t index, uint32_t *off, uint32_t *size)
{
    const uint32_t sigs[4] = CS1_SIGS;
    uint32_t k = 0;
    for (int i = 0; i < 4; i++)
        if (cs1_element(b, sigs[i], off, size) && ++k == index)
            return sigs[i];
    return 0;
}

/* The tags a profile must have for its class and space to be used. */
int32_t tb_CMValidateProfile(gaddr prof, gaddr valid, gaddr preferredCMMnotfound)
{
    gaddr data = profile_data(prof);
    if (!data)
        return paramErr;
    cs_blob b = handle_blob(data), t;
    if (b.p && cs_is_cs1(b.p, b.n)) { /* a 1.0 profile: its response reads */
        uint32_t off, size;
        put_bool(valid, cs1_element(b, CS1_TRC, &off, &size));
        put_bool(preferredCMMnotfound, false);
        return noErr;
    }
    bool ok = cs_blob_valid(b) && cs_blob_tag(b, TAG_DESC, &t) && cs_blob_tag(b, SIG('w', 't', 'p', 't'), &t);
    if (ok) {
        uint32_t cls = cs_be32(b.p + 12), space = cs_be32(b.p + 16);
        bool a2b = cs_blob_tag(b, SIG('A', '2', 'B', '0'), &t);
        if (cls == CLASS_LINK || cls == CLASS_ABSTRACT)
            ok = a2b;
        else if (cls == CLASS_NAMED)
            ok = cs_blob_tag(b, SIG('n', 'c', 'l', '2'), &t);
        else if (space == SPACE_GRAY)
            ok = a2b || cs_blob_tag(b, SIG('k', 'T', 'R', 'C'), &t);
        else if (space == SPACE_RGB && !a2b)
            ok = cs_blob_tag(b, SIG('r', 'X', 'Y', 'Z'), &t) && cs_blob_tag(b, SIG('g', 'X', 'Y', 'Z'), &t) &&
                 cs_blob_tag(b, SIG('b', 'X', 'Y', 'Z'), &t) && cs_blob_tag(b, SIG('r', 'T', 'R', 'C'), &t) &&
                 cs_blob_tag(b, SIG('g', 'T', 'R', 'C'), &t) && cs_blob_tag(b, SIG('b', 'T', 'R', 'C'), &t);
        else
            ok = a2b || space == SPACE_LAB || space == SPACE_XYZ;
    }
    put_bool(valid, ok);
    uint32_t cmm = cs_blob_valid(b) ? cs_be32(b.p + 4) : 0;
    put_bool(preferredCMMnotfound, cmm && cmm != kDefaultCMM);
    return noErr;
}

/* ---- Headers and elements ---- */

int32_t tb_CMGetProfileHeader(gaddr prof, gaddr header)
{
    gaddr data = profile_data(prof);
    if (!data || !header)
        return paramErr;
    cs_blob b;
    if (profile_cs1(prof, &b)) { /* a 1.0 profile's header is a 64-byte CMHeader */
        uint32_t n = b.n < 128 ? b.n : 128;
        gmemcpy(header, rd32(data), n);
        for (uint32_t i = n; i < 128; i++)
            wr8(header + i, 0);
        return noErr;
    }
    gmemcpy(header, rd32(data), 128);
    return noErr;
}

static void mark_modified(gaddr prof) { wr32(prof + PR_FLAGS, rd32(prof + PR_FLAGS) | PR_MODIFIED); }

int32_t tb_CMSetProfileHeader(gaddr prof, gaddr header)
{
    gaddr data = profile_data(prof);
    if (!data || !header)
        return paramErr;
    cs_blob b;
    if (profile_cs1(prof, &b)) /* a 1.0 profile can't be modified */
        return cmCantCopyModifiedV1Profile;
    gmemcpy(rd32(data) + 4, header + 4, 124); /* its size stays the bytes' */
    mark_modified(prof);
    return noErr;
}

typedef struct {
    uint32_t sig, off, size;
} tag_ref;

/* A profile's tag table, read into the host (count returned, at most max). */
static uint32_t read_tags(cs_blob b, tag_ref *tags, uint32_t max)
{
    if (!cs_blob_valid(b))
        return 0;
    uint32_t count = cs_be32(b.p + 128);
    if (count > max)
        count = max;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = b.p + 132 + 12 * i;
        tags[i].sig = cs_be32(e), tags[i].off = cs_be32(e + 4), tags[i].size = cs_be32(e + 8);
        if (tags[i].off > b.n || tags[i].size > b.n - tags[i].off)
            tags[i].off = tags[i].size = 0;
    }
    return count;
}

enum { MAX_TAGS = 512 };

/* The profile rebuilt: tag `sig` given new bytes (data, n), removed
 * (remove), or made to share `ref`'s; the other tags kept, those sharing
 * data still sharing it. */
static int32_t rebuild(gaddr prof, uint32_t sig, const uint8_t *data, uint32_t n, bool remove, uint32_t ref)
{
    gaddr h = profile_data(prof);
    cs_blob old = handle_blob(h);
    if (!cs_blob_valid(old))
        return cmInvalidProfile;
    tag_ref *tags = bb_host_calloc(MAX_TAGS + 1, sizeof *tags);
    uint8_t *src = bb_host_malloc(old.n);
    if (!tags || !src) {
        bb_host_free(tags);
        bb_host_free(src);
        return memFullErr;
    }
    memcpy(src, old.p, old.n);
    old.p = src;
    uint32_t count = read_tags(old, tags, MAX_TAGS), found = count;
    for (uint32_t i = 0; i < count; i++)
        if (tags[i].sig == sig)
            found = i;
    int32_t err = noErr;
    tag_ref shared = { 0 };
    if (ref) {
        uint32_t r = count;
        for (uint32_t i = 0; i < count; i++)
            if (tags[i].sig == ref)
                r = i;
        if (r == count)
            err = cmElementTagNotFound;
        else
            shared = tags[r];
    }
    if (remove && found == count)
        err = cmElementTagNotFound;
    if (err) {
        bb_host_free(tags);
        bb_host_free(src);
        return err;
    }
    /* The new tag list: the old, the changed one in its place or last. */
    const uint32_t NEW = 0xFFFFFFFF;
    if (remove) {
        memmove(&tags[found], &tags[found + 1], (count - found - 1) * sizeof *tags);
        count--;
    } else {
        if (found == count)
            count++;
        tags[found].sig = sig;
        tags[found].off = ref ? shared.off : NEW;
        tags[found].size = ref ? shared.size : n;
    }
    uint32_t cap = 132 + 12 * count + old.n + n + 4 * count + 16, len = 132 + 12 * count;
    uint8_t *out = bb_host_calloc(1, cap);
    uint32_t *placed = bb_host_calloc(count + 1, sizeof *placed);
    if (!out || !placed) {
        bb_host_free(out);
        bb_host_free(placed);
        bb_host_free(tags);
        bb_host_free(src);
        return memFullErr;
    }
    memcpy(out, src, 128);
    out[128] = (uint8_t)(count >> 24), out[129] = (uint8_t)(count >> 16), out[130] = (uint8_t)(count >> 8),
    out[131] = (uint8_t)count;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = 0;
        for (uint32_t j = 0; j < i && !at; j++) /* data another tag already placed */
            if (tags[j].off == tags[i].off && tags[j].size == tags[i].size && tags[i].off != NEW)
                at = placed[j];
        if (!at) {
            len = (len + 3) & ~3u;
            at = len;
            if (tags[i].off == NEW) {
                if (data)
                    memcpy(out + at, data, n);
            } else
                memcpy(out + at, src + tags[i].off, tags[i].size);
            len += tags[i].size;
        }
        placed[i] = at;
        uint8_t *e = out + 132 + 12 * i;
        uint32_t v[3] = { tags[i].sig, at, tags[i].size };
        for (int k = 0; k < 3; k++)
            e[4 * k] = (uint8_t)(v[k] >> 24), e[4 * k + 1] = (uint8_t)(v[k] >> 16), e[4 * k + 2] = (uint8_t)(v[k] >> 8),
                          e[4 * k + 3] = (uint8_t)v[k];
    }
    out[0] = (uint8_t)(len >> 24), out[1] = (uint8_t)(len >> 16), out[2] = (uint8_t)(len >> 8), out[3] = (uint8_t)len;
    err = set_handle_bytes(h, out, len) ? noErr : memFullErr;
    if (!err)
        mark_modified(prof);
    bb_host_free(out);
    bb_host_free(placed);
    bb_host_free(tags);
    bb_host_free(src);
    return err;
}

/* A tag's place in the profile's bytes. */
static bool find_tag(gaddr prof, uint32_t sig, uint32_t *off, uint32_t *size)
{
    cs_blob b = handle_blob(profile_data(prof)), t;
    if (!cs_blob_valid(b))
        return false;
    uint32_t count = cs_be32(b.p + 128);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = b.p + 132 + 12 * i;
        if (cs_be32(e) == sig) {
            *off = cs_be32(e + 4), *size = cs_be32(e + 8);
            return *off <= b.n && *size <= b.n - *off;
        }
    }
    (void)t;
    return false;
}

int32_t tb_CMProfileElementExists(gaddr prof, int32_t tag, gaddr found)
{
    if (!profile_data(prof))
        return paramErr;
    uint32_t off, size;
    cs_blob b;
    if (profile_cs1(prof, &b)) {
        put_bool(found, cs1_element(b, (uint32_t)tag, &off, &size));
        return noErr;
    }
    put_bool(found, find_tag(prof, tag, &off, &size));
    return noErr;
}

int32_t tb_CMCountProfileElements(gaddr prof, gaddr elementCount)
{
    cs_blob b = handle_blob(profile_data(prof));
    if (!b.p || !elementCount)
        return paramErr;
    if (cs_is_cs1(b.p, b.n))
        wr32(elementCount, cs1_count(b));
    else
        wr32(elementCount, cs_blob_valid(b) ? cs_be32(b.p + 128) : 0);
    return noErr;
}

int32_t tb_CMGetProfileElement(gaddr prof, int32_t tag, gaddr elementSize, gaddr elementData)
{
    gaddr data = profile_data(prof);
    if (!data || !elementSize)
        return paramErr;
    uint32_t off, size;
    cs_blob b;
    if (profile_cs1(prof, &b)) {
        if (!cs1_element(b, (uint32_t)tag, &off, &size))
            return cmElementTagNotFound;
    } else if (!find_tag(prof, tag, &off, &size))
        return cmElementTagNotFound;
    if (elementData) {
        uint32_t room = rd32(elementSize);
        if (room < size)
            size = room;
        gmemcpy(elementData, rd32(data) + off, size);
    }
    wr32(elementSize, size);
    return noErr;
}

int32_t tb_CMGetPartialProfileElement(gaddr prof, int32_t tag, uint32_t offset, gaddr byteCount, gaddr elementData)
{
    gaddr data = profile_data(prof);
    if (!data || !byteCount || !elementData)
        return paramErr;
    uint32_t off, size;
    cs_blob b;
    if (profile_cs1(prof, &b)) {
        if (!cs1_element(b, (uint32_t)tag, &off, &size))
            return cmElementTagNotFound;
    } else if (!find_tag(prof, tag, &off, &size))
        return cmElementTagNotFound;
    if (offset > size)
        return paramErr;
    uint32_t n = rd32(byteCount);
    if (n > size - offset)
        n = size - offset;
    gmemcpy(elementData, rd32(data) + off + offset, n);
    wr32(byteCount, n);
    return noErr;
}

/* A 1.0 profile can't be modified; its elements are read only. */
static bool profile_is_cs1(gaddr prof)
{
    cs_blob b;
    return profile_cs1(prof, &b);
}

int32_t tb_CMSetProfileElement(gaddr prof, int32_t tag, uint32_t elementSize, gaddr elementData)
{
    if (!profile_data(prof) || (!elementData && elementSize))
        return paramErr;
    if (profile_is_cs1(prof))
        return cmCantCopyModifiedV1Profile;
    uint8_t *copy = bb_host_malloc(elementSize ? elementSize : 1);
    if (!copy)
        return memFullErr;
    if (elementSize)
        gget(copy, elementData, elementSize);
    int32_t err = rebuild(prof, tag, copy, elementSize, false, 0);
    bb_host_free(copy);
    return err;
}

/* Room for an element, its bytes after those it had zero, to be filled
 * by CMSetPartialProfileElement. */
int32_t tb_CMSetProfileElementSize(gaddr prof, int32_t tag, uint32_t elementSize)
{
    gaddr data = profile_data(prof);
    if (!data)
        return paramErr;
    if (profile_is_cs1(prof))
        return cmCantCopyModifiedV1Profile;
    uint8_t *bytes = bb_host_calloc(1, elementSize ? elementSize : 1);
    if (!bytes)
        return memFullErr;
    uint32_t off, size;
    if (find_tag(prof, tag, &off, &size))
        gget(bytes, rd32(data) + off, size < elementSize ? size : elementSize);
    int32_t err = rebuild(prof, tag, bytes, elementSize, false, 0);
    bb_host_free(bytes);
    return err;
}

int32_t tb_CMSetPartialProfileElement(gaddr prof, int32_t tag, uint32_t offset, uint32_t byteCount, gaddr elementData)
{
    gaddr data = profile_data(prof);
    if (!data || !elementData)
        return paramErr;
    if (profile_is_cs1(prof))
        return cmCantCopyModifiedV1Profile;
    uint32_t off, size;
    if (!find_tag(prof, tag, &off, &size))
        return cmElementTagNotFound;
    if (offset > size || byteCount > size - offset)
        return paramErr;
    gmemcpy(rd32(data) + off + offset, elementData, byteCount);
    mark_modified(prof);
    return noErr;
}

int32_t tb_CMSetProfileElementReference(gaddr prof, int32_t elementTag, int32_t referenceTag)
{
    if (!profile_data(prof))
        return paramErr;
    if (profile_is_cs1(prof))
        return cmCantCopyModifiedV1Profile;
    return rebuild(prof, elementTag, NULL, 0, false, referenceTag);
}

int32_t tb_CMRemoveProfileElement(gaddr prof, int32_t tag)
{
    if (!profile_data(prof))
        return paramErr;
    if (profile_is_cs1(prof))
        return cmCantCopyModifiedV1Profile;
    return rebuild(prof, tag, NULL, 0, true, 0);
}

int32_t tb_CMGetIndProfileElementInfo(gaddr prof, uint32_t index, gaddr tag, gaddr elementSize, gaddr refs)
{
    cs_blob b = handle_blob(profile_data(prof));
    if (!b.p)
        return paramErr;
    if (cs_is_cs1(b.p, b.n)) {
        uint32_t off, size, sig = cs1_nth(b, index, &off, &size);
        if (!sig)
            return cmIndexRangeErr;
        put32_opt(tag, sig);
        put32_opt(elementSize, size);
        put_bool(refs, false);
        return noErr;
    }
    tag_ref tags[MAX_TAGS];
    uint32_t count = read_tags(b, tags, MAX_TAGS);
    if (index < 1 || index > count)
        return cmIndexRangeErr;
    const tag_ref *t = &tags[index - 1];
    bool shared = false;
    for (uint32_t i = 0; i < count; i++)
        if (i != index - 1 && tags[i].off == t->off && tags[i].size == t->size)
            shared = true;
    put32_opt(tag, t->sig);
    put32_opt(elementSize, t->size);
    put_bool(refs, shared);
    return noErr;
}

int32_t tb_CMGetIndProfileElement(gaddr prof, uint32_t index, gaddr elementSize, gaddr elementData)
{
    gaddr data = profile_data(prof);
    cs_blob b = handle_blob(data);
    if (!b.p || !elementSize)
        return paramErr;
    uint32_t off, size;
    if (cs_is_cs1(b.p, b.n)) {
        if (!cs1_nth(b, index, &off, &size))
            return cmIndexRangeErr;
    } else {
        tag_ref tags[MAX_TAGS];
        uint32_t count = read_tags(b, tags, MAX_TAGS);
        if (index < 1 || index > count)
            return cmIndexRangeErr;
        off = tags[index - 1].off, size = tags[index - 1].size;
    }
    if (elementData) {
        uint32_t room = rd32(elementSize);
        if (room < size)
            size = room;
        gmemcpy(elementData, rd32(data) + off, size);
    }
    wr32(elementSize, size);
    return noErr;
}

/* ---- Descriptions ---- */

typedef struct {
    char ascii[256];
    uint8_t mac[68]; /* a Pascal string */
    int16_t script;
    uint16_t uni[256];
    uint32_t nuni;
} description;

/* A profile's 'desc': textDescriptionType (ICC 2), multiLocalizedUnicode
 * (ICC 4), or plain text. */
static bool read_description(cs_blob b, description *d)
{
    memset(d, 0, sizeof *d);
    cs_blob t;
    if (!cs_blob_tag(b, TAG_DESC, &t))
        return false;
    uint32_t type = cs_be32(t.p);
    if (type == SIG('d', 'e', 's', 'c') && t.n >= 12) {
        uint32_t n = cs_be32(t.p + 8), at = 12;
        if (n > t.n - at)
            n = t.n - at;
        for (uint32_t i = 0; i < n && i < sizeof d->ascii - 1 && t.p[at + i]; i++)
            d->ascii[i] = (char)t.p[at + i];
        at += n;
        if (at + 8 <= t.n) {
            uint32_t un = cs_be32(t.p + at + 4);
            at += 8;
            for (uint32_t i = 0; i < un && at + 2 <= t.n; i++, at += 2)
                if (d->nuni < 256 && cs_be16(t.p + at))
                    d->uni[d->nuni++] = cs_be16(t.p + at);
        }
        if (at + 3 <= t.n) {
            d->script = (int16_t)cs_be16(t.p + at);
            uint32_t mn = t.p[at + 2];
            if (mn > 67)
                mn = 67;
            if (mn > t.n - at - 3)
                mn = t.n - at - 3;
            while (mn && !t.p[at + 3 + mn - 1]) /* the count may take in its NUL */
                mn--;
            d->mac[0] = (uint8_t)mn;
            memcpy(d->mac + 1, t.p + at + 3, mn);
        }
    } else if (type == SIG('m', 'l', 'u', 'c') && t.n >= 16) {
        uint32_t recs = cs_be32(t.p + 8), rsize = cs_be32(t.p + 12);
        if (recs && rsize >= 12 && 16 + rsize <= t.n) {
            uint32_t len = cs_be32(t.p + 16 + 4), off = cs_be32(t.p + 16 + 8);
            if (off <= t.n && len <= t.n - off)
                for (uint32_t i = 0; i + 1 < len && d->nuni < 256; i += 2)
                    d->uni[d->nuni++] = cs_be16(t.p + off + i);
        }
        for (uint32_t i = 0; i < d->nuni && i < sizeof d->ascii - 1; i++)
            d->ascii[i] = d->uni[i] < 0x80 ? (char)d->uni[i] : '?';
    } else if (type == SIG('t', 'e', 'x', 't')) {
        for (uint32_t i = 8; i < t.n && i - 8 < sizeof d->ascii - 1 && t.p[i]; i++)
            d->ascii[i - 8] = (char)t.p[i];
    } else
        return false;
    if (!d->mac[0]) {
        size_t n = strlen(d->ascii);
        if (n > 63)
            n = 63;
        d->mac[0] = (uint8_t)n;
        memcpy(d->mac + 1, d->ascii, n);
        d->script = 0;
    }
    if (!d->ascii[0] && d->mac[0])
        memcpy(d->ascii, d->mac + 1, d->mac[0]);
    if (!d->nuni)
        for (size_t i = 0; d->ascii[i] && d->nuni < 256; i++)
            d->uni[d->nuni++] = (uint8_t)d->ascii[i];
    return true;
}

static bool profile_description(gaddr prof, description *d)
{
    return read_description(handle_blob(profile_data(prof)), d);
}

int32_t tb_CMGetScriptProfileDescription(gaddr prof, gaddr name, gaddr code)
{
    if (!profile_data(prof))
        return paramErr;
    description d;
    if (!profile_description(prof, &d))
        return cmElementTagNotFound;
    if (name)
        gput(name, d.mac, (uint32_t)d.mac[0] + 1);
    if (code)
        wr16(code, (uint16_t)d.script);
    return noErr;
}

int32_t tb_CMGetProfileDescriptions(gaddr prof, gaddr aName, gaddr aCount, gaddr mName, gaddr mCode, gaddr uName,
                                    gaddr uCount)
{
    if (!profile_data(prof))
        return paramErr;
    description d;
    if (!profile_description(prof, &d))
        return cmElementTagNotFound;
    if (aCount) {
        uint32_t n = (uint32_t)strlen(d.ascii) + 1;
        if (aName) {
            uint32_t room = rd32(aCount);
            if (n > room)
                n = room;
            if (n) {
                gput(aName, d.ascii, n);
                wr8(aName + n - 1, 0);
            }
        }
        wr32(aCount, n);
    }
    if (mName)
        gput(mName, d.mac, (uint32_t)d.mac[0] + 1);
    if (mCode)
        wr16(mCode, (uint16_t)d.script);
    if (uCount) {
        uint32_t n = d.nuni;
        if (uName) {
            uint32_t room = rd32(uCount);
            if (n > room)
                n = room;
            for (uint32_t i = 0; i < n; i++)
                wr16(uName + 2 * i, d.uni[i]);
        }
        wr32(uCount, n);
    }
    return noErr;
}

int32_t tb_CMSetProfileDescriptions(gaddr prof, gaddr aName, uint32_t aCount, gaddr mName, int16_t mCode, gaddr uName,
                                    uint32_t uCount)
{
    if (!profile_data(prof))
        return paramErr;
    if (aCount > 4096 || uCount > 4096)
        return paramErr;
    uint32_t alen = aName ? aCount : 0;
    if (alen && rd8(aName + alen - 1) == 0)
        alen--;
    uint32_t ulen = uName ? uCount : 0, mlen = mName ? rd8(mName) : 0;
    if (mlen > 66)
        mlen = 66;
    uint32_t size = 12 + alen + 1 + 8 + 2 * ulen + 3 + 67;
    uint8_t *t = bb_host_calloc(1, size);
    if (!t)
        return memFullErr;
    memcpy(t, "desc", 4);
    uint32_t at = 8;
    t[at] = (uint8_t)((alen + 1) >> 24), t[at + 1] = (uint8_t)((alen + 1) >> 16), t[at + 2] = (uint8_t)((alen + 1) >> 8),
    t[at + 3] = (uint8_t)(alen + 1);
    at += 4;
    if (alen)
        gget(t + at, aName, alen);
    at += alen + 1;
    at += 4; /* Unicode language: none given */
    t[at] = (uint8_t)(ulen >> 24), t[at + 1] = (uint8_t)(ulen >> 16), t[at + 2] = (uint8_t)(ulen >> 8),
    t[at + 3] = (uint8_t)ulen;
    at += 4;
    for (uint32_t i = 0; i < ulen; i++, at += 2) {
        uint16_t c = rd16(uName + 2 * i);
        t[at] = (uint8_t)(c >> 8), t[at + 1] = (uint8_t)c;
    }
    t[at] = (uint8_t)((uint16_t)mCode >> 8), t[at + 1] = (uint8_t)mCode;
    t[at + 2] = (uint8_t)(mlen ? mlen + 1 : 0);
    if (mlen)
        gget(t + at + 3, mName + 1, mlen);
    int32_t err = rebuild(prof, TAG_DESC, t, size, false, 0);
    bb_host_free(t);
    return err;
}

/* ---- Named colors ---- */

static bool named_tag(gaddr prof, cs_blob *t)
{
    return cs_blob_tag(handle_blob(profile_data(prof)), SIG('n', 'c', 'l', '2'), t);
}

/* A C string of up to 32 bytes as a Pascal string. */
static void put_pname(gaddr dst, const uint8_t *s)
{
    uint8_t n = 0;
    while (n < 32 && s[n])
        n++;
    wr8(dst, n);
    gput(dst + 1, s, n);
}

static bool name_matches(const uint8_t *root, gaddr pname)
{
    uint8_t n = rd8(pname), len = 0;
    while (len < 32 && root[len])
        len++;
    if (n != len)
        return false;
    for (uint8_t i = 0; i < n; i++)
        if (root[i] != rd8(pname + 1 + i))
            return false;
    return true;
}

/* A CMColor from its 16-bit values: a five to eight channel color's are
 * bytes. */
static void color_put16(uint32_t space, gaddr c, const uint16_t *v, int n)
{
    if (!c)
        return;
    if (n >= 5)
        for (int i = 0; i < n && i < 8; i++)
            wr8(c + (uint32_t)i, (uint8_t)((v[i] + 128) / 257));
    else
        for (int i = 0; i < n; i++)
            wr16(c + 2 * (uint32_t)i, v[i]);
    (void)space;
}

static void color_get16(gaddr c, int n, uint16_t *v)
{
    if (n >= 5)
        for (int i = 0; i < n && i < 8; i++)
            v[i] = (uint16_t)(rd8(c + (uint32_t)i) * 257);
    else
        for (int i = 0; i < n; i++)
            v[i] = rd16(c + 2 * (uint32_t)i);
}

/* A named color's values: its device color and its PCS color (as CMColor
 * encodes L*a*b*: the profile's L* runs to 0xFF00). */
static void named_values(gaddr prof, const uint8_t *e, uint32_t channels, gaddr deviceColor, gaddr PCSColor)
{
    cs_blob b = handle_blob(profile_data(prof));
    uint32_t space = cs_be32(b.p + 16), pcs = cs_be32(b.p + 20);
    uint16_t v[CS_MAX_CHANNELS];
    for (uint32_t i = 0; i < 3; i++)
        v[i] = cs_be16(e + 32 + 2 * i);
    if (pcs == SPACE_LAB)
        v[0] = (uint16_t)(v[0] >= 0xFF00 ? 0xFFFF : (uint32_t)v[0] * 65535 / 65280);
    color_put16(pcs, PCSColor, v, 3);
    for (uint32_t i = 0; i < channels; i++)
        v[i] = cs_be16(e + 38 + 2 * i);
    color_put16(space, deviceColor, v, (int)channels);
}

int32_t tb_CMGetNamedColorInfo(gaddr prof, gaddr deviceChannels, gaddr deviceColorSpace, gaddr PCSColorSpace, gaddr count,
                               gaddr prefix, gaddr suffix)
{
    if (!profile_data(prof))
        return paramErr;
    cs_blob t;
    uint32_t n, channels;
    if (!named_tag(prof, &t) || !cs_named_info(t, &n, &channels))
        return cmElementTagNotFound;
    put32_opt(deviceChannels, channels);
    put32_opt(deviceColorSpace, profile_header32(prof, 16));
    put32_opt(PCSColorSpace, profile_header32(prof, 20));
    put32_opt(count, n);
    if (prefix)
        put_pname(prefix, t.p + 20);
    if (suffix)
        put_pname(suffix, t.p + 52);
    return noErr;
}

int32_t tb_CMGetNamedColorIndex(gaddr prof, gaddr name, gaddr index)
{
    cs_blob t;
    uint32_t n, channels;
    if (!profile_data(prof) || !name)
        return paramErr;
    if (!named_tag(prof, &t) || !cs_named_info(t, &n, &channels))
        return cmElementTagNotFound;
    for (uint32_t i = 0; i < n; i++)
        if (name_matches(cs_named_entry(t, i), name)) {
            put32_opt(index, i + 1);
            return noErr;
        }
    return cmNamedColorNotFound;
}

int32_t tb_CMGetNamedColorValue(gaddr prof, gaddr name, gaddr deviceColor, gaddr PCSColor)
{
    cs_blob t;
    uint32_t n, channels;
    if (!profile_data(prof) || !name)
        return paramErr;
    if (!named_tag(prof, &t) || !cs_named_info(t, &n, &channels))
        return cmElementTagNotFound;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = cs_named_entry(t, i);
        if (name_matches(e, name)) {
            named_values(prof, e, channels, deviceColor, PCSColor);
            return noErr;
        }
    }
    return cmNamedColorNotFound;
}

int32_t tb_CMGetIndNamedColorValue(gaddr prof, uint32_t index, gaddr deviceColor, gaddr PCSColor)
{
    cs_blob t;
    uint32_t n, channels;
    if (!profile_data(prof))
        return paramErr;
    if (!named_tag(prof, &t) || !cs_named_info(t, &n, &channels))
        return cmElementTagNotFound;
    if (index < 1 || index > n)
        return cmNamedColorNotFound;
    named_values(prof, cs_named_entry(t, index - 1), channels, deviceColor, PCSColor);
    return noErr;
}

int32_t tb_CMGetNamedColorName(gaddr prof, uint32_t index, gaddr name)
{
    cs_blob t;
    uint32_t n, channels;
    if (!profile_data(prof) || !name)
        return paramErr;
    if (!named_tag(prof, &t) || !cs_named_info(t, &n, &channels))
        return cmElementTagNotFound;
    if (index < 1 || index > n)
        return cmNamedColorNotFound;
    put_pname(name, cs_named_entry(t, index - 1));
    return noErr;
}

/* ---- Color worlds ---- */

static gaddr world_ok(gaddr cw)
{
    return cw && mm_pointer_valid(cw) && rd32(cw + CW_MAGIC) == MAGIC_WORLD ? cw : 0;
}

typedef struct {
    gaddr prof;
    int kind;
    uint32_t intent; /* 0xFFFFFFFF: the source profile's */
} world_step;

/* A profile's class and color space: a 1.0 profile opened as itself keeps
 * its 1.0 header (its space at 12, its class at 16, swapped from the ICC
 * order), but matches as the ICC profile it amounts to (XYZ connected). */
static uint32_t prof_class(gaddr prof)
{
    cs_blob b;
    if (!profile_cs1(prof, &b))
        return profile_header32(prof, 12);
    uint32_t cls = cs_be32(b.p + 16);
    return cls == SIG('s', 'c', 'n', 'r') || cls == SIG('p', 'r', 't', 'r') ? cls : SIG('m', 'n', 't', 'r');
}

static uint32_t prof_space(gaddr prof)
{
    cs_blob b;
    return profile_cs1(prof, &b) ? cs_be32(b.p + 12) : profile_header32(prof, 16);
}

/* The space at a profile's end (out_off 20 the connection space, 16 the
 * device); a 1.0 profile connects through XYZ. */
static uint32_t prof_end_space(gaddr prof, uint32_t out_off)
{
    cs_blob b;
    if (profile_cs1(prof, &b))
        return out_off == 20 ? SPACE_XYZ : cs_be32(b.p + 12);
    return profile_header32(prof, out_off);
}

/* A handle of a step's bytes as an ICC profile: a 1.0 one converted to the
 * ICC profile it amounts to, an ICC one copied. */
static gaddr step_icc_handle(gaddr prof)
{
    cs_blob b;
    if (!profile_cs1(prof, &b))
        return copy_handle(profile_data(prof));
    uint32_t n = 0;
    uint8_t *icc = cs_icc_of_cs1(b.p, b.n, &n);
    if (!icc)
        return 0;
    gaddr h = new_handle_with(icc, n);
    bb_host_free(icc);
    return h;
}

/* A world of these profiles used so; between one profile and itself
 * nothing to do. */
static int32_t world_new(const world_step *steps, int n, gaddr *out)
{
    if (n < 1 || n > CS_MAX_STEPS)
        return cmCantConcatenateError;
    for (int i = 0; i < n; i++)
        if (!profile_data(steps[i].prof))
            return paramErr;
    gaddr cw = new_ptr(CW_SIZE);
    if (!cw)
        return memFullErr;
    wr32(cw + CW_MAGIC, MAGIC_WORLD);
    uint32_t intent = profile_is_cs1(steps[0].prof) ? 0 : profile_header32(steps[0].prof, 64);
    uint32_t first_class = prof_class(steps[0].prof);
    bool named = first_class == CLASS_NAMED;
    /* the spaces at the ends */
    const world_step *last = &steps[n - 1];
    uint32_t in_space = named ? profile_header32(steps[0].prof, 20) : prof_space(steps[0].prof);
    uint32_t out_off = last->kind == CS_STEP_TO_PCS || last->kind == CS_STEP_PCS_PCS || last->kind == CS_STEP_LINK ? 20 : 16;
    wr32(cw + CW_IN, in_space);
    wr32(cw + CW_OUT, prof_end_space(last->prof, out_off));
    if (named)
        wr32(cw + CW_FLAGS, CW_NAMED);
    /* The same profile both ends, and nothing between: nothing to do. */
    bool same = n == 2 && !named;
    if (same) {
        cs_blob a = handle_blob(profile_data(steps[0].prof)), b = handle_blob(profile_data(steps[1].prof));
        same = a.n == b.n && !memcmp(a.p, b.p, a.n);
    }
    if (!same) {
        for (int i = 0; i < n; i++) {
            gaddr copy = step_icc_handle(steps[i].prof);
            if (!copy) {
                for (int j = 0; j < i; j++)
                    tb_DisposeHandle(rd32(cw + CW_STEPS + CW_STEP_SIZE * (uint32_t)j + 8));
                tb_DisposePtr(cw);
                return memFullErr;
            }
            gaddr s = cw + CW_STEPS + CW_STEP_SIZE * (uint32_t)i;
            wr32(s, (uint32_t)(named && i == 0 ? CS_STEP_NAMED : steps[i].kind));
            wr32(s + 4, steps[i].intent == 0xFFFFFFFF ? intent : steps[i].intent);
            wr32(s + 8, copy);
        }
        wr32(cw + CW_NSTEPS, (uint32_t)n);
    }
    *out = cw;
    return noErr;
}

/* A world's transform, its handles locked until world_done. */
typedef struct {
    cs_xform *x;
    uint32_t in, out;
    bool named;
    cs_blob named_tag;
    int8_t states[CS_MAX_STEPS];
    int n;
    gaddr cw;
} compiled;

static void world_compile(gaddr cw, compiled *c)
{
    memset(c, 0, sizeof *c);
    c->cw = cw;
    c->in = rd32(cw + CW_IN);
    c->out = rd32(cw + CW_OUT);
    c->n = (int)rd32(cw + CW_NSTEPS);
    if (c->n > CS_MAX_STEPS)
        c->n = 0;
    cs_step steps[CS_MAX_STEPS];
    int ns = 0;
    for (int i = 0; i < c->n; i++) {
        gaddr s = cw + CW_STEPS + CW_STEP_SIZE * (uint32_t)i, h = rd32(s + 8);
        c->states[i] = tb_HGetState(h);
        tb_HLock(h);
        cs_blob b = handle_blob(h);
        if (rd32(s) == CS_STEP_NAMED) {
            c->named = cs_blob_tag(b, SIG('n', 'c', 'l', '2'), &c->named_tag);
            continue;
        }
        steps[ns].kind = (int)rd32(s);
        steps[ns].intent = rd32(s + 4);
        steps[ns].blob = b;
        ns++;
    }
    c->x = ns ? cs_xform_new(steps, ns) : NULL;
}

static void world_done(compiled *c)
{
    cs_xform_free(c->x);
    for (int i = 0; i < c->n; i++)
        tb_HSetState(rd32(c->cw + CW_STEPS + CW_STEP_SIZE * (uint32_t)i + 8), c->states[i]);
}

/* One color through the world, from its space's units to the out
 * space's; whether it was out of gamut. */
static bool world_run(const compiled *c, const double *in, double *out)
{
    if (c->x)
        return cs_xform_run(c->x, in, out);
    cs_naive_convert(c->in, in, c->out, out);
    return false;
}

/* A named color (its index, from 1) as its PCS value. */
static bool named_pcs(const compiled *c, uint32_t index, double *pcs)
{
    uint32_t n, channels;
    if (!c->named || !cs_named_info(c->named_tag, &n, &channels) || index < 1 || index > n)
        return false;
    const uint8_t *e = cs_named_entry(c->named_tag, index - 1);
    uint16_t v[3] = { cs_be16(e + 32), cs_be16(e + 34), cs_be16(e + 36) };
    if (c->in == SPACE_LAB) {
        pcs[0] = v[0] * 100.0 / 65280;
        pcs[1] = v[1] / 256.0 - 128;
        pcs[2] = v[2] / 256.0 - 128;
    } else
        for (int i = 0; i < 3; i++)
            pcs[i] = v[i] / 32768.0;
    return true;
}

int32_t tb_NCWNewColorWorld(gaddr cw, gaddr src, gaddr dst)
{
    if (!cw)
        return paramErr;
    gaddr s, d;
    bool so, dop;
    int32_t err = profile_or_system(src, &s, &so);
    if (err)
        return err;
    err = profile_or_system(dst, &d, &dop);
    if (!err) {
        uint32_t scls = prof_class(s);
        world_step steps[2] = { { s, scls == CLASS_LINK ? CS_STEP_LINK : CS_STEP_TO_PCS, 0xFFFFFFFF },
                                { d, CS_STEP_FROM_PCS, 0xFFFFFFFF } };
        gaddr w = 0;
        err = world_new(steps, scls == CLASS_LINK ? 1 : 2, &w);
        wr32(cw, err ? 0 : w);
    }
    if (so)
        tb_CMCloseProfile(s);
    if (dop)
        tb_CMCloseProfile(d);
    return err;
}

/* The steps of a chain of profiles: the first to the PCS, the last from
 * it, abstract profiles between applied in the PCS, devices between to
 * them and back (proofing). */
static int chain_kind(gaddr prof, int i, int n)
{
    uint32_t cls = prof_class(prof);
    if (cls == CLASS_LINK)
        return CS_STEP_LINK;
    if (cls == CLASS_ABSTRACT)
        return CS_STEP_PCS_PCS;
    if (i == 0)
        return CS_STEP_TO_PCS;
    if (i == n - 1)
        return CS_STEP_FROM_PCS;
    return CS_STEP_PROOF;
}

static int32_t concat_set(gaddr set, world_step *steps, int *n)
{
    if (!set)
        return paramErr;
    int count = rd16(set + 2);
    if (count < 1 || count > CS_MAX_STEPS)
        return cmCantConcatenateError;
    for (int i = 0; i < count; i++) {
        steps[i].prof = rd32(set + 4 + 4 * (uint32_t)i);
        if (!profile_data(steps[i].prof))
            return paramErr;
        steps[i].kind = chain_kind(steps[i].prof, i, count);
        steps[i].intent = 0xFFFFFFFF;
    }
    *n = count;
    return noErr;
}

/* NCMConcatProfileSet: each profile with its intent and which way. */
static int32_t nconcat_set(gaddr set, world_step *steps, int *n)
{
    if (!set)
        return paramErr;
    uint32_t count = rd32(set + 12);
    if (count < 1 || count > CS_MAX_STEPS)
        return cmCantConcatenateError;
    for (uint32_t i = 0; i < count; i++) {
        gaddr spec = set + 16 + 12 * i;
        steps[i].prof = rd32(spec + 8);
        if (!profile_data(steps[i].prof))
            return paramErr;
        uint32_t how = rd32(spec + 4);
        steps[i].kind = how == 1 ? (prof_class(steps[i].prof) == CLASS_ABSTRACT ? CS_STEP_PCS_PCS
                                     : prof_class(steps[i].prof) == CLASS_LINK  ? CS_STEP_LINK
                                                                                : CS_STEP_TO_PCS)
                        : how == 2 ? CS_STEP_FROM_PCS
                        : how == 3 ? CS_STEP_PROOF
                                   : chain_kind(steps[i].prof, (int)i, (int)count);
        steps[i].intent = rd32(spec);
    }
    *n = (int)count;
    return noErr;
}

int32_t tb_CWConcatColorWorld(gaddr cw, gaddr profileSet)
{
    world_step steps[CS_MAX_STEPS];
    int n;
    if (!cw)
        return paramErr;
    int32_t err = concat_set(profileSet, steps, &n);
    gaddr w = 0;
    if (!err)
        err = world_new(steps, n, &w);
    wr32(cw, err ? 0 : w);
    return err;
}

int32_t tb_NCWConcatColorWorld(gaddr cw, gaddr profileSet, gaddr proc, gaddr refCon)
{
    world_step steps[CS_MAX_STEPS];
    int n;
    if (!cw)
        return paramErr;
    int32_t err = nconcat_set(profileSet, steps, &n);
    gaddr w = 0;
    if (!err)
        err = world_new(steps, n, &w);
    wr32(cw, err ? 0 : w);
    if (!err && proc) { /* its progress: done */
        uint32_t a[2] = { 0, refCon };
        call_proc(proc, uppCMConcatCallBackProcInfo, a, 2);
    }
    return err;
}

/* A device link of the steps, at a location, opened. */
static int32_t link_profile(const world_step *steps, int n, gaddr prof, gaddr targetLocation)
{
    gaddr w = 0;
    int32_t err = world_new(steps, n, &w);
    if (err)
        return err;
    compiled c;
    world_compile(w, &c);
    uint32_t size = 0;
    uint8_t *bytes = cs_make_link(c.x, c.in, c.out, &size);
    world_done(&c);
    tb_CWDisposeColorWorld(w);
    if (!bytes)
        return cmCantConcatenateError;
    gaddr data = new_handle_with(bytes, size);
    bb_host_free(bytes);
    if (!data)
        return memFullErr;
    gaddr loc = targetLocation && rd16(targetLocation) != cmNoProfileBase ? targetLocation : 0;
    err = loc ? write_location(loc, data) : noErr;
    if (err) {
        tb_DisposeHandle(data);
        return err;
    }
    gaddr p = profile_new(data, loc);
    if (prof)
        wr32(prof, p);
    else if (p)
        profile_dispose(p);
    return p ? noErr : memFullErr;
}

int32_t tb_CWNewLinkProfile(gaddr prof, gaddr targetLocation, gaddr profileSet)
{
    world_step steps[CS_MAX_STEPS];
    int n;
    int32_t err = concat_set(profileSet, steps, &n);
    return err ? err : link_profile(steps, n, prof, targetLocation);
}

int32_t tb_NCWNewLinkProfile(gaddr prof, gaddr targetLocation, gaddr profileSet, gaddr proc, gaddr refCon)
{
    world_step steps[CS_MAX_STEPS];
    int n;
    int32_t err = nconcat_set(profileSet, steps, &n);
    if (!err)
        err = link_profile(steps, n, prof, targetLocation);
    if (!err && proc) {
        uint32_t a[2] = { 0, refCon };
        call_proc(proc, uppCMConcatCallBackProcInfo, a, 2);
    }
    return err;
}

void tb_CWDisposeColorWorld(gaddr cw)
{
    if (!world_ok(cw))
        return;
    uint32_t n = rd32(cw + CW_NSTEPS);
    for (uint32_t i = 0; i < n && i < CS_MAX_STEPS; i++)
        tb_DisposeHandle(rd32(cw + CW_STEPS + CW_STEP_SIZE * i + 8));
    wr32(cw + CW_MAGIC, 0);
    tb_DisposePtr(cw);
}

int32_t tb_CMGetCWInfo(gaddr cw, gaddr info)
{
    if (!world_ok(cw) || !info)
        return paramErr;
    wr32(info, 1);
    wr32(info + 4, kDefaultCMM);
    wr32(info + 8, (uint32_t)gestalt_value(SIG('c', 'm', 't', 'c'), kCSVersionPPC) << 16);
    return noErr;
}

/* A CMColor of a space as the transform's units. */
static void color_in(uint32_t space, gaddr c, double *v)
{
    int n = cs_space_channels(space);
    if (n < 1)
        n = 3;
    uint16_t u[CS_MAX_CHANNELS];
    color_get16(c, n, u);
    cs_decode16(space, u, n, v);
}

static void color_out(uint32_t space, const double *v, gaddr c)
{
    int n = cs_space_channels(space);
    if (n < 1)
        n = 3;
    uint16_t u[CS_MAX_CHANNELS];
    cs_encode16(space, v, n, u);
    color_put16(space, c, u, n);
}

int32_t tb_CWMatchColors(gaddr cw, gaddr myColors, uint32_t count)
{
    if (!world_ok(cw) || (!myColors && count))
        return paramErr;
    compiled c;
    world_compile(cw, &c);
    int32_t err = noErr;
    for (uint32_t i = 0; i < count; i++) {
        gaddr col = myColors + 8 * i;
        double in[CS_MAX_CHANNELS] = { 0 }, out[CS_MAX_CHANNELS] = { 0 };
        if (c.named) {
            if (!named_pcs(&c, rd32(col), in)) {
                err = cmNamedColorNotFound;
                continue;
            }
        } else
            color_in(c.in, col, in);
        if (!c.named && rd32(cw + CW_NSTEPS) == 0 && c.in == c.out)
            continue; /* nothing to do */
        world_run(&c, in, out);
        color_out(c.out, out, col);
    }
    world_done(&c);
    return err;
}

int32_t tb_CWCheckColors(gaddr cw, gaddr myColors, uint32_t count, gaddr result)
{
    if (!world_ok(cw) || !result || (!myColors && count))
        return paramErr;
    gmemset(result, 0, (count + 31) / 32 * 4);
    compiled c;
    world_compile(cw, &c);
    if (c.x && cs_xform_checks_gamut(c.x))
        for (uint32_t i = 0; i < count; i++) {
            double in[CS_MAX_CHANNELS] = { 0 }, out[CS_MAX_CHANNELS];
            if (c.named) {
                if (!named_pcs(&c, rd32(myColors + 8 * i), in))
                    continue;
            } else
                color_in(c.in, myColors + 8 * i, in);
            if (cs_xform_run(c.x, in, out)) {
                gaddr word = result + 4 * (i / 32);
                wr32(word, rd32(word) | 0x80000000u >> (i % 32));
            }
        }
    world_done(&c);
    return noErr;
}

/* ---- Bitmaps ---- */

/* A CMBitmap's pixels: the space's channels, how they are packed. */
typedef struct {
    uint32_t space; /* the colors' space (a profile's signature) */
    int ch;         /* color channels */
    int bits;       /* a channel's: 1, 5, 6 (565), 8, 10, 16, 32 */
    int slots;      /* values in a pixel, alpha and padding included */
    int alpha_at;   /* the alpha's (or padding's) slot, -1 for none */
    bool alpha;
    bool little, reverse;
    uint32_t pixel_bits;
} pixfmt;

static uint32_t general_space(uint32_t gen)
{
    static const uint32_t sigs[21] = {
        0, SPACE_RGB, SPACE_CMYK, SPACE_HSV, SPACE_HLS, SPACE_YXY, SPACE_XYZ, SPACE_LUV, SPACE_LAB, 0, SPACE_GRAY, 0, 0,
        0, 0, 0, 0, SIG('M', 'C', 'H', '5'), SIG('M', 'C', 'H', '6'), SIG('M', 'C', 'H', '7'), SIG('M', 'C', 'H', '8'),
    };
    return gen < 21 ? sigs[gen] : 0;
}

static bool pixfmt_of(uint32_t cs, uint32_t pixel_size, pixfmt *f)
{
    memset(f, 0, sizeof *f);
    uint32_t gen = cs & 0x7F, pack = cs & 0x2F00;
    f->alpha = cs & 0x80;
    f->little = cs & 0x4000;
    f->reverse = cs & 0x8000;
    bool alpha_first = cs & 0x1000;
    f->space = general_space(gen);
    f->ch = gen == 16 ? 1 : cs_space_channels(f->space);
    if (gen == 12 || (!f->space && gen != 16) || f->ch < 1)
        return false;
    int n = f->ch + (f->alpha ? 1 : 0);
    f->alpha_at = f->alpha ? (alpha_first ? 0 : f->ch) : -1;
    switch (pack) {
    case 0x0000: /* none: 8 or 16 bits a channel, as the pixel's size says */
        f->bits = pixel_size == (uint32_t)(8 * n) ? 8 : 16;
        f->slots = n;
        break;
    case 0x0500: f->bits = 5, f->slots = 3, f->pixel_bits = 16; break;
    case 0x0600: f->bits = 6, f->slots = 3, f->pixel_bits = 16; break;
    case 0x0800: /* 32 bits, four channels of 8: xRGB without alpha */
        f->bits = 8, f->slots = 4;
        if (n == 3)
            f->alpha_at = 0;
        else if (n != 4)
            return false;
        break;
    case 0x0A00: f->bits = 10, f->slots = 3, f->pixel_bits = 32; break;
    case 0x2800: f->bits = 8, f->slots = 1; break;
    case 0x2000: f->bits = 8, f->slots = 2; break;
    case 0x2100: f->bits = 8, f->slots = 3; break;
    case 0x2200: f->bits = 8, f->slots = 5; break;
    case 0x2300: f->bits = 8, f->slots = 6; break;
    case 0x2400: f->bits = 8, f->slots = 7; break;
    case 0x2500: f->bits = 8, f->slots = 8; break;
    case 0x2600: f->bits = 16, f->slots = 2; break;
    case 0x2900: f->bits = 16, f->slots = 3; break;
    case 0x2A00: f->bits = 16, f->slots = 4; break;
    case 0x2700: f->bits = 32, f->slots = 1; break;
    default: return false;
    }
    if (f->bits >= 8 && f->slots != n && !(pack == 0x0800 && n == 3))
        return false;
    if (f->bits == 5 || f->bits == 6 || f->bits == 10) {
        if (f->alpha || f->ch != 3)
            return false;
        f->alpha_at = -1;
    }
    if (!f->pixel_bits)
        f->pixel_bits = (uint32_t)(f->bits * f->slots);
    return true;
}

/* A channel's value in its bitmap encoding to CMColor's 16 bits, and back:
 * L*a*b*'s a* and b* (u*, v*) and XYZ are fixed point, the rest fractions. */
static bool signed_channel(uint32_t space, int c)
{
    return space == SPACE_XYZ || ((space == SPACE_LAB || space == SPACE_LUV) && c > 0);
}

static uint16_t widen(uint32_t v, int bits, bool fixed)
{
    switch (bits) {
    case 8: return (uint16_t)(fixed ? v << 8 : v * 257);
    case 10: return (uint16_t)(fixed ? v << 6 : (v * 65535 + 511) / 1023);
    case 5: return (uint16_t)((v * 65535 + 15) / 31);
    case 6: return (uint16_t)((v * 65535 + 31) / 63);
    }
    return (uint16_t)v;
}

static uint32_t narrow(uint16_t v, int bits, bool fixed)
{
    switch (bits) {
    case 8: return fixed ? (v + 128u > 0xFFFF ? 255u : (v + 128u) >> 8) : (v + 128u) / 257;
    case 10: return fixed ? (v + 32u > 0xFFFF ? 1023u : (v + 32u) >> 6) : (v * 1023u + 32767) / 65535;
    case 5: return (v * 31u + 32767) / 65535;
    case 6: return (v * 63u + 32767) / 65535;
    }
    return v;
}

static uint32_t rd_slot(gaddr p, int bits, bool little)
{
    if (bits == 16)
        return little ? (uint32_t)(rd8(p) | rd8(p + 1) << 8) : rd16(p);
    if (bits == 32)
        return little ? (uint32_t)rd8(p) | (uint32_t)rd8(p + 1) << 8 | (uint32_t)rd8(p + 2) << 16 | (uint32_t)rd8(p + 3) << 24
                      : rd32(p);
    return rd8(p);
}

static void wr_slot(gaddr p, int bits, bool little, uint32_t v)
{
    if (bits == 16) {
        if (little)
            wr8(p, (uint8_t)v), wr8(p + 1, (uint8_t)(v >> 8));
        else
            wr16(p, (uint16_t)v);
    } else if (bits == 32) {
        if (little)
            for (int i = 0; i < 4; i++)
                wr8(p + (uint32_t)i, (uint8_t)(v >> (8 * i)));
        else
            wr32(p, v);
    } else
        wr8(p, (uint8_t)v);
}

/* A pixel's channels (CMColor's 16 bits) and its alpha (-1 for none). */
static void pixel_get(const pixfmt *f, gaddr row, uint32_t x, uint16_t *v, int32_t *alpha)
{
    *alpha = -1;
    if (f->bits == 5 || f->bits == 6 || f->bits == 10) {
        uint32_t w = f->bits == 10 ? rd_slot(row + 4 * x, 32, f->little) : rd_slot(row + 2 * x, 16, f->little);
        uint32_t c[3];
        if (f->bits == 5)
            c[0] = w >> 10 & 31, c[1] = w >> 5 & 31, c[2] = w & 31;
        else if (f->bits == 6)
            c[0] = w >> 11 & 31, c[1] = w >> 5 & 63, c[2] = w & 31;
        else
            c[0] = w >> 20 & 1023, c[1] = w >> 10 & 1023, c[2] = w & 1023;
        for (int i = 0; i < 3; i++) {
            int bits = f->bits == 6 && i != 1 ? 5 : f->bits;
            v[f->reverse ? 2 - i : i] = widen(c[i], bits, f->bits == 10 && signed_channel(f->space, i));
        }
        return;
    }
    uint32_t bytes = (uint32_t)f->bits / 8;
    gaddr p = row + x * f->pixel_bits / 8;
    int c = 0;
    for (int s = 0; s < f->slots; s++) {
        uint32_t raw = rd_slot(p + (uint32_t)s * bytes, f->bits, f->little);
        if (s == f->alpha_at) {
            *alpha = f->alpha ? (int32_t)widen(raw, f->bits, false) : -1;
            continue;
        }
        if (c < f->ch) {
            int at = f->reverse ? f->ch - 1 - c : c;
            v[at] = f->bits == 32 ? (uint16_t)raw : widen(raw, f->bits, signed_channel(f->space, at));
            c++;
        }
    }
}

static void pixel_put(const pixfmt *f, gaddr row, uint32_t x, const uint16_t *v, int32_t alpha)
{
    if (f->bits == 5 || f->bits == 6 || f->bits == 10) {
        uint32_t c[3];
        for (int i = 0; i < 3; i++) {
            int bits = f->bits == 6 && i != 1 ? 5 : f->bits;
            c[i] = narrow(v[f->reverse ? 2 - i : i], bits, f->bits == 10 && signed_channel(f->space, i));
        }
        if (f->bits == 5)
            wr_slot(row + 2 * x, 16, f->little, (rd_slot(row + 2 * x, 16, f->little) & 0x8000) | c[0] << 10 | c[1] << 5 | c[2]);
        else if (f->bits == 6)
            wr_slot(row + 2 * x, 16, f->little, c[0] << 11 | c[1] << 5 | c[2]);
        else
            wr_slot(row + 4 * x, 32, f->little, (rd_slot(row + 4 * x, 32, f->little) & 0xC0000000u) | c[0] << 20 | c[1] << 10 | c[2]);
        return;
    }
    uint32_t bytes = (uint32_t)f->bits / 8;
    gaddr p = row + x * f->pixel_bits / 8;
    int c = 0;
    for (int s = 0; s < f->slots; s++) {
        gaddr at_p = p + (uint32_t)s * bytes;
        if (s == f->alpha_at) {
            if (f->alpha)
                wr_slot(at_p, f->bits, f->little, alpha >= 0 ? narrow((uint16_t)alpha, f->bits, false) : (1u << f->bits) - 1);
            continue;
        }
        if (c < f->ch) {
            int at = f->reverse ? f->ch - 1 - c : c;
            wr_slot(at_p, f->bits, f->little, f->bits == 32 ? v[at] : narrow(v[at], f->bits, signed_channel(f->space, at)));
            c++;
        }
    }
}

/* Spaces one converts to the other exactly: RGB's and the PCS's own. */
static bool related(uint32_t a, uint32_t b)
{
    if (a == b)
        return true;
    bool ra = a == SPACE_RGB || a == SPACE_HSV || a == SPACE_HLS, rb = b == SPACE_RGB || b == SPACE_HSV || b == SPACE_HLS;
    bool pa = a == SPACE_XYZ || a == SPACE_LAB || a == SPACE_LUV || a == SPACE_YXY;
    bool pb = b == SPACE_XYZ || b == SPACE_LAB || b == SPACE_LUV || b == SPACE_YXY;
    return (ra && rb) || (pa && pb);
}

typedef struct {
    gaddr image;
    uint32_t width, height, row_bytes, pixel_size, space;
} cmbitmap;

static void bitmap_read(gaddr b, cmbitmap *m)
{
    m->image = rd32(b);
    m->width = rd32(b + 4);
    m->height = rd32(b + 8);
    m->row_bytes = rd32(b + 12);
    m->pixel_size = rd32(b + 16);
    m->space = rd32(b + 20);
}

/* Progress every 16 rows, counting down; whether the program said stop. */
static bool progress(gaddr proc, gaddr refCon, uint32_t y, uint32_t height)
{
    if (!proc || (y % 16 && y != height))
        return false;
    uint32_t a[2] = { height - y, refCon };
    return (call_proc(proc, uppCMBitmapCallBackProcInfo, a, 2) & 0xFF) != 0;
}

int32_t tb_CWMatchBitmap(gaddr cw, gaddr bitmap, gaddr progressProc, gaddr refCon, gaddr matchedBitmap)
{
    if (!world_ok(cw) || !bitmap)
        return paramErr;
    cmbitmap sb, db;
    bitmap_read(bitmap, &sb);
    bitmap_read(matchedBitmap ? matchedBitmap : bitmap, &db);
    pixfmt sf, df;
    if (!sb.image || !pixfmt_of(sb.space, sb.pixel_size, &sf))
        return cmInvalidSrcMap;
    if (!db.image || !pixfmt_of(db.space, db.pixel_size, &df) || db.width < sb.width || db.height < sb.height)
        return cmInvalidDstMap;
    compiled c;
    world_compile(cw, &c);
    int32_t err = noErr;
    if (c.named ? (sb.space & 0x7F) != 16 : !related(sf.space, c.in))
        err = cmInvalidSrcMap;
    else if (!related(df.space, c.out))
        err = cmInvalidDstMap;
    for (uint32_t y = 0; y < sb.height && !err; y++) {
        gaddr srow = sb.image + y * sb.row_bytes, drow = db.image + y * db.row_bytes;
        for (uint32_t x = 0; x < sb.width; x++) {
            uint16_t v[CS_MAX_CHANNELS] = { 0 };
            int32_t alpha;
            double a[CS_MAX_CHANNELS] = { 0 }, b[CS_MAX_CHANNELS] = { 0 }, o[CS_MAX_CHANNELS] = { 0 };
            pixel_get(&sf, srow, x, v, &alpha);
            if (c.named) {
                uint32_t index = sf.bits == 32 ? rd_slot(srow + 4 * x, 32, sf.little) : v[0];
                if (!named_pcs(&c, index, b))
                    continue;
            } else {
                cs_decode16(sf.space, v, sf.ch, a);
                cs_naive_convert(sf.space, a, c.in, b);
            }
            world_run(&c, b, o);
            cs_naive_convert(c.out, o, df.space, a);
            cs_encode16(df.space, a, df.ch, v);
            pixel_put(&df, drow, x, v, alpha);
        }
        if (progress(progressProc, refCon, y + 1, sb.height))
            err = userCanceledErr;
    }
    world_done(&c);
    return err;
}

/* A 1-bit result: set where the color is out of the destination's gamut. */
int32_t tb_CWCheckBitmap(gaddr cw, gaddr bitmap, gaddr progressProc, gaddr refCon, gaddr resultBitmap)
{
    if (!world_ok(cw) || !bitmap || !resultBitmap)
        return paramErr;
    cmbitmap sb, rb;
    bitmap_read(bitmap, &sb);
    bitmap_read(resultBitmap, &rb);
    pixfmt sf;
    if (!sb.image || !pixfmt_of(sb.space, sb.pixel_size, &sf))
        return cmInvalidSrcMap;
    if (!rb.image || rb.width < sb.width || rb.height < sb.height)
        return cmInvalidDstMap;
    compiled c;
    world_compile(cw, &c);
    bool checks = c.x && cs_xform_checks_gamut(c.x);
    int32_t err = c.named || related(sf.space, c.in) ? noErr : cmInvalidSrcMap;
    for (uint32_t y = 0; y < sb.height && !err; y++) {
        gaddr srow = sb.image + y * sb.row_bytes, rrow = rb.image + y * rb.row_bytes;
        for (uint32_t x = 0; x < sb.width; x++) {
            bool outside = false;
            if (checks) {
                uint16_t v[CS_MAX_CHANNELS] = { 0 };
                int32_t alpha;
                double a[CS_MAX_CHANNELS] = { 0 }, b[CS_MAX_CHANNELS] = { 0 }, o[CS_MAX_CHANNELS];
                pixel_get(&sf, srow, x, v, &alpha);
                if (c.named) {
                    if (named_pcs(&c, rd_slot(srow + 4 * x, 32, sf.little), b))
                        outside = cs_xform_run(c.x, b, o);
                } else {
                    cs_decode16(sf.space, v, sf.ch, a);
                    cs_naive_convert(sf.space, a, c.in, b);
                    outside = cs_xform_run(c.x, b, o);
                }
            }
            gaddr byte = rrow + x / 8;
            uint8_t bit = (uint8_t)(0x80 >> (x % 8));
            wr8(byte, outside ? rd8(byte) | bit : rd8(byte) & ~bit);
        }
        if (progress(progressProc, refCon, y + 1, sb.height))
            err = userCanceledErr;
    }
    world_done(&c);
    return err;
}

/* ---- QuickDraw pixel maps ---- */

/* A pixel map's color: 16-bit (5-5-5) and 32-bit direct pixels, or the
 * color table's entry for indexed ones (whose table is matched). */
static int32_t pixmap_check(gaddr pm, gaddr *base, uint32_t *rb, int16_t *top, int16_t *left, int16_t *bottom,
                            int16_t *right, uint16_t *size)
{
    if (!pm)
        return paramErr;
    *base = rd32(pm + PixMap_baseAddr_off);
    *rb = rd16(pm + PixMap_rowBytes_off) & 0x3FFF;
    *top = (int16_t)rd16(pm + PixMap_bounds_off), *left = (int16_t)rd16(pm + PixMap_bounds_off + 2);
    *bottom = (int16_t)rd16(pm + PixMap_bounds_off + 4), *right = (int16_t)rd16(pm + PixMap_bounds_off + 6);
    *size = rd16(pm + PixMap_pixelSize_off);
    if (!*base || *bottom < *top || *right < *left)
        return cmInvalidSrcMap;
    if (*size != 16 && *size != 32 && *size != 1 && *size != 2 && *size != 4 && *size != 8)
        return cmInvalidSrcMap;
    return noErr;
}

static void rgb_run(const compiled *c, uint16_t *rgb, bool *outside)
{
    double in[CS_MAX_CHANNELS] = { 0 }, a[CS_MAX_CHANNELS] = { 0 }, o[CS_MAX_CHANNELS] = { 0 };
    cs_decode16(SPACE_RGB, rgb, 3, a);
    cs_naive_convert(SPACE_RGB, a, c->in, in);
    bool out = world_run(c, in, o);
    if (outside)
        *outside = out;
    cs_naive_convert(c->out, o, SPACE_RGB, a);
    cs_encode16(SPACE_RGB, a, 3, rgb);
}

static void direct_get(gaddr p, uint16_t size, uint16_t *rgb)
{
    if (size == 16) {
        uint16_t w = rd16(p);
        rgb[0] = widen(w >> 10 & 31, 5, false), rgb[1] = widen(w >> 5 & 31, 5, false), rgb[2] = widen(w & 31, 5, false);
    } else
        rgb[0] = (uint16_t)(rd8(p + 1) * 257), rgb[1] = (uint16_t)(rd8(p + 2) * 257), rgb[2] = (uint16_t)(rd8(p + 3) * 257);
}

int32_t tb_CWMatchPixMap(gaddr cw, gaddr myPixMap, gaddr progressProc, gaddr refCon)
{
    if (!world_ok(cw))
        return paramErr;
    gaddr base;
    uint32_t rb;
    int16_t top, left, bottom, right;
    uint16_t size;
    int32_t err = pixmap_check(myPixMap, &base, &rb, &top, &left, &bottom, &right, &size);
    if (err)
        return err;
    compiled c;
    world_compile(cw, &c);
    if (!related(c.in, SPACE_RGB) && c.in != SPACE_GRAY)
        err = cmInvalidSrcMap;
    else if (!related(c.out, SPACE_RGB) && c.out != SPACE_GRAY)
        err = cmInvalidDstMap;
    else if (size <= 8) { /* the color table */
        gaddr ct = rd32(myPixMap + PixMap_pmTable_off);
        if (!ct || !rd32(ct))
            err = cmInvalidSrcMap;
        else {
            gaddr t = rd32(ct);
            uint32_t n = (uint32_t)rd16(t + 6) + 1;
            for (uint32_t i = 0; i < n; i++) {
                gaddr e = t + 8 + 8 * i + 2;
                uint16_t rgb[3] = { rd16(e), rd16(e + 2), rd16(e + 4) };
                rgb_run(&c, rgb, NULL);
                wr16(e, rgb[0]), wr16(e + 2, rgb[1]), wr16(e + 4, rgb[2]);
            }
            tb_CTabChanged(ct);
            progress(progressProc, refCon, 1, 1);
        }
    } else {
        uint32_t h = (uint32_t)(bottom - top), w = (uint32_t)(right - left), bpp = size / 8u;
        for (uint32_t y = 0; y < h && !err; y++) {
            gaddr row = base + y * rb;
            for (uint32_t x = 0; x < w; x++) {
                gaddr p = row + x * bpp;
                uint16_t rgb[3];
                direct_get(p, size, rgb);
                rgb_run(&c, rgb, NULL);
                if (size == 16)
                    wr16(p, (uint16_t)((rd16(p) & 0x8000) | narrow(rgb[0], 5, false) << 10 | narrow(rgb[1], 5, false) << 5 |
                                       narrow(rgb[2], 5, false)));
                else
                    wr8(p + 1, (uint8_t)narrow(rgb[0], 8, false)), wr8(p + 2, (uint8_t)narrow(rgb[1], 8, false)),
                        wr8(p + 3, (uint8_t)narrow(rgb[2], 8, false));
            }
            if (progress(progressProc, refCon, y + 1, h))
                err = userCanceledErr;
        }
    }
    world_done(&c);
    return err;
}

int32_t tb_CWCheckPixMap(gaddr cw, gaddr myPixMap, gaddr progressProc, gaddr refCon, gaddr resultBitMap)
{
    if (!world_ok(cw) || !resultBitMap)
        return paramErr;
    gaddr base;
    uint32_t rb;
    int16_t top, left, bottom, right;
    uint16_t size;
    int32_t err = pixmap_check(myPixMap, &base, &rb, &top, &left, &bottom, &right, &size);
    if (err)
        return err;
    gaddr rbase = rd32(resultBitMap + BitMap_baseAddr_off);
    uint32_t rrb = rd16(resultBitMap + BitMap_rowBytes_off) & 0x3FFF;
    if (!rbase)
        return cmInvalidDstMap;
    compiled c;
    world_compile(cw, &c);
    bool checks = c.x && cs_xform_checks_gamut(c.x);
    gaddr table = size <= 8 && rd32(myPixMap + PixMap_pmTable_off) ? rd32(rd32(myPixMap + PixMap_pmTable_off)) : 0;
    uint32_t h = (uint32_t)(bottom - top), w = (uint32_t)(right - left);
    for (uint32_t y = 0; y < h && !err; y++) {
        gaddr row = base + y * rb;
        for (uint32_t x = 0; x < w; x++) {
            bool outside = false;
            if (checks) {
                uint16_t rgb[3] = { 0, 0, 0 };
                if (size > 8)
                    direct_get(row + x * (size / 8u), size, rgb);
                else if (table) {
                    uint32_t bit = x * size, index = rd8(row + bit / 8) >> (8 - size - bit % 8) & ((1u << size) - 1);
                    if (index <= rd16(table + 6)) {
                        gaddr e = table + 8 + 8 * index + 2;
                        rgb[0] = rd16(e), rgb[1] = rd16(e + 2), rgb[2] = rd16(e + 4);
                    }
                }
                rgb_run(&c, rgb, &outside);
            }
            gaddr byte = rbase + y * rrb + x / 8;
            uint8_t bit = (uint8_t)(0x80 >> (x % 8));
            wr8(byte, outside ? rd8(byte) | bit : rd8(byte) & ~bit);
        }
        if (progress(progressProc, refCon, y + 1, h))
            err = userCanceledErr;
    }
    world_done(&c);
    return err;
}

/* ---- QuickDraw matching ----
 *
 * Between NCMBeginMatching and CMEndMatching, what QuickDraw draws into
 * the port that was current is matched from the source profile to the
 * destination's, as ColorSync's QuickDraw patches did: the port's colours
 * as they are drawn (QuickDraw asks cs_qd_match where it turns an RGB
 * colour into a pixel), pixel patterns, and the colours of CopyBits's
 * deep sources.  The match record (the program's reference) holds copies
 * of the two profiles' bytes, the system profile's for none; sessions
 * nest, the last begun applying.  Pictures drawn with DrawMatchedPicture,
 * or within a session, follow their ColorSync comments: an embedded
 * profile (cmComment's pieces, or an identifier of one in the profiles
 * folder) becomes the source until cmEndProfile, and cmDisableMatching
 * and cmEnableMatching turn matching off and on, for the rest of that
 * picture.  Matching between one profile and itself changes nothing,
 * so drawing with the system profile both ends is as it is unmatched. */

enum {
    MR_MAGIC = 0,
    MR_SRC = 4, /* the profiles' bytes, handles */
    MR_DST = 8,
    MR_PORT = 12,
    MR_SIZE = 16,
    CS_SESSIONS = 16,
    CS_PICTURES = 8,
    MC_CACHE = 4096,
};

/* QuickDraw's comments for ColorSync (PicComment kinds and cmComment's
 * selectors, CMApplication.h). */
enum {
    cmBeginProfile = 220,
    cmEndProfile = 221,
    cmEnableMatching = 222,
    cmDisableMatching = 223,
    cmComment = 224,
    cmBeginProfileSel = 0,
    cmContinueProfileSel = 1,
    cmEndProfileSel = 2,
    cmProfileIdentifierSel = 3,
};

int qd_cs_match; /* sessions on, and matched pictures being drawn */
static gaddr cs_sessions[CS_SESSIONS]; /* their match records, innermost last */
static int cs_nsessions;

/* Pictures being drawn into a matched port (the host's, for the call). */
BB_HOST static struct {
    gaddr port;
    bool matched;      /* its comments are heeded */
    bool own;          /* DrawMatchedPicture's, which ends it */
    bool disabled;     /* cmDisableMatching */
    uint8_t *dst;      /* DrawMatchedPicture's destination (NULL: the session's or the system's) */
    uint32_t dst_n;
    uint8_t *embedded; /* the profile the comments gave */
    uint32_t embedded_n;
    uint8_t *reading;  /* one being read from cmComment's pieces */
    uint32_t reading_n;
} cs_pics[CS_PICTURES];
BB_HOST static int cs_npics;

/* The transform last used, for a port and the state it was made in (any
 * change to the sessions or pictures makes it again, and a snapshot put
 * back: its sessions are the snapshot's), with the colours it last
 * matched. */
BB_HOST static uint32_t mc_gen = 1;
BB_HOST static struct {
    uint32_t gen;
    unsigned epoch; /* g_restore_epoch + 1 when made */
    gaddr port;
    bool on;
    cs_xform *x;
    uint8_t *src, *dst;
    struct {
        uint64_t key; /* the colour in, with bit 48 set */
        uint16_t out[3];
    } cache[MC_CACHE];
} mc;

static void mc_changed(void) { mc_gen++; }

static gaddr match_ok(gaddr ref)
{
    return ref && mm_pointer_valid(ref) && rd32(ref + MR_MAGIC) == MAGIC_MATCH ? ref : 0;
}

/* A copy of a profile's bytes, or the system profile's for none. */
static int32_t profile_copy(gaddr prof, gaddr *out)
{
    gaddr p;
    bool opened;
    int32_t err = profile_or_system(prof, &p, &opened);
    if (err)
        return err;
    *out = copy_handle(profile_data(p));
    if (opened)
        tb_CMCloseProfile(p);
    return *out ? noErr : memFullErr;
}

static uint8_t *host_bytes(gaddr h, uint32_t *n)
{
    cs_blob b = handle_blob(h);
    uint8_t *p = b.n ? bb_host_malloc(b.n) : NULL;
    if (p)
        memcpy(p, b.p, b.n);
    *n = p ? b.n : 0;
    return p;
}

static uint8_t *host_dup(const uint8_t *p, uint32_t n)
{
    uint8_t *c = p && n ? bb_host_malloc(n) : NULL;
    if (c)
        memcpy(c, p, n);
    return c;
}

static void mc_clear(void)
{
    cs_xform_free(mc.x);
    bb_host_free(mc.src);
    bb_host_free(mc.dst);
    mc.x = NULL, mc.src = mc.dst = NULL;
    mc.on = false;
}

/* The profiles for drawing into the port now: the innermost picture's
 * and session's for it.  False when the port isn't matched. */
static bool match_profiles(gaddr port, uint8_t **src, uint32_t *sn, uint8_t **dst, uint32_t *dn)
{
    *src = *dst = NULL;
    *sn = *dn = 0;
    int pic = -1, ses = -1;
    for (int i = cs_npics - 1; i >= 0 && pic < 0; i--)
        if (cs_pics[i].port == port)
            pic = i;
    for (int i = cs_nsessions - 1; i >= 0 && ses < 0; i--)
        if (match_ok(cs_sessions[i]) && rd32(cs_sessions[i] + MR_PORT) == port)
            ses = i;
    if (pic >= 0 && (!cs_pics[pic].matched || cs_pics[pic].disabled))
        return false;
    if (pic < 0 && ses < 0)
        return false;
    if (pic >= 0 && cs_pics[pic].embedded)
        *src = host_dup(cs_pics[pic].embedded, *sn = cs_pics[pic].embedded_n);
    if (pic >= 0 && cs_pics[pic].dst)
        *dst = host_dup(cs_pics[pic].dst, *dn = cs_pics[pic].dst_n);
    if (ses >= 0) {
        if (!*src)
            *src = host_bytes(rd32(cs_sessions[ses] + MR_SRC), sn);
        if (!*dst)
            *dst = host_bytes(rd32(cs_sessions[ses] + MR_DST), dn);
    }
    gaddr sys = 0;
    if ((!*src || !*dst) && profile_copy(0, &sys) == noErr) {
        if (!*src)
            *src = host_bytes(sys, sn);
        if (!*dst)
            *dst = host_bytes(sys, dn);
        tb_DisposeHandle(sys);
    }
    return *src && *dst;
}

/* Whether any session or picture is for the port (nothing made). */
static bool port_matched(gaddr port)
{
    for (int i = 0; i < cs_npics; i++)
        if (cs_pics[i].port == port)
            return true;
    for (int i = 0; i < cs_nsessions; i++)
        if (match_ok(cs_sessions[i]) && rd32(cs_sessions[i] + MR_PORT) == port)
            return true;
    return false;
}

bool cs_qd_matching(gaddr port)
{
    if (mc.gen == mc_gen && mc.epoch == g_restore_epoch + 1 && mc.port == port)
        return mc.on;
    if (!port_matched(port)) /* another port drawn into meanwhile keeps the transform */
        return false;
    mc_clear();
    mc.gen = mc_gen;
    mc.epoch = g_restore_epoch + 1;
    mc.port = port;
    memset(mc.cache, 0, sizeof mc.cache);
    uint8_t *src, *dst;
    uint32_t sn, dn;
    if (!match_profiles(port, &src, &sn, &dst, &dn) || (sn == dn && !memcmp(src, dst, sn))) {
        bb_host_free(src);
        bb_host_free(dst);
        return false;
    }
    cs_blob s = { src, sn }, d = { dst, dn };
    if (cs_blob_valid(s) && cs_blob_valid(d)) {
        uint32_t intent = cs_be32(src + 64);
        bool link = cs_be32(src + 12) == CLASS_LINK;
        cs_step steps[2] = { { link ? CS_STEP_LINK : CS_STEP_TO_PCS, intent, s }, { CS_STEP_FROM_PCS, intent, d } };
        mc.x = cs_xform_new(steps, link ? 1 : 2);
    }
    mc.src = src, mc.dst = dst;
    mc.on = mc.x != NULL;
    return mc.on;
}

void cs_qd_match(gaddr port, uint16_t rgb[3])
{
    if (!cs_qd_matching(port))
        return;
    uint64_t key = (uint64_t)1 << 48 | (uint64_t)rgb[0] << 32 | (uint64_t)rgb[1] << 16 | rgb[2];
    uint32_t slot = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 52) % MC_CACHE;
    if (mc.cache[slot].key == key) {
        memcpy(rgb, mc.cache[slot].out, sizeof mc.cache[slot].out);
        return;
    }
    /* QuickDraw's colours are RGB: in the source's space and out of the
     * destination's as ColorSync took them (a CMYK or gray end through
     * the conversion without profiles). */
    double in[CS_MAX_CHANNELS] = { 0 }, a[CS_MAX_CHANNELS] = { 0 }, o[CS_MAX_CHANNELS] = { 0 };
    cs_decode16(SPACE_RGB, rgb, 3, a);
    cs_naive_convert(SPACE_RGB, a, cs_xform_in_space(mc.x), in);
    cs_xform_run(mc.x, in, o);
    cs_naive_convert(cs_xform_out_space(mc.x), o, SPACE_RGB, a);
    cs_encode16(SPACE_RGB, a, 3, rgb);
    mc.cache[slot].key = key;
    memcpy(mc.cache[slot].out, rgb, sizeof mc.cache[slot].out);
}

static void sessions_count(void)
{
    qd_cs_match = cs_nsessions + cs_npics;
    mc_changed();
}

static void match_dispose(gaddr ref)
{
    tb_DisposeHandle(rd32(ref + MR_SRC));
    tb_DisposeHandle(rd32(ref + MR_DST));
    wr32(ref + MR_MAGIC, 0);
    tb_DisposePtr(ref);
}

int32_t tb_NCMBeginMatching(gaddr src, gaddr dst, gaddr myRef)
{
    if (!myRef)
        return paramErr;
    if ((src && !profile_data(src)) || (dst && !profile_data(dst)))
        return paramErr;
    gaddr port = qd_port();
    if (!port)
        return paramErr;
    if (cs_nsessions >= CS_SESSIONS)
        return cmCantConcatenateError;
    gaddr m = new_ptr(MR_SIZE);
    if (!m)
        return memFullErr;
    gaddr s = 0, d = 0;
    int32_t err = profile_copy(src, &s);
    if (!err)
        err = profile_copy(dst, &d);
    if (err) {
        tb_DisposeHandle(s);
        tb_DisposeHandle(d);
        tb_DisposePtr(m);
        return err;
    }
    wr32(m + MR_MAGIC, MAGIC_MATCH);
    wr32(m + MR_SRC, s);
    wr32(m + MR_DST, d);
    wr32(m + MR_PORT, port);
    cs_sessions[cs_nsessions++] = m;
    sessions_count();
    wr32(myRef, m);
    return noErr;
}

void tb_CMEndMatching(gaddr myRef)
{
    if (!match_ok(myRef))
        return;
    for (int i = 0; i < cs_nsessions; i++)
        if (cs_sessions[i] == myRef) {
            memmove(&cs_sessions[i], &cs_sessions[i + 1], sizeof cs_sessions[0] * (size_t)(cs_nsessions - i - 1));
            cs_nsessions--;
            break;
        }
    match_dispose(myRef);
    sessions_count();
}

/* A port that goes away (ClosePort, DisposeGWorld, a window closed) ends
 * nothing by itself; a session whose port isn't drawn into again costs
 * nothing but its record. */

static void pic_free(int i)
{
    bb_host_free(cs_pics[i].dst);
    bb_host_free(cs_pics[i].embedded);
    bb_host_free(cs_pics[i].reading);
    memset(&cs_pics[i], 0, sizeof cs_pics[i]);
}

/* A picture DrawPicture starts into the port: heeded when the port is
 * matched (DrawMatchedPicture's own picture is already there). */
bool cs_qd_picture_begin(gaddr port)
{
    if (cs_npics && cs_pics[cs_npics - 1].port == port && cs_pics[cs_npics - 1].own &&
        !cs_pics[cs_npics - 1].matched) {
        cs_pics[cs_npics - 1].matched = true; /* DrawMatchedPicture's, now begun */
        mc_changed();
        return false;
    }
    if (cs_npics >= CS_PICTURES)
        return false;
    bool matched = false;
    for (int i = 0; i < cs_nsessions && !matched; i++)
        matched = match_ok(cs_sessions[i]) && rd32(cs_sessions[i] + MR_PORT) == port;
    for (int i = 0; i < cs_npics && !matched; i++)
        matched = cs_pics[i].port == port && cs_pics[i].matched && !cs_pics[i].disabled;
    if (!matched)
        return false;
    memset(&cs_pics[cs_npics], 0, sizeof cs_pics[0]);
    cs_pics[cs_npics].port = port;
    cs_pics[cs_npics].matched = true;
    cs_npics++;
    sessions_count();
    return true;
}

void cs_qd_picture_end(gaddr port)
{
    if (cs_npics && cs_pics[cs_npics - 1].port == port) {
        pic_free(--cs_npics);
        sessions_count();
    }
}

static int list_profiles(char ***out);
static void free_list(char **paths, int n);
static bool identifier_matches(gaddr ident, cs_blob b);

/* The profile in the folder an identifier names (its bytes, the host's). */
static uint8_t *identified_profile(gaddr ident, uint32_t *n)
{
    char **paths;
    int count = list_profiles(&paths);
    uint8_t *found = NULL;
    for (int i = 0; i < count && !found; i++) {
        uint32_t size = 0;
        uint8_t *data = read_host_file(paths[i], &size);
        if (data && identifier_matches(ident, (cs_blob){ data, size })) {
            found = data;
            *n = size;
        } else
            bb_host_free(data);
    }
    free_list(paths, count);
    return found;
}

void cs_qd_comment(gaddr port, int kind, gaddr data, int size)
{
    if (kind < cmBeginProfile || kind > cmComment)
        return;
    int i = cs_npics - 1;
    while (i >= 0 && cs_pics[i].port != port)
        i--;
    if (i < 0 || !cs_pics[i].matched)
        return;
    gaddr p = data && rd32(data) && size > 0 ? rd32(data) : 0;
    switch (kind) {
    case cmEnableMatching:
    case cmDisableMatching:
        cs_pics[i].disabled = kind == cmDisableMatching;
        break;
    case cmEndProfile:
        bb_host_free(cs_pics[i].embedded);
        cs_pics[i].embedded = NULL;
        cs_pics[i].embedded_n = 0;
        break;
    case cmBeginProfile: { /* ColorSync 1.0's profile (or an ICC one) */
        uint8_t *b = p ? bb_host_malloc((size_t)size) : NULL;
        uint32_t n = (uint32_t)size;
        if (b) {
            gget(b, p, n);
            if (cs_is_cs1(b, n)) {
                uint8_t *icc = cs_icc_of_cs1(b, n, &n);
                bb_host_free(b);
                b = icc;
            }
        }
        if (b && cs_blob_valid((cs_blob){ b, n })) {
            bb_host_free(cs_pics[i].embedded);
            cs_pics[i].embedded = b;
            cs_pics[i].embedded_n = n;
        } else
            bb_host_free(b);
        break;
    }
    case cmComment: {
        if (!p || size < 4)
            return;
        uint32_t sel = rd32(p), n = (uint32_t)size - 4;
        if (sel == cmBeginProfileSel || sel == cmContinueProfileSel) {
            if (sel == cmBeginProfileSel) {
                bb_host_free(cs_pics[i].reading);
                cs_pics[i].reading = NULL;
                cs_pics[i].reading_n = 0;
            } else if (!cs_pics[i].reading)
                return;
            uint8_t *r = bb_host_realloc(cs_pics[i].reading, cs_pics[i].reading_n + n + 1);
            if (!r)
                return;
            gget(r + cs_pics[i].reading_n, p + 4, n);
            cs_pics[i].reading = r;
            cs_pics[i].reading_n += n;
            return; /* nothing drawn differently yet */
        }
        if (sel == cmEndProfileSel && cs_pics[i].reading) {
            if (cs_blob_valid((cs_blob){ cs_pics[i].reading, cs_pics[i].reading_n })) {
                bb_host_free(cs_pics[i].embedded);
                cs_pics[i].embedded = cs_pics[i].reading;
                cs_pics[i].embedded_n = cs_pics[i].reading_n;
            } else
                bb_host_free(cs_pics[i].reading);
            cs_pics[i].reading = NULL;
            cs_pics[i].reading_n = 0;
        } else if (sel == cmProfileIdentifierSel && n >= 144) {
            uint32_t found_n = 0;
            uint8_t *found = identified_profile(p + 4, &found_n);
            if (found) {
                bb_host_free(cs_pics[i].embedded);
                cs_pics[i].embedded = found;
                cs_pics[i].embedded_n = found_n;
            }
        } else
            return;
        break;
    }
    }
    mc_changed();
}

/* A picture drawn matched to the destination profile (the system's for
 * none), its own comments saying the source. */
void tb_NCMDrawMatchedPicture(gaddr myPicture, gaddr dst, gaddr myRect)
{
    gaddr port = qd_port();
    if (!myPicture || !myRect || !port)
        return;
    if ((dst && !profile_data(dst)) || cs_npics >= CS_PICTURES) {
        tb_DrawPicture(myPicture, myRect);
        return;
    }
    int i = cs_npics++;
    memset(&cs_pics[i], 0, sizeof cs_pics[i]);
    cs_pics[i].port = port;
    cs_pics[i].own = true;
    if (dst)
        cs_pics[i].dst = host_bytes(profile_data(dst), &cs_pics[i].dst_n);
    sessions_count();
    tb_DrawPicture(myPicture, myRect);
    /* DrawPicture's own pictures pair up, leaving this one last */
    while (cs_npics > i)
        pic_free(--cs_npics);
    sessions_count();
}

/* A new launch: no sessions (their records went with the old heap). */
static void matching_reset(void)
{
    cs_nsessions = 0;
    while (cs_npics)
        pic_free(--cs_npics);
    sessions_count();
}

/* In the picture being recorded, a comment turning matching on or off. */
void tb_CMEnableMatchingComment(int8_t enableIt)
{
    tb_PicComment(enableIt ? cmEnableMatching : cmDisableMatching, 0, 0);
}

/* The profile in a picture being recorded: cmComment ($E0) comments, the
 * first cmBeginProfileSel, the rest cmContinueProfileSel, then
 * cmEndProfileSel; or one cmProfileIdentifierSel. */
static void profile_comments(gaddr data, uint32_t n, bool identifier)
{
    enum { cmComment = 224, CHUNK = 32000 };
    gaddr h = tb_NewHandle(4 + CHUNK, false, false);
    if (!h)
        return;
    for (uint32_t at = 0, first = 1; at < n || first; first = 0) {
        uint32_t len = n - at < CHUNK ? n - at : CHUNK;
        wr32(rd32(h), identifier ? 3 : first ? 0 : 1);
        gmemcpy(rd32(h) + 4, data + at, len);
        tb_PicComment(cmComment, (int16_t)(4 + len), h);
        at += len;
        if (identifier)
            break;
    }
    if (!identifier) {
        wr32(rd32(h), 2);
        tb_PicComment(cmComment, 4, h);
    }
    tb_DisposeHandle(h);
}

int32_t tb_NCMUseProfileComment(gaddr prof, uint32_t flags)
{
    gaddr data = profile_data(prof);
    if (!data)
        return paramErr;
    if (flags & 1) { /* cmEmbedProfileIdentifier */
        gaddr size = new_ptr(4);
        if (!size)
            return memFullErr;
        int32_t err = tb_CMCreateProfileIdentifier(prof, 0, size);
        gaddr ident = err ? 0 : new_ptr(rd32(size));
        if (ident && !tb_CMCreateProfileIdentifier(prof, ident, size))
            profile_comments(ident, rd32(size), true);
        tb_DisposePtr(ident);
        tb_DisposePtr(size);
        return err;
    }
    int8_t state = tb_HGetState(data);
    tb_HLock(data);
    profile_comments(rd32(data), (uint32_t)tb_GetHandleSize(data), false);
    tb_HSetState(data, state);
    return noErr;
}

/* ---- Profile identifiers ---- */

/* An identifier: the header, the calibration date ('calt'), and the
 * ASCII description's length and characters. */
int32_t tb_CMCreateProfileIdentifier(gaddr prof, gaddr ident, gaddr size)
{
    gaddr data = profile_data(prof);
    if (!data || !size)
        return paramErr;
    description d;
    profile_description(prof, &d);
    uint32_t len = (uint32_t)strlen(d.ascii) + 1, need = 128 + 12 + 4 + len;
    if (!ident) {
        wr32(size, need);
        return noErr;
    }
    if (rd32(size) < need)
        return paramErr;
    gmemcpy(ident, rd32(data), 128);
    gmemset(ident + 128, 0, 12);
    cs_blob t;
    if (cs_blob_tag(handle_blob(data), SIG('c', 'a', 'l', 't'), &t) && t.n >= 20)
        gput(ident + 128, t.p + 8, 12);
    wr32(ident + 140, len);
    gput(ident + 144, d.ascii, len);
    wr32(size, need);
    return noErr;
}

/* Whether a profile's bytes are the identifier's: the same header (but its
 * size and date), calibration date and description, those the identifier
 * gives. */
static bool identifier_matches(gaddr ident, cs_blob b)
{
    if (!cs_blob_valid(b))
        return false;
    uint8_t head[128];
    gget(head, ident, 128);
    if (memcmp(head + 4, b.p + 4, 20) || memcmp(head + 36, b.p + 36, 64))
        return false;
    uint8_t date[12];
    gget(date, ident + 128, 12);
    static const uint8_t none[12];
    cs_blob t;
    if (memcmp(date, none, 12)) {
        if (!cs_blob_tag(b, SIG('c', 'a', 'l', 't'), &t) || t.n < 20 || memcmp(t.p + 8, date, 12))
            return false;
    }
    uint32_t len = rd32(ident + 140);
    if (len > 1) {
        description d;
        if (!read_description(b, &d))
            return false;
        char want[256] = { 0 };
        gget(want, ident + 144, len < 255 ? len : 255);
        if (strcmp(want, d.ascii))
            return false;
    }
    return true;
}

int32_t tb_CMProfileIdentifierListSearch(gaddr ident, gaddr profileList, uint32_t listSize, gaddr matchedCount,
                                         gaddr matchedList)
{
    if (!ident || !matchedCount || (!profileList && listSize))
        return paramErr;
    uint32_t found = 0;
    for (uint32_t i = 0; i < listSize; i++) {
        gaddr prof = rd32(profileList + 4 * i);
        if (profile_data(prof) && identifier_matches(ident, handle_blob(profile_data(prof)))) {
            if (matchedList && found < rd32(matchedCount))
                wr32(matchedList + 4 * found, prof);
            found++;
        }
    }
    wr32(matchedCount, found);
    return noErr;
}

/* ---- The ColorSync Profiles folder ---- */

/* The profiles in the folder and those in it, by host path, sorted; the
 * caller frees each and the array. */
static int list_profiles(char ***out)
{
    char dir[CS_PATH];
    *out = NULL;
    if (!profiles_folder(dir, sizeof dir))
        return 0;
    char own[CS_PATH];
    own_profile(OWN_SRGB, own, sizeof own);
    own_profile(OWN_GRAY, own, sizeof own);
    char **found = NULL;
    int n = 0, cap = 0;
    char *dirs[16];
    int ndirs = 0;
    dirs[ndirs++] = bb_strdup(dir);
    for (int d = 0; d < ndirs; d++) {
        char **paths = NULL;
        int count = fm_list_dir(dirs[d], &paths);
        for (int i = 0; i < count; i++) {
            if (fm_is_dir(paths[i])) {
                if (ndirs < 16)
                    dirs[ndirs++] = paths[i], paths[i] = NULL;
            } else {
                uint8_t head[132];
                FILE *f = fopen(paths[i], "rb");
                bool ok = f && fread(head, 1, sizeof head, f) == sizeof head &&
                          cs_be32(head + 36) == SIG('a', 'c', 's', 'p');
                if (f)
                    fclose(f);
                if (ok) {
                    if (n == cap) {
                        cap = cap ? cap * 2 : 16;
                        char **grown = bb_realloc(found, (size_t)cap * sizeof *found, BB_UNTYPED);
                        if (!grown)
                            ok = false;
                        else
                            found = grown;
                    }
                    if (ok)
                        found[n++] = paths[i], paths[i] = NULL;
                }
            }
            bb_free(paths[i]);
        }
        bb_free(paths);
        bb_free(dirs[d]);
    }
    *out = found;
    return n;
}

static void free_list(char **paths, int n)
{
    for (int i = 0; i < n; i++)
        bb_free(paths[i]);
    bb_free(paths);
}

static bool read_header(const char *path, uint8_t *head)
{
    FILE *f = fopen(path, "rb");
    bool ok = f && fread(head, 1, 128, f) == 128;
    if (f)
        fclose(f);
    return ok;
}

int32_t tb_CMGetColorSyncFolderSpec(int16_t vRefNum, int8_t createFolder, gaddr foundVRefNum, gaddr foundDirID)
{
    int16_t err = tb_FindFolder(vRefNum, (int32_t)FOLDER_PROFILES, createFolder, foundVRefNum, foundDirID);
    return err == fnfErr ? cmProfileNotFound : err;
}

int32_t tb_CMGetColorSyncFolderPath(int8_t createFolder, gaddr lpBuffer, uint32_t uSize)
{
    char dir[CS_PATH];
    if (!lpBuffer || !uSize)
        return paramErr;
    if (fm_find_folder(FOLDER_PROFILES, createFolder != 0, dir, sizeof dir))
        return cmProfileNotFound;
    uint8_t mac[CS_PATH];
    size_t n = fm_mac_path_of_host(dir, mac, sizeof mac);
    if (!n || n + 1 > uSize)
        return paramErr;
    gput(lpBuffer, mac, (uint32_t)n);
    wr8(lpBuffer + (uint32_t)n, 0);
    return noErr;
}

/* What a search record asks of a header. */
static bool search_matches(gaddr rec, const uint8_t *head)
{
    uint32_t mask = rd32(rec + 36);
    static const struct {
        uint32_t bit, rec_off, head_off, len;
    } fields[] = {
        { 0x01, 0, 4, 4 },   { 0x02, 4, 12, 4 },  { 0x04, 8, 16, 4 }, { 0x08, 12, 20, 4 },
        { 0x10, 16, 48, 4 }, { 0x20, 20, 52, 4 }, { 0x40, 24, 56, 8 }, { 0x80, 32, 44, 4 },
    };
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++) {
        if (!(mask & fields[i].bit))
            continue;
        for (uint32_t k = 0; k < fields[i].len; k++)
            if (rd8(rec + fields[i].rec_off + k) != head[fields[i].head_off + k])
                return false;
    }
    return true;
}

/* A search's files found again: those the record (or identifier) matches
 * and the filter keeps. */
static int32_t run_search(gaddr *search, gaddr refCon)
{
    char **paths;
    int n = list_profiles(&paths);
    gaddr s = *search;
    uint32_t kind = rd32(rd32(s) + SR_KIND);
    tb_SetHandleSize(s, SR_FILES);
    uint32_t found = 0;
    gaddr spec = new_ptr(FSSpec_SIZEOF + 2);
    int32_t err = spec ? noErr : memFullErr;
    for (int i = 0; i < n && !err; i++) {
        uint8_t head[128];
        if (!read_header(paths[i], head))
            continue;
        bool keep;
        if (kind == 1) {
            uint32_t size = 0;
            uint8_t *data = read_host_file(paths[i], &size);
            cs_blob b = { data, size };
            gaddr ident = rd32(rd32(s) + SR_IDENT);
            int8_t state = tb_HGetState(ident);
            tb_HLock(ident);
            keep = data && identifier_matches(rd32(ident), b);
            tb_HSetState(ident, state);
            bb_host_free(data);
        } else {
            uint8_t rec[44];
            gget(rec, rd32(s) + SR_RECORD, 44);
            gaddr r = new_ptr(44);
            if (!r) {
                err = memFullErr;
                break;
            }
            gput(r, rec, 44);
            keep = search_matches(r, head);
            gaddr filter = rd32(r + 40);
            tb_DisposePtr(r);
            if (keep && filter) { /* the program's filter: true leaves it out */
                gaddr prof;
                if (open_path(paths[i], &prof) == noErr) {
                    uint32_t a[2] = { prof, refCon };
                    keep = (call_proc(filter, uppCMProfileFilterProcInfo, a, 2) & 0xFF) == 0;
                    tb_CMCloseProfile(prof);
                }
            }
        }
        if (!keep)
            continue;
        fm_spec_of_path(paths[i], spec);
        tb_SetHandleSize(s, (int32_t)(SR_FILES + SR_FILE_SIZE * (found + 1)));
        if ((uint32_t)tb_GetHandleSize(s) != SR_FILES + SR_FILE_SIZE * (found + 1)) {
            err = memFullErr;
            break;
        }
        gmemcpy(rd32(s) + SR_FILES + SR_FILE_SIZE * found, spec, FSSpec_SIZEOF);
        found++;
    }
    tb_DisposePtr(spec);
    free_list(paths, n);
    wr32(rd32(s) + SR_COUNT, found);
    wr32(rd32(s) + SR_REFCON, refCon);
    return err;
}

static gaddr search_ok(gaddr search)
{
    return search && mm_handle_valid(search) && rd32(search) && (uint32_t)tb_GetHandleSize(search) >= SR_FILES &&
                   rd32(rd32(search)) == MAGIC_SEARCH
               ? search
               : 0;
}

static int32_t new_search(uint32_t kind, gaddr record, gaddr ident, uint32_t ident_size, gaddr refCon, gaddr count,
                          gaddr searchResult)
{
    if (!searchResult)
        return paramErr;
    gaddr s = tb_NewHandle(SR_FILES, false, true);
    if (!s)
        return memFullErr;
    wr32(rd32(s) + SR_MAGIC, MAGIC_SEARCH);
    wr32(rd32(s) + SR_KIND, kind);
    if (record)
        gmemcpy(rd32(s) + SR_RECORD, record, 44);
    if (ident) {
        gaddr h = tb_NewHandle((int32_t)ident_size, false, false);
        if (!h) {
            tb_DisposeHandle(s);
            return memFullErr;
        }
        gmemcpy(rd32(h), ident, ident_size);
        wr32(rd32(s) + SR_IDENT, h);
    }
    int32_t err = run_search(&s, refCon);
    put32_opt(count, rd32(rd32(s) + SR_COUNT));
    wr32(searchResult, s);
    return err;
}

int32_t tb_CMNewProfileSearch(gaddr searchSpec, gaddr refCon, gaddr count, gaddr searchResult)
{
    if (!searchSpec)
        return paramErr;
    return new_search(0, searchSpec, 0, 0, refCon, count, searchResult);
}

int32_t tb_CMProfileIdentifierFolderSearch(gaddr ident, gaddr matchedCount, gaddr searchResult)
{
    if (!ident)
        return paramErr;
    uint32_t len = rd32(ident + 140);
    if (len > 4096)
        return paramErr;
    return new_search(1, 0, ident, 144 + len, 0, matchedCount, searchResult);
}

int32_t tb_CMUpdateProfileSearch(gaddr search, gaddr refCon, gaddr count)
{
    if (!search_ok(search))
        return cmInvalidSearch;
    int32_t err = run_search(&search, refCon);
    put32_opt(count, rd32(rd32(search) + SR_COUNT));
    return err;
}

void tb_CMDisposeProfileSearch(gaddr search)
{
    if (!search_ok(search))
        return;
    if (rd32(rd32(search) + SR_IDENT))
        tb_DisposeHandle(rd32(rd32(search) + SR_IDENT));
    wr32(rd32(search), 0);
    tb_DisposeHandle(search);
}

int32_t tb_CMSearchGetIndProfileFileSpec(gaddr search, uint32_t index, gaddr profileFile)
{
    if (!search_ok(search))
        return cmInvalidSearch;
    if (index < 1 || index > rd32(rd32(search) + SR_COUNT))
        return cmIndexRangeErr;
    if (profileFile)
        gmemcpy(profileFile, rd32(search) + SR_FILES + SR_FILE_SIZE * (index - 1), FSSpec_SIZEOF);
    return noErr;
}

int32_t tb_CMSearchGetIndProfile(gaddr search, uint32_t index, gaddr prof)
{
    if (!prof)
        return paramErr;
    gaddr loc = new_ptr(LOC_CURRENT);
    if (!loc)
        return memFullErr;
    wr16(loc, cmFileBasedProfile);
    int32_t err = tb_CMSearchGetIndProfileFileSpec(search, index, loc + 2);
    gaddr p = 0;
    if (!err)
        err = open_location(loc, &p);
    wr32(prof, err ? 0 : p);
    tb_DisposePtr(loc);
    return err;
}

/* The folder's seed: its profiles' names, sizes and dates, hashed. */
static uint32_t folder_seed(char **paths, int n)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) {
        for (const char *p = paths[i]; *p; p++)
            h = (h ^ (uint8_t)*p) * 16777619u;
        struct stat st;
        if (stat(paths[i], &st) == 0) {
            h = (h ^ (uint32_t)st.st_size) * 16777619u;
            h = (h ^ (uint32_t)st.st_mtime) * 16777619u;
        }
    }
    return h | 1;
}

/* Each profile in the folder to the program's routine, with its header,
 * name and location (CMProfileIterateData, version 2's form). */
int32_t tb_CMIterateColorSyncFolder(gaddr proc, gaddr seed, gaddr count, gaddr refCon)
{
    enum {
        IT_VERSION = 0, IT_HEADER = 4, IT_CODE = 132, IT_NAME = 134, IT_LOC = 390, IT_UNICOUNT = 648,
        IT_UNINAME = 652, IT_ASCII = 656, IT_MAKE = 660, IT_SIZE = 664,
    };
    char **paths;
    int n = list_profiles(&paths);
    uint32_t s = folder_seed(paths, n);
    put32_opt(seed, s);
    put32_opt(count, (uint32_t)n);
    int32_t err = noErr;
    if (proc) {
        gaddr it = new_ptr(IT_SIZE), uni = new_ptr(512), ascii = new_ptr(256);
        if (!it || !uni || !ascii)
            err = memFullErr;
        for (int i = 0; i < n && !err; i++) {
            uint32_t size = 0;
            uint8_t *data = read_host_file(paths[i], &size);
            cs_blob b = { data, size };
            if (!data || !cs_blob_valid(b)) {
                bb_host_free(data);
                continue;
            }
            description d;
            read_description(b, &d);
            gmemset(it, 0, IT_SIZE);
            wr32(it + IT_VERSION, 0x00020000); /* cmProfileIterateDataVersion2 */
            gput(it + IT_HEADER, data, 128);
            wr16(it + IT_CODE, (uint16_t)d.script);
            gput(it + IT_NAME, d.mac, (uint32_t)d.mac[0] + 1);
            wr16(it + IT_LOC, cmFileBasedProfile);
            fm_spec_of_path(paths[i], it + IT_LOC + 2);
            wr32(it + IT_UNICOUNT, d.nuni);
            for (uint32_t k = 0; k < d.nuni; k++)
                wr16(uni + 2 * k, d.uni[k]);
            wr32(it + IT_UNINAME, uni);
            gput(ascii, d.ascii, (uint32_t)strlen(d.ascii) + 1);
            wr32(it + IT_ASCII, ascii);
            bb_host_free(data);
            uint32_t a[2] = { it, refCon };
            err = (int16_t)call_proc(proc, uppCMProfileIterateProcInfo, a, 2);
        }
        tb_DisposePtr(it);
        tb_DisposePtr(uni);
        tb_DisposePtr(ascii);
    }
    free_list(paths, n);
    return err;
}

/* ---- The system profile and the defaults ---- */

/* For printing (print_layout.c): a profile file's bytes as an ICC
 * profile (a ColorSync 1.0 one made one), or the system profile's for
 * NULL (Blue Box's sRGB when none is set); NULL when it isn't one. */
uint8_t *cs_profile_bytes(const char *path, uint32_t *size)
{
    char own[CS_PATH];
    if (!path) {
        path = cs_system_path[0] ? cs_system_path : own_profile(OWN_SRGB, own, sizeof own) ? own : NULL;
        if (!path) /* no folder for it: made in code */
            return cs_make_srgb(size);
    }
    uint32_t n = 0;
    uint8_t *data = read_host_file(path, &n);
    if (data && cs_is_cs1(data, n)) {
        uint32_t m = 0;
        uint8_t *icc = cs_icc_of_cs1(data, n, &m);
        bb_host_free(data);
        data = icc;
        n = m;
    }
    if (data && !cs_blob_valid((cs_blob){ data, n })) {
        bb_host_free(data);
        data = NULL;
    }
    *size = data ? n : 0;
    return data;
}

int32_t tb_CMGetSystemProfile(gaddr prof)
{
    if (!prof)
        return paramErr;
    gaddr p = 0;
    int32_t err = open_system(&p);
    wr32(prof, err ? 0 : p);
    return err;
}

/* A profile file's host path, if it is one. */
static int32_t profile_file(gaddr spec, char *path, size_t pathsize)
{
    if (!spec_path(spec, path, pathsize))
        return fnfErr;
    uint8_t head[128];
    if (!read_header(path, head) || cs_be32(head + 36) != SIG('a', 'c', 's', 'p'))
        return cmInvalidProfile;
    return noErr;
}

int32_t tb_CMSetSystemProfile(gaddr profileFileSpec)
{
    char path[CS_PATH];
    if (!profileFileSpec)
        return paramErr;
    cs_load_prefs();
    int32_t err = profile_file(profileFileSpec, path, sizeof path);
    if (!err) {
        snprintf(cs_system_path, sizeof cs_system_path, "%s", path);
        cs_save_system();
    }
    return err;
}

int32_t tb_NCMSetSystemProfile(gaddr profLoc)
{
    if (!profLoc)
        return paramErr;
    if (rd16(profLoc) != cmFileBasedProfile)
        return cmInvalidProfileLocation;
    return tb_CMSetSystemProfile(profLoc + 2);
}

static char *default_slot(uint32_t kind, uint32_t key, bool make)
{
    for (int i = 0; i < CS_DEFAULTS; i++)
        if (cs_defaults[i].kind == kind && cs_defaults[i].key == key)
            return cs_defaults[i].path;
    if (make)
        for (int i = 0; i < CS_DEFAULTS; i++)
            if (!cs_defaults[i].kind) {
                cs_defaults[i].kind = kind, cs_defaults[i].key = key;
                return cs_defaults[i].path;
            }
    return NULL;
}

static int32_t open_default(uint32_t kind, uint32_t key, gaddr *prof)
{
    cs_load_prefs();
    char *path = default_slot(kind, key, false);
    if (path && path[0] && open_path(path, prof) == noErr)
        return noErr;
    return cmProfileNotFound;
}

static int32_t set_default(uint32_t kind, uint32_t key, gaddr prof)
{
    char path[CS_PATH];
    if (!profile_data(prof))
        return paramErr;
    if (!profile_path(prof, path, sizeof path))
        return cmInvalidProfileLocation;
    cs_load_prefs();
    char *slot = default_slot(kind, key, true);
    if (!slot)
        return memFullErr;
    snprintf(slot, CS_PATH, "%s", path);
    cs_save_defaults();
    return noErr;
}

/* By space: the one set, or Blue Box's sRGB and gray. */
static int32_t open_by_space(uint32_t space, gaddr *prof)
{
    if (open_default(DEF_SPACE, space, prof) == noErr)
        return noErr;
    if (space == SPACE_RGB)
        return open_own(OWN_SRGB, prof);
    if (space == SPACE_GRAY)
        return open_own(OWN_GRAY, prof);
    return cmProfileNotFound;
}

int32_t tb_CMGetDefaultProfileBySpace(int32_t dataColorSpace, gaddr prof)
{
    if (!prof)
        return paramErr;
    gaddr p = 0;
    int32_t err = open_by_space(dataColorSpace, &p);
    wr32(prof, err ? 0 : p);
    return err;
}

int32_t tb_CMSetDefaultProfileBySpace(int32_t dataColorSpace, gaddr prof)
{
    if (profile_data(prof) && profile_header32(prof, 16) != (uint32_t)dataColorSpace)
        return cmInvalidColorSpace;
    return set_default(DEF_SPACE, dataColorSpace, prof);
}

/* The main display's ID (the system profile is its). */
static uint32_t main_avid(void)
{
    gaddr id = new_ptr(4);
    uint32_t v = 0;
    if (id && tb_DMGetDisplayIDByGDevice(tb_GetMainDevice(), id, 1) == noErr)
        v = rd32(id);
    tb_DisposePtr(id);
    return v;
}

int32_t tb_CMGetProfileByAVID(uint32_t theAVID, gaddr prof)
{
    if (!prof)
        return paramErr;
    gaddr p = 0;
    int32_t err = open_default(DEF_AVID, theAVID, &p);
    if (err)
        err = open_system(&p);
    wr32(prof, err ? 0 : p);
    return err;
}

int32_t tb_CMSetProfileByAVID(uint32_t theAVID, gaddr prof)
{
    int32_t err = set_default(DEF_AVID, theAVID, prof);
    char path[CS_PATH];
    if (!err && theAVID == main_avid() && profile_path(prof, path, sizeof path)) {
        snprintf(cs_system_path, sizeof cs_system_path, "%s", path);
        cs_save_system();
    }
    return err;
}

/* By use (ColorSync 3's): the one set; else the display's and proofing's
 * the system profile, input's the RGB default, output's the CMYK
 * default or the RGB. */
int32_t tb_CMGetDefaultProfileByUse(int32_t use, gaddr prof)
{
    if (!prof)
        return paramErr;
    gaddr p = 0;
    int32_t err = open_default(DEF_USE, use, &p);
    if (err) {
        if ((uint32_t)use == SIG('i', 'n', 'p', 't'))
            err = open_by_space(SPACE_RGB, &p);
        else if ((uint32_t)use == SIG('o', 'u', 't', 'p'))
            err = open_by_space(SPACE_CMYK, &p) == noErr ? noErr : open_by_space(SPACE_RGB, &p);
        else
            err = open_system(&p);
    }
    wr32(prof, err ? 0 : p);
    return err;
}

int32_t tb_CMSetDefaultProfileByUse(int32_t use, gaddr prof) { return set_default(DEF_USE, use, prof); }

/* ---- The CMM ---- */

int32_t tb_CMGetPreferredCMM(gaddr cmmType, gaddr preferredCMMnotfound)
{
    put32_opt(cmmType, kDefaultCMM);
    put_bool(preferredCMMnotfound, false);
    return noErr;
}

/* The one CMM (CMMInfo): Blue Box's, standing for the default. */
int32_t tb_CMIterateCMMInfo(gaddr proc, gaddr count, gaddr refCon)
{
    enum { MI_SIZE = 4 + 4 + 4 + 4 + 32 + 256 + 4 + 64 + 4 + 512 };
    put32_opt(count, 1);
    if (!proc)
        return noErr;
    gaddr info = new_ptr(MI_SIZE);
    if (!info)
        return memFullErr;
    static const char name[] = "Blue Box CMM", desc[] = "Matrix, tone curve and table matching";
    wr32(info, MI_SIZE);
    wr32(info + 4, kDefaultCMM);
    wr32(info + 8, SIG('b', 'b', 'o', 'x'));
    wr32(info + 12, (uint32_t)gestalt_value(SIG('c', 'm', 't', 'c'), kCSVersionPPC) << 16);
    wr8(info + 16, sizeof name - 1);
    gput(info + 17, name, sizeof name - 1);
    wr8(info + 48, sizeof desc - 1);
    gput(info + 49, desc, sizeof desc - 1);
    wr32(info + 304, sizeof name - 1);
    for (uint32_t i = 0; i < sizeof name - 1; i++)
        wr16(info + 308 + 2 * i, (uint8_t)name[i]);
    wr32(info + 372, sizeof desc - 1);
    for (uint32_t i = 0; i < sizeof desc - 1; i++)
        wr16(info + 376 + 2 * i, (uint8_t)desc[i]);
    uint32_t a[2] = { info, refCon };
    int32_t err = (int16_t)call_proc(proc, uppCMMIterateProcInfo, a, 2);
    tb_DisposePtr(info);
    return err;
}

int32_t tb_CMGetColorSyncVersion(gaddr version)
{
    if (!version)
        return paramErr;
    wr32(version, gestalt_value(SIG('c', 'm', 't', 'c'), kCSVersionPPC));
    return noErr;
}

/* There is no ColorSync control panel to open. */
int32_t tb_CMLaunchControlPanel(uint32_t flags)
{
    (void)flags;
    return unimpErr;
}

/* A ColorSync 1.0 profile in a new handle: a display's or scanner's
 * matrix and tone curves, or a gray curve (1.0 had no tables: other
 * profiles can't be made one). */
int32_t tb_CMConvertProfile2to1(gaddr profv2, gaddr profv1)
{
    put32_opt(profv1, 0);
    gaddr data = profile_data(profv2);
    if (!data || !profv1)
        return paramErr;
    description d;
    if (!profile_description(profv2, &d))
        memset(&d, 0, sizeof d);
    int8_t state = tb_HGetState(data);
    tb_HLock(data);
    uint32_t n = 0;
    uint8_t *v1 = cs_make_cs1(handle_blob(data), d.mac, d.script, &n);
    tb_HSetState(data, state);
    if (!v1)
        return cmMethodError;
    gaddr h = new_handle_with(v1, n);
    bb_host_free(v1);
    if (!h)
        return memFullErr;
    wr32(profv1, h);
    return noErr;
}

/* ---- Flattening ---- */

/* Bytes to the program's flatten routine: open, the bytes in pieces,
 * close. */
static int32_t flatten_out(gaddr proc, gaddr refCon, gaddr data, uint32_t n)
{
    enum { PIECE = 0x4000 };
    gaddr size = new_ptr(4);
    if (!size)
        return memFullErr;
    wr32(size, n);
    uint32_t a[4] = { 2 /* cmOpenWriteSpool */, size, 0, refCon };
    int32_t err = (int16_t)call_proc(proc, uppCMFlattenProcInfo, a, 4);
    for (uint32_t at = 0; at < n && !err;) {
        uint32_t len = n - at < PIECE ? n - at : PIECE;
        wr32(size, len);
        uint32_t w[4] = { 4 /* cmWriteSpool */, size, data + at, refCon };
        err = (int16_t)call_proc(proc, uppCMFlattenProcInfo, w, 4);
        at += len;
    }
    wr32(size, 0);
    uint32_t c[4] = { 5 /* cmCloseSpool */, size, 0, refCon };
    int32_t e2 = (int16_t)call_proc(proc, uppCMFlattenProcInfo, c, 4);
    tb_DisposePtr(size);
    return err ? err : e2;
}

int32_t tb_CMFlattenProfile(gaddr prof, uint32_t flags, gaddr proc, gaddr refCon, gaddr preferredCMMnotfound)
{
    gaddr data = profile_data(prof);
    if (!data || !proc)
        return paramErr;
    (void)flags;
    put_bool(preferredCMMnotfound, false);
    int8_t state = tb_HGetState(data);
    tb_HLock(data);
    int32_t err = flatten_out(proc, refCon, rd32(data), (uint32_t)tb_GetHandleSize(data));
    tb_HSetState(data, state);
    return err;
}

/* The bytes the program's routine gives, in a new handle. */
static int32_t flatten_in(gaddr proc, gaddr refCon, gaddr *out)
{
    enum { PIECE = 0x4000 };
    gaddr size = new_ptr(4), buf = new_ptr(PIECE), h = tb_NewHandle(0, false, false);
    int32_t err = size && buf && h ? noErr : memFullErr;
    if (!err) {
        uint32_t a[4] = { 1 /* cmOpenReadSpool */, size, 0, refCon };
        err = (int16_t)call_proc(proc, uppCMFlattenProcInfo, a, 4);
    }
    for (uint32_t total = 0; !err;) {
        wr32(size, PIECE);
        uint32_t r[4] = { 3 /* cmReadSpool */, size, buf, refCon };
        err = (int16_t)call_proc(proc, uppCMFlattenProcInfo, r, 4);
        uint32_t got = rd32(size);
        if (err || !got)
            break;
        if (got > PIECE)
            got = PIECE;
        tb_SetHandleSize(h, (int32_t)(total + got));
        if ((uint32_t)tb_GetHandleSize(h) != total + got)
            err = memFullErr;
        else
            gmemcpy(rd32(h) + total, buf, got);
        total += got;
    }
    if (size) {
        wr32(size, 0);
        uint32_t c[4] = { 5 /* cmCloseSpool */, size, 0, refCon };
        call_proc(proc, uppCMFlattenProcInfo, c, 4);
    }
    if (!err && !cs_blob_valid(handle_blob(h)))
        err = cmInvalidProfile;
    tb_DisposePtr(size);
    tb_DisposePtr(buf);
    if (err && h) {
        tb_DisposeHandle(h);
        h = 0;
    }
    *out = h;
    return err;
}

/* A new file in the Temporary Items folder. */
static bool temp_file(char *path, size_t pathsize)
{
    char dir[CS_PATH];
    if (fm_find_folder(SIG('t', 'e', 'm', 'p'), true, dir, sizeof dir))
        return false;
    for (int i = 1; i < 10000; i++) {
        snprintf(path, pathsize, "%s/Unflattened Profile %d", dir, i);
        struct stat st;
        if (stat(path, &st) != 0)
            return true;
    }
    return false;
}

int32_t tb_CMUnflattenProfile(gaddr resultFileSpec, gaddr proc, gaddr refCon, gaddr preferredCMMnotfound)
{
    if (!resultFileSpec || !proc)
        return paramErr;
    put_bool(preferredCMMnotfound, false);
    gaddr h;
    int32_t err = flatten_in(proc, refCon, &h);
    if (err)
        return err;
    char path[CS_PATH];
    if (!temp_file(path, sizeof path))
        err = ioErr;
    else {
        uint32_t n = (uint32_t)tb_GetHandleSize(h);
        uint8_t *copy = bb_host_malloc(n);
        if (!copy)
            err = memFullErr;
        else {
            gget(copy, rd32(h), n);
            err = write_host_profile(path, copy, n);
            bb_host_free(copy);
        }
        if (!err)
            fm_spec_of_path(path, resultFileSpec);
    }
    tb_DisposeHandle(h);
    return err;
}

int32_t tb_NCMUnflattenProfile(gaddr targetLocation, gaddr proc, gaddr refCon, gaddr preferredCMMnotfound)
{
    if (!targetLocation || !proc)
        return paramErr;
    put_bool(preferredCMMnotfound, false);
    gaddr h;
    int32_t err = flatten_in(proc, refCon, &h);
    if (err)
        return err;
    err = write_location(targetLocation, h);
    tb_DisposeHandle(h);
    return err;
}

/* ---- PostScript ---- */

static int32_t ps_out(gaddr proc, gaddr refCon, char *text)
{
    if (!text)
        return cmMethodError;
    uint32_t n = (uint32_t)strlen(text);
    gaddr buf = new_ptr(n + 1);
    int32_t err = buf ? noErr : memFullErr;
    if (buf) {
        gput(buf, text, n);
        err = flatten_out(proc, refCon, buf, n);
        tb_DisposePtr(buf);
    }
    bb_host_free(text);
    return err;
}

/* A profile's bytes copied to the host (the program's routine may move
 * memory). */
static uint8_t *host_copy(gaddr prof, cs_blob *b)
{
    cs_blob g = handle_blob(profile_data(prof));
    uint8_t *p = g.n ? bb_host_malloc(g.n) : NULL;
    if (p)
        memcpy(p, g.p, g.n);
    b->p = p, b->n = p ? g.n : 0;
    return p;
}

int32_t tb_CMGetPS2ColorSpace(gaddr srcProf, uint32_t flags, gaddr proc, gaddr refCon, gaddr preferredCMMnotfound)
{
    if (!profile_data(srcProf) || !proc)
        return paramErr;
    (void)flags;
    put_bool(preferredCMMnotfound, false);
    cs_blob b;
    uint8_t *copy = host_copy(srcProf, &b);
    char *text = copy ? cs_ps_color_space(b) : NULL;
    bb_host_free(copy);
    return ps_out(proc, refCon, text);
}

int32_t tb_CMGetPS2ColorRenderingIntent(gaddr srcProf, uint32_t flags, gaddr proc, gaddr refCon,
                                        gaddr preferredCMMnotfound)
{
    if (!profile_data(srcProf) || !proc)
        return paramErr;
    (void)flags;
    put_bool(preferredCMMnotfound, false);
    static const char *const intents[4] = { "/Perceptual", "/RelativeColorimetric", "/Saturation",
                                            "/AbsoluteColorimetric" };
    uint32_t intent = profile_header32(srcProf, 64) & 3;
    char *text = bb_host_malloc(32);
    if (!text)
        return memFullErr;
    snprintf(text, 32, "%s", intents[intent]);
    return ps_out(proc, refCon, text);
}

static char *rendering_of(gaddr srcProf, gaddr dstProf)
{
    cs_blob s, d;
    uint8_t *sc = host_copy(srcProf, &s), *dc = host_copy(dstProf, &d);
    char *text = sc && dc ? cs_ps_rendering(s, d) : NULL;
    bb_host_free(sc);
    bb_host_free(dc);
    return text;
}

int32_t tb_CMGetPS2ColorRendering(gaddr srcProf, gaddr dstProf, uint32_t flags, gaddr proc, gaddr refCon,
                                  gaddr preferredCMMnotfound)
{
    if (!profile_data(srcProf) || !profile_data(dstProf) || !proc)
        return paramErr;
    (void)flags;
    put_bool(preferredCMMnotfound, false);
    return ps_out(proc, refCon, rendering_of(srcProf, dstProf));
}

int32_t tb_CMGetPS2ColorRenderingVMSize(gaddr srcProf, gaddr dstProf, gaddr vmSize, gaddr preferredCMMnotfound)
{
    if (!profile_data(srcProf) || !profile_data(dstProf) || !vmSize)
        return paramErr;
    put_bool(preferredCMMnotfound, false);
    char *text = rendering_of(srcProf, dstProf);
    if (!text)
        return cmMethodError;
    wr32(vmSize, (uint32_t)strlen(text) * 2 + 1024); /* the dictionary and its procedures */
    bb_host_free(text);
    return noErr;
}

/* ---- Conversions ---- */

static void convert(gaddr src, gaddr dst, uint32_t count, uint32_t from, uint32_t to,
                    void (*fn)(const double *in, const double *white, double *out), const double *white)
{
    for (uint32_t i = 0; i < count; i++) {
        double in[3], out[3];
        color_in(from, src + 8 * i, in);
        fn(in, white, out);
        color_out(to, out, dst + 8 * i);
    }
}

static void white_of(gaddr white, double *w)
{
    if (!white) {
        memcpy(w, cs_d50, sizeof cs_d50);
        return;
    }
    for (int i = 0; i < 3; i++)
        w[i] = rd16(white + 2 * (uint32_t)i) / 32768.0;
}

static void f_xyz_lab(const double *in, const double *w, double *out) { cs_xyz_to_lab(in, w, out); }
static void f_lab_xyz(const double *in, const double *w, double *out) { cs_lab_to_xyz(in, w, out); }
static void f_xyz_luv(const double *in, const double *w, double *out) { cs_xyz_to_luv(in, w, out); }
static void f_luv_xyz(const double *in, const double *w, double *out) { cs_luv_to_xyz(in, w, out); }
static void f_rgb_hls(const double *in, const double *w, double *out) { (void)w, cs_rgb_to_hls(in, out); }
static void f_hls_rgb(const double *in, const double *w, double *out) { (void)w, cs_hls_to_rgb(in, out); }
static void f_rgb_hsv(const double *in, const double *w, double *out) { (void)w, cs_rgb_to_hsv(in, out); }
static void f_hsv_rgb(const double *in, const double *w, double *out) { (void)w, cs_hsv_to_rgb(in, out); }

static void f_xyz_yxy(const double *in, const double *w, double *out)
{
    (void)w;
    double sum = in[0] + in[1] + in[2];
    out[0] = in[1];
    out[1] = sum > 0 ? in[0] / sum : 0;
    out[2] = sum > 0 ? in[1] / sum : 0;
}

static void f_yxy_xyz(const double *in, const double *w, double *out)
{
    (void)w;
    out[1] = in[0];
    out[0] = in[2] > 0 ? in[1] * in[0] / in[2] : 0;
    out[2] = in[2] > 0 ? (1 - in[1] - in[2]) * in[0] / in[2] : 0;
}

static int32_t convert_white(gaddr src, gaddr white, gaddr dst, uint32_t count, uint32_t from, uint32_t to,
                             void (*fn)(const double *in, const double *white, double *out))
{
    if ((!src || !dst) && count)
        return paramErr;
    double w[3];
    white_of(white, w);
    convert(src, dst, count, from, to, fn, w);
    return noErr;
}

static int32_t convert_plain(gaddr src, gaddr dst, uint32_t count, uint32_t from, uint32_t to,
                             void (*fn)(const double *in, const double *white, double *out))
{
    if ((!src || !dst) && count)
        return paramErr;
    convert(src, dst, count, from, to, fn, NULL);
    return noErr;
}

int32_t tb_CMConvertXYZToLab(gaddr src, gaddr white, gaddr dst, uint32_t count)
{
    return convert_white(src, white, dst, count, SPACE_XYZ, SPACE_LAB, f_xyz_lab);
}

int32_t tb_CMConvertLabToXYZ(gaddr src, gaddr white, gaddr dst, uint32_t count)
{
    return convert_white(src, white, dst, count, SPACE_LAB, SPACE_XYZ, f_lab_xyz);
}

int32_t tb_CMConvertXYZToLuv(gaddr src, gaddr white, gaddr dst, uint32_t count)
{
    return convert_white(src, white, dst, count, SPACE_XYZ, SPACE_LUV, f_xyz_luv);
}

int32_t tb_CMConvertLuvToXYZ(gaddr src, gaddr white, gaddr dst, uint32_t count)
{
    return convert_white(src, white, dst, count, SPACE_LUV, SPACE_XYZ, f_luv_xyz);
}

int32_t tb_CMConvertXYZToYxy(gaddr src, gaddr dst, uint32_t count)
{
    return convert_plain(src, dst, count, SPACE_XYZ, SPACE_YXY, f_xyz_yxy);
}

int32_t tb_CMConvertYxyToXYZ(gaddr src, gaddr dst, uint32_t count)
{
    return convert_plain(src, dst, count, SPACE_YXY, SPACE_XYZ, f_yxy_xyz);
}

int32_t tb_CMConvertRGBToHLS(gaddr src, gaddr dst, uint32_t count)
{
    return convert_plain(src, dst, count, SPACE_RGB, SPACE_HLS, f_rgb_hls);
}

int32_t tb_CMConvertHLSToRGB(gaddr src, gaddr dst, uint32_t count)
{
    return convert_plain(src, dst, count, SPACE_HLS, SPACE_RGB, f_hls_rgb);
}

int32_t tb_CMConvertRGBToHSV(gaddr src, gaddr dst, uint32_t count)
{
    return convert_plain(src, dst, count, SPACE_RGB, SPACE_HSV, f_rgb_hsv);
}

int32_t tb_CMConvertHSVToRGB(gaddr src, gaddr dst, uint32_t count)
{
    return convert_plain(src, dst, count, SPACE_HSV, SPACE_RGB, f_hsv_rgb);
}

int32_t tb_CMConvertRGBToGray(gaddr src, gaddr dst, uint32_t count)
{
    if ((!src || !dst) && count)
        return paramErr;
    for (uint32_t i = 0; i < count; i++) {
        double rgb[3], g;
        color_in(SPACE_RGB, src + 8 * i, rgb);
        cs_naive_convert(SPACE_RGB, rgb, SPACE_GRAY, &g);
        color_out(SPACE_GRAY, &g, dst + 8 * i);
    }
    return noErr;
}

/* CMXYZColor (1.15 fixed point, 6 bytes) to CMFixedXYZColor (Fixed, 12),
 * and back. */
int32_t tb_CMConvertXYZToFixedXYZ(gaddr src, gaddr dst, uint32_t count)
{
    if ((!src || !dst) && count)
        return paramErr;
    for (uint32_t i = count; i-- > 0;) /* backward: dst may be src, and wider */
        for (int k = 2; k >= 0; k--)
            wr32(dst + 12 * i + 4 * (uint32_t)k, (uint32_t)rd16(src + 6 * i + 2 * (uint32_t)k) << 1);
    return noErr;
}

int32_t tb_CMConvertFixedXYZToXYZ(gaddr src, gaddr dst, uint32_t count)
{
    if ((!src || !dst) && count)
        return paramErr;
    for (uint32_t i = 0; i < count; i++)
        for (int k = 0; k < 3; k++) {
            int32_t v = (int32_t)rd32(src + 12 * i + 4 * (uint32_t)k);
            uint32_t u = v <= 0 ? 0 : (uint32_t)v >> 1;
            wr16(dst + 6 * i + 2 * (uint32_t)k, (uint16_t)(u > 0xFFFF ? 0xFFFF : u));
        }
    return noErr;
}

/* ---- ColorSync 1.0's calls: profiles in handles, none for the system's ---- */

static int32_t open_handle_profile(gaddr h, gaddr *prof, bool *opened)
{
    *opened = false;
    if (!h)
        return profile_or_system(0, prof, opened);
    /* a 1.0 profile, matched as the ICC profile it amounts to */
    gaddr icc = 0;
    cs_blob b = handle_blob(h);
    if (b.p && cs_is_cs1(b.p, b.n)) {
        uint32_t n = 0;
        uint8_t *data = cs_icc_of_cs1(b.p, b.n, &n);
        if (!data)
            return cmProfileError;
        icc = new_handle_with(data, n);
        bb_host_free(data);
        if (!icc)
            return memFullErr;
        h = icc;
    }
    gaddr loc = new_ptr(LOC_CURRENT);
    int32_t err = memFullErr;
    if (loc) {
        wr16(loc, cmHandleBasedProfile);
        wr32(loc + 2, h);
        err = open_location(loc, prof);
        tb_DisposePtr(loc);
    }
    if (icc) {
        if (!err)
            wr16(*prof + PR_LOC, cmNoProfileBase); /* nowhere to update */
        tb_DisposeHandle(icc);
    }
    *opened = err == noErr;
    return err;
}

int32_t tb_CWNewColorWorld(gaddr cw, gaddr src, gaddr dst)
{
    gaddr s = 0, d = 0;
    bool so = false, dop = false;
    int32_t err = open_handle_profile(src, &s, &so);
    if (!err)
        err = open_handle_profile(dst, &d, &dop);
    if (!err)
        err = tb_NCWNewColorWorld(cw, s, d);
    if (so)
        tb_CMCloseProfile(s);
    if (dop)
        tb_CMCloseProfile(d);
    return err;
}

int32_t tb_CMBeginMatching(gaddr src, gaddr dst, gaddr myRef)
{
    gaddr s = 0, d = 0;
    bool so = false, dop = false;
    int32_t err = open_handle_profile(src, &s, &so);
    if (!err)
        err = open_handle_profile(dst, &d, &dop);
    if (!err)
        err = tb_NCMBeginMatching(s, d, myRef);
    if (so)
        tb_CMCloseProfile(s);
    if (dop)
        tb_CMCloseProfile(d);
    return err;
}

void tb_CMDrawMatchedPicture(gaddr myPicture, gaddr dst, gaddr myRect)
{
    gaddr d = 0;
    bool opened = false;
    if (open_handle_profile(dst, &d, &opened) == noErr)
        tb_NCMDrawMatchedPicture(myPicture, opened && dst ? d : 0, myRect);
    else
        tb_NCMDrawMatchedPicture(myPicture, 0, myRect);
    if (opened)
        tb_CMCloseProfile(d);
}

int32_t tb_CMUseProfileComment(gaddr profile)
{
    cs_blob b = handle_blob(profile);
    if (b.p && cs_is_cs1(b.p, b.n) && b.n <= 32767) { /* 1.0's own comment, the profile whole */
        tb_PicComment(cmBeginProfile, (int16_t)b.n, profile);
        return noErr;
    }
    gaddr p;
    bool opened;
    int32_t err = open_handle_profile(profile, &p, &opened);
    if (!err)
        err = tb_NCMUseProfileComment(p, 0);
    if (opened)
        tb_CMCloseProfile(p);
    return err;
}

/* CMIString: a script code, then a Str63. */
void tb_CMGetProfileName(gaddr myProfile, gaddr IStringResult)
{
    if (!IStringResult)
        return;
    gmemset(IStringResult, 0, 66);
    gaddr p;
    bool opened;
    if (open_handle_profile(myProfile, &p, &opened))
        return;
    description d;
    if (profile_description(p, &d)) {
        wr16(IStringResult, (uint16_t)d.script);
        uint32_t n = d.mac[0] > 63 ? 63 : d.mac[0];
        wr8(IStringResult + 2, (uint8_t)n);
        gput(IStringResult + 3, d.mac + 1, n);
    }
    if (opened)
        tb_CMCloseProfile(p);
}

/* A 1.0 profile's private data: ColorSync 2's have none. */
int32_t tb_CMGetProfileAdditionalDataOffset(gaddr myProfile)
{
    (void)myProfile;
    return 0;
}

int32_t tb_ConcatenateProfiles(gaddr thru, gaddr dst, gaddr newDst)
{
    put32_opt(newDst, 0);
    return cmCantConcatenateError;
}

/* The Profile Responder's: a device's profile is the system profile. */
int32_t tb_GetProfile(int32_t deviceType, int32_t refNum, gaddr aProfile, gaddr returnedProfile)
{
    (void)refNum, (void)aProfile;
    if (!returnedProfile)
        return paramErr;
    if ((uint32_t)deviceType != SIG('g', 'd', 'e', 'v') && (uint32_t)deviceType != SIG('s', 'y', 's', ' '))
        return cmProfileNotFound;
    gaddr p;
    int32_t err = open_system(&p);
    if (err)
        return err;
    gaddr h = copy_handle(profile_data(p));
    tb_CMCloseProfile(p);
    wr32(returnedProfile, h);
    return h ? noErr : memFullErr;
}

int32_t tb_SetProfile(int32_t deviceType, int32_t refNum, gaddr newProfile) { return noErr; }

int32_t tb_SetProfileDescription(int32_t deviceType, int32_t refNum, int32_t deviceData, gaddr hProfile)
{
    return noErr;
}

int32_t tb_GetIndexedProfile(int32_t deviceType, int32_t refNum, gaddr search, gaddr returnProfile, gaddr index)
{
    put32_opt(returnProfile, 0);
    return cmProfileNotFound;
}

int32_t tb_DeleteDeviceProfile(int32_t deviceType, int32_t refNum, gaddr deleteMe) { return cmCantDeleteProfile; }
