/*
 * Memory Manager: classic heap zones in the guest arena.
 *
 * A zone is a 52-byte header followed by contiguous blocks up to bkLim,
 * where a 12-byte free "trailer" block marks the end.  In a 32-bit run
 * each block has the 32-bit Memory Manager's 12-byte header:
 *
 *   +0  flags: block use in bits 7-6 (0 free, 1 nonrelocatable, 2 relocatable)
 *   +1  handle state: lock 0x80, purge 0x40, resource 0x20
 *   +2  reserved
 *   +3  size correction (unused bytes at the end)
 *   +4  physical size, header included
 *   +8  relocatable: master pointer offset from the zone; nonrelocatable: zone
 *
 * In a 24-bit run every zone has the 24-bit Memory Manager's 8-byte
 * header, as a Mac started in 24-bit mode made them all; programs of
 * those days walk the heap by it (Brickles' sound driver, Wizard's Fire):
 *
 *   +0  block use in bits 31-30, size correction in bits 27-24, physical
 *       size, header included, in bits 23-0
 *   +4  relocatable: master pointer offset from the zone; nonrelocatable: zone
 *
 * The application zone can grow on demand up to its limit, so there is no
 * fixed partition: memory is committed by the host only when touched.
 *
 * In 24-bit mode a relocatable block's lock, purge and resource flags
 * live where a 24-bit heap kept them, in the top byte of its master
 * pointer: programs of those days set and test them there themselves
 * (BSET #7,(A0) to lock), and read master pointers with the flags in.
 * The 24-bit header has no byte for them.
 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "tb_internal.h"
#include "ppc.h"

enum { USE_FREE = 0, USE_NREL = 1, USE_REL = 2 };
enum { ST_LOCK = 0x80, ST_PURGE = 0x40, ST_RSRC = 0x20 };
enum { TRAILER = 12 }; /* the zone's last block, in both formats */
#define HDR (g_mem_24bit ? 8u : 12u)
#define MIN_BLOCK (g_mem_24bit ? 12u : 16u)
#define MAX_SIZEC (g_mem_24bit ? 15u : 255u)
/* Blocks are whole multiples of GRAIN, so that in a zone whose first
 * block's data is 16-byte aligned (a zone at a 16-byte boundary: its
 * 52-byte header and a 12-byte block header) every block's data is.  On
 * a 68040 or PowerPC Mac, and from System 7.5 on every Mac, blocks were
 * aligned on 16-byte boundaries (Inside Macintosh: Memory errata, 1994),
 * and programs counted on it: Escape Velocity's PowerPC sprite blitter
 * finds a sprite's mask bit from its pixels' address mod 8, and from
 * blocks only 4-byte aligned it drew every other sheet four pixels to the
 * left, leaving trails.  The 24-bit Memory Manager's were longs. */
#define GRAIN (g_mem_24bit ? 4u : 16u)

/* Grace areas: every block made or resized gets a few bytes more than
 * asked for, hidden in its size correction (GetPtrSize and GetHandleSize
 * say what was asked).  Programs that write a little past their blocks
 * (a string's terminating zero, one rectangle too many, a size counted
 * from 1) wrote into the next block's header, which on a real Mac was
 * often harmless for where blocks happened to be; here it destroyed the
 * heap.  In a 32-bit heap the unused tail is filled with GRACE_FILL and
 * the header's reserved byte says so (GRACE_MARK), so damage to it is
 * seen (check_tail: when the block is disposed of or resized, and by the
 * heap check) and the overrunning block named; blocks made before (a
 * snapshot's) have no mark and aren't looked at.  A 24-bit header's size
 * correction holds 15 at most: there the grace is 12 bytes at most, and
 * not checked.  The default is GRACE_DEFAULT bytes; a program's setting
 * (grace-area, machine_set_heap_grace) changes it. */
enum { GRACE_DEFAULT = 16, GRACE_MOST = 128, GRACE_FILL = 0xA5, GRACE_MARK = 0x47 };
BB_HOST static uint32_t grace = GRACE_DEFAULT;
BB_HOST static bool grace_chosen; /* by a setting, or the table of programs known to need one */

void machine_set_heap_grace(int bytes, bool chosen)
{
    grace = bytes < 0 ? GRACE_DEFAULT : bytes > GRACE_MOST ? GRACE_MOST : (uint32_t)bytes;
    grace_chosen = chosen;
}
int machine_heap_grace(void) { return (int)grace; }

static inline uint32_t grace_bytes(void) { return g_mem_24bit && grace > 12 ? 12 : grace; }

/* What the Memory Manager reports at most (free space, Gestalt's RAM):
 * 128 MB, about what the Quadra 800 we answer as could hold (136 MB).
 * Programs add these up in signed longs (SpookHouse adds its own pool to
 * PurgeSpace's contiguous space and a gigabyte overflowed), and the Star
 * Trek demo sized its cache from 256 MB to nothing. */
uint32_t g_mem_report_cap = 1u << 27;
static gaddr appl_max_limit; /* 0 = application zone does not grow */
/* The heap's share of the partition the program's SIZE resource asks for
 * (0 = none asked): what MaxApplZone grows the zone to. */
static uint32_t appl_heap_size;

/* ---------------------------------------------------------------------- */
/* Block helpers */

static inline unsigned b_use(gaddr b) { return rd8(b) >> 6; }
static inline uint8_t b_state(gaddr b) { return g_mem_24bit ? 0 : rd8(b + 1); }
static inline uint8_t b_sizec(gaddr b) { return g_mem_24bit ? rd8(b) & 0x0F : rd8(b + 3); }
static inline uint32_t b_psize(gaddr b) { return g_mem_24bit ? rd32(b) & 0x00FFFFFFu : rd32(b + 4); }
static inline uint32_t b_loc(gaddr b) { return rd32(b + (g_mem_24bit ? 4 : 8)); }
static inline uint32_t b_lsize(gaddr b) { return b_psize(b) - HDR - b_sizec(b); }
/* The block after b; a block too small to have a header is damage (a
 * program writing over it), and ends the walk rather than standing still
 * on it for good (Squark's heap, and MaxBlock never returned). */
static inline gaddr b_next(gaddr b) { return b_psize(b) < HDR ? 0xFFFFFFF0u : b + b_psize(b); }
static inline gaddr b_data(gaddr b) { return b + HDR; }

/* A master pointer's address, without the flags 24-bit mode keeps in it. */
static inline gaddr mp_ptr(gaddr mp) { return mem_strip(rd32(mp)); }

/* Point master pointer mp at data, keeping its flags in 24-bit mode. */
static inline void mp_point(gaddr mp, gaddr data)
{
    g_mm_own++;
    wr32(mp, g_mem_24bit ? ((uint32_t)rd8(mp) << 24) | (data & 0x00FFFFFFu) : data);
    g_mm_own--;
}

/* Block b's handle state (b in zone z): in 24-bit mode its master
 * pointer's top byte, all of it, as HGetState gave it. */
static inline uint8_t blk_state(gaddr z, gaddr b)
{
    return g_mem_24bit && b_use(b) == USE_REL ? rd8(z + b_loc(b)) : b_state(b);
}

/* The same for handle h's block b. */
static inline uint8_t h_state(gaddr h, gaddr b) { return g_mem_24bit ? rd8(mem_strip(h)) : b_state(b); }

/* In 32-bit mode only the three flags change: the rest of the byte is
 * left as it was, as the Memory Manager set and cleared the bits one by
 * one.  A "handle" outside the heaps may have its block header anywhere:
 * DesignerDraw makes its MDEF's handle a master pointer to its jump table
 * entry, the header's flags byte the low byte of the entry before's
 * address, and clearing the other bits there sent that routine's calls six
 * bytes short. */
static inline void h_set_state(gaddr h, gaddr b, uint8_t state)
{
    enum { FLAGS = ST_LOCK | ST_PURGE | ST_RSRC };
    g_mm_own++;
    if (g_mem_24bit)
        wr8(mem_strip(h), state);
    else
        wr8(b + 1, (uint8_t)((rd8(b + 1) & ~FLAGS) | (state & FLAGS)));
    g_mm_own--;
}

/* Counts the changes to blocks' headers (find_lowest's note of where to
 * start holds while it is the same). */
static uint32_t heap_gen;

static void watch_mark_block(gaddr b);
static void grace_fill(gaddr b);
static uint32_t phys_bare(uint32_t logical, uint32_t extra);
/* The heap watch's marks follow every header written (heapwatch.c). */
static inline void watch_block(gaddr b)
{
    if (__builtin_expect(g_heapwatch, 0))
        watch_mark_block(b);
}

static void low_hint_header(gaddr z, gaddr b, uint32_t psize, bool free);

/* Block b's header written, b a block of zone z (0 for a zone's trailer). */
static void b_set(gaddr z, gaddr b, unsigned use, uint8_t state, uint8_t sizec, uint32_t psize, uint32_t loc)
{
    heap_gen++;
    low_hint_header(z, b, psize, use == USE_FREE);
    g_mm_own++;
    if (g_mem_24bit) {
        wr32(b, (uint32_t)use << 30 | (uint32_t)(sizec & 0x0F) << 24 | (psize & 0x00FFFFFFu));
        wr32(b + 4, loc);
    } else {
        wr8(b, (uint8_t)(use << 6));
        wr8(b + 1, state);
        wr8(b + 2, 0);
        wr8(b + 3, sizec);
        wr32(b + 4, psize);
        wr32(b + 8, loc);
        if (use != USE_FREE)
            grace_fill(b);
    }
    g_mm_own--;
    watch_block(b);
}

static inline void b_set_psize(gaddr z, gaddr b, uint32_t psize)
{
    heap_gen++;
    low_hint_header(z, b, psize, b_use(b) == USE_FREE);
    g_mm_own++;
    if (g_mem_24bit)
        wr32(b, (rd32(b) & 0xFF000000u) | (psize & 0x00FFFFFFu));
    else
        wr32(b + 4, psize);
    g_mm_own--;
    watch_block(b);
}

static inline void b_set_sizec(gaddr b, uint8_t sizec)
{
    g_mm_own++;
    if (g_mem_24bit)
        wr8(b, (uint8_t)((rd8(b) & 0xF0) | (sizec & 0x0F)));
    else {
        wr8(b + 3, sizec);
        grace_fill(b);
    }
    g_mm_own--;
    watch_block(b);
}

/* A 32-bit block's unused tail filled, and marked so, when it has a grace
 * area. */
static void grace_fill(gaddr b)
{
    uint32_t ps = rd32(b + 4), sc = rd8(b + 3);
    bool fill = grace && sc && ps >= HDR + sc;
    g_mm_own++;
    if (fill)
        gmemset(b + ps - sc, GRACE_FILL, sc);
    wr8(b + 2, fill ? GRACE_MARK : 0);
    g_mm_own--;
}

/* Whether block b (32-bit, in use, marked) had its tail written past its
 * data: logged with the block, and the tail filled again.  why: what the
 * Memory Manager was doing. */
static unsigned tails_told;
static void check_tail(gaddr b, const char *why)
{
    if (g_mem_24bit || rd8(b + 2) != GRACE_MARK || b_use(b) == USE_FREE)
        return;
    uint32_t sc = b_sizec(b), ps = b_psize(b);
    if (ps < HDR + sc)
        return;
    gaddr t = b + ps - sc;
    uint32_t worst = 0;
    /* A whole tail, the usual case, compared eight bytes at a time: the
     * heap check looks at every block's. */
    if (t + sc > t) {
        const uint64_t fill = 0x0101010101010101ull * GRACE_FILL;
        uint32_t i = 0;
        for (; i + 8 <= sc; i += 8) {
            uint64_t w;
            memcpy(&w, g_mem + t + i, 8);
            if (w != fill)
                break;
        }
        while (i < sc && g_mem[t + i] == GRACE_FILL)
            i++;
        if (i == sc)
            return;
    }
    for (uint32_t i = 0; i < sc; i++)
        if (rd8(t + i) != GRACE_FILL)
            worst = i + 1;
    if (!worst)
        return;
    g_mm_own++;
    gmemset(t, GRACE_FILL, sc);
    g_mm_own--;
    if (tails_told >= 30)
        return;
    tails_told++;
    char name[128];
    mm_watch_name_block(b, name, sizeof name);
    uint32_t lsize = b_lsize(b), room = phys_bare(lsize, 0) - HDR - lsize;
    log_printf("mm: %s was written %u bytes past its end (found %s)%s\n", name, worst, why,
               worst > room ? ": its grace area kept the next block's header whole" : "");
    if (worst > room && !grace_chosen) {
        char app[40], value[8], why[96];
        mm_app_name(app, sizeof app);
        uint32_t more = worst > grace / 2 ? (grace * 2 > GRACE_MOST ? GRACE_MOST : grace * 2) : grace;
        log_printf("mm: this program needs grace areas of at least %u bytes (bluebox set \"%s\" grace-area %u)%s\n",
                   worst, app, more, worst >= sc ? "; it may have written further than the grace area" : "");
        snprintf(value, sizeof value, "%u", more);
        snprintf(why, sizeof why, "it writes %u bytes past the end of a heap block", worst);
        tb_option_hint("grace-area", value, why);
    }
}

/* The program's name, as `bluebox set` takes it (CurApName). */
void mm_app_name(char *out, size_t n)
{
    char name[64];
    pstr_to_c(LM_CurApName, name, sizeof name);
    snprintf(out, n, "%s", name[0] ? name : "the program");
}

static inline gaddr z_first(gaddr z) { return z + Zone_heapData_off; }

/* The zone header's zcbFree, the free bytes in the zone, kept as blocks
 * are taken and given back: programs read it themselves (Director 6
 * projectors give up a heap of their own made with InitZone when its
 * zcbFree is back to what it was when made, and went on using the blocks
 * in it). */
static void free_sum_add(gaddr z, int64_t delta);
static void free_sum_forget(gaddr z);

static void zone_free_add(gaddr z, int64_t delta)
{
    if (z && delta) {
        Zone_set_zcbFree(z, (int32_t)(Zone_zcbFree(z) + delta));
        free_sum_add(z, delta);
    }
}

