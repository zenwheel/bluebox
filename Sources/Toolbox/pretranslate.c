/*
 * Ahead-of-time translation (`bluebox pretranslate`, and `bluebox install`
 * through it): the launched program's code translated before it runs, into
 * the JITs' persistent cache, so its first run starts with what a run
 * would otherwise translate as it goes.
 *
 * The program is launched as for a run (its fragments prepared, or its A5
 * world and jump table made) but not started.  From its entry points the
 * blocks are translated as the dispatcher would translate them (the same
 * translator, the same cache records), and what each block can go on to
 * is followed: its branch targets, the instruction after a conditional
 * branch or a call, what follows an instruction the interpreter runs.
 * Indirect jumps are not followed; their targets come from the entry
 * points where they are known.
 *
 * PowerPC: every fragment loaded from a file, from its main, init and term
 * routines, its exports, and the words of its data section that point into
 * its code (transition vectors and tables of routines: the loader's
 * relocations put the code's address there).
 *
 * 68k: each segment the jump table names, loaded in turn as LoadSeg would,
 * from its jump table entries; and the application's other code resources
 * (WDEF, CDEF, MDEF, LDEF, MBDF and PACK from their first byte, a DRVR
 * from its five routines).  Calls between segments go through the jump
 * table, A5-relative, and so are not followed; their targets are entries.
 * Code a program copies, unpacks or patches before it runs it (segments
 * a GetResource patch expands, the far model's segments, which LoadSeg
 * relocates) is translated as it is in the file, and those blocks are not
 * used when the code differs at run time: their records simply don't match.
 */
#include <stdio.h>
#include <string.h>

#include "ppc.h"
#include "tb_internal.h"

/* Blocks made at most, whatever the program, and the cache file's size it
 * stops at: a big program's whole code (Photoshop 6's, half a million
 * blocks) is many times what a run uses, and the walk is breadth first, so
 * what it leaves out is what is furthest from the entry points. */
enum { MAX_BLOCKS = 1 << 18 };
#define MAX_CACHE_BYTES (32ull << 20)

typedef struct walk {
    uint32_t *queue;
    size_t head, nqueue, capqueue; /* first in, first out: what is nearest the entry points first */
    uint32_t *seen; /* open addressing, 0 empty (stored +1) */
    size_t capseen, nseen;
    uint32_t lo, hi; /* the code being walked */
    uint64_t blocks, markers, bytes;
    bool ppc, full;
} walk;

/* Whether there is room left (looked at every so often). */
static bool room(walk *w)
{
    if (w->blocks + w->markers >= MAX_BLOCKS || w->full)
        return false;
    if ((w->blocks & 1023) == 1023) {
        uint64_t records, bytes;
        machine_jit_cache_counts(w->ppc, &records, &bytes);
        w->full = bytes >= MAX_CACHE_BYTES;
    }
    return !w->full;
}

static bool seen_add(walk *w, uint32_t a)
{
    if (2 * (w->nseen + 1) > w->capseen) {
        size_t cap = w->capseen ? 2 * w->capseen : 1 << 16;
        uint32_t *n = bb_host_calloc(cap, sizeof *n);
        if (!n)
            return false;
        for (size_t i = 0; i < w->capseen; i++)
            if (w->seen[i])
                for (size_t k = (w->seen[i] * 2654435761u) & (cap - 1);; k = (k + 1) & (cap - 1))
                    if (!n[k]) {
                        n[k] = w->seen[i];
                        break;
                    }
        bb_host_free(w->seen);
        w->seen = n;
        w->capseen = cap;
    }
    uint32_t v = a + 1;
    for (size_t k = (v * 2654435761u) & (w->capseen - 1);; k = (k + 1) & (w->capseen - 1)) {
        if (w->seen[k] == v)
            return false;
        if (!w->seen[k]) {
            w->seen[k] = v;
            w->nseen++;
            return true;
        }
    }
}

static void push(walk *w, uint32_t a)
{
    if (a < w->lo || a >= w->hi || !seen_add(w, a))
        return;
    if (w->head && w->head == w->nqueue)
        w->head = w->nqueue = 0;
    if (w->nqueue == w->capqueue && w->head > w->capqueue / 2) {
        memmove(w->queue, w->queue + w->head, (w->nqueue - w->head) * sizeof *w->queue);
        w->nqueue -= w->head;
        w->head = 0;
    }
    if (w->nqueue == w->capqueue) {
        size_t cap = w->capqueue ? 2 * w->capqueue : 4096;
        uint32_t *q = bb_host_realloc(w->queue, cap * sizeof *q);
        if (!q)
            return;
        w->queue = q;
        w->capqueue = cap;
    }
    w->queue[w->nqueue++] = a;
}

static void push_root(gaddr a, void *ctx) { push(ctx, a); }

static void walk_free(walk *w)
{
    bb_host_free(w->queue);
    bb_host_free(w->seen);
}

/* ------------------------------------------------------------------ */
/* PowerPC */

