/*
 * The shared system heap (PLAN.md M21 phase 2): memory programs shared
 * through the system heap on one Mac, now that each program is its own
 * run.  A run whose shared-heap setting is on maps a host shared memory
 * object (a file beside the runs' sockets, SHARED_SIZE bytes) at the same
 * guest address, SHARED_BASE, as every other such run: its first page
 * holds the Gestalt selectors published there, the rest is a Memory
 * Manager zone made by the first run that maps it.  In such a run the
 * program's own NewPtrSys and NewHandleSys (their traps, or InterfaceLib's
 * names; never the Toolbox's own allocations) come from that zone, a
 * Gestalt selector
 * whose value or procedure lies in it is published, and Gestalt for a
 * selector the run lacks looks there, so a sibling finds the block a
 * program left a pointer to.
 *
 * Every Memory Manager call on the zone, or on a handle in it, holds the
 * file's lock (flock): one run at a time changes it.  A handle's master
 * pointer and its block's header are in the zone, so a run compacting it
 * moves another's unlocked blocks and points their master pointers anew,
 * as one Mac's system heap did, and a block another run locked stays put.
 * The heap lasts as long as a
 * sharing run does: the first to map it after the last has gone finds a
 * fresh one, as a Mac's system heap was after a restart (each run holds a
 * shared lock on "shared-heap.users" for its life).
 *
 * Code another run writes there: the region is the code map's owner
 * CODE_SHARED in each sharing run, so every store into it (the processors'
 * and the Toolbox's) counts a change of its 64K chunk in the first page's
 * table; a run looking at the heap (taking its lock: a Gestalt lookup, a
 * Memory Manager call on it, an event call) drops its translations of the
 * chunks whose count moved since it last looked, as for self-modifying
 * code.  (A program that changed code for a sibling told it some way, and
 * that way goes through one of those.)
 *
 * Snapshots: nothing saved changes.  The region is in the arena, so a
 * sharing run hibernates with it as it is, and resumed keeps it as its
 * own private memory: it no longer shares (on is a host static, false
 * after a resume).
 */
#include <errno.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "machine.h"
#include "ppc.h"
#include "tb_internal.h"

#define SHARED_BASE 0xE0000000u
#define SHARED_SIZE (8u << 20)
#define SHARED_ZONE (SHARED_BASE + 0x1000u)
#define MAGIC 0x42427368u /* 'BBsh' */
enum { H_MAGIC = 0, H_VERSION = 4, H_COUNT = 8, H_ENTRIES = 16, MAX_SELECTORS = 128, ENTRY = 12 };
/* The changes counted per chunk, after the selectors. */
enum { H_CHANGES = 0x800, CHUNK_SHIFT = 16, CHUNKS = SHARED_SIZE >> CHUNK_SHIFT };
enum { KIND_VALUE = 1, KIND_PROC = 2 };

BB_HOST static bool on;
BB_HOST static int fd = -1, users_fd = -1, depth;
BB_HOST static uint32_t seen[CHUNKS]; /* each chunk's count when this run last looked */

static _Atomic uint32_t *changes(void) { return (_Atomic uint32_t *)gptr(SHARED_BASE + H_CHANGES); }

/* The code map's CODE_SHARED owner: this run stored into [lo, hi).  Its
 * own translations went with the store (their owners were told); the
 * others' go when they look.  A count that moved under this run meanwhile
 * stays unseen, so its next look still drops what it has there. */
static void shared_written(gaddr lo, gaddr hi)
{
    if (!on || hi <= SHARED_ZONE || lo >= SHARED_BASE + SHARED_SIZE)
        return;
    if (lo < SHARED_ZONE)
        lo = SHARED_ZONE;
    if (hi > SHARED_BASE + SHARED_SIZE)
        hi = SHARED_BASE + SHARED_SIZE;
    for (uint32_t c = (lo - SHARED_BASE) >> CHUNK_SHIFT; c <= (hi - 1 - SHARED_BASE) >> CHUNK_SHIFT; c++) {
        uint32_t was = atomic_fetch_add(&changes()[c], 1);
        if (seen[c] == was)
            seen[c] = was + 1;
    }
}

/* What other runs changed since this one last looked: its translations
 * of those chunks go (the translators' and the 68020's cache's). */
void sharedheap_poll(void)
{
    if (!on)
        return;
    for (uint32_t c = 0; c < CHUNKS; c++) {
        uint32_t now = atomic_load(&changes()[c]);
        if (now != seen[c]) {
            seen[c] = now;
            mem_code_changed(SHARED_BASE + (c << CHUNK_SHIFT), 1u << CHUNK_SHIFT, CODE_PPC | CODE_68K | CODE_ICACHE);
            LOGF(LOG_MEM, "shared system heap: %08X changed by another run\n", SHARED_BASE + (c << CHUNK_SHIFT));
        }
    }
}