/* Block b of zone z (nonrelocatable or relocatable) becomes free. */
static void b_free(gaddr z, gaddr b)
{
    uint32_t ps = b_psize(b);
    /* The grace area's fill goes with the block: memory a program gets
     * again without clearing it holds what was there, as on a Mac, not
     * 0xA5s (IPNetMonitor kept them in its preferences, shown as a byte
     * count and a date). */
    if (!g_mem_24bit && rd8(b + 2) == GRACE_MARK && b_use(b) != USE_FREE) {
        uint32_t sc = b_sizec(b);
        if (sc && ps >= HDR + sc) {
            g_mm_own++;
            gmemset(b + ps - sc, 0, sc);
            g_mm_own--;
        }
    }
    b_set(z, b, USE_FREE, 0, 0, ps, 0);
    zone_free_add(z, ps);
}

/* Programs from the 64K ROM's days grow the application zone themselves
 * (MaxApplZone's glue in Sword of Ages): they move bkLim and HeapEnd up
 * to ApplLimit, turn the old trailer into a free block reaching the new
 * one and write the new trailer, all with 24-bit headers (size in the
 * first long's low three bytes).  When the trailer is such a header, find
 * the old trailer the same way and rewrite both in the 32-bit format. */
static void adopt_hand_growth(gaddr z, gaddr lim)
{
    for (gaddr b = z_first(z); b < lim; b += b_psize(b)) {
        uint32_t ps = b_psize(b);
        if (b_use(b) == USE_FREE && (rd32(b) & 0x00FFFFFFu) == lim - b && b + ps != lim) {
            b_set(z, b, USE_FREE, 0, 0, lim - b, 0);
            b_set(z, lim, USE_FREE, 0, 0, TRAILER, 0);
            return;
        }
        if (ps < HDR || (ps & 3) || b + ps > lim)
            return;
    }
}

static inline gaddr z_lim(gaddr z)
{
    gaddr lim = Zone_bkLim(z);
    if (__builtin_expect(rd32(lim) == TRAILER, 0) && !g_mem_24bit && rd32(lim + 4) != TRAILER && lim < 0x01000000u &&
        lim > z)
        adopt_hand_growth(z, lim);
    return lim;
}

static inline gaddr cur_zone(void) { return rd32(LM_TheZone); }
static inline gaddr sys_zone(void) { return rd32(LM_SysZone); }
static inline gaddr appl_zone(void) { return rd32(LM_ApplZone); }
static inline gaddr pick_zone(bool sys) { return sys ? sys_zone() : cur_zone(); }

static uint32_t cap(uint32_t v) { return v > g_mem_report_cap ? g_mem_report_cap : v; }

/* Physical size for a logical size: header + data, a multiple of GRAIN, at
 * least MIN_BLOCK; 0 when it can't be had (a 24-bit header holds 24 bits). */
static uint32_t phys_bare(uint32_t logical, uint32_t extra)
{
    uint64_t p = ((uint64_t)logical + extra + HDR + GRAIN - 1) & ~(uint64_t)(GRAIN - 1);
    if (p < MIN_BLOCK)
        p = MIN_BLOCK;
    return p > (g_mem_24bit ? 0x00FFFFFCu : 0xFFFFFFF0u) ? 0 : (uint32_t)p;
}

/* ... with the grace area after the data. */
static uint32_t phys_for(uint32_t logical) { return phys_bare(logical, grace_bytes()); }

/* The zone's allocPtr is the rover: allocation searches from it (next
 * fit), as the Memory Manager did, rather than from the zone's start.  It
 * must always be a block start, so whatever merges blocks moves it back.
 * A program may set it itself: HyperCard's standalones point it at a
 * handle's block they have just disposed of, 8 bytes before its data as
 * a 24-bit header would be, which in a 32-bit zone is inside the header;
 * a search from there reads data as headers.  So the rover is trusted
 * only while it is what Blue Box last left there, and otherwise the
 * search starts at the zone's first block. */
enum { MAX_ROVERS = 80 }; /* the system and application zones, and programs' own */
static struct { gaddr z, r; } rovers[MAX_ROVERS];
static unsigned next_rover;

static void set_rover(gaddr z, gaddr r)
{
    Zone_set_allocPtr(z, r);
    unsigned i = 0;
    while (i < MAX_ROVERS && rovers[i].z != z)
        i++;
    if (i == MAX_ROVERS)
        i = next_rover++ % MAX_ROVERS;
    rovers[i].z = z;
    rovers[i].r = r;
}

/* The rover, or 0 when the zone's allocPtr is not the one Blue Box set. */
static gaddr get_rover(gaddr z)
{
    gaddr r = Zone_allocPtr(z);
    for (unsigned i = 0; i < MAX_ROVERS; i++)
        if (rovers[i].z == z)
            return rovers[i].r == r ? r : 0;
    return 0;
}

static void rover_merged(gaddr z, gaddr b, uint32_t ps)
{
    gaddr r = get_rover(z);
    if (r > b && r < b + ps)
        set_rover(z, b);
}

/* Merge b with any free blocks that follow it (b must be free). */
static void coalesce(gaddr z, gaddr b)
{
    gaddr lim = z_lim(z);
    uint32_t ps = b_psize(b);
    gaddr n = b + ps;
    while (n < lim && b_use(n) == USE_FREE && b_psize(n) >= HDR) { /* a smashed header ends it */
        ps += b_psize(n);
        n = b + ps;
    }
    b_set_psize(z, b, ps);
    rover_merged(z, b, ps);
}

/* Zones a program made with InitZone, usually inside a block of the
 * application zone (NCSA Mosaic gives each text field one).  An address in
 * such a zone belongs to it, not to the zone around it.  An entry lasts
 * while the zone's header keeps the limit it was made with and the block
 * holding it isn't disposed of. */
enum { MAX_SUBZONES = 64 };
static struct { gaddr z, lim; } subzones[MAX_SUBZONES];
static int nsubzones;

/* The zones whose headers were in from..to, a block disposed of or a zone
 * made over them.  A block disposed of inside a zone leaves the zone be
 * (Director makes its heaps in temporary memory and disposes pointers in
 * them; forgetting the heap then had its handles resized in the zone
 * around it, which said memWZErr). */
static void forget_subzones(gaddr from, gaddr to)
{
    int k = 0;
    for (int i = 0; i < nsubzones; i++)
        if (subzones[i].z < from || subzones[i].z >= to)
            subzones[k++] = subzones[i];
    nsubzones = k;
}

static bool in_zone(gaddr z, gaddr addr) { return z && addr >= z && addr < z_lim(z) + TRAILER; }

/* Blue Box's scratch zone (see mm_scratch_ptr): 0 until made; with
 * scratch_lim alone, none to be had. */
static gaddr scratch_zone, scratch_lim;
static gaddr scratch_ok(void);

/* A zone made elsewhere (the shared system heap's, sharedheap.c), known
 * by its address from now on. */
void mm_add_subzone(gaddr z)
{
    for (int i = 0; i < nsubzones; i++)
        if (subzones[i].z == z)
            return;
    if (nsubzones < MAX_SUBZONES) {
        subzones[nsubzones].z = z;
        subzones[nsubzones++].lim = z_lim(z);
    }
}

/* Which zone owns this address?  The innermost one that holds it. */
static gaddr zone_of(gaddr addr)
{
    addr = mem_strip(addr);
    gaddr best = 0;
    for (int i = 0; i < nsubzones; i++)
        if (z_lim(subzones[i].z) == subzones[i].lim && in_zone(subzones[i].z, addr) && subzones[i].z > best)
            best = subzones[i].z;
    if (best)
        return best;
    gaddr x = scratch_ok();
    if (in_zone(x, addr))
        return x;
    gaddr s = sys_zone(), a = appl_zone(), t = cur_zone();
    if (in_zone(t, addr) && t != s && t != a && (in_zone(s, t) || in_zone(a, t)))
        return t; /* the current zone, nested in another */
    if (in_zone(s, addr))
        return s;
    if (in_zone(a, addr))
        return a;
    if (in_zone(t, addr))
        return t;
    return 0;
}

/* Validate a handle; returns its block, or 0 (empty) with *err set. */
/* Is b a relocatable block, its own master pointer pointing back at it?
 * A disposed handle's master pointer holds the next free one, and twelve
 * bytes before that is no header, but in 24-bit mode a locked handle's
 * master pointer there starts with $80 and reads as a relocatable block's
 * use bits; writing that "header" damages the handle (Pararena unlocks a
 * handle it has disposed). The master pointer is the block's, not h: a
 * program may hand over its own copy of one. */
static bool rel_block(gaddr b)
{
    if (b_use(b) != USE_REL)
        return false;
    gaddr z = zone_of(b);
    if (!z)
        return true; /* a heap Blue Box doesn't know: as it says */
    if (b_loc(b) >= z_lim(z) - z)
        return false;
    gaddr v = rd32(z + b_loc(b));
    return mem_strip(v) == b + HDR || (b + HDR <= 0x00FFFFFFu && (v & 0x00FFFFFFu) == b + HDR);
}

static gaddr handle_block(gaddr h, int16_t *err)
{
    *err = noErr;
    if (h == 0) {
        *err = nilHandleErr;
        return 0;
    }
    gaddr p = mp_ptr(mem_strip(h));
    if (p == 0) {
        *err = nilHandleErr;
        return 0;
    }
    gaddr b = p - HDR;
    /* The top byte may be the handle's flags, as programs of the 24-bit
     * days set them (RMaker locks its strings with BSET #7 and then asks
     * GetHandleSize), for a block below 16 MB, in 32-bit mode too. */
    if (!rel_block(b) && (p >> 24) && (p & 0x00FFFFFFu) >= HDR)
        b = (p & 0x00FFFFFFu) - HDR;
    if (!rel_block(b)) {
        *err = memWZErr;
        return 0;
    }
    return b;
}

/* ---------------------------------------------------------------------- */
/* Zone setup and growth */

/* The furthest end at or before `to` for blocks starting at `from`: whole
 * GRAINs from it, so the blocks after keep their alignment. */
static inline gaddr grain_end(gaddr from, gaddr to) { return to > from ? from + ((to - from) & ~(GRAIN - 1)) : to; }

static void write_trailer(gaddr lim)
{
    b_set(0, lim, USE_FREE, 0, 0, TRAILER, 0);
}

static void link_masters(gaddr z, gaddr first, unsigned n)
{
    /* Thread new master pointers onto the zone's free list. */
    g_mm_own++;
    gaddr head = Zone_hFstFree(z);
    for (unsigned i = n; i-- > 0;) {
        wr32(first + i * 4, head);
        head = first + i * 4;
    }
    Zone_set_hFstFree(z, head);
    g_mm_own--;
    if (g_heapwatch)
        heapwatch_mark(first, first + n * 4);
}

void mm_init_zone(gaddr z, gaddr limit, uint16_t more_masters)
{
    limit &= ~3u;
    if (scratch_zone >= z && scratch_zone < limit) /* made over: the system heap made again */
        scratch_zone = scratch_lim = 0;
    g_mm_own++;
    gmemset(z, 0, Zone_SIZEOF);
    g_mm_own--;
    gaddr first = z_first(z);
    gaddr lim = grain_end(first, limit - TRAILER);
    forget_subzones(z, limit);
    g_mm_own++;
    Zone_set_bkLim(z, lim);
    g_mm_own--;
    Zone_set_moreMast(z, more_masters ? more_masters : 32);
    if (g_heapwatch) { /* its bkLim and hFstFree */
        heapwatch_mark(z, z + 4);
        heapwatch_mark(z + Zone_hFstFree_off, z + Zone_hFstFree_off + 4);
    }
    b_set(z, first, USE_FREE, 0, 0, lim - first, 0);
    write_trailer(lim);
    free_sum_forget(z);
    Zone_set_zcbFree(z, (int32_t)(lim - first));
    set_rover(z, first);
    Zone_set_purgePtr(z, first);
}

void mm_set_appl_growth(gaddr max_limit) { appl_max_limit = max_limit; }
void mm_set_appl_heap_size(uint32_t size) { appl_heap_size = size; }
uint32_t mm_appl_heap_size(void) { return appl_heap_size; }

/* Grow the application zone so that at least `need` more bytes exist at
 * the top: a megabyte more for what comes next, or an eighth of the zone
 * when that is more, or (exact) just that.  (Each growth comes after
 * walks of every block: Grand-Ma told me counts its free memory by taking
 * 1000-byte pointers until there are none, and growing by a megabyte at a
 * time walked the hundreds of thousands of them hundreds of times.) */
static bool grow_zone_by(gaddr z, uint32_t need, bool exact)
{
    if (z != appl_zone() || !appl_max_limit)
        return false;
    gaddr lim = z_lim(z);
    uint32_t more = (lim - z_first(z)) / 8;
    uint64_t want = (uint64_t)need + (more > (1u << 20) ? more : (1u << 20));
    want = exact ? ((uint64_t)need + GRAIN - 1) & ~(uint64_t)(GRAIN - 1) : (want + 0xFFFF) & ~(uint64_t)0xFFFF;
    gaddr limit = rd32(LM_ApplLimit);
    if (limit > appl_max_limit || limit == 0)
        limit = appl_max_limit;
    /* Blocks are whole longs: a limit that isn't (one set from the stack's
     * place, as below 16 MB for programs not 32-bit clean) would leave the
     * zone's last block an odd size. */
    limit &= ~3u;
    if (lim + TRAILER >= limit)
        return false;
    /* With less room than asked for, all of it: the free block ending the
     * zone makes up the rest, as MaxMem counted it (Vampire Castle asks
     * for nearly what MaxMem said and makes its own heap at address 0 if
     * it doesn't get it). */
    uint64_t room = (limit - TRAILER - lim) & ~(uint64_t)(GRAIN - 1);
    if (room < MIN_BLOCK)
        return false;
    if (want > room)
        want = room;
    gaddr newlim = lim + (uint32_t)want;
    /* The machine's I/O space (the chips at $50F00000 on a Quadra) is not
     * RAM, and a zone growing across it keeps it in a nonrelocatable block
     * of its own: a block there would be read and written by the chips
     * (Fastback Plus's stack, in a block it took at $50F17xxx, ran into the
     * IWM). */
    gaddr io_lo = 0, io_hi = 0;
    for (gaddr m = lim >> 20; m <= (newlim - 1) >> 20; m++)
        if (g_hw_map[m]) {
            io_lo = m << 20;
            while (m < 4095 && g_hw_map[m + 1])
                m++;
            io_hi = (m + 1) << 20;
            break;
        }
    if (io_hi) {
        /* the blocks past it keep the zone's alignment */
        gaddr past = io_hi + (lim & (GRAIN - 1));
        if (past + MIN_BLOCK + HDR <= limit) {
            /* across it: the hole, and all the growth asked for above */
            uint64_t top = (uint64_t)past + (newlim - lim);
            newlim = top + HDR <= limit ? (gaddr)top : grain_end(past, limit - HDR);
            gaddr hole = io_lo >= lim + MIN_BLOCK ? grain_end(lim, io_lo) : lim;
            if (hole > lim) {
                b_set(z, lim, USE_FREE, 0, 0, hole - lim, 0);
                zone_free_add(z, hole - lim);
            }
            b_set(z, hole, USE_NREL, 0, 0, past - hole, z);
            lim = past;
        } else if (io_lo >= lim + MIN_BLOCK + HDR) {
            newlim = grain_end(lim, io_lo - HDR); /* up to it */
        } else {
            return false;
        }
    }
    /* The old trailer becomes a free block covering the new space. */
    b_set(z, lim, USE_FREE, 0, 0, newlim - lim, 0);
    zone_free_add(z, newlim - lim);
    write_trailer(newlim);
    g_mm_own++;
    Zone_set_bkLim(z, newlim);
    g_mm_own--;
    wr32(LM_HeapEnd, newlim);
    LOGF(LOG_MEM, "mm: application zone grown to %08X\n", newlim);
    return true;
}

