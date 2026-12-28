/*
 * BLUEBOX_HEAPWATCH=1: the heap watch.  A program's own stores into the
 * structure of a heap (a block's header, the zone header's bkLim and
 * hFstFree, a master pointer) are stopped at the instruction that makes
 * them, rather than found by a heap check some calls later under the name
 * of whatever call came next.  Stores into the unused bytes at the end of
 * a block (its size correction: the grace area and the rounding) are
 * logged, naming the block, and go on.
 *
 * BLUEBOX_HEAPWATCH_GRACE_TRAP=1 (or machine_set_heap_grace_trap) stops
 * those too, at the instruction: a buffer overrun caught where a program
 * wrote past its block into the grace area, rather than left to the heap
 * check to find later (or, were the grace area too small, to corrupt the
 * next block's header).  It turns the watch on by itself.
 *
 * The Memory Manager marks the words it keeps that structure in, a bit
 * each (a 4-byte word; headers, master pointers and the fields watched are
 * all whole words), as it writes headers (memmgr.c's b_set and the moves
 * that carry headers along), makes master pointers and zones.  The marks
 * are only a filter: a store into a marked word is looked up in the heap
 * as it is then (mm_watch_classify), and a mark nothing holds any more (a
 * block merged into its neighbour, a header moved by compaction) is
 * cleared there.  Stores are seen through the processors' store watch
 * (mem.h's g_watch_fn, which the 68k and PowerPC interpreters and both
 * JITs call for every store when its range is the whole space): the
 * Toolbox's own writes never come through it.  The watch the display set
 * (the screen, idle.c's) is passed on.  A store is judged after it is
 * made, at the next store or Toolbox call, by what it changed: a lock bit
 * set in a 24-bit master pointer, or a word written with what it held,
 * is no damage.  The JITs store each instruction's address before it runs
 * while the watch is on (g_jit_store_pcs), and don't use their caches.
 *
 * Off, nothing here runs: the marks are never made, and the store watch is
 * the display's own.
 */
#include <dlfcn.h>
#include <execinfo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "jit.h"
#include "machine.h"
#include "ppc.h"
#include "tb_internal.h"

BB_HOST bool g_heapwatch;
BB_HOST static bool grace_trap; /* BLUEBOX_HEAPWATCH_GRACE_TRAP: a write into a block's grace area stops too */
BB_HOST static uint8_t *bits; /* a bit a guest word */
BB_HOST static uint32_t gen;  /* the heaps' shape changed: the lookups below are stale */

/* The store watch the display set, passed on.  Saved: a snapshot taken
 * while watching has g_watch_fn here. */
static void (*next_fn)(gaddr a, uint32_t len);
static gaddr next_lo, next_len;

enum { BITS_SIZE = 1u << 27 }; /* 2^30 words */

static inline bool marked(gaddr w) { return bits[w >> 5] & (1u << ((w >> 2) & 7)); }

void heapwatch_mark(gaddr lo, gaddr hi)
{
    if (!bits)
        return;
    gen++;
    for (gaddr w = lo & ~3u; w < hi && w >= (lo & ~3u); w += 4)
        bits[w >> 5] |= (uint8_t)(1u << ((w >> 2) & 7));
    mem_code_mark(lo, hi, CODE_HEAP); /* the Toolbox's writes there seen too */
}

void heapwatch_unmark(gaddr lo, gaddr hi)
{
    if (!bits || hi <= lo)
        return;
    gen++;
    /* whole words only: a word shared with what is still marked stays */
    gaddr w = (lo + 3) & ~3u, end = hi & ~3u;
    while (w < end && (w & 31)) {
        bits[w >> 5] &= (uint8_t)~(1u << ((w >> 2) & 7));
        w += 4;
    }
    if (end - w >= 32 && w < end) {
        uint32_t n = (end - w) >> 5;
        memset(bits + (w >> 5), 0, n);
        w += n << 5;
    }
    while (w < end) {
        bits[w >> 5] &= (uint8_t)~(1u << ((w >> 2) & 7));
        w += 4;
    }
}

void heapwatch_changed(void) { gen++; }

/* ------------------------------------------------------------------ */
/* Lookups, kept while the heaps keep their shape */

enum { NCACHE = 512 };
BB_HOST static struct {
    gaddr a;
    uint32_t len, gen;
    mm_watch_hit h;
} cache[NCACHE];