const char *aem_socket_folder(void);

/* At exit: this run lets go of the heap's files, so a run that is the last
 * can remove them (sharedheap_unused_unlink). */
void sharedheap_release(void)
{
    if (users_fd >= 0)
        close(users_fd); /* its shared lock goes with it */
    if (fd >= 0)
        close(fd);
    fd = users_fd = -1;
}

/* Remove the heap's files in the folder when no run holds a lock on them;
 * true if they are gone (or never were). */
bool sharedheap_unused_unlink(const char *folder)
{
    char path[600], users[620];
    snprintf(path, sizeof path, "%s/shared-heap", folder);
    snprintf(users, sizeof users, "%s.users", path);
    int u = open(users, O_RDWR | O_CLOEXEC);
    if (u < 0)
        return errno == ENOENT;
    bool alone = flock(u, LOCK_EX | LOCK_NB) == 0;
    if (alone) {
        unlink(path);
        unlink(users);
    }
    close(u);
    return alone;
}

/* A save point about to be put back in this process: the restore writes
 * the save point's copy of the region over it, which here is every
 * sharing run's heap.  So this run leaves the sharing first, as a resumed
 * run has left it, keeping what the heap holds now as its own (should the
 * restore fail, it goes on with it). */
void sharedheap_before_restore(void)
{
    if (!on)
        return;
    uint8_t *now = bb_host_malloc(SHARED_SIZE);
    if (now) {
        sharedheap_lock();
        memcpy(now, gptr(SHARED_BASE), SHARED_SIZE);
        sharedheap_unlock();
    }
    sharedheap_reset();
    if (now)
        memcpy(gptr(SHARED_BASE), now, SHARED_SIZE);
    bb_host_free(now);
    LOGF(LOG_MEM, "shared system heap: left for a save point put back (the run's own now)\n");
}

bool sharedheap_on(void) { return on; }
bool sharedheap_contains(gaddr a) { return on && a >= SHARED_ZONE && a < SHARED_BASE + SHARED_SIZE; }
gaddr shared_heap_zone(void) { return on ? SHARED_ZONE : 0; }

void sharedheap_lock(void)
{
    if (on && depth++ == 0) {
        while (flock(fd, LOCK_EX) != 0 && errno == EINTR) {
        }
        sharedheap_poll();
    }
}

void sharedheap_unlock(void)
{
    if (on && depth > 0 && --depth == 0)
        flock(fd, LOCK_UN);
}

