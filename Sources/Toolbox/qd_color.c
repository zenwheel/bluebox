/*
 * Colour for QuickDraw: pixel values <-> RGB through colour tables, and the
 * standard Macintosh colour tables.
 */
#include <stdlib.h>
#include <string.h>

#include "qd_internal.h"
#include "tb_internal.h"

/* The standard 8-bit table: a 6x6x6 cube from white, then ten-step ramps
 * of red, green, blue and grey, then black. */
void qd_std_rgb8(int i, uint16_t rgb[3])
{
    if (i < 215) {
        int r = 5 - i / 36, g = 5 - (i / 6) % 6, b = 5 - i % 6;
        rgb[0] = (uint16_t)(r * 0x3333);
        rgb[1] = (uint16_t)(g * 0x3333);
        rgb[2] = (uint16_t)(b * 0x3333);
        return;
    }
    if (i >= 255) {
        rgb[0] = rgb[1] = rgb[2] = 0;
        return;
    }
    static const uint16_t ramp[10] = { 0xEEEE, 0xDDDD, 0xBBBB, 0xAAAA, 0x8888, 0x7777, 0x5555, 0x4444, 0x2222, 0x1111 };
    uint16_t v = ramp[(i - 215) % 10];
    rgb[0] = rgb[1] = rgb[2] = 0;
    switch ((i - 215) / 10) {
    case 0: rgb[0] = v; break;
    case 1: rgb[1] = v; break;
    case 2: rgb[2] = v; break;
    default: rgb[0] = rgb[1] = rgb[2] = v; break;
    }
}

static void std_rgb(int depth, uint32_t v, uint16_t rgb[3])
{
    if (depth == 8) {
        qd_std_rgb8((int)v, rgb);
        return;
    }
    /* The standard 'clut' 4 and 'clut' 2 of the ROM: the sixteen system
     * colours, and four greys. */
    static const uint16_t clut4[16][3] = {
        { 0xFFFF, 0xFFFF, 0xFFFF }, { 0xFC00, 0xF37D, 0x052F }, { 0xFFFF, 0x648A, 0x028C }, { 0xDD6B, 0x08C2, 0x06A2 },
        { 0xF2D7, 0x0856, 0x84EC }, { 0x46E3, 0x0000, 0xA53E }, { 0x0000, 0x0000, 0xD400 }, { 0x0241, 0xAB54, 0xEAFF },
        { 0x1F21, 0xB793, 0x1431 }, { 0x0000, 0x64AF, 0x11B0 }, { 0x5600, 0x2C9D, 0x0524 }, { 0x90D7, 0x7160, 0x3A34 },
        { 0xC000, 0xC000, 0xC000 }, { 0x8000, 0x8000, 0x8000 }, { 0x4000, 0x4000, 0x4000 }, { 0x0000, 0x0000, 0x0000 },
    };
    static const uint16_t clut2[4] = { 0xFFFF, 0xACAC, 0x5555, 0x0000 };
    if (depth == 4) {
        memcpy(rgb, clut4[v & 15], sizeof clut4[0]);
        return;
    }
    rgb[0] = rgb[1] = rgb[2] = clut2[v & 3];
}