static void classify(gaddr a, uint32_t len, mm_watch_hit *h)
{
    unsigned k = (a >> 1 ^ a >> 11) % NCACHE;
    if (cache[k].a == a && cache[k].len == len && cache[k].gen == gen && gen) {
        *h = cache[k].h;
        return;
    }
    mm_watch_classify(a, len, h);
    cache[k].a = a;
    cache[k].len = len;
    cache[k].gen = gen;
    cache[k].h = *h;
}

/* ------------------------------------------------------------------ */
/* The store, made: judged by what it changed */

BB_HOST static struct {
    gaddr a;
    uint32_t len;
    uint8_t was[4];
    bool ppc;
    gaddr pc;
    mm_watch_hit h;
} pend;

/* The Toolbox's writes, made since the last judgement. */
enum { NHOST = 32, NFRAMES = 10 };
BB_HOST static struct {
    gaddr a;
    uint32_t len;
    uint8_t was[4];
    mm_watch_hit h;
    char call[40]; /* (a copy: a PowerPC export's name is in a block) */
    void *frames[NFRAMES];
    int nframes;
} host[NHOST];
BB_HOST static int nhost;
static void host_settle(void);

BB_HOST static unsigned tails_logged, free_logged, nil_logged;
/* What the run stopped for, kept for the log's last word. */
BB_HOST static unsigned stops;

/* "MOVE.L D0,(A2)+ at 0040A2C4 (CODE 3+$0A2C, MAIN+$012C)" */
static void instruction(bool ppc, gaddr pc, char *out, size_t n)
{
    char dis[96] = "", sym[96] = "", where[96] = "";
    if (ppc) {
        ppc_disasm(pc, rd32(pc), dis, sizeof dis);
        char frag[64], name[96];
        uint32_t so = 0, fo = 0;
        if (cfm_describe(pc, frag, sizeof frag, name, sizeof name, &so, &fo))
            snprintf(where, sizeof where, "fragment \"%s\"+$%X", frag, fo);
    } else {
        cpu_disasm(pc, dis, sizeof dis);
        mm_watch_code_of(pc, where, sizeof where);
    }
    macsbug_describe(pc, sym, sizeof sym);
    snprintf(out, n, "%s instruction %s at %08X%s%s%s%s%s", ppc ? "PowerPC" : "68k", dis, pc,
             where[0] || sym[0] ? " (" : "", where, where[0] && sym[0] ? ", " : "", sym, where[0] || sym[0] ? ")" : "");
}

static const char *zone_named(gaddr z)
{
    if (z == rd32(LM_SysZone))
        return "the system zone";
    if (z == rd32(LM_ApplZone))
        return "the application zone";
    if (z == mm_scratch_zone())
        return "Blue Box's scratch zone";
    return "a zone";
}

/* The run halted: the whole story in the log, the gist (the processors'
 * reasons are 160 bytes) in the halt. */
static void stop(const char *brief, const char *more)
{
    if (stops)
        return; /* the first is the one: the run is stopping */
    char ins[256];
    instruction(pend.ppc, pend.pc, ins, sizeof ins);
    log_printf("heapwatch: %s wrote %u byte%s at %08X: %s%s%s\n", ins, pend.len, pend.len == 1 ? "" : "s", pend.a, brief,
               more[0] ? "; " : "", more);
    stops++;
    if (pend.ppc)
        ppc_halt(&g_ppc, "heap damaged at %08X by PowerPC code at %08X: %s", pend.a, pend.pc, brief);
    else if (g_cpu)
        cpu_halt(g_cpu, "heap damaged at %08X by 68k code at %08X: %s", pend.a, pend.pc, brief);
}

/* How far past where a block's data ends the store began. */
static uint32_t past(gaddr end) { return pend.a - end; }

/* The first of the store's bytes that is the structure's. */
static gaddr first_hit(void) { return pend.a + (gaddr)__builtin_ctz(pend.h.mask ? pend.h.mask : 1); }

