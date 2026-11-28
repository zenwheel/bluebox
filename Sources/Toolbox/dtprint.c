/*
 * Desktop printers, as LaserWriter 8.6's Desktop Printing made them: a
 * file on the desktop for each printer set up, named for it, which the
 * Finder shows with the printer's own icon, the default printer (the one
 * the Chooser chose) outlined in bold, one that can't be reached dimmed.
 * Opening one shows its queue (Desktop PrintMonitor's window: our
 * PrintMonitor, for that printer).
 *
 * What the file is, as Desktop Printing 1.0.3's Finder extension and
 * Desktop Printer Utility show it: its type says its state, 'dpnn' a
 * desktop printer, 'dpcn' the default one, 'dpna' one not available
 * (the extension's code picks the three so), its creator the printer
 * driver's ('vgrd' LaserWriter 8's), and the extension's BNDLs give each
 * driver's three icons for the three types.  LaserWriter 8.5 and later
 * PPDs carry the same: FREFs for 'dpnn', 'dpcn' and 'dpna' (local IDs 0
 * to 2) and an icon family for each three IDs on ('dpnn' -7192 with its
 * icons at -7189).  The rest is inferred, as no desktop printer file is
 * in the corpus: Desktop Printer Utility keeps the printer's address in
 * a 'PAPA' resource (LaserWriter 8's own -8192 form: the NBP name's three
 * strings, then its address), and Blue Box adds the printer's spec in
 * 'BBdp' 0 and the printer's icon as the file's own custom icon (-16455),
 * so that every Finder shows it, with or without Apple's Desktop Printer
 * Extension.  The real files are folders holding the queued jobs under
 * Desktop Printing 2; the queue here is Background Printing's
 * (PrintMonitor Documents).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chooser.h"
#include "deskacc_internal.h"
#include "filemgr_internal.h"
#include "lw.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

enum { CUSTOM_ICON = -16455, PPD_FREF_BASE = -7192 };

/* Our own desktop printer icon, for a PPD without one. */
static const char *const art[32] = {
    "                                ", "                                ",
    "         ##############         ", "         #            #         ",
    "         #  ########  #         ", "         #            #         ",
    "         #  ######    #         ", "         #            #         ",
    "    ########################    ", "   #                        #   ",
    "  #                          #  ", " ############################## ",
    " #                            # ", " #                     ###    # ",
    " #                     ###    # ", " #                            # ",
    " ############################## ", " #                            # ",
    " #   ####################     # ", " #   #                  #     # ",
    " ############################## ", "  ##                        ##  ",
    "                                ", "                                ",
    "                                ", "                                ",
    "                                ", "                                ",
    "                                ", "                                ",
    "                                ", "                                ",
};

/* The printers set up: LaserWriter 8 Prefs' 'PPD ' resources, named by
 * each printer's NBP name (MacRoman). */
static int set_up_printers(char (*names)[100], int max)
{
    char path[1024];
    da_system_path("Preferences", "LaserWriter 8 Prefs", path, sizeof path);
    uint8_t *fork;
    size_t len;
    if (!da_read_fork(path, true, &fork, &len))
        return 0;
    rsrc_index idx;
    char err[128];
    int n = 0;
    if (rsrc_parse(fork, len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count && n < max; i++)
            if (idx.entries[i].type == T("PPD ") && idx.entries[i].name[0])
                snprintf(names[n++], sizeof names[0], "%s", idx.entries[i].name);
        rsrc_index_free(&idx);
    }
    bb_free(fork);
    return n;
}

/* "Name:LaserWriter@Zone" as the Chooser's spec "laserwriter:Name@Zone"
 * (UTF-8), and the name alone (MacRoman). */
static void spec_of(const char *nbp, char *spec, size_t size, char *name, size_t nsize)
{
    const char *colon = strchr(nbp, ':'), *at = strrchr(nbp, '@');
    size_t on = colon ? (size_t)(colon - nbp) : strlen(nbp);
    snprintf(name, nsize, "%.*s", (int)on, nbp);
    char u_name[200], u_zone[200];
    macroman_to_utf8((const uint8_t *)nbp, on, u_name, sizeof u_name);
    macroman_to_utf8((const uint8_t *)(at ? at + 1 : "*"), strlen(at ? at + 1 : "*"), u_zone, sizeof u_zone);
    snprintf(spec, size, "laserwriter:%s@%s", u_name, u_zone);
}