void qd_px_rgb(int depth, gaddr ctab, uint32_t v, uint16_t rgb[3])
{
    switch (depth) {
    case 1:
        rgb[0] = rgb[1] = rgb[2] = v ? 0 : 0xFFFF;
        return;
    case 16:
        rgb[0] = (uint16_t)(((v >> 10) & 31) * 0xFFFF / 31);
        rgb[1] = (uint16_t)(((v >> 5) & 31) * 0xFFFF / 31);
        rgb[2] = (uint16_t)((v & 31) * 0xFFFF / 31);
        return;
    case 32:
        rgb[0] = (uint16_t)(((v >> 16) & 0xFF) * 0x101);
        rgb[1] = (uint16_t)(((v >> 8) & 0xFF) * 0x101);
        rgb[2] = (uint16_t)((v & 0xFF) * 0x101);
        return;
    default:
        break;
    }
    if (ctab && rd32(ctab)) {
        gaddr t = rd32(ctab);
        int n = (int16_t)rd16(t + 6) + 1;
        bool device = (rd16(t + 4) & 0x8000) != 0;
        for (int i = 0; i < n; i++) {
            gaddr e = t + 8 + (uint32_t)i * 8;
            if ((device ? (uint32_t)i : rd16(e)) == v) {
                rgb[0] = rd16(e + 2);
                rgb[1] = rd16(e + 4);
                rgb[2] = rd16(e + 6);
                return;
            }
        }
    }
    std_rgb(depth, v, rgb);
}

/* Every value's colour at an indexed depth (2, 4 or 8), as qd_px_rgb gives
 * each, in one pass over the table instead of a search per value: the
 * first entry with a value wins, as in qd_px_rgb. */
void qd_px_rgb_all(int depth, gaddr ctab, uint16_t (*rgb)[3])
{
    uint32_t n = 1u << depth;
    /* The standard colours, worked out once a depth (host state). */
    BB_HOST static uint16_t std8[256][3], std4[16][3], std2[4][3];
    BB_HOST static bool std_made;
    if (!std_made) {
        for (uint32_t v = 0; v < 256; v++)
            std_rgb(8, v, std8[v]);
        for (uint32_t v = 0; v < 16; v++)
            std_rgb(4, v, std4[v]);
        for (uint32_t v = 0; v < 4; v++)
            std_rgb(2, v, std2[v]);
        std_made = true;
    }
    if (depth == 8 || depth == 4 || depth == 2)
        memcpy(rgb, depth == 8 ? std8 : depth == 4 ? std4 : std2, sizeof *rgb * n);
    else
        for (uint32_t v = 0; v < n; v++)
            std_rgb(depth, v, rgb[v]);
    if (!ctab || !rd32(ctab))
        return;
    gaddr t = rd32(ctab);
    int count = (int16_t)rd16(t + 6) + 1;
    bool device = (rd16(t + 4) & 0x8000) != 0;
    for (int i = count - 1; i >= 0; i--) {
        gaddr e = t + 8 + (uint32_t)i * 8;
        uint32_t v = device ? (uint32_t)i : rd16(e);
        if (v < n) {
            rgb[v][0] = rd16(e + 2);
            rgb[v][1] = rd16(e + 4);
            rgb[v][2] = rd16(e + 6);
        }
    }
}

/* Inlined: at -Os it was a call in qd_rgb_px's search, and a call in a loop
 * that tight ran 13% slower or not by where the linker put it (an
 * address 4 bytes off a multiple of 8: Sirtet Voyager's fades). */
static inline __attribute__((always_inline)) uint32_t dist(const uint16_t a[3], const uint16_t b[3])
{
    int dr = (a[0] >> 8) - (b[0] >> 8), dg = (a[1] >> 8) - (b[1] >> 8), db = (a[2] >> 8) - (b[2] >> 8);
    return (uint32_t)(dr * dr * 3 + dg * dg * 4 + db * db * 2);
}

/* Nearest entry.  Each table's colours are decoded once (a copy of up to
 * 256), and recent answers are kept by colour: a CopyBits into an indexed
 * port asks for every pixel, and each question used to decode the whole
 * table once per entry (Snavely! drew its frames for minutes).  Several
 * tables are kept, by what they hold: a program drawing between ports
 * with different tables (SimTower's offscreen worlds and its windows)
 * asks of each in turn, and each turn decoded the table again.  The one
 * asked last is taken again while its handle and seed are the same, as
 * before; any other is found by the table's bytes, the entries and how
 * they are numbered, so an answer is the same whichever table was asked
 * before.  Host state: a fresh process decodes again. */