static bool grow_zone(gaddr z, uint32_t need) { return grow_zone_by(z, need, false); }

/* ---------------------------------------------------------------------- */
/* Allocation */

/* The lowest free block of at least psize bytes: where the Memory Manager
 * put a nonrelocatable block, as low in the zone as it could, so that
 * pointers don't end up after the relocatable blocks and keep them from
 * growing (SpaceCURVS loads its Forth dictionary, frees a pointer below
 * it, takes small pointers and then grows the dictionary, locked). */
/* What the last search of a zone found: no block below at is free, and
 * none below big_at of big bytes or more, so the next search starts at one
 * of them.  Each free block written (b_set, b_set_psize) moves them down
 * past itself where it breaks that (low_hint_freed); a block taken from a
 * free one leaves it so.  Grand-Ma told me counts its free memory by
 * taking 1000-byte pointers until there are none, and the application
 * zone grows: each NewPtr walked every pointer before it.  (MandelZot
 * takes a pointer between handles taken and given back: the hint once
 * held only while no header changed, and each NewPtr walked its zone.)
 * (gen is no longer read: the layout stays as snapshots saved it.) */
enum { NLOW = 4 };
static struct {
    gaddr z, at, big_at;
    uint32_t big, gen;
} low_hint[NLOW];
static unsigned low_next;

/* Block b of zone z written, psize bytes, free or not: a free one below
 * where a hint of z says none is moves it down to it, as does one that
 * now reaches over that place (a block grown into the free one there),
 * so the search still starts at a block's header. */
static void low_hint_header(gaddr z, gaddr b, uint32_t psize, bool free)
{
    if (!z)
        return;
    for (int i = 0; i < NLOW; i++) {
        if (low_hint[i].z != z)
            continue;
        if (b < low_hint[i].at && (free || b + psize > low_hint[i].at))
            low_hint[i].at = b;
        if (b < low_hint[i].big_at && ((free && psize >= low_hint[i].big) || b + psize > low_hint[i].big_at))
            low_hint[i].big_at = b;
    }
}

/* Blocks of zone z moved by copying them, headers and all (compacting,
 * MoveHHi's shuffle): where its hints were may be inside one now. */
static void low_hint_forget(gaddr z)
{
    for (int i = 0; i < NLOW; i++)
        if (low_hint[i].z == z)
            low_hint[i].z = 0;
}

/* Where zone z's first free block could be: no block below is free, so
 * none there moves when compacting, nor is taken from (the zone's first
 * block when nothing is known).  3D-Edit, its heap full, grows small
 * handles near its top one after another, and each compacted the zone and
 * looked for room from its first block. */
static gaddr free_floor(gaddr z)
{
    gaddr first = z_first(z);
    for (int i = 0; i < NLOW; i++)
        if (low_hint[i].z == z && low_hint[i].at > first && low_hint[i].at <= z_lim(z))
            return low_hint[i].at;
    return first;
}

/* No block of zone z below at is free (a walk of it found so). */
static void low_hint_set(gaddr z, gaddr at)
{
    int k = -1;
    for (int i = 0; i < NLOW && k < 0; i++)
        if (low_hint[i].z == z)
            k = i;
    if (k < 0)
        k = (int)(low_next++ % NLOW);
    low_hint[k].z = z;
    low_hint[k].at = at;
    low_hint[k].big = UINT32_MAX; /* nothing known of the bigger ones */
    low_hint[k].big_at = at;
    low_hint[k].gen = heap_gen;
}

static gaddr find_lowest(gaddr z, uint32_t psize)
{
    gaddr lim = z_lim(z), first = z_first(z), start = first, none_below = first;
    int k = -1;
    for (int i = 0; i < NLOW; i++)
        if (low_hint[i].z == z)
            k = i;
    if (k < 0)
        k = (int)(low_next++ % NLOW);
    else if (low_hint[k].at > first && low_hint[k].at <= lim) {
        start = none_below = low_hint[k].at;
        if (psize >= low_hint[k].big && low_hint[k].big_at > start && low_hint[k].big_at <= lim)
            start = low_hint[k].big_at;
    }
    low_hint[k].z = 0;
    gaddr lowest = 0, found = 0;
    for (gaddr b = start; b < lim; b = b_next(b)) {
        if (b_psize(b) < HDR) {
            LOGF(LOG_MEM, "mm: zone %08X damaged at block %08X\n", z, b);
            return 0;
        }
        if (b_use(b) != USE_FREE)
            continue;
        if (!lowest)
            lowest = b;
        coalesce(z, b);
        if (b_psize(b) >= psize) {
            found = b;
            break;
        }
    }
    low_hint[k].z = z;
    low_hint[k].at = start != none_below ? none_below : lowest ? lowest : lim;
    low_hint[k].big = psize;
    low_hint[k].big_at = found ? found : lim;
    low_hint[k].gen = heap_gen;
    return found;
}

static gaddr find_free(gaddr z, uint32_t psize)
{
    gaddr lim = z_lim(z), first = free_floor(z); /* (none free below) */
    gaddr start = get_rover(z);
    if (start < first || start >= lim)
        start = first;
    /* From the rover to the end, then from the start up to the rover. */
    for (int pass = 0; pass < 2; pass++) {
        gaddr end = pass ? start : lim;
        for (gaddr b = pass ? first : start; b < end; b = b_next(b)) {
            if (b_psize(b) < HDR) { /* a smashed header: no way past it */
                LOGF(LOG_MEM, "mm: zone %08X damaged at block %08X\n", z, b);
                return 0;
            }
            if (b_use(b) != USE_FREE)
                continue;
            coalesce(z, b);
            if (b_psize(b) >= psize) {
                set_rover(z, b);
                return b;
            }
        }
        if (start == first)
            break;
    }
    return 0;
}

/* Slide unlocked relocatable blocks down over free space. Returns the
 * largest free block afterwards. */
static uint32_t compact(gaddr z)
{
    set_rover(z, 0); /* blocks move */
    gaddr from = free_floor(z); /* nothing below moves */
    low_hint_forget(z);
    heap_gen++;
    gaddr lim = z_lim(z);
    gaddr dst = 0, first_free = 0; /* start of the free run being filled, or 0 */
    uint32_t largest = 0;
    bool whole = true;
    for (gaddr b = from; b < lim;) {
        uint32_t ps = b_psize(b);
        unsigned use = b_use(b);
        if (ps < HDR) { /* a damaged header: no way past it */
            LOGF(LOG_MEM, "mm: zone %08X damaged at block %08X\n", z, b);
            dst = 0;
            whole = false;
            break;
        }
        if (use == USE_FREE) {
            if (!first_free)
                first_free = b;
            if (!dst)
                dst = b;
            b += ps;
            continue;
        }
        if (dst && use == USE_REL && !(blk_state(z, b) & ST_LOCK)) {
            LOGF(LOG_MEM, "mm: compacting moved handle %08X from %08X to %08X\n", z + b_loc(b), b + HDR, dst + HDR);
            g_mm_own++;
            gmemcpy(dst, b, ps);
            g_mm_own--;
            watch_block(dst);
            mp_point(z + b_loc(dst), dst + HDR); /* update the master pointer */
            dst += ps;
            gaddr next = b + ps;
            if (next > dst) /* mark the gap free so the walk stays valid */
                b_set(z, dst, USE_FREE, 0, 0, next - dst, 0);
            b = next;
            continue;
        }
        if (dst) {
            uint32_t gap = b - dst;
            if (gap) {
                b_set(z, dst, USE_FREE, 0, 0, gap, 0);
                if (gap > largest)
                    largest = gap;
            }
            dst = 0;
        }
        b += ps;
    }
    if (dst && lim > dst) {
        b_set(z, dst, USE_FREE, 0, 0, lim - dst, 0);
        if (lim - dst > largest)
            largest = lim - dst;
    }
    /* Still none free below the first free block it came to. */
    if (whole)
        low_hint_set(z, first_free ? first_free : lim);
    return largest;
}

/* Purge unlocked purgeable blocks. */
static void purge(gaddr z)
{
    gaddr lim = z_lim(z);
    for (gaddr b = z_first(z); b < lim; b = b_next(b)) {
        if (b_use(b) == USE_REL && (blk_state(z, b) & (ST_PURGE | ST_LOCK)) == ST_PURGE) {
            gaddr h = z + b_loc(b);
            g_mm_own++;
            wr32(h, 0);
            g_mm_own--;
            b_free(z, b);
            LOGF(LOG_MEM, "mm: purged handle %08X\n", h);
        }
    }
}

/* Whether compacting and purging could leave a free block of psize bytes
 * (physical) in the zone as it is, without growing it. */
static bool purge_makes_room(gaddr z, uint32_t psize)
{
    uint32_t run = 0;
    gaddr lim = z_lim(z);
    for (gaddr b = z_first(z); b < lim; b = b_next(b)) {
        unsigned use = b_use(b);
        uint8_t st = blk_state(z, b);
        if (use == USE_FREE || (use == USE_REL && !(st & ST_LOCK))) {
            if (use == USE_FREE || (st & ST_PURGE))
                run += b_psize(b);
            if (run >= psize)
                return true;
        } else {
            run = 0;
        }
    }
    return false;
}

/* The zone's grow-zone function, FUNCTION (cbNeeded: Size): LONGINT,
 * called when compacting and purging leave too little room, for as long as
 * it says it freed something (System 7.1's Finder unloads code segments
 * from its code zone so).  Not again while one runs. */
static bool call_gz_proc(gaddr z, uint32_t psize)
{
    static bool in_gz;
    gaddr proc = Zone_gzProc(z);
    if (!proc || in_gz || !g_cpu)
        return false;
    in_gz = true;
    gaddr saved = rd32(LM_TheZone);
    wr32(LM_TheZone, z);
    wr32(LM_GZRootHnd, 0);
    wr32(LM_GZMoveHnd, 0);
    gaddr sp0 = g_cpu->a[7];
    cpu_push32(g_cpu, 0);
    cpu_push32(g_cpu, psize);
    guest_call(proc);
    uint32_t freed = guest_result(sp0, 4);
    wr32(LM_TheZone, saved);
    in_gz = false;
    return freed != 0;
}

/* Find (making room if needed) a free block of at least psize bytes: the
 * lowest one for a nonrelocatable block, else the next from the rover. */
static gaddr make_room_for(gaddr z, uint32_t psize, bool low)
{
    gaddr (*find)(gaddr, uint32_t) = low ? find_lowest : find_free;
    gaddr b = find(z, psize);
    if (b)
        return b;
    compact(z);
    if ((b = find(z, psize)))
        return b;
    /* Purging that could not make the room would only throw away what the
     * program has loaded: the zone grows first then.  (Graphing Calculator
     * fills in its purgeable 'CDEF' stubs once, after loading them; making
     * a GWorld bigger than all its purgeable blocks emptied them, and its
     * next control's definition was a JMP to nil.) */
    if (!purge_makes_room(z, psize) && grow_zone(z, psize)) {
        compact(z);
        if ((b = find(z, psize)))
            return b;
    }
    purge(z);
    compact(z);
    if ((b = find(z, psize)))
        return b;
    if (grow_zone(z, psize)) {
        compact(z);
        return find(z, psize);
    }
    for (int tries = 0; tries < 64 && call_gz_proc(z, psize); tries++) {
        purge(z);
        compact(z);
        if ((b = find(z, psize)))
            return b;
    }
    return 0;
}

static gaddr make_room(gaddr z, uint32_t psize) { return make_room_for(z, psize, false); }

/* Where a block of ps bytes holding logical bytes is to be split when its
 * size correction would be more than a header holds (a 24-bit header's
 * four bits): with its grace area when what is left makes a block, else
 * with as much of it as leaves one; ps when it can't be split. */
static uint32_t split_at(uint32_t ps, uint32_t logical)
{
    uint32_t keep = phys_for(logical);
    if (keep && ps >= keep && ps - keep >= MIN_BLOCK)
        return keep;
    keep = ps >= MIN_BLOCK ? (ps - MIN_BLOCK) & ~(GRAIN - 1) : 0;
    return keep >= phys_bare(logical, 0) ? keep : ps;
}

/* Claim the front of free block b for a block of psize bytes. */
static void carve(gaddr z, gaddr b, uint32_t psize, unsigned use, uint8_t state, uint32_t logical, uint32_t loc)
{
    uint32_t have = b_psize(b);
    if (have - psize >= MIN_BLOCK) {
        b_set(z, b + psize, USE_FREE, 0, 0, have - psize, 0);
    } else {
        psize = have;
    }
    uint32_t sizec = psize - HDR - logical;
    if (sizec > MAX_SIZEC) { /* oversized tail: split it off after all */
        uint32_t keep = split_at(psize, logical);
        if (keep < psize) {
            b_set(z, b + keep, USE_FREE, 0, 0, psize - keep, 0);
            psize = keep;
            sizec = psize - HDR - logical;
        }
    }
    b_set(z, b, use, state, (uint8_t)sizec, psize, loc);
    zone_free_add(z, -(int64_t)psize);
}

static gaddr alloc_master(gaddr z)
{
    gaddr mp = Zone_hFstFree(z);
    if (!mp) {
        unsigned n = Zone_moreMast(z);
        if (!n)
            n = 32;
        gaddr p = mm_new_ptr_in(z, n * 4, true);
        if (!p)
            return 0;
        link_masters(z, p, n);
        mp = Zone_hFstFree(z);
    }
    g_mm_own++;
    Zone_set_hFstFree(z, rd32(mp));
    wr32(mp, 0);
    g_mm_own--;
    return mp;
}

