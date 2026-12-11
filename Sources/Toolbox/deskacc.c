/*
 * Blue Box's own Apple menu items: desk accessories written in C (the
 * Calculator, Note Pad, Scrapbook, Key Caps, Stickies, the Jigsaw Puzzle,
 * SimpleSound, the Alarm Clock and PrintMonitor, da_*.c), each a desk accessory file
 * (type 'dfil') in the System Folder's Apple Menu Items, so that every
 * program's Apple menu lists them and opens them in the program's own run,
 * as System 7 opened desk accessories.  They are put there the first time
 * a run's Apple menu is made; one the user throws away stays away
 * (Preferences:Blue Box Desk Accessories lists the ones put there).
 *
 * A file's DRVR holds no Blue Box code of its own, so files written by one
 * version run in another: its Open, Control and Close are 68k glue that
 * gets the System file's 'bbDA' 0 (GetResource) and goes on into it, at 0,
 * 6 or 16; there the NATIVE words of this build call deskacc.c's routines,
 * which know the desk accessory by the tag after the glue ('BBda' and its
 * creator) and call its own (da_class).  Control's entry ends with IODone,
 * as the Chooser's does.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "deskacc_internal.h"
#include "lw.h"
#include "m68k.h"
#include "trap.h"

enum { goodbye = -1, accEvent = 64, accRun = 65, accCursor = 66, accMenu = 67 };
enum { DRVR_HDR = 18 };
enum { dNeedLock = 0x4000, dNeedTime = 0x2000, dNeedGoodBye = 0x1000, dCtlEnable = 0x0400, dRAMBased = 0x0040 };

static const da_class *const classes[] = {
    &da_alarmclock, &da_calculator, &da_jigsaw, &da_keycaps, &da_notepad, &da_scrapbook, &da_simplesound, &da_stickies,
    &da_printmonitor,
};
enum { NCLASSES = sizeof classes / sizeof classes[0] };

int da_count(void) { return NCLASSES; }
const char *da_name(int i) { return i >= 0 && i < NCLASSES ? classes[i]->name : NULL; }
uint32_t da_creator(int i) { return i >= 0 && i < NCLASSES ? classes[i]->creator : 0; }

/* ---------------------------------------------------------------------- */
/* The files */

/* The glue: Open, Control and Close each say where in 'bbDA' 0 they go
 * (D2), then the common part gets it and goes there, A0 (the parameter
 * block) and A1 (the entry) as they were. */
static const uint16_t glue[] = {
    0x7400, 0x6006,                 /* open:  MOVEQ #0,D2; BRA.S common */
    0x7406, 0x6002,                 /* ctl:   MOVEQ #6,D2; BRA.S common */
    0x7410,                         /* close: MOVEQ #16,D2 */
    0x48E7, 0x20C0,                 /* common: MOVEM.L D2/A0-A1,-(SP) */
    0x598F,                         /* SUBQ.L #4,SP */
    0x2F3C, 0x6262, 0x4441,         /* MOVE.L #'bbDA',-(SP) */
    0x4267,                         /* CLR.W -(SP) */
    0xA9A0,                         /* _GetResource */
    0x221F,                         /* MOVE.L (SP)+,D1 */
    0x670E,                         /* BEQ.S fail */
    0x2041,                         /* MOVEA.L D1,A0 */
    0x2210,                         /* MOVE.L (A0),D1 */
    0x4CDF, 0x0304,                 /* MOVEM.L (SP)+,D2/A0-A1 */
    0xD282,                         /* ADD.L D2,D1 */
    0x2F01,                         /* MOVE.L D1,-(SP) */
    0x4E75,                         /* RTS: into 'bbDA' */
    0x4CDF, 0x0304,                 /* fail: MOVEM.L (SP)+,D2/A0-A1 */
    0x70E9,                         /* MOVEQ #-23,D0 (openErr) */
    0x4E75,                         /* RTS */
};
enum { GLUE_WORDS = sizeof glue / sizeof glue[0] };

static size_t make_drvr(const da_class *k, uint8_t *out)
{
    size_t nl = strlen(k->name) + 1; /* a desk accessory's name starts with a NUL */
    size_t code = (DRVR_HDR + 1 + nl + 1) & ~(size_t)1;
    uint16_t flags = dNeedLock | dNeedGoodBye | dCtlEnable | (k->delay >= 0 ? dNeedTime : 0);
    uint16_t hdr[9] = { flags, (uint16_t)(k->delay >= 0 ? k->delay : 0), k->emask, (uint16_t)k->menu_id,
                        (uint16_t)code, 0, (uint16_t)(code + 4), 0, (uint16_t)(code + 8) };
    memset(out, 0, code);
    for (int i = 0; i < 9; i++) {
        out[2 * i] = (uint8_t)(hdr[i] >> 8);
        out[2 * i + 1] = (uint8_t)hdr[i];
    }
    out[DRVR_HDR] = (uint8_t)nl;
    out[DRVR_HDR + 1] = 0;
    memcpy(out + DRVR_HDR + 2, k->name, nl - 1);
    for (int i = 0; i < GLUE_WORDS; i++) {
        out[code + 2 * (size_t)i] = (uint8_t)(glue[i] >> 8);
        out[code + 2 * (size_t)i + 1] = (uint8_t)glue[i];
    }
    size_t at = code + 2 * GLUE_WORDS;
    memcpy(out + at, "BBda", 4);
    for (int i = 0; i < 4; i++)
        out[at + 4 + (size_t)i] = (uint8_t)(k->creator >> (24 - 8 * i));
    return at + 8;
}