static void judge(void)
{
    bool changed = false;
    for (uint32_t i = 0; i < pend.len; i++)
        if ((pend.h.mask & (1u << i)) && rd8(pend.a + i) != pend.was[i])
            changed = true;
    if (!changed)
        return;
    char brief[160], more[256], blk[128];
    mm_watch_hit *h = &pend.h;
    more[0] = 0;
    switch (h->kind) {
    case MMW_HEADER:
        if (h->prev && h->prev_use) {
            mm_watch_name_block(h->prev, blk, sizeof blk);
            snprintf(brief, sizeof brief, "%u bytes past the end of %s", past(h->prev_end), blk);
            snprintf(more, sizeof more, "into the header of the block at %08X in %s %08X", h->block,
                     zone_named(h->zone), h->zone);
        } else {
            mm_watch_name_block(h->block, blk, sizeof blk);
            snprintf(brief, sizeof brief, "the header of %s", blk);
            snprintf(more, sizeof more, "in %s %08X, %s", zone_named(h->zone), h->zone,
                     h->prev ? "the block before it free (a store through a pointer disposed of?)"
                             : "the zone's first block");
        }
        stop(brief, more);
        break;
    case MMW_ZONE:
        snprintf(brief, sizeof brief, "the %s of %s %08X", first_hit() - h->zone < 4 ? "bkLim" : "hFstFree",
                 zone_named(h->zone), h->zone);
        stop(brief, "");
        break;
    case MMW_MASTER:
        if (mm_watch_master_ok(h->block, first_hit() & ~3u))
            return; /* its flags, or a locked block's pointer stepped within it */
        mm_watch_name_block(h->block, blk, sizeof blk);
        snprintf(brief, sizeof brief, "the master pointer of %s", blk);
        snprintf(more, sizeof more, "in %s %08X, now %08X", zone_named(h->zone), h->zone, rd32(first_hit() & ~3u));
        stop(brief, more);
        break;
    case MMW_FREE_MASTER:
        if (free_logged++ < 20) {
            char ins[256];
            instruction(pend.ppc, pend.pc, ins, sizeof ins);
            log_printf("heapwatch: %s wrote %u bytes at %08X, a free master pointer of %s %08X (through a handle "
                       "disposed of?)\n",
                       ins, pend.len, pend.a, zone_named(h->zone), h->zone);
        }
        break;
    case MMW_TAIL:
        mm_watch_name_block(h->block, blk, sizeof blk);
        if (grace_trap) {
            snprintf(brief, sizeof brief, "%u bytes past the end of %s, into its grace area", past(h->prev_end), blk);
            stop(brief, "a buffer overrun");
        } else if (tails_logged++ < 20) {
            char ins[256];
            instruction(pend.ppc, pend.pc, ins, sizeof ins);
            log_printf("heapwatch: %s wrote %u bytes at %08X, %u bytes past the end of %s (into its unused tail: "
                       "no harm done)\n",
                       ins, pend.len, pend.a, past(h->prev_end), blk);
        }
        break;
    }
}

void heapwatch_settle(void)
{
    if (pend.len) {
        judge();
        pend.len = 0;
    }
    if (nhost)
        host_settle();
}

static void hit(gaddr a, uint32_t len)
{
    mm_watch_hit h;
    classify(a, len, &h);
    if (h.kind == MMW_NONE) {
        /* marks nothing holds any more: gone */
        for (gaddr w = a & ~3u; w < a + len; w += 4) {
            mm_watch_hit wh;
            classify(w, 4, &wh);
            if (wh.kind == MMW_NONE)
                heapwatch_unmark(w, w + 4);
        }
        return;
    }
    if (h.kind == MMW_EMPTY_MASTER)
        return;
    pend.a = a;
    pend.len = len > 4 ? 4 : len;
    for (uint32_t i = 0; i < pend.len; i++)
        pend.was[i] = rd8(a + i);
    pend.ppc = g_ppc_mode && !mm_level_68k();
    pend.pc = pend.ppc ? g_ppc.op_pc : g_cpu ? g_cpu->op_pc : 0;
    pend.h = h;
}

/* The processor's store being made (heapwatch_store saw it): the code
 * map's call for it is not the Toolbox's. */
BB_HOST static gaddr cpu_at = 1;
BB_HOST static uint32_t cpu_len;

void heapwatch_store(gaddr a, uint32_t len)
{
    if (pend.len || nhost)
        heapwatch_settle();
    cpu_at = mem_strip(a);
    cpu_len = len;
    gaddr nil = rd32(0); /* writes through a nil handle land round there: told of, harmless */
    if (nil && cpu_at - (nil - NIL_TARGET_SIZE) < 2 * NIL_TARGET_SIZE && nil_logged < 20) {
        bool ppc = g_ppc_mode && !mm_level_68k();
        char ins[256];
        nil_logged++;
        instruction(ppc, ppc ? g_ppc.op_pc : g_cpu ? g_cpu->op_pc : 0, ins, sizeof ins);
        log_printf("heapwatch: %s wrote %u bytes at nil handle's target %+d (through a nil handle: harmless here)\n", ins,
                   len, (int)(cpu_at - nil));
    }
    if (bits) {
        gaddr s = mem_strip(a);
        if (marked(s) || marked(s + len - 1))
            hit(s, len);
    }
    if (next_fn && a - next_lo < next_len)
        next_fn(a, len);
}