static void free_master(gaddr z, gaddr mp)
{
    g_mm_own++;
    wr32(mp, Zone_hFstFree(z));
    Zone_set_hFstFree(z, mp);
    g_mm_own--;
}

static gaddr new_ptr_in(gaddr z, uint32_t size, bool clear, bool low)
{
    uint32_t ps = phys_for(size);
    gaddr b = ps ? make_room_for(z, ps, low) : 0;
    if (!b) {
        set_mem_err(memFullErr);
        return 0;
    }
    carve(z, b, ps, USE_NREL, 0, size, z);
    if (clear)
        gmemset(b_data(b), 0, size);
    set_mem_err(noErr);
    alloctrace_alloc(b_data(b), size, 'P');
    return b_data(b);
}

gaddr mm_new_ptr_in(gaddr z, uint32_t size, bool clear) { return new_ptr_in(z, size, clear, true); }

/* A block for malloc and its kin in the PowerPC C library, from the rover
 * rather than as low as it goes.  Apple's StdCLib took its blocks from a
 * pool of its own, not each from the Memory Manager, so a block a program
 * had just freed was not the next one handed out; as the lowest free
 * block it was at once, and GrafEq 2.03's PowerPC Paste read a 168-byte
 * block it had freed at Copy, a malloc's since. */
gaddr mm_new_ptr_pool(int32_t size, bool clear)
{
    if (size < 0) {
        set_mem_err(memFullErr);
        return 0;
    }
    return new_ptr_in(cur_zone(), (uint32_t)size, clear, false);
}

/* Allocate a relocatable block for master pointer mp. */
static gaddr alloc_rel(gaddr z, gaddr mp, uint32_t size, bool clear)
{
    uint32_t ps = phys_for(size);
    gaddr b = ps ? make_room(z, ps) : 0;
    if (!b)
        return 0;
    carve(z, b, ps, USE_REL, 0, size, mp - z);
    if (clear)
        gmemset(b_data(b), 0, size);
    mp_point(mp, b_data(b));
    return b;
}

gaddr mm_new_handle_in(gaddr z, uint32_t size, bool clear)
{
    gaddr mp = alloc_master(z);
    if (!mp) {
        set_mem_err(memFullErr);
        return 0;
    }
    if (!alloc_rel(z, mp, size, clear)) {
        free_master(z, mp);
        set_mem_err(memFullErr);
        return 0;
    }
    set_mem_err(noErr);
    alloctrace_alloc(mp, size, 'H');
    return mp;
}

/* ---------------------------------------------------------------------- */
/* The scratch zone */

/* Blocks Blue Box takes for itself inside a Toolbox call and disposes of
 * before the call returns (a picture's decoded image, a rectangle handed
 * to a definition procedure, a menu item's text being measured) come from
 * a zone of its own, inside a block of the system heap, rather than from
 * the program's.  The ROM's code kept such buffers on its stack, so they
 * never appeared in the program's heap; taken from the program's zone, as
 * low as its own pointers go, they landed at once on blocks it had just
 * disposed of and still read (mrc2M's Apple event handlers' routine
 * descriptors, Font List's handles; NetHack, Infini-D, Word Translator,
 * GrafEq, CD Remote Buddy and 3-D Cannon too).  It is an ordinary zone:
 * its blocks are disposed of as any are (DisposePtr, DisposeHandle), in
 * any order, by nested calls and the Thread Manager's threads alike.  It
 * is made when first wanted, not as the machine boots: a machine booted to
 * resume a snapshot of a build that had none leaves it unset, and the
 * snapshot's system heap then gets one.  A block too big for it, or one
 * it has no room left for, comes from the system heap, and failing that
 * from the current zone, as low as it goes. */
enum { SCRATCH_SIZE = 128 * 1024, SCRATCH_MOST = SCRATCH_SIZE / 4 };

/* The scratch zone, or 0 when there is none or it was written over (given
 * up then: its blocks stay where they are, inside the system heap's). */
static gaddr scratch_ok(void)
{
    if (scratch_zone && Zone_bkLim(scratch_zone) != scratch_lim) {
        log_printf("mm: Blue Box's scratch zone at %08X was written over; it is no longer used\n", scratch_zone);
        scratch_zone = 0;
    }
    return scratch_zone;
}

static gaddr scratch(void)
{
    gaddr sys = sys_zone();
    if (!scratch_zone && !scratch_lim && sys) {
        for (uint32_t size = SCRATCH_SIZE; size >= SCRATCH_SIZE / 4 && !scratch_zone; size /= 2) {
            gaddr p = mm_new_ptr_in(sys, size, false);
            if (p) {
                mm_init_zone(p, p + size, 16);
                scratch_zone = p;
                scratch_lim = Zone_bkLim(p);
                LOGF(LOG_MEM, "mm: the scratch zone is %08X..%08X\n", p, p + size);
            }
        }
        if (!scratch_zone)
            scratch_lim = 1;
    }
    return scratch_ok();
}

gaddr mm_scratch_ptr(int32_t size, bool clear)
{
    if (size < 0) {
        set_mem_err(memFullErr);
        return 0;
    }
    gaddr z = (uint32_t)size <= SCRATCH_MOST ? scratch() : 0, p = z ? mm_new_ptr_in(z, (uint32_t)size, clear) : 0;
    if (!p && sys_zone()) {
        if (z)
            LOGF(LOG_MEM, "mm: the scratch zone has no room for %d bytes: from the system heap\n", size);
        p = mm_new_ptr_in(sys_zone(), (uint32_t)size, clear);
    }
    if (!p) {
        LOGF(LOG_MEM, "mm: no room for %d scratch bytes in the system heap: from the current zone\n", size);
        p = mm_new_ptr_in(cur_zone(), (uint32_t)size, clear);
    }
    return p;
}

gaddr mm_scratch_handle(int32_t size, bool clear)
{
    if (size < 0) {
        set_mem_err(memFullErr);
        return 0;
    }
    gaddr z = (uint32_t)size <= SCRATCH_MOST ? scratch() : 0, h = z ? mm_new_handle_in(z, (uint32_t)size, clear) : 0;
    if (!h && sys_zone()) {
        if (z)
            LOGF(LOG_MEM, "mm: the scratch zone has no room for a %d-byte handle: from the system heap\n", size);
        h = mm_new_handle_in(sys_zone(), (uint32_t)size, clear);
    }
    if (!h) {
        LOGF(LOG_MEM, "mm: no room for a %d-byte scratch handle in the system heap: from the current zone\n", size);
        h = mm_new_handle_in(cur_zone(), (uint32_t)size, clear);
    }
    return h;
}

gaddr mm_scratch_zone(void) { return scratch_ok(); }

/* ---------------------------------------------------------------------- */
/* Pointers */

gaddr tb_NewPtr(int32_t size, bool sys_p, bool clear_p)
{
    if (size < 0) {
        set_mem_err(memFullErr);
        return 0;
    }
    if (sys_p && sharedheap_for_program_trap(0x1E)) /* the program's NewPtrSys, in a run sharing its system heap */
        return sharedheap_new_ptr((uint32_t)size, clear_p);
    gaddr p = mm_new_ptr_in(pick_zone(sys_p), (uint32_t)size, clear_p);
    LOGF(LOG_MEM, "NewPtr(%d) -> %08X\n", size, p);
    return p;
}

void tb_DisposePtr(gaddr p)
{
    LOGF(LOG_MEM, "DisposePtr(%08X)\n", p);
    p = mem_strip(p);
    if (!p) {
        set_mem_err(noErr);
        return;
    }
    gaddr b = p - HDR;
    if (b_use(b) != USE_NREL) {
        set_mem_err(memWZErr);
        return;
    }
    bool shared = sharedheap_contains(p);
    if (shared) /* another run may be changing the shared zone */
        sharedheap_lock();
    forget_subzones(b, b + b_psize(b));
    check_tail(b, "as it was disposed of");
    b_free(b_loc(b), b);
    if (shared)
        sharedheap_unlock();
    alloctrace_free(p);
    set_mem_err(noErr);
}

int32_t tb_GetPtrSize(gaddr p)
{
    p = mem_strip(p);
    gaddr b = p - HDR;
    if (!p || b_use(b) != USE_NREL) {
        set_mem_err(memWZErr);
        return memWZErr;
    }
    set_mem_err(noErr);
    return (int32_t)b_lsize(b);
}

/* Resize block b in place if the following free space allows. */
static bool resize_in_place(gaddr z, gaddr b, uint32_t newsize)
{
    uint32_t ps = b_psize(b), was = ps;
    /* the grace area's fill, where the block grows over it */
    uint32_t was_len = b_lsize(b), was_fill = !g_mem_24bit && rd8(b + 2) == GRACE_MARK ? b_sizec(b) : 0;
    uint32_t need = phys_for(newsize);
    if (!need)
        return false;
    if (need > ps) {
        gaddr n = b + ps;
        if (n >= z_lim(z) || b_use(n) != USE_FREE)
            return false;
        coalesce(z, n);
        if (ps + b_psize(n) < need)
            return false;
        uint32_t total = ps + b_psize(n);
        b_set_psize(z, b, total);
        rover_merged(z, b, total);
        ps = total;
    }
    /* Shrink to fit, returning any tail of MIN_BLOCK or more. */
    if (ps - need >= MIN_BLOCK) {
        b_set(z, b + need, USE_FREE, 0, 0, ps - need, 0);
        coalesce(z, b + need);
        ps = need;
        b_set_psize(z, b, ps);
    }
    if (ps - HDR - newsize > MAX_SIZEC) { /* a tail too long to say: split where it can be */
        uint32_t keep = split_at(ps, newsize);
        if (keep < ps) {
            b_set(z, b + keep, USE_FREE, 0, 0, ps - keep, 0);
            coalesce(z, b + keep);
            ps = keep;
            b_set_psize(z, b, ps);
        }
    }
    zone_free_add(z, (int64_t)was - ps);
    uint32_t sizec = ps - HDR - newsize;
    if (sizec > MAX_SIZEC)
        return false;
    b_set_sizec(b, (uint8_t)sizec);
    /* ...reads as zeros, as a fresh heap's slack mostly did, not as 0xA5
     * (IPNetMonitor grows a preference over it and shows what it finds
     * there as a byte count and a date) */
    if (newsize > was_len && was_fill) {
        g_mm_own++;
        gmemset(b + HDR + was_len, 0, newsize - was_len < was_fill ? newsize - was_len : was_fill);
        g_mm_own--;
    }
    return true;
}

/* A free block of at least psize bytes outside [from, to). */
static gaddr find_free_outside(gaddr z, uint32_t psize, gaddr from, gaddr to)
{
    gaddr lim = z_lim(z);
    for (gaddr f = z_first(z); f < lim; f = b_next(f)) {
        if (b_psize(f) < HDR)
            return 0;
        if (b_use(f) != USE_FREE || (f >= from && f < to))
            continue;
        coalesce(z, f);
        if (b_psize(f) >= psize)
            return f;
    }
    return 0;
}

/* Room for block b to grow in place to need bytes: the unlocked
 * relocatable blocks after it moved elsewhere in the zone, as the Memory
 * Manager moved them for a locked handle or a pointer that grew (Sirtet
 * Info locks its TextEdit text, deletes it and inserts the next page). */
static bool clear_after(gaddr z, gaddr b, uint32_t need)
{
    gaddr lim = z_lim(z), end = b + need;
    if (!need || end < b)
        return false;
    if (end > lim && !(grow_zone(z, end - lim) && end <= (lim = z_lim(z))))
        return false;
    for (gaddr n = b + b_psize(b); n < end; n = b_next(n)) {
        if (n >= lim || b_psize(n) < HDR)
            return false;
        if (b_use(n) != USE_FREE && (b_use(n) != USE_REL || (blk_state(z, n) & ST_LOCK)))
            return false; /* a pointer or a locked handle in the way */
    }
    for (gaddr n = b + b_psize(b); n < end;) {
        uint32_t ps = b_psize(n);
        if (b_use(n) == USE_REL) {
            gaddr f = find_free_outside(z, ps, b, end);
            if (!f && grow_zone(z, ps)) /* the application zone grows past the end */
                f = find_free_outside(z, ps, b, end);
            if (!f)
                return false; /* what moved stays moved: the heap is whole */
            carve(z, f, ps, USE_REL, blk_state(z, n), b_lsize(n), b_loc(n));
            gmemcpy(b_data(f), b_data(n), b_lsize(n));
            mp_point(z + b_loc(n), b_data(f)); /* the master pointer follows */
            b_free(z, n);
        }
        n += ps;
    }
    return true;
}

static void set_ptr_size(gaddr p, int32_t newsize);

void tb_SetPtrSize(gaddr p, int32_t newsize)
{
    bool shared = sharedheap_contains(mem_strip(p));
    if (shared) /* another run may be changing the shared zone */
        sharedheap_lock();
    set_ptr_size(p, newsize);
    if (shared)
        sharedheap_unlock();
}

static void set_ptr_size(gaddr p, int32_t newsize)
{
    LOGF(LOG_MEM, "SetPtrSize(%08X, %d)\n", p, newsize);
    p = mem_strip(p);
    gaddr b = p - HDR;
    if (!p || b_use(b) != USE_NREL || newsize < 0) {
        set_mem_err(newsize < 0 ? memFullErr : memWZErr);
        return;
    }
    gaddr z = b_loc(b);
    check_tail(b, "as it was resized");
    if (!resize_in_place(z, b, (uint32_t)newsize) &&
        !(clear_after(z, b, phys_for((uint32_t)newsize)) && resize_in_place(z, b, (uint32_t)newsize))) {
        set_mem_err(memFullErr);
        return;
    }
    set_mem_err(noErr);
}

gaddr tb_PtrZone(gaddr p)
{
    p = mem_strip(p);
    gaddr b = p - HDR;
    if (!p || b_use(b) != USE_NREL) {
        set_mem_err(memWZErr);
        return 0;
    }
    set_mem_err(noErr);
    return b_loc(b);
}

/* CarbonLib's checks: a pointer is the start of a nonrelocatable block of
 * a zone, a handle a master pointer whose block points back to it (or an
 * empty one in a zone), and the heaps are intact. */
bool mm_pointer_valid(gaddr p)
{
    p = mem_strip(p);
    if (!p || p < HDR)
        return false;
    gaddr b = p - HDR, z = zone_of(b);
    return z && b_use(b) == USE_NREL && b_loc(b) == z && b_psize(b) >= HDR;
}