void da_make_icn(const char *const *art, uint8_t out[256])
{
    uint8_t px[32][32], mask[32][32];
    memset(out, 0, 256);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            char ch = x < (int)strlen(art[y]) ? art[y][x] : ' ';
            px[y][x] = ch == '#';
            mask[y][x] = 1;
        }
    int stack[32 * 32][2], sp = 0;
    for (int i = 0; i < 32; i++) {
        int edge[4][2] = { { 0, i }, { 31, i }, { i, 0 }, { i, 31 } };
        for (int k = 0; k < 4; k++)
            if (!px[edge[k][0]][edge[k][1]] && mask[edge[k][0]][edge[k][1]]) {
                mask[edge[k][0]][edge[k][1]] = 0;
                stack[sp][0] = edge[k][0];
                stack[sp++][1] = edge[k][1];
            }
    }
    while (sp) {
        sp--;
        int y = stack[sp][0], x = stack[sp][1];
        int nb[4][2] = { { y - 1, x }, { y + 1, x }, { y, x - 1 }, { y, x + 1 } };
        for (int k = 0; k < 4; k++) {
            int ny = nb[k][0], nx = nb[k][1];
            if (ny < 0 || ny > 31 || nx < 0 || nx > 31 || px[ny][nx] || !mask[ny][nx])
                continue;
            mask[ny][nx] = 0;
            stack[sp][0] = ny;
            stack[sp++][1] = nx;
        }
    }
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            if (px[y][x])
                out[y * 4 + x / 8] |= (uint8_t)(0x80 >> (x & 7));
            if (mask[y][x])
                out[128 + y * 4 + x / 8] |= (uint8_t)(0x80 >> (x & 7));
        }
}

/* The small icon: the large one halved (a pixel black where any of its
 * four was), the mask likewise. */
static void make_ics(const uint8_t icn[256], uint8_t out[64])
{
    memset(out, 0, 64);
    for (int part = 0; part < 2; part++)
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                bool on = false;
                for (int dy = 0; dy < 2; dy++)
                    for (int dx = 0; dx < 2; dx++) {
                        int sx = 2 * x + dx, sy = 2 * y + dy;
                        on |= (icn[part * 128 + sy * 4 + sx / 8] >> (7 - (sx & 7))) & 1;
                    }
                if (on)
                    out[part * 32 + y * 2 + x / 8] |= (uint8_t)(0x80 >> (x & 7));
            }
}

bool da_file_fork(int i, uint8_t **fork, size_t *len)
{
    if (i < 0 || i >= NCLASSES)
        return false;
    const da_class *k = classes[i];
    uint8_t drvr[160], icn[256], ics[64];
    size_t dlen = make_drvr(k, drvr);
    da_make_icn(k->icon, icn);
    make_ics(icn, ics);
    uint8_t name[40];
    name[0] = 0;
    memcpy(name + 1, k->name, strlen(k->name));
    rsrc_spec specs[] = {
        /* the DRVR's ID is the unit it would like; another is found when taken */
        { fourcc("DRVR"), (int16_t)(20 + i), (const char *)name, 0x20 /* resPurgeable */, drvr, (uint32_t)dlen,
          (uint8_t)(strlen(k->name) + 1) },
        { fourcc("ICN#"), -16455, NULL, 0, icn, 256, 0 }, /* the file's custom icon */
        { fourcc("ics#"), -16455, NULL, 0, ics, 64, 0 },
    };
    return rsrc_build(specs, 3, fork, len);
}

static bool make_dir(const char *path) { return mkdir(path, 0755) == 0 || errno == EEXIST; }

bool da_read_fork(const char *path, bool rsrc, uint8_t **buf, size_t *len)
{
    mac_file mf;
    char err[256];
    *buf = NULL;
    *len = 0;
    if (!appledouble_read(path, &mf, err, sizeof err))
        return false;
    if (rsrc) {
        *buf = mf.rsrc;
        *len = mf.rsrc_len;
        mf.rsrc = NULL;
        mf.rsrc_len = 0;
    } else {
        *buf = mf.data;
        *len = mf.data_len;
        mf.data = NULL;
        mf.data_len = 0;
    }
    mac_file_free(&mf);
    return true;
}

