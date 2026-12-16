/*
 * BLUEBOX_ALLOCTRACE=<dir>: which of Blue Box's own allocations inside a
 * program's Toolbox calls are transient.  Every pointer and handle taken
 * while a call is being made is noted with its C call site (the return
 * addresses above it) and the call; it is "transient" when it is disposed
 * of before that call returns, "survived" when the call returns with it
 * still there.  Each process writes <dir>/at-<pid>.tsv, one line a site:
 *
 *   kind  allocs  transient  survived  bytes  smallest  largest  call  addr...
 *
 * the addresses as offsets from the executable's header, for atos (the
 * first line says the program and the header's address).  The calls are
 * kept a stack a thread (the Thread Manager's threads make calls of their
 * own while another's waits).  Nothing of this is saved: a debugging aid.
 */
#include <dlfcn.h>
#include <execinfo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <crt_externs.h>
#endif

#include "tb_internal.h"

enum { DEPTH = 8, MAX_THREADS = 32, MAX_FRAMES = 64, MAX_LIVE = 8192, NSITES = 1 << 14 };

typedef struct {
    void *ret[DEPTH];
    const char *call;
    char kind;
    uint64_t allocs, transient, survived, bytes;
    uint32_t smallest, largest;
} site;

typedef struct {
    gaddr addr;
    uint32_t serial;
    int thread;
    int site;
} live;

BB_HOST static int on = -1;
BB_HOST static char path[1024];
BB_HOST static site *sites;
BB_HOST static int nsites;
BB_HOST static live lives[MAX_LIVE];
BB_HOST static int nlive;
BB_HOST static uint64_t untracked, noted;
BB_HOST static uint32_t serial_next;
BB_HOST static struct {
    uint32_t serial;
    const char *name;
} frames[MAX_THREADS][MAX_FRAMES];
BB_HOST static int depth[MAX_THREADS];

static void dump(void);

static bool tracing(void)
{
    if (on < 0) {
        const char *d = getenv("BLUEBOX_ALLOCTRACE");
        on = d && *d;
        if (on) {
            snprintf(path, sizeof path, "%s/at-%d.tsv", d, (int)getpid());
            sites = bb_host_calloc(NSITES, sizeof *sites);
            if (!sites)
                on = 0;
            else
                atexit(dump);
        }
    }
    return on;
}

static int thread_slot(void)
{
    int t = thread_current_index();
    return t < 0 ? 0 : t % MAX_THREADS;
}

bool alloctrace_on(void) { return tracing(); }

void alloctrace_enter(const char *name)
{
    if (!tracing())
        return;
    int t = thread_slot();
    if (depth[t] < MAX_FRAMES) {
        frames[t][depth[t]].serial = ++serial_next;
        frames[t][depth[t]].name = name;
    }
    depth[t]++;
}

static void survived(uint32_t serial)
{
    for (int i = 0; i < nlive;)
        if (lives[i].serial == serial) {
            sites[lives[i].site].survived++;
            lives[i] = lives[--nlive];
        } else {
            i++;
        }
}

void alloctrace_leave(const char *name)
{
    if (!tracing())
        return;
    int t = thread_slot();
    /* The frame that call pushed: any above it left without returning
     * (a call rewound) go with it. */
    int d = depth[t];
    while (d > 0 && (d > MAX_FRAMES || frames[t][d - 1].name != name))
        d--;
    if (d == 0)
        return;
    while (depth[t] >= d) {
        if (depth[t] <= MAX_FRAMES)
            survived(frames[t][depth[t] - 1].serial);
        depth[t]--;
    }
}

static unsigned site_hash(void *const *ret, const char *call, char kind)
{
    uint64_t h = 1469598103934665603ull ^ (uint64_t)kind;
    for (int i = 0; i < DEPTH; i++)
        h = (h ^ (uint64_t)(uintptr_t)ret[i]) * 1099511628211ull;
    h = (h ^ (uint64_t)(uintptr_t)call) * 1099511628211ull;
    return (unsigned)(h ^ (h >> 29)) & (NSITES - 1);
}

void alloctrace_alloc(gaddr addr, uint32_t size, char kind)
{
    if (!tracing() || !addr)
        return;
    int t = thread_slot();
    if (!depth[t] || depth[t] > MAX_FRAMES)
        return;
    void *bt[DEPTH + 1] = { 0 };
    int n = backtrace(bt, DEPTH + 1);
    void *ret[DEPTH] = { 0 };
    for (int i = 1; i < n && i - 1 < DEPTH; i++) /* past this one */
        ret[i - 1] = bt[i];
    const char *call = frames[t][depth[t] - 1].name;
    unsigned k = site_hash(ret, call, kind);
    for (unsigned probes = 0;; probes++, k = (k + 1) & (NSITES - 1)) {
        if (probes == NSITES || nsites >= NSITES * 3 / 4) {
            untracked++;
            return;
        }
        site *s = &sites[k];
        if (!s->allocs) {
            memcpy(s->ret, ret, sizeof ret);
            s->call = call;
            s->kind = kind;
            s->smallest = size;
            nsites++;
            break;
        }
        if (s->call == call && s->kind == kind && !memcmp(s->ret, ret, sizeof ret))
            break;
    }
    site *s = &sites[k];
    s->allocs++;
    s->bytes += size;
    if (size < s->smallest)
        s->smallest = size;
    if (size > s->largest)
        s->largest = size;
    if (nlive == MAX_LIVE) {
        untracked++;
        return;
    }
    lives[nlive++] = (live){ addr, frames[t][depth[t] - 1].serial, t, (int)k };
    if (++noted % 50000 == 0)
        dump();
}

void alloctrace_free(gaddr addr)
{
    if (on <= 0 || !addr)
        return;
    for (int i = nlive - 1; i >= 0; i--)
        if (lives[i].addr == addr) {
            sites[lives[i].site].transient++;
            lives[i] = lives[--nlive];
            return;
        }
}

static void dump(void)
{
    if (on <= 0)
        return;
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    /* The image the Toolbox is in: the program's, or a test bundle. */
    Dl_info info = { 0 };
    dladdr((void *)(uintptr_t)alloctrace_alloc, &info);
    uintptr_t base = (uintptr_t)info.dli_fbase;
#if defined(__APPLE__)
    char **argv = *_NSGetArgv();
    int argc = *_NSGetArgc();
    fprintf(f, "# base %lx untracked %llu image %s program", (unsigned long)base, (unsigned long long)untracked,
            info.dli_fname ? info.dli_fname : "?");
    for (int i = 1; i < argc && i < 3; i++)
        fprintf(f, " %s", argv[i]);
    fprintf(f, "\n");
#endif
    for (int i = 0; i < NSITES; i++) {
        site *s = &sites[i];
        if (!s->allocs)
            continue;
        fprintf(f, "%c\t%llu\t%llu\t%llu\t%llu\t%u\t%u\t%s", s->kind, (unsigned long long)s->allocs,
                (unsigned long long)s->transient, (unsigned long long)s->survived, (unsigned long long)s->bytes,
                s->smallest, s->largest, s->call ? s->call : "?");
        for (int j = 0; j < DEPTH && s->ret[j]; j++)
            fprintf(f, "\t%lx", (unsigned long)((uintptr_t)s->ret[j] - base));
        fprintf(f, "\n");
    }
    fclose(f);
    rename(tmp, path);
}