bool mm_handle_valid(gaddr h)
{
    gaddr z = h ? zone_of(h) : 0;
    if (!z)
        return false;
    gaddr p = mp_ptr(h);
    if (!p)
        return true; /* empty or purged */
    if (p < HDR)
        return false;
    gaddr b = p - HDR, bz = zone_of(b);
    return bz && b_use(b) == USE_REL && bz + b_loc(b) == mem_strip(h);
}

bool mm_heap_valid(void)
{
    gaddr cur = cur_zone(), sys = sys_zone();
    return (!cur || mm_check_zone(cur)) && (!sys || sys == cur || mm_check_zone(sys));
}

/* ---------------------------------------------------------------------- */
/* Handles */

gaddr tb_NewHandle(int32_t size, bool sys_p, bool clear_p)
{
    if (size < 0) {
        set_mem_err(memFullErr);
        return 0;
    }
    if (sys_p && sharedheap_for_program_trap(0x22)) /* the program's NewHandleSys, likewise */
        return sharedheap_new_handle((uint32_t)size, clear_p);
    gaddr h = mm_new_handle_in(pick_zone(sys_p), (uint32_t)size, clear_p);
    LOGF(LOG_MEM, "NewHandle(%d) -> %08X (at %08X)\n", size, h, h ? mp_ptr(h) : 0);
    return h;
}

/* A call on a handle in the shared system heap holds its lock while it
 * looks at or changes the zone (sharedheap.c): another run may be
 * compacting it. */
static bool shared_begin(gaddr h)
{
    bool shared = h && sharedheap_contains(mem_strip(h));
    if (shared)
        sharedheap_lock();
    return shared;
}

static void shared_end(bool shared)
{
    if (shared)
        sharedheap_unlock();
}

gaddr tb_NewEmptyHandle(bool sys_p)
{
    gaddr mp = alloc_master(pick_zone(sys_p));
    set_mem_err(mp ? noErr : memFullErr);
    alloctrace_alloc(mp, 0, 'E');
    return mp;
}

static void dispose_handle(gaddr h)
{
    if (!h) {
        set_mem_err(nilHandleErr);
        return;
    }
    LOGF(LOG_MEM, "DisposeHandle(%08X)\n", h);
    h = mem_strip(h);
    gaddr p = mp_ptr(h);
    gaddr z = 0;
    if (p) {
        gaddr b = p - HDR;
        if (!rel_block(b)) {
            set_mem_err(memWZErr); /* disposed already, or no handle */
            return;
        }
        z = zone_of(b);
        forget_subzones(b, b + b_psize(b));
        check_tail(b, "as it was disposed of");
        b_free(z, b);
    }
    if (!z)
        z = zone_of(h);
    if (z)
        free_master(z, h);
    alloctrace_free(h);
    set_mem_err(noErr);
}

void tb_DisposeHandle(gaddr h)
{
    /* A resource map handle still open: close the file, so the resource
     * chain stays whole rather than pointing at the freed block (rsrcmgr.c). */
    if (rm_close_if_map_handle(h)) {
        set_mem_err(noErr);
        return;
    }
    bool shared = shared_begin(h);
    dispose_handle(h);
    shared_end(shared);
}

static int32_t get_handle_size(gaddr h)
{
    int16_t err;
    gaddr b = handle_block(h, &err);
    if (!b) {
        /* Empty (purged) handles report nilHandleErr, as on System 7.1. */
        set_mem_err(err);
        return err;
    }
    set_mem_err(noErr);
    return (int32_t)b_lsize(b);
}

int32_t tb_GetHandleSize(gaddr h)
{
    bool shared = shared_begin(h);
    int32_t n = get_handle_size(h);
    shared_end(shared);
    return n;
}

static void set_handle_size(gaddr h, int32_t newsize)
{
    int16_t err;
    gaddr b = handle_block(h, &err);
    if (!b || newsize < 0) {
        set_mem_err(b ? memFullErr : err);
        return;
    }
    gaddr z = zone_of(b);
    check_tail(b, "as it was resized");
    if (resize_in_place(z, b, (uint32_t)newsize)) {
        set_mem_err(noErr);
        return;
    }
    if (h_state(h, b) & ST_LOCK) {
        bool grew = clear_after(z, b, phys_for((uint32_t)newsize)) && resize_in_place(z, b, (uint32_t)newsize);
        if (!grew)
            LOGF(LOG_MEM, "SetHandleSize(%08X, %d): locked, no room after it\n", h, newsize);
        set_mem_err(grew ? noErr : memFullErr);
        return;
    }
    /* Move the block: lock it while room is made so it stays put, then copy. */
    h = mem_strip(h);
    uint8_t state = h_state(h, b);
    uint32_t old = b_lsize(b);
    h_set_state(h, b, state | ST_LOCK);
    uint32_t ps = phys_for((uint32_t)newsize);
    gaddr nb = ps ? make_room(z, ps) : 0;
    b = mp_ptr(h) - HDR;
    if (!nb) {
        h_set_state(h, b, state);
        set_mem_err(memFullErr);
        return;
    }
    LOGF(LOG_MEM, "SetHandleSize(%08X, %d) moved it from %08X to %08X\n", h, newsize, b + HDR, nb + HDR);
    carve(z, nb, ps, USE_REL, state & (ST_LOCK | ST_PURGE | ST_RSRC), (uint32_t)newsize, h - z);
    gmemcpy(b_data(nb), b_data(b), old < (uint32_t)newsize ? old : (uint32_t)newsize);
    b_free(z, b);
    mp_point(h, b_data(nb));
    if (g_mem_24bit) {
        g_mm_own++;
        wr8(h, state); /* the flags as they were, unlocked again */
        g_mm_own--;
    }
    set_mem_err(noErr);
}

void tb_SetHandleSize(gaddr h, int32_t newsize)
{
    bool shared = shared_begin(h);
    set_handle_size(h, newsize);
    shared_end(shared);
}

gaddr tb_HandleZone(gaddr h)
{
    if (!h) {
        set_mem_err(nilHandleErr);
        return 0;
    }
    gaddr p = mp_ptr(mem_strip(h));
    gaddr z = zone_of(p ? p : h);
    set_mem_err(z ? noErr : memWZErr);
    return z;
}

gaddr tb_RecoverHandle(gaddr p, bool sys_p)
{
    p = mem_strip(p);
    gaddr b = p - HDR;
    if (!p || b_use(b) != USE_REL) {
        set_mem_err(memWZErr);
        return 0;
    }
    gaddr z = zone_of(b);
    if (!z)
        z = pick_zone(sys_p);
    set_mem_err(noErr);
    return z + b_loc(b);
}

static void reallocate_handle(gaddr h, int32_t size)
{
    if (!h || size < 0) {
        set_mem_err(h ? memFullErr : nilHandleErr);
        return;
    }
    h = mem_strip(h);
    gaddr p = mp_ptr(h);
    gaddr z = zone_of(p ? p : h);
    if (!z)
        z = cur_zone();
    uint8_t state = 0;
    if (p) {
        gaddr b = p - HDR;
        if (h_state(h, b) & ST_LOCK) {
            set_mem_err(memLockedErr);
            return;
        }
        state = h_state(h, b) & ST_RSRC;
        b_free(z, b);
        g_mm_own++;
        wr32(h, 0);
        g_mm_own--;
    }
    gaddr b = alloc_rel(z, h, (uint32_t)size, false);
    if (!b) {
        set_mem_err(memFullErr);
        return;
    }
    h_set_state(h, b, state);
    set_mem_err(noErr);
}

void tb_ReallocateHandle(gaddr h, int32_t size)
{
    bool shared = shared_begin(h);
    reallocate_handle(h, size);
    shared_end(shared);
}

static void empty_handle(gaddr h)
{
    int16_t err;
    gaddr b = handle_block(h, &err);
    if (!b) {
        set_mem_err(h && mp_ptr(mem_strip(h)) == 0 ? noErr : err);
        return;
    }
    if (h_state(h, b) & ST_LOCK) {
        set_mem_err(memPurErr);
        return;
    }
    b_free(zone_of(b), b);
    g_mm_own++;
    wr32(mem_strip(h), 0);
    g_mm_own--;
    set_mem_err(noErr);
}

void tb_EmptyHandle(gaddr h)
{
    bool shared = shared_begin(h);
    empty_handle(h);
    shared_end(shared);
}

/* Is master pointer mp one of zone z's free (disposed) ones? */
static bool mp_free_listed(gaddr z, gaddr mp)
{
    mp = mem_strip(mp);
    unsigned n = 0;
    for (gaddr m = Zone_hFstFree(z); m && in_zone(z, m) && n++ < 1000000; m = mem_strip(rd32(m)))
        if (mem_strip(m) == mp)
            return true;
    return false;
}

static void set_state_bits_in(gaddr h, uint8_t set, uint8_t clear)
{
    int16_t err;
    gaddr b = handle_block(h, &err);
    if (!b && g_mem_24bit && err == memWZErr && mp_ptr(mem_strip(h))) {
        /* In 24-bit mode the lock, purge and resource flags live in the high
         * byte of the master pointer, not in the block's header, so HLock,
         * HUnlock and the rest only flip a bit there and succeed for any
         * live handle, as the ROM did -- they never read the block.  A
         * program may have overwritten the block's own header: the Mac XL
         * Migration Tools (LisaCalc to SYLK, LisaWrite to MicroSoft Word)
         * read a p-code segment in over a locked handle's block and then
         * unlock it, which leaves the block unrecognisable but must still
         * clear the lock bit (a stale memWZErr in D0 there sent the p-code
         * loader's segment base below the heap).  A disposed handle whose
         * master pointer is now a free-list link is left alone, flags and
         * all, so the free list is not damaged (Pararena unlocks a handle it
         * has disposed): only the flag calls on a handle that is not free. */
        gaddr z = zone_of(mem_strip(h));
        if (!z || !mp_free_listed(z, h)) {
            h_set_state(h, 0, (uint8_t)((h_state(h, 0) | set) & ~clear));
            set_mem_err(noErr);
            return;
        }
    }
    if (!b) {
        set_mem_err(err);
        return;
    }
    h_set_state(h, b, (uint8_t)((h_state(h, b) | set) & ~clear));
    set_mem_err(noErr);
}

static void set_state_bits(gaddr h, uint8_t set, uint8_t clear)
{
    bool shared = shared_begin(h);
    set_state_bits_in(h, set, clear);
    shared_end(shared);
}

void tb_HLock(gaddr h) { set_state_bits(h, ST_LOCK, 0); }
void tb_HUnlock(gaddr h) { set_state_bits(h, 0, ST_LOCK); }
void tb_HPurge(gaddr h) { set_state_bits(h, ST_PURGE, 0); }
void tb_HNoPurge(gaddr h) { set_state_bits(h, 0, ST_PURGE); }
void tb_HSetRBit(gaddr h) { set_state_bits(h, ST_RSRC, 0); }
void tb_HClrRBit(gaddr h) { set_state_bits(h, 0, ST_RSRC); }
/* Move handle h's block up to the top of the run of free space and
 * unlocked relocatable blocks it is in (to just below the next pointer or
 * locked block, or the zone's end), sliding those relocatable blocks down
 * under it, as MoveHHi did; or with high false down to the bottom of the
 * run, sliding them up over it, as MoveHLow.  A program moves a handle it
 * will keep locked out of the way so (SpaceCURVS's Forth dictionary,
 * locked low in the heap, grows over where its terminal buffer was
 * made). */
int16_t mm_move_handle(gaddr h, bool high)
{
    int16_t err;
    gaddr b = handle_block(h, &err);
    if (!b)
        return err;
    if (h_state(h, b) & ST_LOCK)
        return memLockedErr;
    gaddr z = zone_of(b), lim = z_lim(z);
    uint32_t ps = b_psize(b);
    /* The run around b: lo its first block, hi the end of its last. */
    gaddr lo = z_first(z), hi = lim, q;
    for (q = z_first(z); q < lim; q = b_next(q)) {
        if (b_psize(q) < HDR)
            return noErr; /* a damaged zone: leave it as it is */
        bool fixed = b_use(q) == USE_NREL || (b_use(q) == USE_REL && (blk_state(z, q) & ST_LOCK));
        if (q > b && fixed) {
            hi = q;
            break;
        }
        if (q < b && fixed)
            lo = b_next(q);
    }
    /* The relocatable blocks to slide and the free space there is. */
    gaddr from = high ? b + ps : lo, to = high ? hi : b;
    uint32_t moving = 0, nmoving = 0;
    for (q = from; q < to; q = b_next(q))
        if (b_use(q) == USE_REL) {
            moving += b_psize(q);
            nmoving++;
        }
    uint32_t gap = (to - from) - moving;
    uint32_t sizec = b_sizec(b);
    if (!gap || (gap < MIN_BLOCK && sizec + gap > MAX_SIZEC))
        return noErr; /* already there, or nowhere to put a sliver of space */
    uint8_t *blk = bb_malloc(ps, BB_BYTES);
    gaddr *list = high ? 0 : bb_malloc((nmoving ? nmoving : 1) * sizeof *list, BB_BYTES);
    if (!blk || (!high && !list)) {
        bb_free(blk);
        bb_free(list);
        return noErr;
    }
    memcpy(blk, g_mem + b, ps);
    g_mm_own++;
    set_rover(z, 0); /* blocks move */
    low_hint_forget(z);
    heap_gen++;
    gaddr nb;
    if (high) {
        gaddr dst = b;
        for (q = from; q < to;) {
            uint32_t qs = b_psize(q);
            if (b_use(q) == USE_REL) {
                gmemcpy(dst, q, qs);
                watch_block(dst);
                mp_point(z + b_loc(dst), dst + HDR);
                dst += qs;
            }
            q += qs;
        }
        nb = gap < MIN_BLOCK ? dst : dst + gap;
        if (gap >= MIN_BLOCK)
            b_set(z, dst, USE_FREE, 0, 0, gap, 0);
    } else {
        uint32_t n = 0;
        for (q = from; q < to; q = b_next(q))
            if (b_use(q) == USE_REL)
                list[n++] = q;
        gaddr dst = b + ps;
        while (n--) {
            uint32_t qs = b_psize(list[n]);
            dst -= qs;
            gmemcpy(dst, list[n], qs);
            watch_block(dst);
            mp_point(z + b_loc(dst), dst + HDR);
        }
        nb = lo;
        if (gap >= MIN_BLOCK)
            b_set(z, lo + ps, USE_FREE, 0, 0, gap, 0);
    }
    bb_free(list);
    if (g_code_map)
        mem_code_range(nb, ps);
    memcpy(g_mem + nb, blk, ps);
    g_mm_own--;
    bb_free(blk);
    watch_block(nb);
    if (gap < MIN_BLOCK) { /* the sliver goes with the block */
        b_set_psize(z, nb, ps + gap);
        b_set_sizec(nb, (uint8_t)(sizec + gap));
        zone_free_add(z, -(int64_t)gap);
    }
    mp_point(mem_strip(h), nb + HDR);
    return noErr;
}