enum { PAL_TABLES = 8, PAL_HITS = 4096, PAL_ENTRIES = 256 };
typedef struct {
    bool used;
    int depth;
    gaddr ctab;
    uint32_t seed;
    uint32_t age;
    /* What the colours were decoded from: whether there was a table, its
     * flags' device bit, its count and its entries' bytes. */
    bool table, device;
    int count;
    uint8_t entries[PAL_ENTRIES * 8];
    uint32_t n;
    uint16_t rgb[PAL_ENTRIES][3];
    /* A device table's reserved entries, which colours are never matched
     * to; and a table whose values number its entries other than in order
     * is matched by position (npos entries, their colours in pos_rgb). */
    bool excluded[PAL_ENTRIES], any_excluded;
    int npos;
    uint16_t pos_rgb[PAL_ENTRIES][3];
    struct { uint32_t key; uint8_t v; bool used; } hits[PAL_HITS];
} palette;
BB_HOST static palette *palettes;
BB_HOST static int pal_last = -1;
BB_HOST static uint32_t pal_clock;
BB_HOST static unsigned pal_epoch; /* g_restore_epoch + 1 while pal_last stands */

/* The palette for depth and ctab, decoded if no kept one holds the same. */
static palette *palette_for(int depth, gaddr ctab, uint32_t seed)
{
    if (!palettes) {
        palettes = bb_host_calloc(PAL_TABLES, sizeof *palettes);
        if (!palettes)
            abort();
    }
    if (pal_epoch != g_restore_epoch + 1) { /* a snapshot put back: found again by the bytes */
        pal_epoch = g_restore_epoch + 1;
        pal_last = -1;
    }
    if (pal_last >= 0) {
        palette *p = &palettes[pal_last];
        if (p->depth == depth && p->ctab == ctab && p->seed == seed)
            return p;
    }
    gaddr t = ctab ? rd32(ctab) : 0;
    bool device = false;
    int count = 0;
    if (t) {
        device = (rd16(t + 4) & 0x8000) != 0;
        count = (int16_t)rd16(t + 6) + 1;
        if (count < 0)
            count = 0;
    }
    /* A table of more entries than a palette holds (none real) is
     * decoded every time, into the oldest slot. */
    bool fits = count <= PAL_ENTRIES && mem_below_top(t + 8, (uint32_t)count * 8) == (uint32_t)count * 8;
    int pick = 0;
    for (int i = 0; i < PAL_TABLES; i++) {
        palette *p = &palettes[i];
        if (fits && p->used && p->depth == depth && p->table == (t != 0) && p->device == device &&
            p->count == count && (!t || !memcmp(p->entries, gptr(t + 8), (size_t)count * 8))) {
            p->ctab = ctab;
            p->seed = seed;
            p->age = ++pal_clock;
            pal_last = i;
            return p;
        }
        if (!p->used || (palettes[pick].used && p->age < palettes[pick].age))
            pick = i;
    }
    palette *p = &palettes[pick];
    p->used = true;
    p->depth = depth;
    p->ctab = ctab;
    p->seed = seed;
    p->age = ++pal_clock;
    p->table = t != 0;
    p->device = device;
    p->count = fits ? count : -1; /* never matched */
    if (t && fits)
        memcpy(p->entries, gptr(t + 8), (size_t)count * 8);
    p->n = px_mask(depth) + 1;
    if (p->n > PAL_ENTRIES)
        p->n = PAL_ENTRIES;
    qd_px_rgb_all(depth, ctab, p->rgb);
    memset(p->excluded, 0, sizeof p->excluded);
    p->any_excluded = false;
    p->npos = 0;
    if (t && fits) {
        bool distinct = true, in_order = true, seen[PAL_ENTRIES] = { false };
        for (int i = 0; i < count; i++) {
            uint16_t v = rd16(t + 8 + (uint32_t)i * 8);
            if (device) {
                if ((v & ctReserveBit) && (uint32_t)i < p->n)
                    p->excluded[i] = p->any_excluded = true;
                continue;
            }
            in_order &= v == i;
            if (v >= p->n || seen[v])
                distinct = false;
            else
                seen[v] = true;
        }
        if (!device && !in_order && distinct) {
            p->npos = count < (int)p->n ? count : (int)p->n;
            for (int i = 0; i < p->npos; i++)
                for (int c = 0; c < 3; c++)
                    p->pos_rgb[i][c] = rd16(t + 8 + (uint32_t)i * 8 + 2 + (uint32_t)c * 2);
        }
    }
    memset(p->hits, 0, sizeof p->hits);
    pal_last = fits ? pick : -1;
    return p;
}