/* A fresh machine: the arena was mapped again, so the region with it. */
void sharedheap_reset(void)
{
    if (on) { /* the region the arena's own again */
        mmap(gptr(SHARED_BASE), SHARED_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        mem_code_unmark(SHARED_BASE, SHARED_BASE + SHARED_SIZE, CODE_SHARED);
    }
    g_code_written[5] = NULL;
    if (fd >= 0)
        close(fd);
    if (users_fd >= 0)
        close(users_fd);
    fd = users_fd = -1;
    on = false;
    depth = 0;
}

bool machine_share_system_heap(void)
{
    if (on)
        return true;
    if (g_mem_24bit) /* no room in a 24-bit space */
        return false;
    char path[600], users[620];
    snprintf(path, sizeof path, "%s/shared-heap", aem_socket_folder());
    snprintf(users, sizeof users, "%s.users", path);
    users_fd = open(users, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0 || users_fd < 0) {
        sharedheap_reset();
        return false;
    }
    flock(fd, LOCK_EX);
    /* No other run has it: a fresh heap, as after a restart. */
    bool alone = flock(users_fd, LOCK_EX | LOCK_NB) == 0;
    struct stat st;
    if (alone || fstat(fd, &st) != 0 || st.st_size < (off_t)SHARED_SIZE) {
        if (ftruncate(fd, 0) != 0 || ftruncate(fd, SHARED_SIZE) != 0) {
            flock(fd, LOCK_UN);
            sharedheap_reset();
            return false;
        }
    }
    if (mmap(gptr(SHARED_BASE), SHARED_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) {
        flock(fd, LOCK_UN);
        sharedheap_reset();
        return false;
    }
    if (rd32(SHARED_BASE + H_MAGIC) != MAGIC) {
        gmemset(SHARED_BASE, 0, 0x1000);
        mm_init_zone(SHARED_ZONE, SHARED_BASE + SHARED_SIZE - 16, 0);
        wr32(SHARED_BASE + H_VERSION, 1);
        wr32(SHARED_BASE + H_MAGIC, MAGIC);
    }
    mm_add_subzone(SHARED_ZONE);
    flock(users_fd, LOCK_SH); /* held for this run's life */
    for (uint32_t c = 0; c < CHUNKS; c++)
        seen[c] = atomic_load(&changes()[c]);
    g_code_written[5] = shared_written; /* CODE_SHARED's */
    mem_code_mark(SHARED_ZONE, SHARED_BASE + SHARED_SIZE, CODE_SHARED);
    flock(fd, LOCK_UN);
    on = true;
    LOGF(LOG_MEM, "shared system heap at %08X (%s)\n", SHARED_ZONE, path);
    return true;
}

/* The program's NewPtrSys and NewHandleSys: in the shared zone. */
gaddr sharedheap_new_ptr(uint32_t size, bool clear)
{
    sharedheap_lock();
    gaddr p = mm_new_ptr_in(SHARED_ZONE, size, clear);
    sharedheap_unlock();
    LOGF(LOG_MEM, "NewPtrSys(%u) -> %08X, shared\n", size, p);
    return p;
}

gaddr sharedheap_new_handle(uint32_t size, bool clear)
{
    sharedheap_lock();
    gaddr h = mm_new_handle_in(SHARED_ZONE, size, clear);
    sharedheap_unlock();
    LOGF(LOG_MEM, "NewHandleSys(%u) -> %08X, shared\n", size, h);
    return h;
}

/* Whether this call is the program's own NewPtrSys or NewHandleSys, from
 * its 68k trap ($A51E or $A522, $A71E or $A722 with the clear bit; trap
 * is $1E or $22): not one the Toolbox makes for itself inside another
 * call. */
bool sharedheap_for_program_trap(uint16_t trap)
{
    if (!on || !g_cpu)
        return false;
    uint16_t w = rd16(g_cpu->op_pc);
    return (w & 0xF9FF) == (0xA100 | trap) && (w & 0x0400);
}

/* ---- Gestalt ---- */

static gaddr entry_at(uint32_t i) { return SHARED_BASE + H_ENTRIES + i * ENTRY; }

void sharedheap_publish_gestalt(uint32_t selector, uint32_t value, bool proc)
{
    if (!sharedheap_contains(value))
        return;
    sharedheap_lock();
    uint32_t n = rd32(SHARED_BASE + H_COUNT), i = 0;
    while (i < n && rd32(entry_at(i)) != selector)
        i++;
    if (i < MAX_SELECTORS) {
        wr32(entry_at(i), selector);
        wr32(entry_at(i) + 4, proc ? KIND_PROC : KIND_VALUE);
        wr32(entry_at(i) + 8, value);
        if (i == n)
            wr32(SHARED_BASE + H_COUNT, n + 1);
    }
    sharedheap_unlock();
}

/* A selector another sharing run published: its value, or its procedure. */
bool sharedheap_gestalt(uint32_t selector, uint32_t *value, bool *proc)
{
    if (!on)
        return false;
    sharedheap_lock();
    uint32_t n = rd32(SHARED_BASE + H_COUNT);
    bool found = false;
    for (uint32_t i = 0; i < n && i < MAX_SELECTORS && !found; i++)
        if (rd32(entry_at(i)) == selector) {
            *proc = rd32(entry_at(i) + 4) == KIND_PROC;
            *value = rd32(entry_at(i) + 8);
            found = true;
        }
    sharedheap_unlock();
    return found;
}

/* InterfaceLib's NewPtrSys and NewPtrSysClear: the program's own, so in
 * the shared zone when this run shares (else as the Memory Manager's). */
static void ppc_new_ptr_sys(ppc_cpu *c, bool clear)
{
    int32_t size = (int32_t)c->gpr[3];
    c->gpr[3] = on && size >= 0 ? sharedheap_new_ptr((uint32_t)size, clear) : tb_NewPtr(size, true, clear);
    c->pc = c->lr;
}
static void ppc_NewPtrSys(ppc_cpu *c) { ppc_new_ptr_sys(c, false); }
static void ppc_NewPtrSysClear(ppc_cpu *c) { ppc_new_ptr_sys(c, true); }

static void ppc_new_handle_sys(ppc_cpu *c, bool clear)
{
    int32_t size = (int32_t)c->gpr[3];
    c->gpr[3] = on && size >= 0 ? sharedheap_new_handle((uint32_t)size, clear) : tb_NewHandle(size, true, clear);
    c->pc = c->lr;
}
static void ppc_NewHandleSys(ppc_cpu *c) { ppc_new_handle_sys(c, false); }
static void ppc_NewHandleSysClear(ppc_cpu *c) { ppc_new_handle_sys(c, true); }

void (*sharedheap_export_fn(const char *name))(ppc_cpu *)
{
    if (!strcmp(name, "NewPtrSys"))
        return ppc_NewPtrSys;
    if (!strcmp(name, "NewPtrSysClear"))
        return ppc_NewPtrSysClear;
    if (!strcmp(name, "NewHandleSys"))
        return ppc_NewHandleSys;
    if (!strcmp(name, "NewHandleSysClear"))
        return ppc_NewHandleSysClear;
    return NULL;
}