/* A loaded segment stays where it is: its jump table entries point into
 * it.  The Segment Loader had moved it high as it loaded it, so a
 * program's own MoveHHi on it found it there and did nothing; NetHack
 * 3.0j's runtime calls MoveHHi on each segment it has just loaded, from
 * glue in that very segment, and the segment moved away under its jump
 * table entries and the code running in it.  (Loading segments high
 * here instead leaves them in the middle of a zone that grows as it is
 * needed, and a big pointer no longer fits: MPj Astro's printing.) */
static void move_h_hi(gaddr h)
{
    int16_t err;
    gaddr b = handle_block(h, &err);
    if (b && seg_loaded_at(b_data(b), b_psize(b) - HDR)) {
        set_mem_err(noErr);
        return;
    }
    set_mem_err(mm_move_handle(h, true));
}

void tb_MoveHHi(gaddr h)
{
    bool shared = shared_begin(h);
    move_h_hi(h);
    shared_end(shared);
}

static int8_t h_get_state(gaddr h)
{
    int16_t err;
    gaddr b = handle_block(h, &err);
    if (!b) {
        set_mem_err(err);
        return 0;
    }
    set_mem_err(noErr);
    return (int8_t)h_state(h, b);
}

int8_t tb_HGetState(gaddr h)
{
    bool shared = shared_begin(h);
    int8_t st = h_get_state(h);
    shared_end(shared);
    return st;
}

static void h_set_state_of(gaddr h, int8_t flags)
{
    int16_t err;
    gaddr b = handle_block(h, &err);
    if (!b) {
        set_mem_err(err);
        return;
    }
    /* In 24-bit mode the whole byte, as it was the master pointer's top. */
    h_set_state(h, b, (uint8_t)(g_mem_24bit ? flags : flags & (ST_LOCK | ST_PURGE | ST_RSRC)));
    set_mem_err(noErr);
}

void tb_HSetState(gaddr h, int8_t flags)
{
    bool shared = shared_begin(h);
    h_set_state_of(h, flags);
    shared_end(shared);
}

/* MoreMasterPointers(count): a block of count master pointers at once. */
void tb_MoreMasterPointers(uint32_t count)
{
    gaddr z = cur_zone();
    gaddr p = count ? mm_new_ptr_in(z, count * 4, true) : 0;
    if (p)
        link_masters(z, p, count);
}

void tb_MoreMasters(void)
{
    gaddr z = cur_zone();
    tb_MoreMasterPointers(Zone_moreMast(z) ? Zone_moreMast(z) : 32);
}

/* ---------------------------------------------------------------------- */
/* Zones and free space */

gaddr tb_GetZone(void)
{
    set_mem_err(noErr);
    return cur_zone();
}

void tb_SetZone(gaddr hz)
{
    wr32(LM_TheZone, hz);
    set_mem_err(noErr);
}

void tb_SetGrowZone(gaddr newgz)
{
    Zone_set_gzProc(cur_zone(), newgz);
    set_mem_err(noErr);
}

/* A zone's free bytes, counted once by a walk of its blocks and then kept
 * as blocks are taken and given back (zone_free_add), as the Memory
 * Manager kept zcbFree: MandelZot asks FreeMem between NewPtrs and
 * NewHandles over and over, and each walked every block of the zone.
 * The count is used while the zone's own zcbFree, kept alongside it,
 * agrees (a program that writes it, or a zone made anew, has its blocks
 * counted again). */
enum { NFREE = 4 };
static struct {
    gaddr z, first, lim;
    uint32_t sum;
} free_sums[NFREE];
static unsigned free_sums_next;

static void free_sum_add(gaddr z, int64_t delta)
{
    for (unsigned i = 0; i < NFREE; i++)
        if (free_sums[i].z == z)
            free_sums[i].sum = (uint32_t)(free_sums[i].sum + delta);
}

static void free_sum_forget(gaddr z)
{
    for (unsigned i = 0; i < NFREE; i++)
        if (free_sums[i].z == z)
            free_sums[i].z = 0;
}

static uint32_t total_free(gaddr z)
{
    gaddr first = z_first(z), lim = z_lim(z);
    for (unsigned i = 0; i < NFREE; i++)
        if (free_sums[i].z == z && z && free_sums[i].first == first && free_sums[i].lim == lim &&
            (uint32_t)Zone_zcbFree(z) == free_sums[i].sum)
            return free_sums[i].sum;
    free_sum_forget(z);
    uint32_t sum = 0;
    for (gaddr b = first; b < lim; b = b_next(b))
        if (b_use(b) == USE_FREE)
            sum += b_psize(b);
    /* Kept only when zcbFree agrees, which zone_free_add then keeps so. */
    if (z && (uint32_t)Zone_zcbFree(z) == sum) {
        unsigned k = free_sums_next++ % NFREE;
        free_sums[k].z = z;
        free_sums[k].first = first;
        free_sums[k].lim = lim;
        free_sums[k].sum = sum;
    }
    return sum;
}

/* Bytes the application zone could still grow by. */
static uint32_t growth_room(gaddr z)
{
    if (z != appl_zone() || !appl_max_limit)
        return 0;
    gaddr limit = rd32(LM_ApplLimit);
    if (limit > appl_max_limit || !limit)
        limit = appl_max_limit;
    limit &= ~3u; /* blocks are whole longs, as grow_zone makes them */
    return limit > z_lim(z) + TRAILER ? (limit - TRAILER - z_lim(z)) & ~(GRAIN - 1) : 0;
}

/* Largest block obtainable by compaction (and purging, if purge is set),
 * without changing anything; includes room the zone could still grow. */
static uint32_t largest_possible(gaddr z, bool with_purge)
{
    uint32_t best = 0, run = 0;
    gaddr lim = z_lim(z);
    for (gaddr b = z_first(z); b < lim; b = b_next(b)) {
        unsigned use = b_use(b);
        uint8_t st = blk_state(z, b);
        bool movable = use == USE_FREE || (use == USE_REL && !(st & ST_LOCK));
        if (!movable) {
            if (run > best)
                best = run;
            run = 0;
            continue;
        }
        if (use == USE_FREE || (with_purge && (st & ST_PURGE)))
            run += b_psize(b);
    }
    run += growth_room(z);
    if (run > best)
        best = run;
    /* what NewPtr of that size gets: the header and grace area come off */
    uint32_t over = HDR + grace_bytes();
    return best > over ? (best - over) & ~(g_mem_24bit ? 3u : 15u) : 0;
}

/* Zero the free blocks of a zone, as a fresh heap's memory is (After
 * Dark gave each module a heap of its own; Peek-a-boo reads a field of
 * the storage it allocates without clearing as nil when sound is off). */
void mm_clear_free(gaddr z)
{
    gaddr lim = z_lim(z);
    for (gaddr b = z_first(z); b < lim; b = b_next(b))
        if (b_use(b) == USE_FREE && b_psize(b) > HDR)
            gmemset(b + HDR, 0, b_psize(b) - HDR);
}

/* What the machine has left for temporary memory (process.c): the memory
 * Gestalt reports less the system heap, the low memory under it, and what
 * the application zone has in use.  The application zone may reach far
 * past the reported memory, the rest of the arena free in it. */
uint32_t mm_machine_room(uint32_t ram)
{
    gaddr sz = sys_zone(), az = appl_zone();
    uint64_t used = sz ? z_lim(sz) : 0;
    if (az && az != sz)
        used += (uint64_t)(z_lim(az) - z_first(az)) - total_free(az);
    return used < ram ? (uint32_t)(ram - used) : 0;
}

/* The application zone as it stands (its header to its trailer) and what
 * of it is in use: a run's partition and use, told to the others
 * (process.c). */
uint32_t mm_appl_zone_extent(void)
{
    gaddr az = appl_zone();
    return az ? z_lim(az) - az : 0;
}

uint32_t mm_appl_zone_used(void)
{
    gaddr az = appl_zone();
    if (!az)
        return 0;
    uint64_t span = z_lim(az) - z_first(az), free_ = total_free(az);
    return span > free_ ? (uint32_t)(span - free_) : 0;
}

int32_t tb_FreeMem(bool sys_p)
{
    gaddr z = pick_zone(sys_p);
    set_mem_err(noErr);
    return (int32_t)cap(total_free(z) + growth_room(z));
}

int32_t tb_MaxBlock(bool sys_p)
{
    set_mem_err(noErr);
    return (int32_t)cap(largest_possible(pick_zone(sys_p), false));
}

int32_t tb_MaxMem(uint32_t *growp, bool sys_p)
{
    gaddr z = pick_zone(sys_p);
    purge(z);
    compact(z);
    *growp = 0;
    set_mem_err(noErr);
    return (int32_t)cap(largest_possible(z, false));
}

int32_t tb_CompactMem(int32_t sizeneeded, bool sys_p)
{
    gaddr z = pick_zone(sys_p);
    uint32_t largest = compact(z), over = HDR + grace_bytes();
    set_mem_err(noErr);
    return (int32_t)cap(largest > over ? (largest - over) & ~(g_mem_24bit ? 3u : 15u) : 0);
}

void tb_PurgeMem(int32_t needed, bool sys_p)
{
    gaddr z = pick_zone(sys_p);
    purge(z);
    uint32_t largest = compact(z);
    set_mem_err(phys_for((uint32_t)needed) && largest >= phys_for((uint32_t)needed) ? noErr : memFullErr);
}

/* The free space purging would leave, and the largest block in it; both
 * count the room the application zone may still grow into, as FreeMem
 * and MaxBlock do, so the total is never less than the block. */
void tb_PurgeSpace(uint32_t *totalp, uint32_t *contigp, bool sys_p)
{
    gaddr z = pick_zone(sys_p);
    uint32_t total = total_free(z) + growth_room(z);
    gaddr lim = z_lim(z);
    for (gaddr b = z_first(z); b < lim; b = b_next(b))
        if (b_use(b) == USE_REL && (blk_state(z, b) & (ST_PURGE | ST_LOCK)) == ST_PURGE)
            total += b_psize(b);
    *totalp = cap(total);
    *contigp = cap(largest_possible(z, true));
    LOGF(LOG_TRAPS, "  PurgeSpace in zone %08X: total %u, contiguous %u\n", z, *totalp, *contigp);
    set_mem_err(noErr);
}

/* ReserveMem makes room as low in the zone as it can, and the next
 * allocation goes there: programs reserve before a handle they will lock
 * for good, so it doesn't stand in the middle of the heap.  (Trilogy's
 * FileMaker runtime reserves, makes a handle, locks it and grows it by a
 * cursor at a time; made at the rover, high up between other locked
 * handles, it couldn't grow, and the runtime wrote past its end.) */
void tb_ReserveMem(int32_t needed, bool sys_p)
{
    gaddr z = pick_zone(sys_p);
    uint32_t ps = phys_for(needed < 0 ? 0 : (uint32_t)needed);
    gaddr b = ps ? make_room_for(z, ps, true) : 0;
    if (b)
        set_rover(z, b);
    set_mem_err(b ? noErr : memFullErr);
}

int32_t tb_StackSpace(void)
{
    set_mem_err(noErr);
    return g_cpu ? (int32_t)thread_stack_space() : 0; /* the running thread's, PowerPC or 68k */
}

void tb_SetApplLimit(gaddr newlimit)
{
    gaddr z = appl_zone();
    if (newlimit < z_lim(z) + TRAILER) {
        set_mem_err(memFullErr);
        return;
    }
    wr32(LM_ApplLimit, newlimit);
    set_mem_err(noErr);
}

/* MaxApplZone grows the zone to the program's partition, as the Process
 * Manager had made it, not to everything the zone could grow into: that
 * is still there on demand.  Programs size their own heaps from the zone
 * MaxApplZone leaves them (Grades and Photomatica make one of three
 * quarters of it, with a master pointer for every 256 bytes in a word:
 * from a zone of nearly 2 GB the count wrapped, NewHandle failed in the
 * new zone and they called Debugger, or with the I/O space in the zone
 * the block wasn't there and they made their heap at address 0). */
void tb_MaxApplZone(void)
{
    gaddr z = appl_zone();
    gaddr limit = rd32(LM_ApplLimit);
    if (appl_max_limit && limit > appl_max_limit)
        limit = appl_max_limit;
    bool partition = appl_heap_size && (uint64_t)z + appl_heap_size < limit;
    if (partition)
        limit = (z + appl_heap_size) & ~3u;
    if (limit > z_lim(z) + TRAILER)
        grow_zone_by(z, limit - TRAILER - z_lim(z), partition);
    set_mem_err(noErr);
}

void tb_SetApplBase(gaddr newbase) { set_mem_err(noErr); }

/* The zones' shape, for idle.c: their headers and every block's (size,
 * use, state, its master pointer's place), so that a loop making handles
 * and disposing of them is seen to leave the heaps as it found them.  0
 * if a walk goes astray. */
uint64_t mm_heap_fingerprint(void)
{
    uint64_t h = 0xCBF29CE484222325ull;
    gaddr zones[2] = { sys_zone(), appl_zone() };
    for (int i = 0; i < 2; i++) {
        gaddr z = zones[i];
        if (!z)
            continue;
        for (uint32_t k = 0; k < Zone_heapData_off; k++)
            h = (h ^ rd8(z + k)) * 0x100000001B3ull;
        gaddr lim = Zone_bkLim(z);
        unsigned n = 0;
        for (gaddr b = z_first(z); b < lim; b = b_next(b)) {
            if (++n > 1000000)
                return 0;
            for (uint32_t k = 0; k < HDR; k += 4)
                h = (h ^ rd32(b + k)) * 0x100000001B3ull;
        }
    }
    return h | 1;
}

void tb_BlockMove(gaddr src, gaddr dst, int32_t cnt, bool flush_p)
{
    if (cnt > 0) {
        gmemcpy(dst, src, (uint32_t)cnt);
        idle_wrote(dst, (uint32_t)cnt);
    }
    set_mem_err(noErr);
}