static void ppc_follow(walk *w, uint32_t pc, uint32_t len, uint32_t ninsn)
{
    if (!ninsn) {
        /* The interpreter runs it: what follows a system call, a trap or
         * a native call is reached again. */
        uint32_t op = rd32(pc), opcd = op >> 26;
        if (opcd == 17 || opcd == 3 || (opcd == 31 && (op >> 1 & 0x3FF) == 4) || op == PPC_NATIVE_OP)
            push(w, pc + 4);
        return;
    }
    uint32_t last = pc + 4 * (ninsn - 1), op = rd32(last), opcd = op >> 26;
    bool link = op & 1;
    if (opcd == 18) { /* b */
        int32_t li = (int32_t)(op << 6) >> 6 & ~3;
        push(w, (op & 2) ? (uint32_t)li : last + (uint32_t)li);
        if (link)
            push(w, last + 4);
    } else if (opcd == 16) { /* bc */
        int32_t bd = (int16_t)(op & 0xFFFC);
        push(w, (op & 2) ? (uint32_t)bd : last + (uint32_t)bd);
        push(w, last + 4);
    } else if (opcd == 19 && ((op >> 1 & 0x3FF) == 16 || (op >> 1 & 0x3FF) == 528)) { /* bclr, bcctr */
        uint32_t bo = op >> 21 & 31;
        if (link || (bo & 0x14) != 0x14) /* a call, or a branch that may not be taken */
            push(w, last + 4);
    } else {
        push(w, pc + len); /* ended at the block limit or before what the interpreter runs */
    }
}

static void walk_run_ppc(walk *w)
{
    while (w->head < w->nqueue && room(w)) {
        uint32_t pc = w->queue[w->head++], ninsn;
        uint32_t len = ppc_jit_pretranslate(pc, &ninsn);
        if (!len)
            continue;
        if (ninsn) {
            w->blocks++;
            w->bytes += len;
        } else {
            w->markers++;
        }
        ppc_follow(w, pc, len, ninsn);
    }
}

static void pretranslate_ppc(walk *w)
{
    gaddr code;
    uint32_t size;
    for (int i = 0; ; i++) {
        w->head = w->nqueue = 0;
        w->lo = 0;
        w->hi = UINT32_MAX;
        if (!cfm_fragment_code(i, &code, &size, push_root, w))
            break;
        if (!size)
            continue;
        /* (roots were queued before the bounds were known: keep those inside) */
        size_t k = 0;
        for (size_t j = 0; j < w->nqueue; j++)
            if (w->queue[j] - code < size)
                w->queue[k++] = w->queue[j];
        w->nqueue = k;
        w->lo = code;
        w->hi = code + size;
        walk_run_ppc(w);
    }
}

/* ------------------------------------------------------------------ */
/* 68k */

static void m68k_follow(walk *w, cpu68k *c, uint32_t pc, uint32_t len, uint32_t ninsn)
{
    char text[128];
    if (!ninsn) {
        /* The interpreter runs it: past an A-line trap, a TRAP, the FPU. */
        uint16_t op = rd16(pc);
        if ((op & 0xF000) == 0xA000 || (op & 0xFFF0) == 0x4E40 || (op & 0xF000) == 0xF000) {
            int n = cpu_disasm(pc, text, sizeof text);
            if (n > 0)
                push(w, pc + (uint32_t)n);
        }
        return;
    }
    uint32_t last = pc;
    for (uint32_t i = 0; i + 1 < ninsn; i++) {
        int n = cpu_disasm(last, text, sizeof text);
        if (n <= 0)
            return;
        last += (uint32_t)n;
    }
    int n = cpu_disasm(last, text, sizeof text);
    if (n <= 0 || last + (uint32_t)n != pc + len) {
        push(w, pc + len);
        return;
    }
    uint32_t next = last + (uint32_t)n;
    uint16_t op = rd16(last);
    (void)c;
    if ((op & 0xF000) == 0x6000) { /* Bcc, BRA, BSR */
        int32_t d = (int8_t)(op & 0xFF);
        if ((op & 0xFF) == 0)
            d = (int16_t)rd16(last + 2);
        else if ((op & 0xFF) == 0xFF)
            d = (int32_t)rd32(last + 2);
        push(w, last + 2 + (uint32_t)d);
        if ((op & 0x0F00) != 0) /* all but BRA go on */
            push(w, next);
    } else if ((op & 0xF0F8) == 0x50C8) { /* DBcc */
        push(w, last + 2 + (uint32_t)(int16_t)rd16(last + 2));
        push(w, next);
    } else if ((op & 0xFF80) == 0x4E80) { /* JSR, JMP */
        if ((op & 0x3F) == 0x3A) /* (d16,PC) */
            push(w, last + 2 + (uint32_t)(int16_t)rd16(last + 2));
        if (!(op & 0x40)) /* JSR returns */
            push(w, next);
    } else if (op != 0x4E75 && op != 0x4E74 && op != 0x4E77) { /* not RTS, RTD, RTR */
        push(w, pc + len);
    }
}