bool da_write_file(const char *path, const uint8_t *data, size_t dlen, const uint8_t *rsrc, size_t rlen, uint32_t type,
                   uint32_t creator)
{
    mac_file mf;
    memset(&mf, 0, sizeof mf);
    static uint8_t nothing[1];
    mf.data = data ? (uint8_t *)data : nothing;
    mf.data_len = data ? dlen : 0;
    mf.rsrc = rsrc ? (uint8_t *)rsrc : NULL;
    mf.rsrc_len = rsrc ? rlen : 0;
    for (int i = 0; i < 4; i++) {
        mf.finder_info[i] = (uint8_t)(type >> (24 - 8 * i));
        mf.finder_info[4 + i] = (uint8_t)(creator >> (24 - 8 * i));
    }
    mf.has_finder_info = true;
    char err[256];
    fm_volume_changed();
    return appledouble_write(path, &mf, err, sizeof err);
}

int da_install_into(const char *sysfolder)
{
    char dir[1024], prefs[1024], marker[1100];
    snprintf(dir, sizeof dir, "%s/Apple Menu Items", sysfolder);
    snprintf(prefs, sizeof prefs, "%s/Preferences", sysfolder);
    snprintf(marker, sizeof marker, "%s/Blue Box Desk Accessories", prefs);
    if (!make_dir(sysfolder) || !make_dir(dir) || !make_dir(prefs))
        return 0;
    char done[1024] = "";
    size_t dn = 0;
    FILE *f = fopen(marker, "r");
    if (f) {
        dn = fread(done, 1, sizeof done - 1, f);
        done[dn] = 0;
        fclose(f);
    }
    int written = 0;
    char added[256] = "";
    for (int i = 0; i < NCLASSES; i++) {
        char code[6];
        for (int b = 0; b < 4; b++)
            code[b] = (char)(classes[i]->creator >> (24 - 8 * b));
        code[4] = '\n';
        code[5] = 0;
        if (strstr(done, code))
            continue; /* put there before: thrown away, or there */
        strncat(added, code, sizeof added - strlen(added) - 1);
        char path[1200];
        snprintf(path, sizeof path, "%s/%s", dir, classes[i]->name);
        struct stat st;
        if (stat(path, &st) == 0)
            continue;
        uint8_t *fork;
        size_t len;
        if (!da_file_fork(i, &fork, &len))
            continue;
        uint8_t *rsrc = fork;
        mac_file mf;
        memset(&mf, 0, sizeof mf);
        static uint8_t nothing[1];
        mf.data = nothing;
        mf.rsrc = rsrc;
        mf.rsrc_len = len;
        uint32_t type = fourcc("dfil"), creator = classes[i]->creator;
        for (int b = 0; b < 4; b++) {
            mf.finder_info[b] = (uint8_t)(type >> (24 - 8 * b));
            mf.finder_info[4 + b] = (uint8_t)(creator >> (24 - 8 * b));
        }
        mf.finder_info[8] = 0x04; /* kHasCustomIcon */
        mf.has_finder_info = true;
        char err[256];
        if (appledouble_write(path, &mf, err, sizeof err))
            written++;
        bb_free(fork);
    }
    /* The desktop printers of the printers set up (dtprint.c). */
    dtp_update();
    /* The Scripts folder, and its alias in Apple Menu Items (applemenu.c). */
    if (!strstr(done, "Scrp\n")) {
        amenu_install(sysfolder);
        strncat(added, "Scrp\n", sizeof added - strlen(added) - 1);
    }
    /* The Control Panels folder's alias, as System 7.5 put it there. */
    if (!strstr(done, "Ctrl\n")) {
        amenu_install_control_panels(sysfolder);
        strncat(added, "Ctrl\n", sizeof added - strlen(added) - 1);
    }
    if (added[0]) {
        f = fopen(marker, "a");
        if (f) {
            fputs(added, f);
            fclose(f);
        }
    }
    return written;
}

void da_system_path(const char *sub, const char *name, char *out, size_t size)
{
    const char *sys = fm_system_folder_host();
    if (sub)
        snprintf(out, size, "%s/%s/%s", sys, sub, name);
    else
        snprintf(out, size, "%s/%s", sys, name);
}

/* ---------------------------------------------------------------------- */
/* What has been added to the System file: kept in the System Folder's
 * "System Additions" (a resource file), since the System file itself is
 * made afresh as the machine boots, and put into it then.  SimpleSound's
 * recordings go there, as they went into the System file. */

/* The file read, while the System file is made from it (its blocks are
 * tracked ones: kept past the boot, a snapshot put back would free them
 * under these pointers, and the next boot free them again). */
static BB_HOST uint8_t *additions;
static BB_HOST rsrc_index additions_idx;

void da_additions_path(char *out, size_t size) { da_system_path(NULL, "System Additions", out, size); }

void da_system_additions_done(void)
{
    if (additions) {
        rsrc_index_free(&additions_idx);
        bb_free(additions);
        additions = NULL;
    }
}