/* ---------------------------------------------------------------------- */
/* Handle and pointer utilities (ToolboxUtil) */

int16_t tb_HandToHand(uint32_t *h)
{
    gaddr src = *h;
    int32_t n = tb_GetHandleSize(src);
    if (n < 0)
        return (int16_t)n;
    gaddr nh = tb_NewHandle(n, false, false);
    if (!nh)
        return memFullErr;
    gmemcpy(rd32(nh), rd32(src), (uint32_t)n);
    idle_wrote(rd32(nh), (uint32_t)n);
    *h = nh;
    return noErr;
}

int16_t tb_PtrToHand(gaddr p, uint32_t *h, int32_t s)
{
    gaddr nh = tb_NewHandle(s, false, false);
    if (!nh) {
        *h = 0;
        return memFullErr;
    }
    gmemcpy(rd32(nh), p, (uint32_t)s);
    *h = nh;
    return noErr;
}

int16_t tb_PtrToXHand(gaddr p, gaddr h, int32_t s)
{
    tb_SetHandleSize(h, s);
    int16_t e = (int16_t)rd16(LM_MemErr);
    if (e)
        return e;
    gmemcpy(rd32(h), p, (uint32_t)s);
    return noErr;
}

int16_t tb_PtrAndHand(gaddr p, gaddr h, int32_t s1)
{
    int32_t n = tb_GetHandleSize(h);
    if (n < 0)
        return (int16_t)n;
    tb_SetHandleSize(h, n + s1);
    int16_t e = (int16_t)rd16(LM_MemErr);
    if (e)
        return e;
    gmemcpy(rd32(h) + (uint32_t)n, p, (uint32_t)s1);
    return noErr;
}

int16_t tb_HandAndHand(gaddr h1, gaddr h2)
{
    int32_t n1 = tb_GetHandleSize(h1);
    if (n1 < 0)
        return (int16_t)n1;
    /* Lock h1 so growing h2 cannot move it out from under the copy. */
    int8_t st = tb_HGetState(h1);
    tb_HLock(h1);
    int16_t e = tb_PtrAndHand(rd32(h1), h2, n1);
    tb_HSetState(h1, st);
    return e;
}

/* ---------------------------------------------------------------------- */
/* Debugging */

/* Whether the program pointed relocatable block b's master pointer mp
 * somewhere of its own on purpose, as the Memory Manager let it (it read
 * master pointers only to move a block, and then set them): emptied (0),
 * or into another block's data.  WordHunter swaps two handles' master
 * pointers to swap their buffers, New Venus points a handle at another
 * block, MicroWorld's Demo-Viewer points one at a picture inside the file
 * it read into another handle, Plug Master empties a resource's handle
 * itself, Helpdesk Pro points a resource's handle at a string buffer on
 * its stack to write that out (its own bug, which a Mac let pass).  The
 * block is left where it is, as it was; a stray store leaves the pointer
 * anywhere else (in free space, outside the heaps and the stack, at an
 * odd place in its own block). */
static unsigned repointed_told;
/* Master pointers seen so, with what they held: one stays the program's
 * while it holds that, wherever it then points (MicroWorld's picture
 * handle still points into the file's block after it disposes of it, and
 * is never used again). */
static struct {
    gaddr mp, v;
} repointed[32];
static unsigned repointed_next;
static bool mp_repointed(gaddr b, gaddr mp)
{
    gaddr v = mp_ptr(mp);
    for (unsigned i = 0; i < sizeof repointed / sizeof repointed[0]; i++)
        if (repointed[i].mp == mp && repointed[i].v == v && v)
            return true;
    bool ok = v == 0;
    gaddr z = v >= HDR ? zone_of(v - HDR) : 0;
    if (!ok && z && v - HDR != b) {
        gaddr lim = z_lim(z);
        for (gaddr q = z_first(z); q < lim && b_psize(q) >= HDR && q < v; q += b_psize(q))
            if (v >= q + HDR && v < q + b_psize(q)) {
                ok = q != b && b_use(q) != USE_FREE;
                break;
            }
    }
    /* Into the 68k stack, below its base: a buffer of the program's. */
    gaddr base = rd32(LM_CurStackBase);
    bool stack = !ok && !z && v && !(v & 1) && v < base && base - v <= 0x100000;
    ok = ok || stack;
    if (ok && v) {
        repointed[repointed_next].mp = mp;
        repointed[repointed_next].v = v;
        repointed_next = (repointed_next + 1) % (sizeof repointed / sizeof repointed[0]);
    }
    if (ok && repointed_told++ < 10)
        log_printf("mm: the program pointed the handle %08X of the block at %08X at %08X, %s\n", mp, b, v,
                   stack ? "a buffer on its stack" : "a block of its own");
    return ok;
}

/* The block before the header the last check found damaged, when it is
 * in use (the damage was likely its overrun), else 0. */
static gaddr damage_after;

/* Blocks the heap checks have walked (BLUEBOX_HEAPCHECK's budget, below),
 * past a start that is never thinned. */
#define HEAPCHECK_ALLOWANCE 50000000u
BB_HOST static uint64_t blocks_walked;

/* Whether mp could be where a master pointer of zone z lives: a long-
 * aligned address within the zone's heap data.  Master pointers sit in the
 * zone's own blocks, never in its 52-byte header, so mp below z_first can
 * never be one.  When a relocatable block's recorded back-reference (b_loc)
 * reaches such a place but the master pointer there no longer points back,
 * a master pointer was smashed and the block's handle dangles: that is the
 * damage to report.  When b_loc does not reach the heap data at all, it is
 * the block's own 8-byte header that was overwritten, not a master pointer
 * that was smashed: the Lisa Clascal p-code loader (Macintosh Migration
 * Tools) reads a segment into masterPtr-8, borrowing a locked block's
 * header as scratch, and restores the tag byte and the relative handle
 * right after (the header-overwrite pattern noted at the top of this file).
 * A heap check that samples the zone in that window must not cry damage;
 * the restored header is checked whole at the next call. */
static bool mp_in_heap(gaddr z, gaddr mp)
{
    return !(mp & 3) && mp >= z_first(z) && mp < z_lim(z);
}

bool mm_check_zone(gaddr z)
{
    gaddr lim = z_lim(z);
    gaddr b = z_first(z), prev = 0;
    while (b < lim) {
        uint32_t ps = b_psize(b);
        blocks_walked++;
        /* Blocks may be whole words only: a 68000's Memory Manager made
         * them so, and programs grow heaps and carve blocks by hand (UPS
         * Helper's runtime splits a resource into handles, the last block
         * taking the resource's size correction, two bytes over a long). */
        if (ps < HDR || b + ps > lim || (ps & 1)) {
            /* The block before says where this one starts: its size may be
             * what was damaged. */
            log_printf("mm: zone %08X damaged at block %08X (size %u; the block before is %08X)\n", z, b, ps, prev);
            damage_after = prev && b_use(prev) != USE_FREE ? prev : 0;
            return false;
        }
        prev = b;
        if (b_use(b) == USE_REL) {
            gaddr mp = z + b_loc(b);
            /* The top byte may be the handle's flags, set as programs of
             * the 24-bit days set them (Shufflepuck locks its handles with
             * BSET #7), harmless to blocks below 16 MB. */
            uint32_t v = rd32(mp);
            /* A locked block is never moved, so its master pointer is not
             * the Memory Manager's to read: programs step it through the
             * block for a while (Bloodsuckers steps past a length word with
             * ADDQ.L #4,(A4) and puts it back before it disposes). */
            bool stepped = (blk_state(z, b) & ST_LOCK) && mem_strip(v) > b + HDR && mem_strip(v) <= b + ps;
            if (v != b + HDR && !stepped && ((v & 0x00FFFFFFu) != b + HDR || b + HDR > 0x00FFFFFFu) &&
                !mp_repointed(b, mp)) {
                /* b_loc does not even reach a master pointer: the block's
                 * own 8-byte header has been borrowed as scratch (the
                 * masterPtr-8 trick) and will be restored before the next
                 * call.  Its size word is scratch too, so the walk can go
                 * no further this pass; the next call checks the zone
                 * whole.  A smashed master pointer, with b_loc intact, lands
                 * in the heap and is reported. */
                if (!mp_in_heap(z, mp)) {
                    LOGF(LOG_MEM, "mm: zone %08X: block %08X has a borrowed 8-byte header (its relative handle %08X is "
                                  "no master pointer): a read into masterPtr-8, restored right after; not damage\n",
                         z, b, mp);
                    return true;
                }
                log_printf("mm: zone %08X: block %08X master pointer %08X does not point back (it holds %08X)\n", z, b,
                           mp, rd32(mp));
                return false;
            }
        }
        b += ps;
    }
    if (b != lim) {
        log_printf("mm: zone %08X: blocks end at %08X, bkLim is %08X\n", z, b, lim);
        return false;
    }
    return true;
}

/* BLUEBOX_HEAPCHECK=N: the system and application zones checked after
 * every Nth Toolbox call (1, or nothing, for every one; 0 for none, as
 * walk-corpus.sh's HEAPCHECK=0 asks), so a call that
 * damages a heap is named rather than whatever trips over it later (an
 * "accepted" Boolean written through a stray pointer broke a menu icon's
 * master pointer, and the crash came two redraws on).  False, with the
 * damage logged, when a zone is damaged. */
BB_HOST static int every = -1; /* the run's environment */
static const char *checked_after; /* the call the last check followed */

void machine_set_heap_check(int n)
{
    every = n > 0 ? n : 0;
    blocks_walked = 0; /* a budget of its own */
    mm_call_checks_changed();
}

/* What BLUEBOX_HEAPCHECK's value asks for: every nth call; none when
 * unset or "0"; every call for anything else. */
int heap_check_setting(const char *e)
{
    if (!e)
        return 0;
    int n = atoi(e);
    return n > 0 ? n : strcmp(e, "0") ? 1 : 0;
}

static int heap_check_every(void)
{
    if (every < 0) {
        const char *e = getenv("BLUEBOX_HEAPCHECK");
        every = heap_check_setting(e);
    }
    return every;
}

/* Damage a stack did, run past its end by a recursion too deep (XContact's
 * walk up its folders, Game Atlas's search asked to start again and again),
 * is said so. */
static void note_stack_overrun(void)
{
    gaddr r1 = g_ppc.gpr[1];
    if (cfm_ppc_stack_lo && r1 && r1 < cfm_ppc_stack_lo && r1 > cfm_ppc_stack_lo - 0x100000)
        log_printf("mm: the PowerPC stack has run %u bytes below its block at %08X (r1 %08X): a recursion too deep\n",
                   cfm_ppc_stack_lo - r1, cfm_ppc_stack_lo, r1);
    gaddr a7 = g_cpu ? g_cpu->a[7] : 0, limit = rd32(LM_ApplLimit);
    /* (A thread's stack is a block in the heap: a7 there is no overrun.) */
    if (a7 && limit && a7 < limit && a7 > rd32(LM_ApplZone) && !thread_stack_holds(a7))
        log_printf("mm: the 68k stack has run below ApplLimit %08X (a7 %08X) into the heap\n", limit, a7);
}

/* Where the current port draws: a drawing call that damaged a heap drew
 * there, through a bit map bigger than the block holding it. */
static void note_port_bits(void)
{
    gaddr port = g_cpu ? qd_port() : 0;
    if (!port)
        return;
    gaddr bm = port + GrafPort_portBits_off;
    if (qd_port_is_color(port)) {
        gaddr h = rd32(port + CGrafPort_portPixMap_off);
        bm = h ? rd32(h) : 0;
        if (!bm)
            return;
    }
    uint16_t rb = rd16(bm + 4) & 0x3FFF;
    int16_t top = (int16_t)rd16(bm + 6), bottom = (int16_t)rd16(bm + 10);
    log_printf("mm: the current port %08X draws into %08X, %u bytes a row, rows %d to %d (to %08X)\n", port,
               rd32(bm), rb, top, bottom, rd32(bm) + rb * (uint32_t)(bottom > top ? bottom - top : 0));
}

static bool zones_intact(void)
{
    gaddr zones[3] = { rd32(LM_SysZone), rd32(LM_ApplZone), scratch_ok() };
    damage_after = 0;
    for (int i = 0; i < 3; i++)
        if (zones[i] && !mm_check_zone(zones[i])) {
            note_stack_overrun();
            return false;
        }
    /* intact: any grace area written into is told of, at every eighth
     * check (each is a walk of every block; blocks disposed of or resized
     * are looked at anyway) */
    BB_HOST static unsigned checks;
    bool tails = checks++ % 8 == 0;
    for (int i = 0; i < 3 && tails; i++) {
        gaddr z = zones[i], lim = z ? z_lim(z) : 0;
        for (gaddr b = z ? z_first(z) : 0; b < lim; b += b_psize(b), blocks_walked++)
            check_tail(b, "by the heap check");
    }
    return true;
}

uint64_t mm_heap_check_walked(void) { return blocks_walked; }

/* Whether the heap check after (or before) a call is over its budget and
 * left out: the blocks walked kept to no more than the instructions run.
 * A big heap checked after every cheap call of a busy loop (Control
 * Commander's thousands of blocks, its WaitNextEvent loop behind a
 * dialog) otherwise spent ten times the program's own time on the checks
 * and the walk ran out of time.  It goes by instructions, not the host's
 * clock, so a run thinned goes the same way each time; the calls a check
 * covers are said when it finds damage. */
static bool over_budget(void)
{
    BB_HOST static bool told;
    uint64_t ran = g_cpu ? g_cpu->icount : 0;
    if (blocks_walked <= ran + HEAPCHECK_ALLOWANCE)
        return false;
    if (!told) {
        told = true;
        log_printf("mm: the heap checks are thinned: the heaps are big for the calls made (%llu blocks walked in %llu "
                   "instructions)\n", (unsigned long long)blocks_walked, (unsigned long long)ran);
    }
    return true;
}

/* For the stop a damaged heap makes: the setting that may help a program
 * with no grace area setting of its own, when the damage follows a block
 * in use ("" otherwise). */