void qd_colors_changed(void) { pal_last = -1; }

uint32_t qd_rgb_px(int depth, gaddr ctab, const uint16_t rgb[3])
{
    switch (depth) {
    case 1: return (rgb[0] * 30u + rgb[1] * 59u + rgb[2] * 11u) / 100u < 0x8000u ? 1 : 0;
    case 16: return (uint32_t)((rgb[0] >> 11) << 10 | (rgb[1] >> 11) << 5 | (rgb[2] >> 11));
    case 32: return (uint32_t)((rgb[0] >> 8) << 16 | (rgb[1] >> 8) << 8 | (rgb[2] >> 8));
    case 2: case 4: case 8: break;
    default: depth = 8; break; /* not a depth (a dead port's pixel map said 64): as 8 bits */
    }
    uint32_t seed = ctab && rd32(ctab) ? rd32(rd32(ctab)) : 0;
    palette *pal = palette_for(depth, ctab, seed);
    /* Black itself is a question of its own: the darkest colours share
     * its key, and black is answered differently (below). */
    bool black = !(rgb[0] | rgb[1] | rgb[2]);
    uint32_t key = (uint32_t)black << 24 | (uint32_t)(rgb[0] >> 8) << 16 | (uint32_t)(rgb[1] >> 8) << 8 | (rgb[2] >> 8);
    uint32_t slot = ((key >> 12) ^ (key >> 4) ^ key) & (PAL_HITS - 1);
    if (pal->hits[slot].used && pal->hits[slot].key == key)
        return pal->hits[slot].v;
    /* A table numbered out of order is matched by its entries' positions,
     * as the Color Manager's inverse tables hold them: Ultimate Pool's
     * table numbers its entries from 1, and the pictures it draws in its
     * worlds put their positions on the screen (its palette's indexes),
     * which drew the green felt in the next entry's grey. */
    const uint16_t (*cols)[3] = pal->npos ? (const uint16_t (*)[3])pal->pos_rgb : (const uint16_t (*)[3])pal->rgb;
    uint32_t best = 0, best_d = UINT32_MAX, n = pal->npos ? (uint32_t)pal->npos : pal->n;
    /* Black is the last entry when that is black, as in a device's table,
     * even while a fade has made other entries black too. */
    if (black && !pal->excluded[n - 1] && !dist(cols[n - 1], rgb)) {
        best = n - 1;
        n = 0;
    }
    /* Reserved entries are left out (Inside Macintosh: Advanced Color
     * Imaging, ReserveEntry): they are for animation, and what is drawn
     * by colour must not change with them.  If every entry is, the
     * nearest of them all still answers. */
    for (int pass = pal->any_excluded ? 0 : 1; pass < 2 && best_d == UINT32_MAX && n; pass++)
        for (uint32_t v = 0; v < n; v++) {
            if (pass == 0 && pal->excluded[v])
                continue;
            uint32_t d = dist(cols[v], rgb);
            if (d < best_d) {
                best_d = d;
                best = v;
                if (!d)
                    break;
            }
        }
    pal->hits[slot].key = key;
    pal->hits[slot].v = (uint8_t)best;
    pal->hits[slot].used = true;
    return best;
}