size_t da_system_additions(rsrc_spec *specs, size_t n, size_t max)
{
    da_system_additions_done();
    if (!fm_system_folder_host())
        return n;
    char path[1024];
    da_additions_path(path, sizeof path);
    size_t len = 0;
    char err[128];
    if (!da_read_fork(path, true, &additions, &len) || !additions ||
        !rsrc_parse(additions, len, &additions_idx, err, sizeof err)) {
        bb_free(additions);
        additions = NULL;
        return n;
    }
    for (size_t i = 0; i < additions_idx.count && n < max; i++) {
        rsrc_entry *e = &additions_idx.entries[i];
        bool taken = false; /* ours stay ours */
        for (size_t k = 0; k < n && !taken; k++)
            taken = specs[k].type == e->type && specs[k].id == e->id;
        if (!taken)
            specs[n++] = (rsrc_spec){ e->type, e->id, e->name, 0x40 | 0x20 /* resSysHeap, resPurgeable */,
                                      rsrc_data(additions, &additions_idx, e), e->data_len, 0 };
    }
    return n;
}

/* ---------------------------------------------------------------------- */
/* The System file's part: the NATIVE words the glue goes on into */

static uint8_t thunk[22];

static void da_open_native(cpu68k *c, uint16_t tw);
static void da_control_native(cpu68k *c, uint16_t tw);
static void da_close_native(cpu68k *c, uint16_t tw);

static void put_native(uint8_t *p, native_fn fn, const char *name)
{
    int idx = native_index_for(native_stub_for(fn, name, 0));
    p[0] = 0x71;
    p[1] = 0xFF;
    p[2] = (uint8_t)(idx >> 8);
    p[3] = (uint8_t)idx;
}

size_t da_system_resources(rsrc_spec *specs, size_t n, size_t max)
{
    if (n >= max)
        return n;
    put_native(thunk, da_open_native, "Desk accessory Open");
    thunk[4] = 0x4E, thunk[5] = 0x75;
    put_native(thunk + 6, da_control_native, "Desk accessory Control");
    static const uint8_t iodone[6] = { 0x2F, 0x38, 0x08, 0xFC, 0x4E, 0x75 }; /* MOVE.L JIODone,-(SP); RTS */
    memcpy(thunk + 10, iodone, 6);
    put_native(thunk + 16, da_close_native, "Desk accessory Close");
    thunk[20] = 0x4E, thunk[21] = 0x75;
    specs[n++] = (rsrc_spec){ fourcc("bbDA"), 0, NULL, 0x40 | 0x10 /* resSysHeap, resLocked */, thunk, sizeof thunk };
    return n;
}

/* ---------------------------------------------------------------------- */
/* Running them */

typedef struct {
    gaddr dce;
    gaddr menu;
    bool menu_shown;
    bool open;
} da_runtime;

static da_runtime rt[NCLASSES];
static int cur = -1;             /* the one whose routine is running */
static gaddr scratch;            /* in the system heap, kept */
static int next_str, next_rect, next_long;

int16_t da_refnum(void) { return cur >= 0 && rt[cur].dce ? (int16_t)rd16(rt[cur].dce + DCtlEntry_dCtlRefNum_off) : 0; }
gaddr da_dce(void) { return cur >= 0 ? rt[cur].dce : 0; }

enum { SCR_STR = 0, SCR_RECT = 8 * 256, SCR_LONG = SCR_RECT + 16 * 8, SCR_BLOCK = SCR_LONG + 16 * 4,
       SCR_SIZE = SCR_BLOCK + 4096 };

static gaddr scratch_area(void)
{
    if (!scratch)
        scratch = tb_NewPtr(SCR_SIZE, true, true);
    return scratch;
}

gaddr da_pstr(const char *mac)
{
    gaddr p = scratch_area() + SCR_STR + (gaddr)(next_str++ % 8) * 256;
    size_t n = strlen(mac);
    if (n > 255)
        n = 255;
    wr8(p, (uint8_t)n);
    gput(p + 1, mac, (uint32_t)n);
    return p;
}

gaddr da_rect(qrect r)
{
    gaddr p = scratch_area() + SCR_RECT + (gaddr)(next_rect++ % 16) * 8;
    qrect_put(p, r);
    return p;
}

gaddr da_long(void)
{
    gaddr p = scratch_area() + SCR_LONG + (gaddr)(next_long++ % 16) * 4;
    wr32(p, 0);
    return p;
}

gaddr da_block(uint32_t n) { return n <= 4096 ? scratch_area() + SCR_BLOCK : 0; }

gaddr da_new_window(qrect bounds, const char *title, int16_t proc, bool goaway, bool color)
{
    gaddr w = color ? tb_NewCWindow(0, da_rect(bounds), da_pstr(title), 0, proc, 0xFFFFFFFFu, goaway, 0)
                    : tb_NewWindow(0, da_rect(bounds), da_pstr(title), 0, proc, 0xFFFFFFFFu, goaway, 0);
    if (!w || cur < 0)
        return w;
    wr16(w + WindowRecord_windowKind_off, (uint16_t)da_refnum());
    if (!rd32(rt[cur].dce + DCtlEntry_dCtlWindow_off))
        wr32(rt[cur].dce + DCtlEntry_dCtlWindow_off, w);
    return w;
}