const char *mm_damage_hint(void)
{
    static char hint[96];
    hint[0] = 0;
    if (!damage_after || grace_chosen || grace >= GRACE_MOST)
        return hint;
    char app[40];
    mm_app_name(app, sizeof app);
    if (g_mem_24bit && grace_bytes() >= 12) {
        /* A 24-bit heap's grace area can't be more than 12 bytes: a 32-bit
         * one's can. */
        snprintf(hint, sizeof hint, " (try bluebox set \"%s\" addressing 32)", app);
        log_printf("mm: the damage follows the block at %08X, in use: in a 32-bit heap a bigger grace area may keep it "
                   "whole%s\n", damage_after, hint);
        tb_option_hint("addressing", "32", "its heap was damaged after a block in use, past what a 24-bit heap's "
                                           "grace area holds");
        return hint;
    }
    uint32_t more = grace ? grace * 2 : 16;
    snprintf(hint, sizeof hint, " (try bluebox set \"%s\" grace-area %u)", app, more > GRACE_MOST ? GRACE_MOST : more);
    log_printf("mm: the damage follows the block at %08X, in use: grace areas of %u bytes may keep it whole%s\n",
               damage_after, more > GRACE_MOST ? GRACE_MOST : more, hint);
    char value[8];
    snprintf(value, sizeof value, "%u", more > GRACE_MOST ? GRACE_MOST : more);
    tb_option_hint("grace-area", value, "its heap was damaged after a block in use, as by a write past its end");
    return hint;
}

/* BLUEBOX_WATCH_CALLS=addr[,len]: the Toolbox calls that change a range
 * (the Toolbox's own writes, which BLUEBOX_WATCH's store watch does not
 * see), logged with what the range holds after them; and changes made
 * between two calls, by the program or anything else that ran. */
BB_HOST static int watch_on = -1;
BB_HOST static gaddr watch_lo, watch_len;
BB_HOST static uint8_t watch_was[64];

static bool watching_calls(void)
{
    if (watch_on < 0) {
        const char *e = getenv("BLUEBOX_WATCH_CALLS");
        watch_on = e && *e;
        if (watch_on) {
            char *end;
            watch_lo = (gaddr)strtoul(e, &end, 16);
            watch_len = *end == ',' ? (gaddr)strtoul(end + 1, NULL, 0) : 4;
            if (watch_len > sizeof watch_was)
                watch_len = sizeof watch_was;
            gget(watch_was, watch_lo, watch_len);
        }
    }
    return watch_on;
}

static void watch_calls(const char *name, bool before)
{
    if (!watching_calls())
        return;
    gaddr lo = watch_lo, len = watch_len;
    uint8_t *was = watch_was, now[64];
    gget(now, lo, len);
    if (!memcmp(now, was, len))
        return;
    memcpy(was, now, len);
    log_printf(before ? "watch: changed before %s (by code run since the call before) %08X:" : "watch: %s changed %08X:",
               name, lo);
    for (gaddr i = 0; i < len; i++)
        log_printf(" %02X", now[i]);
    log_printf("\n");
}

BB_HOST static struct {
    bool known, on;
    unsigned epoch;
} call_checks;

void mm_call_checks_changed(void) { call_checks.known = false; }

bool mm_call_checks_on(void)
{
    if (!call_checks.known || call_checks.epoch != g_restore_epoch) {
        call_checks.on = g_heapwatch || watching_calls() || alloctrace_on() || screen_dirty_verifying() ||
                         heap_check_every() || code_check_on();
        call_checks.known = true;
        call_checks.epoch = g_restore_epoch;
    }
    return call_checks.on;
}

bool mm_debug_after_call(const char *name)
{
    if (g_heapwatch)
        heapwatch_settle();
    alloctrace_leave(name);
    watch_calls(name, false);
    static unsigned calls;
    BB_HOST static unsigned since; /* calls since the last check */
    if (screen_dirty_verifying())
        screen_dirty_note_call(name);
    if (!heap_check_every())
        return true;
    since++;
    if (++calls % (unsigned)every)
        return true;
    if (over_budget()) {
        checked_after = NULL; /* nor the check before the next call, which would say since this one */
        return true;
    }
    checked_after = name;
    unsigned covered = since;
    since = 0;
    if (!zones_intact()) {
        log_printf("mm: the zone was damaged by %s (or within the %u calls before it)\n", name, covered - 1);
        note_port_bits();
        return false;
    }
    return true;
}

/* With every call checked, the zones are checked on the way in too, so
 * damage done by the program's own code between two calls is told from
 * damage the call does. */
bool mm_debug_before_call(const char *name)
{
    if (g_heapwatch) {
        heapwatch_settle();
        heapwatch_call(name);
    }
    watch_calls(name, true);
    alloctrace_enter(name);
    if (heap_check_every() != 1 || !checked_after || over_budget())
        return true;
    if (!zones_intact()) {
        log_printf("mm: the zone was damaged before %s, since the check after %s: by code run between the two"
                   " (the program's own, an interrupt task's, or a call's that called back into the program)\n",
                   name, checked_after);
        return false;
    }
    return true;
}

/* InitZone (A019): A0 points to startPtr, limitPtr, cMoreMasters (word) and
 * pGrowZone.  The new zone becomes the current one. */
void raw_InitZone(cpu68k *c, uint16_t tw)
{
    gaddr pb = c->a[0];
    gaddr start = rd32(pb), limit = rd32(pb + 4);
    uint16_t more = rd16(pb + 8);
    gaddr grow = rd32(pb + 10);
    bool inner = zone_of(start) != 0;
    LOGF(LOG_MEM, "InitZone(%08X..%08X)\n", start, limit);
    mm_init_zone(start, limit, more);
    if (inner && nsubzones < MAX_SUBZONES) {
        subzones[nsubzones].z = start;
        subzones[nsubzones++].lim = z_lim(start);
    }
    Zone_set_gzProc(start, grow);
    wr32(LM_TheZone, start);
    set_mem_err(noErr);
    c->d[0] = 0;
}


/* The end of the block in a heap zone that holds addr, or 0 when no zone
 * holds it (or the walk to it finds damage). */
gaddr mm_block_end(gaddr addr)
{
    addr = mem_strip(addr);
    gaddr z = zone_of(addr);
    if (!z)
        return 0;
    gaddr lim = z_lim(z);
    for (gaddr b = z_first(z); b < lim; b += b_psize(b)) {
        if (b_psize(b) < HDR)
            return 0;
        if (addr < b + b_psize(b))
            return addr >= b ? b + b_psize(b) : 0;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* The debugger's view of a zone (macsbug.c) */

gaddr mm_zone_limit(gaddr z) { return z_lim(z); }

/* The block at *b in zone z (the first when *b is 0) described, and *b
 * moved on to the next; false at the zone's end, or at a block whose size
 * cannot be right (damage: the walk would go astray). */
bool mm_zone_block(gaddr z, gaddr *b, mm_block *out)
{
    gaddr lim = z_lim(z);
    gaddr at = *b ? *b : z_first(z);
    if (at >= lim)
        return false;
    uint32_t ps = b_psize(at);
    memset(out, 0, sizeof *out);
    out->addr = at;
    out->data = b_data(at);
    out->psize = ps;
    out->header = HDR;
    if (ps < HDR || at + ps > lim) {
        out->damaged = true;
        *b = lim;
        return true;
    }
    out->use = (int)b_use(at);
    out->lsize = b_lsize(at);
    out->sizec = b_sizec(at);
    out->state = blk_state(z, at);
    if (out->use == USE_REL)
        out->mp = z + b_loc(at);
    *b = at + ps;
    return true;
}

/* ---------------------------------------------------------------------- */
/* The heap watch's view (heapwatch.c) */

/* Block b's header marked, and its unused tail (the size correction's
 * bytes); its data not. */
static void watch_mark_block(gaddr b)
{
    uint32_t ps = b_psize(b);
    heapwatch_mark(b, b + HDR);
    if (ps < HDR || b_use(b) == USE_FREE)
        return;
    uint32_t sc = b_sizec(b);
    if (sc > ps - HDR)
        return;
    heapwatch_unmark(b + HDR, b + ps - sc);
    if (sc)
        heapwatch_mark(b + ps - sc, b + ps);
}

static void watch_mark_zone(gaddr z)
{
    if (!z)
        return;
    heapwatch_mark(z, z + 4);
    heapwatch_mark(z + Zone_hFstFree_off, z + Zone_hFstFree_off + 4);
    gaddr lim = z_lim(z), b;
    unsigned n = 0;
    for (b = z_first(z); b < lim && b_psize(b) >= HDR && n++ < 4000000; b += b_psize(b)) {
        watch_mark_block(b);
        if (b_use(b) == USE_REL)
            heapwatch_mark(z + b_loc(b), z + b_loc(b) + 4);
    }
    if (b == lim)
        heapwatch_mark(lim, lim + HDR);
    n = 0;
    for (gaddr m = Zone_hFstFree(z); m && in_zone(z, m) && n++ < 1000000; m = rd32(m))
        heapwatch_mark(m, m + 4);
}

void mm_watch_mark_all(void)
{
    watch_mark_zone(sys_zone());
    if (appl_zone() != sys_zone())
        watch_mark_zone(appl_zone());
    watch_mark_zone(scratch_ok());
    for (int i = 0; i < nsubzones; i++)
        watch_mark_zone(subzones[i].z);
}

/* What the store of len bytes at a reaches of a heap's structure. */
void mm_watch_classify(gaddr a, uint32_t len, mm_watch_hit *h)
{
    memset(h, 0, sizeof *h);
    gaddr z = zone_of(a);
    if (!z)
        return;
    h->zone = z;
    for (uint32_t i = 0; i < len; i++) {
        gaddr x = a + i;
        if (x - z < 4 || x - (z + Zone_hFstFree_off) < 4)
            h->mask |= (uint8_t)(1u << i);
    }
    if (h->mask) {
        h->kind = MMW_ZONE;
        return;
    }
    gaddr lim = z_lim(z), last = a + len - 1, prev = 0;
    for (gaddr b = z_first(z); b <= lim && b <= last;) {
        uint32_t ps = b == lim ? TRAILER : b_psize(b);
        if (ps < HDR)
            return; /* damaged already: the check says so */
        for (uint32_t i = 0; i < len; i++)
            if (a + i - b < HDR)
                h->mask |= (uint8_t)(1u << i);
        if (h->mask) {
            h->kind = MMW_HEADER;
            h->block = b;
            h->prev = prev;
            if (prev) {
                h->prev_use = b_use(prev) != USE_FREE;
                h->prev_end = b_data(prev) + b_lsize(prev);
            }
            return;
        }
        if (b < lim && b_use(b) != USE_FREE) {
            uint32_t sc = b_sizec(b);
            gaddr t = b + ps - sc;
            for (uint32_t i = 0; i < len && sc <= ps - HDR; i++)
                if (a + i - t < sc)
                    h->mask |= (uint8_t)(1u << i);
            if (h->mask) {
                h->kind = MMW_TAIL;
                h->block = b;
                h->prev_end = t;
                return;
            }
        }
        if (b == lim || b + ps > last)
            break;
        prev = b;
        b += ps;
    }
    for (gaddr w = a & ~3u; w <= last && w >= (a & ~3u); w += 4) {
        uint8_t m = 0;
        for (uint32_t i = 0; i < len; i++)
            if (a + i - w < 4)
                m |= (uint8_t)(1u << i);
        int16_t err;
        gaddr hb = handle_block(w, &err), hz = hb ? zone_of(hb) : 0;
        if (hz && hz + b_loc(hb) == w) {
            h->kind = MMW_MASTER;
            h->block = hb;
            h->mask = m;
            return;
        }
        unsigned n = 0;
        for (gaddr f = Zone_hFstFree(z); f && n++ < 1000000; f = rd32(f)) {
            if (f == w) {
                h->kind = MMW_FREE_MASTER;
                h->mask = m;
                return;
            }
            if (!in_zone(z, f))
                break;
        }
        if (!mp_ptr(w))
            h->kind = MMW_EMPTY_MASTER; /* or a word of zeros: either way, left marked */
    }
}

/* Whether master pointer mp still holds what the heap check wants of
 * relocatable block b's (mm_check_zone). */
bool mm_watch_master_ok(gaddr b, gaddr mp)
{
    gaddr z = zone_of(b);
    uint32_t v = rd32(mp);
    bool stepped = z && (blk_state(z, b) & ST_LOCK) && mem_strip(v) > b + HDR && mem_strip(v) <= b + b_psize(b);
    return v == b + HDR || stepped || ((v & 0x00FFFFFFu) == b + HDR && b + HDR <= 0x00FFFFFFu) || mp_repointed(b, mp);
}

/* "pointer 004B1F00 (236 bytes)", "handle 004A0010 at 004B2000 (60 bytes, 'STR#' 128)" */
void mm_watch_name_block(gaddr b, char *out, size_t n)
{
    gaddr z = zone_of(b);
    switch (b_use(b)) {
    case USE_NREL:
        snprintf(out, n, "the pointer %08X (%u bytes)", b_data(b), b_lsize(b));
        return;
    case USE_REL: {
        gaddr mp = z ? z + b_loc(b) : 0;
        uint32_t type;
        int16_t id, ref;
        char rn[64];
        if (mp && rsrc_info_of(mp, &type, &id, rn, sizeof rn, &ref))
            snprintf(out, n, "the handle %08X at %08X (%u bytes, resource '%c%c%c%c' %d)", mp, b_data(b), b_lsize(b),
                     (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type, id);
        else
            snprintf(out, n, "the handle %08X at %08X (%u bytes)", mp, b_data(b), b_lsize(b));
        return;
    }
    default:
        snprintf(out, n, "the free block at %08X", b);
    }
}

/* "CODE 3+$0A2C" for 68k code at pc in a heap block (a resource's), or
 * "pointer 004B1F00+$1C". */
void mm_watch_code_of(gaddr pc, char *out, size_t n)
{
    out[0] = 0;
    gaddr z = zone_of(pc);
    if (!z)
        return;
    gaddr lim = z_lim(z);
    for (gaddr b = z_first(z); b < lim; b += b_psize(b)) {
        if (b_psize(b) < HDR)
            return;
        if (pc >= b + b_psize(b))
            continue;
        if (pc < b_data(b) || b_use(b) == USE_FREE)
            return;
        uint32_t type;
        int16_t id, ref;
        char rn[64];
        if (b_use(b) == USE_REL && rsrc_info_of(z + b_loc(b), &type, &id, rn, sizeof rn, &ref))
            snprintf(out, n, "'%c%c%c%c' %d+$%X", (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type,
                     id, pc - b_data(b));
        else
            snprintf(out, n, "%s %08X+$%X", b_use(b) == USE_REL ? "handle block" : "pointer", b_data(b),
                     pc - b_data(b));
        return;
    }
}