/* ------------------------------------------------------------------ */
/* The Toolbox's own writes: the code map's owner CODE_HEAP is told of
 * every write the Toolbox (or a bulk copy) makes into a region holding a
 * heap's structure, before it is made.  The Memory Manager's own are
 * left out (g_mm_own); the rest are judged as the processors' are, once
 * made, and name the call and Blue Box's own code that made them. */

BB_HOST int g_mm_own;
BB_HOST static char call[40]; /* the Toolbox call being made (a copy, not a pointer into a block) */

void heapwatch_call(const char *name) { snprintf(call, sizeof call, "%s", name ? name : ""); }

static void host_record(gaddr a, uint32_t len, const mm_watch_hit *h)
{
    if (nhost >= NHOST)
        return;
    host[nhost].a = a;
    host[nhost].len = len;
    gget(host[nhost].was, a, len);
    host[nhost].h = *h;
    snprintf(host[nhost].call, sizeof host[nhost].call, "%s", call);
    host[nhost].nframes = backtrace(host[nhost].frames, NFRAMES);
    nhost++;
}

static void host_written(gaddr lo, gaddr hi)
{
    if (!bits || g_mm_own || hi <= lo)
        return;
    if (lo == cpu_at && hi - lo == cpu_len) { /* a processor's: seen already */
        cpu_at = 1;
        return;
    }
    for (gaddr w = lo & ~3u; w < hi && w >= (lo & ~3u); w += 4) {
        if (!marked(w))
            continue;
        /* the bytes of this word written */
        gaddr a = w < lo ? lo : w, e = w + 4 < hi ? w + 4 : hi;
        mm_watch_hit h;
        classify(a, e - a, &h);
        if (h.kind != MMW_NONE && h.kind != MMW_EMPTY_MASTER)
            host_record(a, e - a, &h);
    }
}

/* "memmgr.c's tb_SetHandleSize+0x40 <- ..." from a backtrace. */
static void frames_named(void *const *f, int n, char *out, size_t size)
{
    size_t at = 0;
    out[0] = 0;
    for (int i = 2; i < n && at + 1 < size; i++) { /* past host_record and host_written */
        Dl_info di;
        const char *name = "?";
        long off = 0;
        if (dladdr(f[i], &di) && di.dli_sname) {
            name = di.dli_sname;
            off = (long)((char *)f[i] - (char *)di.dli_saddr);
        }
        int k = snprintf(out + at, size - at, "%s%s+%ld", at ? " < " : "", name, off);
        if (k < 0)
            break;
        at += (size_t)k;
    }
}

static void host_judge(int i)
{
    mm_watch_hit *h = &host[i].h;
    bool changed = false;
    gaddr w = host[i].a;
    for (uint32_t k = 0; k < host[i].len; k++)
        if ((h->mask & (1u << k)) && rd8(w + k) != host[i].was[k]) {
            if (!changed)
                w += k; /* the first byte of the structure changed */
            changed = true;
        }
    if (!changed)
        return;
    char blk[128], where[640], what[200];
    frames_named(host[i].frames, host[i].nframes, where, sizeof where);
    switch (h->kind) {
    case MMW_HEADER:
        if (h->prev && h->prev_use) {
            mm_watch_name_block(h->prev, blk, sizeof blk);
            snprintf(what, sizeof what, "%u bytes past the end of %s", w - h->prev_end, blk);
        } else {
            mm_watch_name_block(h->block, blk, sizeof blk);
            snprintf(what, sizeof what, "the header of %s", blk);
        }
        break;
    case MMW_ZONE:
        snprintf(what, sizeof what, "the %s of %s %08X", w - h->zone < 4 ? "bkLim" : "hFstFree", zone_named(h->zone),
                 h->zone);
        break;
    case MMW_MASTER:
        if (mm_watch_master_ok(h->block, w & ~3u))
            return;
        mm_watch_name_block(h->block, blk, sizeof blk);
        snprintf(what, sizeof what, "the master pointer of %s", blk);
        break;
    case MMW_FREE_MASTER:
        snprintf(what, sizeof what, "a free master pointer of %s %08X", zone_named(h->zone), h->zone);
        break;
    case MMW_TAIL:
        mm_watch_name_block(h->block, blk, sizeof blk);
        if (!grace_trap) {
            if (tails_logged++ < 40)
                log_printf("heapwatch: Blue Box's %s wrote at %08X, %u bytes past the end of %s (its unused tail) [%s]\n",
                           host[i].call[0] ? host[i].call : "code", w, w - h->prev_end, blk, where);
            return;
        }
        snprintf(what, sizeof what, "%u bytes past the end of %s (into its grace area)", w - h->prev_end, blk);
        break;
    default:
        return;
    }
    log_printf("heapwatch: Blue Box's %s wrote %08X: %s [%s]\n", host[i].call[0] ? host[i].call : "code", w, what, where);
    if (h->kind == MMW_FREE_MASTER || stops++)
        return;
    if (g_ppc_mode && !mm_level_68k())
        ppc_halt(&g_ppc, "heap damaged at %08X by Blue Box's %s: %s", w, host[i].call[0] ? host[i].call : "code", what);
    else if (g_cpu)
        cpu_halt(g_cpu, "heap damaged at %08X by Blue Box's %s: %s", w, host[i].call[0] ? host[i].call : "code", what);
}