void da_dispose_window(gaddr w)
{
    if (!w)
        return;
    if (cur >= 0 && rd32(rt[cur].dce + DCtlEntry_dCtlWindow_off) == w)
        wr32(rt[cur].dce + DCtlEntry_dCtlWindow_off, 0);
    tb_DisposeWindow(w);
}

void da_set_menu(gaddr mh)
{
    if (cur >= 0)
        rt[cur].menu = mh;
}

gaddr da_menu(void) { return cur >= 0 ? rt[cur].menu : 0; }

static void show_menu(int k, bool on)
{
    if (!rt[k].menu || on == rt[k].menu_shown)
        return;
    if (on)
        tb_InsertMenu(rt[k].menu, 0);
    else
        tb_DeleteMenu((int16_t)MenuInfo_menuID(rd32(rt[k].menu)));
    rt[k].menu_shown = on;
    tb_DrawMenuBar();
}

void da_close_self(void)
{
    int16_t rn = da_refnum();
    if (rn)
        tb_CloseDeskAcc(rn);
}

gaddr da_two_colour_pattern(const uint8_t rows[8], const uint16_t colours[2][3])
{
    gaddr pp = tb_NewPixPat();
    if (!pp || !rd32(pp))
        return 0;
    gaddr p = rd32(pp);
    gput(p + PixPat_pat1Data_off, rows, 8);
    /* 2 bits a pixel, so that its colour table counts */
    uint8_t pixels[16];
    for (int y = 0; y < 8; y++)
        for (int half = 0; half < 2; half++) {
            uint8_t b = 0;
            for (int x = 0; x < 4; x++)
                b = (uint8_t)(b << 2 | ((rows[y] >> (7 - (half * 4 + x))) & 1));
            pixels[y * 2 + half] = b;
        }
    gaddr pm = rd32(rd32(p + PixPat_patMap_off));
    wr16(pm + PixMap_rowBytes_off, 0x8002);
    qrect_put(pm + PixMap_bounds_off, (qrect){ 0, 0, 8, 8 });
    wr16(pm + PixMap_pixelType_off, 0);
    wr16(pm + PixMap_pixelSize_off, 2);
    wr16(pm + PixMap_cmpCount_off, 1);
    wr16(pm + PixMap_cmpSize_off, 2);
    gaddr ct = tb_NewHandle(8 + 2 * 8, false, true);
    if (ct && rd32(ct)) {
        gaddr t = rd32(ct);
        wr32(t + ColorTable_ctSeed_off, 0);
        wr16(t + ColorTable_ctFlags_off, 0);
        wr16(t + ColorTable_ctSize_off, 1);
        for (int i = 0; i < 2; i++) {
            gaddr e = t + ColorTable_ctTable_off + (uint32_t)i * 8;
            wr16(e, (uint16_t)i);
            for (int k = 0; k < 3; k++)
                wr16(e + 2 + (uint32_t)k * 2, colours[i][k]);
        }
        wr32(pm + PixMap_pmTable_off, ct);
    }
    gaddr data = rd32(p + PixPat_patData_off);
    tb_SetHandleSize(data, sizeof pixels);
    gput(rd32(data), pixels, sizeof pixels);
    wr16(p + PixPat_patXValid_off, 0xFFFF);
    return pp;
}

void da_font(int font, int size, int face)
{
    tb_TextFont((int16_t)font);
    tb_TextSize((int16_t)size);
    tb_TextFace((int16_t)face);
}

int da_text_width(const char *mac) { return tb_StringWidth(da_pstr(mac)); }

void da_draw_text(int h, int v, const char *mac)
{
    tb_MoveTo((int16_t)h, (int16_t)v);
    tb_DrawString(da_pstr(mac));
}

void da_rgb_fore(uint16_t r, uint16_t g, uint16_t b)
{
    gaddr p = da_rect((qrect){ (int16_t)r, (int16_t)g, (int16_t)b, 0 });
    tb_RGBForeColor(p);
}

void da_rgb_back(uint16_t r, uint16_t g, uint16_t b)
{
    gaddr p = da_rect((qrect){ (int16_t)r, (int16_t)g, (int16_t)b, 0 });
    tb_RGBBackColor(p);
}

uint32_t da_local_where(gaddr evt)
{
    gaddr pt = da_long();
    wr32(pt, rd32(evt + EventRecord_where_off));
    tb_GlobalToLocal(pt);
    return rd32(pt);
}

static bool in_window_list(gaddr w)
{
    for (gaddr p = rd32(LM_WindowList); p; p = rd32(p + WindowRecord_nextWindow_off))
        if (p == w)
            return true;
    return false;
}

/* The port as it was before a routine, unless it was a window of ours
 * the routine put away. */