/* A resource of a fork, copied (malloc'd), or NULL. */
static uint8_t *fork_resource(const uint8_t *fork, const rsrc_index *idx, uint32_t type, int16_t id, uint32_t *len)
{
    for (size_t i = 0; i < idx->count; i++)
        if (idx->entries[i].type == type && idx->entries[i].id == id) {
            uint8_t *b = bb_malloc(idx->entries[i].data_len + 1, BB_BYTES);
            if (b)
                memcpy(b, rsrc_data(fork, idx, &idx->entries[i]), idx->entries[i].data_len);
            *len = idx->entries[i].data_len;
            return b;
        }
    return NULL;
}

static const uint32_t icon_types[6] = { 0x49434E23 /* ICN# */, 0x69636C38 /* icl8 */, 0x69636C34 /* icl4 */,
                                        0x69637323 /* ics# */, 0x69637338 /* ics8 */, 0x69637334 /* ics4 */ };

/* The PPD's icon family for a state ('dpnn', 'dpcn', 'dpna'): its FREF's
 * local ID (0 to 2) and its family three IDs on, as the PPDs have them
 * (inferred from LaserWriter 8.5.1's).  The count copied. */
static int ppd_icons(const char *ppd_path, uint32_t state, uint8_t *icons[6], uint32_t lens[6])
{
    uint8_t *fork;
    size_t len;
    if (!ppd_path || !ppd_path[0] || !da_read_fork(ppd_path, true, &fork, &len))
        return 0;
    rsrc_index idx;
    char err[128];
    int got = 0;
    if (rsrc_parse(fork, len, &idx, err, sizeof err)) {
        int16_t family = 0;
        for (size_t i = 0; i < idx.count && !family; i++) {
            const rsrc_entry *e = &idx.entries[i];
            if (e->type != T("FREF") || e->data_len < 6)
                continue;
            const uint8_t *d = rsrc_data(fork, &idx, e);
            uint32_t t = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
            if (t == state)
                family = (int16_t)(e->id + 3); /* (-7192 local 0: -7189) */
        }
        for (int k = 0; family && k < 6; k++)
            if ((icons[k] = fork_resource(fork, &idx, icon_types[k], family, &lens[k])))
                got++;
        rsrc_index_free(&idx);
    }
    bb_free(fork);
    return got;
}