static void host_settle(void)
{
    for (int i = 0; i < nhost; i++)
        host_judge(i);
    nhost = 0;
}

static void host_restored(void) {}

/* ------------------------------------------------------------------ */
/* Setup */

/* After the display sets the store watch: ours over it, the display's
 * passed on. */
void heapwatch_install(void)
{
    if (!g_heapwatch)
        return;
    if (g_watch_fn != heapwatch_store) {
        next_fn = g_watch_fn;
        next_lo = g_watch_lo;
        next_len = g_watch_len;
    } else if (g_watch_lo != 0 || g_watch_len != 0xFFFFFFFFu) { /* the range alone changed (display_reset's) */
        next_lo = g_watch_lo;
        next_len = g_watch_len;
    }
    g_watch_fn = heapwatch_store;
    g_watch_lo = 0;
    g_watch_len = 0xFFFFFFFFu;
}

/* The marks, all clear (fresh pages from the host: clearing 128 MB by
 * hand would commit it). */
static bool fresh_bits(void)
{
    if (bits)
        munmap(bits, BITS_SIZE);
    void *p = mmap(NULL, BITS_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    bits = p == MAP_FAILED ? NULL : p;
    return bits != NULL;
}

BB_HOST static int asked = -1;      /* machine_set_heap_watch's; -1: the environment's */
BB_HOST static int asked_trap = -1; /* machine_set_heap_grace_trap's; -1: the environment's */
void machine_set_heap_watch(int on) { asked = on; }
void machine_set_heap_grace_trap(int on) { asked_trap = on; }

/* machine_boot, before the heaps are made. */
void heapwatch_reset(void)
{
    const char *e = getenv("BLUEBOX_HEAPWATCH");
    const char *et = getenv("BLUEBOX_HEAPWATCH_GRACE_TRAP");
    g_heapwatch = asked >= 0 ? asked > 0 : e && *e && strcmp(e, "0");
    grace_trap = asked_trap >= 0 ? asked_trap > 0 : et && *et && strcmp(et, "0");
    if (grace_trap)
        g_heapwatch = true; /* the trap needs the watch to see the write */
    g_jit_store_pcs = g_heapwatch;
    mm_call_checks_changed();
    pend.len = 0;
    nhost = 0;
    tails_logged = free_logged = nil_logged = stops = 0;
    memset(cache, 0, sizeof cache);
    gen = 1;
    if (!g_heapwatch) {
        if (bits)
            munmap(bits, BITS_SIZE);
        bits = NULL;
        g_code_written[4] = NULL;
        g_code_restored[4] = NULL;
        return;
    }
    if (!fresh_bits()) {
        log_printf("heapwatch: no memory for the marks; not watching\n");
        g_heapwatch = g_jit_store_pcs = false;
        mm_call_checks_changed();
        return;
    }
    g_code_written[4] = host_written; /* CODE_HEAP's */
    g_code_restored[4] = host_restored;
    log_printf("heapwatch: watching the program's stores into the heaps' headers and master pointers\n");
}

/* A snapshot put back: the marks made again from the heaps as they are;
 * a snapshot taken while watching, resumed without, has the display's
 * watch back. */
void heapwatch_after_restore(void)
{
    pend.len = 0;
    gen++;
    if (!g_heapwatch) {
        if (g_watch_fn == heapwatch_store) {
            g_watch_fn = next_fn;
            g_watch_lo = next_lo;
            g_watch_len = next_len;
        }
        return;
    }
    if (!fresh_bits())
        return;
    mm_watch_mark_all();
    heapwatch_install();
}