static gaddr saved_kind_port;
static void restore_port(gaddr saved)
{
    if (saved && (saved != saved_kind_port || in_window_list(saved)))
        tb_SetPort(saved);
    else if (tb_FrontWindow())
        tb_SetPort(tb_FrontWindow());
}

/* Which of ours a driver entry is: the tag after its glue. */
static int class_of(gaddr dce)
{
    gaddr h = rd32(dce + DCtlEntry_dCtlDriver_off);
    gaddr p = rd16(dce + DCtlEntry_dCtlFlags_off) & dRAMBased ? (h ? rd32(h) : 0) : h;
    if (!p)
        return -1;
    gaddr tag = p + rd16(p + 8) + 2 * GLUE_WORDS;
    if (rd32(tag) != fourcc("BBda"))
        return -1;
    uint32_t creator = rd32(tag + 4);
    for (int i = 0; i < NCLASSES; i++)
        if (classes[i]->creator == creator)
            return i;
    return -1;
}

static void da_open_native(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr dce = c->a[1];
    int k = class_of(dce);
    c->d[0] = (uint32_t)(int32_t)-23; /* openErr */
    if (k < 0)
        return;
    int was = cur;
    cur = k;
    gaddr saved = qd_port();
    rt[k].dce = dce;
    bool ok = true;
    if (!rt[k].open) {
        rt[k].menu = 0;
        rt[k].menu_shown = false;
        ok = classes[k]->open();
        rt[k].open = ok;
    } else if (classes[k]->reopen) {
        classes[k]->reopen();
    } else {
        gaddr w = rd32(dce + DCtlEntry_dCtlWindow_off);
        if (w)
            tb_SelectWindow(w);
    }
    gaddr w = rd32(dce + DCtlEntry_dCtlWindow_off);
    tb_SetPort(saved && saved != w ? saved : w ? w : saved);
    LOGF(LOG_TRAPS, "  desk accessory %s opened: %s\n", classes[k]->name, ok ? "yes" : "no");
    c->d[0] = ok ? 0 : (uint32_t)(int32_t)-23;
    cur = was;
}

static bool front_is_ours(int k)
{
    gaddr f = tb_FrontWindow();
    return f && (int16_t)rd16(f + WindowRecord_windowKind_off) == (int16_t)rd16(rt[k].dce + DCtlEntry_dCtlRefNum_off);
}

static void da_control_native(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr pb = c->a[0], dce = c->a[1];
    int16_t code = (int16_t)rd16(pb + CntrlParam_csCode_off);
    gaddr param = rd32(pb + CntrlParam_csParam_off);
    int k = class_of(dce);
    c->d[0] = 0;
    if (k < 0 || !rt[k].open)
        return;
    int was = cur;
    cur = k;
    rt[k].dce = dce;
    gaddr saved = qd_port();
    saved_kind_port = in_window_list(saved) && (int16_t)rd16(saved + WindowRecord_windowKind_off) == da_refnum() ? saved : 0;
    const da_class *cl = classes[k];
    gaddr w = rd32(dce + DCtlEntry_dCtlWindow_off);
    if (w)
        tb_SetPort(w);
    switch (code) {
    case accEvent: {
        int16_t what = (int16_t)rd16(param + EventRecord_what_off);
        if (what == da_activateEvt) {
            bool on = rd16(param + EventRecord_modifiers_off) & da_activeFlag;
            show_menu(k, on || front_is_ours(k));
        }
        if (cl->event)
            cl->event(param);
        break;
    }
    case accRun:
        if (cl->run)
            cl->run();
        break;
    case accCursor: break;
    case accMenu:
        if (cl->menu)
            cl->menu((int16_t)(param & 0xFFFF));
        tb_HiliteMenu(0);
        break;
    case da_accUndo:
    case da_accCut:
    case da_accCopy:
    case da_accPaste:
    case da_accClear:
        if (cl->edit)
            cl->edit(code);
        break;
    case goodbye:
        if (cl->goodbye)
            cl->goodbye();
        break;
    default: c->d[0] = (uint32_t)(int32_t)-17; break; /* controlErr */
    }
    restore_port(saved);
    cur = was;
}

static void da_close_native(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr dce = c->a[1];
    int k = class_of(dce);
    c->d[0] = 0;
    if (k < 0)
        return;
    int was = cur;
    cur = k;
    rt[k].dce = dce;
    gaddr saved = qd_port();
    saved_kind_port = in_window_list(saved) && (int16_t)rd16(saved + WindowRecord_windowKind_off) == da_refnum() ? saved : 0;
    if (rt[k].open && classes[k]->close)
        classes[k]->close();
    show_menu(k, false);
    if (rt[k].menu)
        tb_DisposeMenu(rt[k].menu);
    rt[k].menu = 0;
    rt[k].open = false;
    wr32(dce + DCtlEntry_dCtlWindow_off, 0);
    restore_port(saved);
    cur = was;
}

/* MenuSelect and MenuKey: a choice from an open desk accessory's menu goes
 * to it (SystemMenu), and the program is told nothing was chosen. */