/* The desktop printer's file, made or brought up to date. */
static void make_one(const char *desk, const char *nbp, bool is_default, bool available)
{
    char spec[400], name[64];
    spec_of(nbp, spec, sizeof spec, name, sizeof name);
    uint32_t state = is_default ? T("dpcn") : available ? T("dpnn") : T("dpna");
    char host_name[200], path[1024];
    macroman_to_utf8((const uint8_t *)name, strlen(name), host_name, sizeof host_name);
    for (char *c = host_name; *c; c++)
        if (*c == '/')
            *c = ':';
    snprintf(path, sizeof path, "%s/%s", desk, host_name);
    fm_info info;
    if (fm_info_of(path, &info)) {
        uint32_t t = (uint32_t)info.finder_info[0] << 24 | (uint32_t)info.finder_info[1] << 16 |
                     (uint32_t)info.finder_info[2] << 8 | info.finder_info[3];
        if (info.dir || (t != T("dpnn") && t != T("dpcn") && t != T("dpna")))
            return; /* something else of that name: left alone */
        if (t == state)
            return;
    }
    lw_config cfg;
    const ppd_file *ppd = lw_printer_ppd(nbp, &cfg);
    uint8_t *icons[6] = { 0 };
    uint32_t lens[6] = { 0 };
    uint8_t own[256];
    if (!ppd_icons(ppd ? ppd->path : NULL, state, icons, lens)) {
        da_make_icn(art, own);
        if (!available) /* dimmed: every other dot of the icon cleared */
            for (int y = 0; y < 32; y++)
                for (int b = 0; b < 4; b++)
                    own[y * 4 + b] &= y & 1 ? 0x55 : 0xAA;
    }
    /* the PAPA: the NBP name's three strings, then a zero address */
    uint8_t papa[103];
    memset(papa, 0, sizeof papa);
    const char *colon = strchr(nbp, ':'), *at = strrchr(nbp, '@');
    size_t on = colon ? (size_t)(colon - nbp) : strlen(nbp), zl = at ? strlen(at + 1) : 1;
    size_t tl = colon && at && at > colon ? (size_t)(at - colon - 1) : 11;
    size_t k = 0;
    papa[k++] = (uint8_t)(on > 32 ? 32 : on);
    memcpy(papa + k, nbp, papa[k - 1]);
    k += papa[k - 1];
    papa[k++] = (uint8_t)(tl > 32 ? 32 : tl);
    memcpy(papa + k, colon && at && at > colon ? colon + 1 : "LaserWriter", papa[k - 1]);
    k += papa[k - 1];
    papa[k++] = (uint8_t)(zl > 32 ? 32 : zl);
    memcpy(papa + k, at ? at + 1 : "*", papa[k - 1]);
    rsrc_spec specs[10];
    size_t ns = 0;
    specs[ns++] = (rsrc_spec){ T("PAPA"), -8192, NULL, 0, papa, sizeof papa, 0 };
    specs[ns++] = (rsrc_spec){ T("BBdp"), 0, NULL, 0, (const uint8_t *)spec, (uint32_t)strlen(spec), 0 };
    static const uint8_t driver[] = "\x0D" "LaserWriter 8";
    specs[ns++] = (rsrc_spec){ T("STR "), -8192, NULL, 0, driver, sizeof driver - 1, 0 };
    bool any = false;
    for (int i = 0; i < 6; i++)
        if (icons[i]) {
            specs[ns++] = (rsrc_spec){ icon_types[i], CUSTOM_ICON, NULL, 0, icons[i], lens[i], 0 };
            any = true;
        }
    if (!any)
        specs[ns++] = (rsrc_spec){ T("ICN#"), CUSTOM_ICON, NULL, 0, own, sizeof own, 0 };
    uint8_t *fork = NULL;
    size_t flen = 0;
    if (rsrc_build(specs, ns, &fork, &flen)) {
        mac_file mf;
        memset(&mf, 0, sizeof mf);
        mf.rsrc = fork;
        mf.rsrc_len = flen;
        for (int b = 0; b < 4; b++) {
            mf.finder_info[b] = (uint8_t)(state >> (24 - 8 * b));
            mf.finder_info[4 + b] = (uint8_t)(T("vgrd") >> (24 - 8 * b));
        }
        mf.finder_info[8] = 0x04; /* kHasCustomIcon */
        mf.has_finder_info = true;
        char err[256];
        if (appledouble_write(path, &mf, err, sizeof err))
            LOGF(LOG_TRAPS, "  Desktop printer \"%s\": %.4s\n", host_name, (const char *)&(uint32_t){ __builtin_bswap32(state) });
        bb_free(fork);
    }
    for (int i = 0; i < 6; i++)
        bb_free(icons[i]);
}

void dtp_update(void)
{
    if (!g_cpu)
        return;
    char desk[1024];
    if (fm_find_folder(T("desk"), true, desk, sizeof desk) != noErr)
        return;
    char names[32][100];
    int n = set_up_printers(names, 32);
    char current[200] = "";
    chooser_laserwriter(current, sizeof current);
    bool available = appletalk_enabled();
    for (int i = 0; i < n; i++)
        make_one(desk, names[i], !strcmp(names[i], current), available);
    if (n)
        fm_volume_changed();
}

/* A desktop printer's spec and name (UTF-8), from its file: false when
 * the file is no desktop printer. */
bool dtp_of_file(const char *path, char *spec, size_t size, char *name, size_t nsize)
{
    fm_info info;
    if (!fm_info_of(path, &info) || info.dir)
        return false;
    uint32_t t = (uint32_t)info.finder_info[0] << 24 | (uint32_t)info.finder_info[1] << 16 |
                 (uint32_t)info.finder_info[2] << 8 | info.finder_info[3];
    if (t != T("dpnn") && t != T("dpcn") && t != T("dpna"))
        return false;
    uint8_t *fork;
    size_t len;
    spec[0] = 0;
    if (da_read_fork(path, true, &fork, &len)) {
        rsrc_index idx;
        char err[128];
        if (rsrc_parse(fork, len, &idx, err, sizeof err)) {
            uint32_t n = 0;
            uint8_t *b = fork_resource(fork, &idx, T("BBdp"), 0, &n);
            if (b) {
                snprintf(spec, size, "%.*s", (int)n, (const char *)b);
                bb_free(b);
            }
            rsrc_index_free(&idx);
        }
        bb_free(fork);
    }
    const char *base = strrchr(path, '/');
    snprintf(name, nsize, "%s", base ? base + 1 : path);
    return spec[0] != 0;
}