static void walk_code_68k(walk *w, cpu68k *c, uint32_t lo, uint32_t hi)
{
    w->lo = lo;
    w->hi = hi;
    while (w->head < w->nqueue && room(w)) {
        uint32_t pc = w->queue[w->head++], ninsn;
        uint32_t len = cpu_jit_pretranslate(c, pc, &ninsn);
        if (!len)
            continue;
        if (ninsn) {
            w->blocks++;
            w->bytes += len;
        } else {
            w->markers++;
        }
        m68k_follow(w, c, pc, len, ninsn);
    }
}

/* A resource's data as the processor would see the address (24-bit flags
 * in the master pointer's top byte cleared). */
static gaddr res_code(gaddr h)
{
    gaddr p = rd32(h);
    return rd32(LM_CurrentA5) < GA_A5WORLD_TOP_24 ? p & 0x00FFFFFFu : p;
}

/* A fresh walk over [lo, hi): what was seen before belongs to other code
 * that may have been where this is now. */
static void walk_reset(walk *w)
{
    w->head = w->nqueue = 0;
    if (w->seen)
        memset(w->seen, 0, w->capseen * sizeof *w->seen);
    w->nseen = 0;
}

static void pretranslate_68k(walk *w, cpu68k *c)
{
    gaddr jt = 0;
    uint32_t jt_size = seg_jump_table(&jt);
    int16_t saved_map = (int16_t)rd16(LM_CurMap);
    wr16(LM_CurMap, rd16(LM_CurApRefNum));
    /* Segments, from their jump table entries (offset, MOVE.W #seg,-(SP), _LoadSeg). */
    for (int seg = 1; seg < 0x8000 && jt_size; seg++) {
        bool named = false;
        for (gaddr e = jt; e + 8 <= jt + jt_size && !named; e += 8)
            named = rd16(e + 2) == 0x3F3C && (int16_t)rd16(e + 4) == seg && rd16(e + 6) == 0xA9F0;
        if (!named)
            continue;
        gaddr h = tb_Get1Resource((int32_t)fourcc("CODE"), (int16_t)seg);
        if (!h || !rd32(h))
            continue;
        tb_HLock(h);
        gaddr code = res_code(h);
        uint32_t size = (uint32_t)tb_GetHandleSize(h);
        walk_reset(w);
        w->lo = code;
        w->hi = code + size;
        if (size >= 4 && rd16(code) != 0xFFFF && rd16(code) != 0xA89F) /* not the far model, not compressed */
            for (gaddr e = jt; e + 8 <= jt + jt_size; e += 8)
                if (rd16(e + 2) == 0x3F3C && (int16_t)rd16(e + 4) == seg && rd16(e + 6) == 0xA9F0)
                    push(w, code + 4 + rd16(e));
        walk_code_68k(w, c, code, code + size);
        tb_HUnlock(h);
        tb_ReleaseResource(h);
    }
    /* The application's other code resources. */
    static const char *const types[] = { "WDEF", "CDEF", "MDEF", "LDEF", "MBDF", "PACK", "DRVR" };
    for (unsigned t = 0; t < sizeof types / sizeof types[0]; t++) {
        int32_t type = (int32_t)fourcc(types[t]);
        int n = tb_Count1Resources(type);
        for (int i = 1; i <= n; i++) {
            gaddr h = tb_Get1IndResource(type, (int16_t)i);
            if (!h || !rd32(h))
                continue;
            tb_HLock(h);
            gaddr code = res_code(h);
            uint32_t size = (uint32_t)tb_GetHandleSize(h);
            walk_reset(w);
            w->lo = code;
            w->hi = code + size;
            if (t == 6) { /* a driver's open, prime, control, status and close */
                for (uint32_t k = 0; k < 5 && 8 + 2 * k + 2 <= size; k++)
                    if (rd16(code + 8 + 2 * k))
                        push(w, code + rd16(code + 8 + 2 * k));
            } else {
                push(w, code);
            }
            walk_code_68k(w, c, code, code + size);
            tb_HUnlock(h);
            tb_ReleaseResource(h);
        }
    }
    wr16(LM_CurMap, (uint16_t)saved_map);
}

bool machine_pretranslate(char *summary, size_t len)
{
    if (!machine_jit_on()) {
        snprintf(summary, len, "the JIT is off: nothing to translate");
        return false;
    }
    walk w;
    memset(&w, 0, sizeof w);
    w.ppc = g_ppc_mode;
    const char *cpu = g_ppc_mode ? "PowerPC" : "68k";
    if (g_ppc_mode)
        pretranslate_ppc(&w);
    else
        pretranslate_68k(&w, g_cpu);
    walk_free(&w);
    uint64_t records = 0, bytes = 0;
    machine_jit_cache_counts(g_ppc_mode, &records, &bytes);
    machine_jit_cache_close(); /* (its index written) */
    snprintf(summary, len, "%s: %llu blocks (%llu bytes of code)%s, the cache now %llu blocks in %.1f MB", cpu,
             (unsigned long long)w.blocks, (unsigned long long)w.bytes, w.full ? ", stopped at the cache's size" : "",
             (unsigned long long)records, (double)bytes / 1e6);
    return true;
}