bool da_menu_owner(int16_t id)
{
    if (id >= 0)
        return false;
    for (int k = 0; k < NCLASSES; k++)
        if (rt[k].open && rt[k].menu && MenuInfo_menuID(rd32(rt[k].menu)) == id)
            return true;
    return false;
}

/* Which of ours has a window: its class, or -1. */
static int class_of_window(gaddr w)
{
    if (!w || (int16_t)rd16(w + WindowRecord_windowKind_off) >= 0)
        return -1;
    for (int k = 0; k < NCLASSES; k++)
        if (rt[k].open && rt[k].dce &&
            (int16_t)rd16(w + WindowRecord_windowKind_off) == (int16_t)rd16(rt[k].dce + DCtlEntry_dCtlRefNum_off))
            return k;
    return -1;
}

/* Select All for the front window if it is one of ours that has it. */
static bool select_all_front(void)
{
    gaddr f = tb_FrontWindow();
    int k = class_of_window(f);
    if (k < 0 || !classes[k]->select_all)
        return false;
    int was = cur;
    cur = k;
    gaddr saved = qd_port();
    saved_kind_port = 0;
    tb_SetPort(f);
    classes[k]->select_all();
    restore_port(saved);
    cur = was;
    return true;
}

/* An item's words: the word given, alone or before a space or an ellipsis. */
static bool is_word(const char *t, const char *word)
{
    size_t wl = strlen(word);
    return !strncmp(t, word, wl) && (!t[wl] || t[wl] == ' ' || (uint8_t)t[wl] == 0xC9 /* … */);
}

/* An Edit command (Undo, Cut, Copy, Paste, Clear, Select All) or Close
 * chosen from the program's menus while a desk accessory's window is in
 * front: given to it, as System 7's DA Handler gave it its own File and
 * Edit menus.  The item is known by its words. */
bool da_front_edit(int32_t choice)
{
    gaddr f = tb_FrontWindow();
    if (!f || (int16_t)rd16(f + WindowRecord_windowKind_off) >= 0)
        return false;
    int16_t id = (int16_t)(choice >> 16), item = (int16_t)choice;
    gaddr mh = tb_GetMenuHandle(id);
    if (!mh || item < 1)
        return false;
    gaddr s = da_pstr("");
    tb_GetMenuItemText(mh, item, s);
    char t[256];
    int n = rd8(s);
    gget(t, s + 1, (uint32_t)n);
    t[n] = 0;
    static const struct {
        const char *word;
        int cmd; /* SystemEdit's: 0 Undo, 2 Cut ... 5 Clear; -1 Close, -2 Select All */
    } words[] = { { "Undo", 0 },  { "Cut", 2 },    { "Copy", 3 },        { "Paste", 4 },
                  { "Clear", 5 }, { "Close", -1 }, { "Select All", -2 } };
    for (unsigned k = 0; k < sizeof words / sizeof words[0]; k++) {
        if (!is_word(t, words[k].word))
            continue;
        if (words[k].cmd == -1) {
            tb_HiliteMenu(0);
            tb_CloseDeskAcc((int16_t)rd16(f + WindowRecord_windowKind_off));
            return true;
        }
        bool done = words[k].cmd == -2 ? select_all_front() : drv68k_system_edit((int16_t)words[k].cmd);
        if (done)
            tb_HiliteMenu(0);
        return done;
    }
    return false;
}

/* ---------------------------------------------------------------------- */
/* An Edit menu for a desk accessory when the program has none
 *
 * System 7 ran a desk accessory opened from the Apple menu in the DA
 * Handler, whose menu bar had an Edit menu whatever the program's did, so
 * Copy and Paste worked in the Note Pad opened from StuffIt Expander (Apple
 * and File only).  Here a desk accessory runs in the program's layer, so
 * while one's window is in front and no menu of the bar has Copy and
 * Paste, the bar is given this Edit menu; its choices go to the desk
 * accessory as SystemEdit's (da_front_edit) and its Command keys are taken
 * before the program sees them.  Nothing of it is kept: it is in the bar
 * or not, by its ID, so a resumed run finds it as the menu bar has it. */

enum { DA_EDIT_ID = -15790, DA_EDIT_SELECT_ALL = 7 };

static bool bar_has_edit(void)
{
    char t[256];
    for (int i = 0; i < menu_bar_count(); i++) {
        if (menu_bar_id(i) == DA_EDIT_ID)
            continue;
        bool copy = false, paste = false, en, sub;
        for (int n = 1; menu_bar_item(i, n, t, sizeof t, &en, &sub); n++) {
            int key = menu_bar_item_key(i, n);
            copy |= is_word(t, "Copy") || key == 'C' || key == 'c';
            paste |= is_word(t, "Paste") || key == 'V' || key == 'v';
        }
        if (copy && paste)
            return true;
    }
    return false;
}

void da_edit_menu_update(void)
{
    gaddr f = tb_FrontWindow();
    gaddr have = tb_GetMenuHandle(DA_EDIT_ID);
    bool want = f && menu_bar_count() > 0 && drv68k_da_window(f) && !bar_has_edit();
    if (!want) {
        if (have) {
            tb_DeleteMenu(DA_EDIT_ID);
            tb_DisposeMenu(have);
            tb_DrawMenuBar();
        }
        return;
    }
    if (!have) {
        have = tb_NewMenu(DA_EDIT_ID, da_pstr("Edit"));
        if (!have)
            return;
        tb_AppendMenu(have, da_pstr("Undo/Z;(-;Cut/X;Copy/C;Paste/V;Clear;Select All/A"));
        /* after the Apple and File menus, where an Edit menu goes */
        int n = menu_bar_count();
        tb_InsertMenu(have, n > 2 ? menu_bar_id(2) : 0);
        tb_DrawMenuBar();
    }
    int k = class_of_window(f);
    if (k >= 0 && !classes[k]->select_all)
        tb_DisableItem(have, DA_EDIT_SELECT_ALL);
    else
        tb_EnableItem(have, DA_EDIT_SELECT_ALL);
}

bool da_edit_menu_key(gaddr evp)
{
    gaddr mh = tb_GetMenuHandle(DA_EDIT_ID);
    if (!mh || !drv68k_da_window(tb_FrontWindow()))
        return false;
    int ch = (int)(rd32(evp + EventRecord_message_off) & 0xFF);
    if (ch >= 'a' && ch <= 'z')
        ch -= 32;
    char t[256];
    for (int i = 0; i < menu_bar_count(); i++) {
        if (menu_bar_id(i) != DA_EDIT_ID)
            continue;
        bool en, sub;
        for (int n = 1; menu_bar_item(i, n, t, sizeof t, &en, &sub); n++) {
            if (menu_bar_item_key(i, n) != ch)
                continue;
            if (en) {
                tb_HiliteMenu(DA_EDIT_ID);
                if (!da_front_edit((int32_t)((uint32_t)(uint16_t)DA_EDIT_ID << 16 | (uint16_t)n)))
                    tb_HiliteMenu(0);
            }
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------------- */
/* Undo of a desk accessory's text */

static gaddr undo_te, undo_text; /* the record and its text before the change */
static int16_t undo_sel[2];
static bool undo_typing;

static gaddr text_copy(gaddr te, gaddr into)
{
    gaddr t = rd32(te);
    int32_t n = rd16(t + TERec_teLength_off);
    if (into)
        tb_SetHandleSize(into, n);
    else
        into = tb_NewHandle(n, false, false);
    if (!into || !rd32(into) || tb_GetHandleSize(into) != n)
        return into;
    tb_BlockMove(rd32(rd32(t + TERec_hText_off)), rd32(into), n, false);
    return into;
}

void da_undo_forget(gaddr te)
{
    if (te && te != undo_te)
        return;
    if (undo_text)
        tb_DisposeHandle(undo_text);
    undo_text = undo_te = 0;
    undo_typing = false;
}

void da_undo_mark(gaddr te, bool typing)
{
    if (!te || (typing && undo_typing && undo_te == te))
        return;
    if (undo_te != te)
        da_undo_forget(0);
    undo_text = text_copy(te, undo_text);
    if (!undo_text || tb_GetHandleSize(undo_text) != rd16(rd32(te) + TERec_teLength_off)) {
        da_undo_forget(0);
        return;
    }
    undo_te = te;
    undo_sel[0] = (int16_t)rd16(rd32(te) + TERec_selStart_off);
    undo_sel[1] = (int16_t)rd16(rd32(te) + TERec_selEnd_off);
    undo_typing = typing;
}

void da_undo_end_typing(void) { undo_typing = false; }

bool da_undo(gaddr te)
{
    if (!te || te != undo_te || !undo_text)
        return false;
    gaddr now = text_copy(te, 0);
    if (!now || tb_GetHandleSize(now) != rd16(rd32(te) + TERec_teLength_off)) {
        if (now)
            tb_DisposeHandle(now);
        return false;
    }
    int16_t s0 = (int16_t)rd16(rd32(te) + TERec_selStart_off), s1 = (int16_t)rd16(rd32(te) + TERec_selEnd_off);
    tb_HLock(undo_text);
    tb_TESetText(rd32(undo_text), tb_GetHandleSize(undo_text), te);
    tb_HUnlock(undo_text);
    tb_TESetSelect(undo_sel[0], undo_sel[1], te);
    tb_DisposeHandle(undo_text);
    undo_text = now;
    undo_sel[0] = s0;
    undo_sel[1] = s1;
    undo_typing = false;
    return true;
}

void alarm_reset(void); /* da_alarmclock.c */

void deskacc_reset(void)
{
    alarm_reset();
    amenu_reset();
    memset(rt, 0, sizeof rt);
    cur = -1;
    scratch = 0;
    undo_te = undo_text = 0;
    undo_typing = false;
}
