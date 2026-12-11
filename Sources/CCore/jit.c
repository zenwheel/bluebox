#include "jit.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

#if defined(__aarch64__) || defined(__arm64__)
#define JIT_A64_HOST 1
#elif defined(__x86_64__)
#define JIT_X64_HOST 1
#include "jit_x64.h"
#endif

BB_HOST bool g_jit_store_pcs;

/* ------------------------------------------------------------------ */
/* Executable memory (on an Intel Mac one MAP_JIT region, writable and
 * executable at once: only Apple silicon switches it per thread) */

bool jit_code_init(jit_code *j, size_t size)
{
    if (j->base)
        return true;
#if defined(__APPLE__)
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
    if (p == MAP_FAILED)
        return false;
    j->base = p;
    j->size = size;
    j->used = 0;
    return true;
}

void *jit_code_alloc(jit_code *j, size_t n)
{
    n = (n + 3) & ~(size_t)3;
    if (j->used + n > j->size)
        return NULL;
    void *p = j->base + j->used;
    j->used += n;
    return p;
}

#if !defined(__APPLE__)
/* The pages [p, p+n) covers, as mprotect wants them. */
static void code_protect(void *p, size_t n, int prot)
{
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t lo = (uintptr_t)p & ~(page - 1), hi = ((uintptr_t)p + n + page - 1) & ~(page - 1);
    mprotect((void *)lo, hi - lo, prot);
}
#endif

void jit_code_write_begin(jit_code *j, void *p, size_t n)
{
    (void)j;
#if defined(__APPLE__) && defined(JIT_X64_HOST)
    (void)p, (void)n;
#elif defined(__APPLE__)
    (void)p, (void)n;
    pthread_jit_write_protect_np(0);
#else
    code_protect(p, n, PROT_READ | PROT_WRITE);
#endif
}

void jit_code_write_end(jit_code *j, void *p, size_t n)
{
#if defined(__APPLE__) && defined(JIT_X64_HOST)
    (void)j, (void)p, (void)n; /* (x86 needs no instruction cache flush) */
#elif defined(__APPLE__)
    (void)j;
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(p, n);
#else
    (void)j;
    code_protect(p, n, PROT_READ | PROT_EXEC);
#if defined(JIT_A64_HOST)
    __builtin___clear_cache((char *)p, (char *)p + n);
#else
    (void)p, (void)n;
#endif
#endif
}

/* ------------------------------------------------------------------ */
/* The persistent translation cache
 *
 * Data file layout (host byte order; the file is only read by the build
 * that wrote it): a header of the magic "BBJT", a format number and the
 * translator's build identity, then records of
 *   magic "BLK2", pc, ninsn, guest_len, body_len, flags, key (8 bytes),
 *   a check of all that and what follows (8 bytes), the guest code
 *   (guest_len bytes, padded to 4), the body (body_len bytes).
 * A record cut short (a run that ended while writing) ends the file.
 * Runs only add to it, a record a write, so runs adding at once don't mix
 * theirs; one replaced (cut short, or started again) is a new file renamed
 * over it, and runs that have the old one keep that.
 *
 * Records are found by their key, a hash of the guest code; several may
 * share one (the same code with other code after it, or kept for another
 * address).  So that a big file (a program translated ahead of time) costs
 * little to open, an index file beside it (name.idx) holds every record's
 * key and place up to some point, sorted by key with a table by the key's
 * top 16 bits: records are read from the file only when their key is
 * looked for, and checked then.  Records past the index's end are read
 * when the file is opened, and the index is written again when many were.
 *
 * A file grows by what each run translates that it didn't have (code that
 * changed, or followed by other code), so one past CACHE_MAX bytes is
 * started again, and a run stops adding to it there. */

enum { CACHE_FORMAT = 2, BUCKETS = 1 << 16, REC_HDR = 40, FIRST = 1 << 16, IDX_HDR = 32, REINDEX = 4096 };
#define CACHE_MAX (256L << 20)

#define HDR_MAGIC 0x544A4242u /* "BBJT" */
#define REC_MAGIC 0x324B4C42u /* "BLK2" */
#define IDX_MAGIC 0x494A4242u /* "BBJI" */

typedef struct rec_node {
    jit_cache_rec r;
    bool owned; /* added in this run: guest and body in one block from REC_HDR before guest */
    int8_t state; /* 0: its check not yet made (records read are checked when first found), 1 good, -1 bad */
    uint64_t check;
    struct rec_node *next;
} rec_node;

/* Nodes are made in chunks (a file read holds tens of thousands). */
enum { CHUNK = 4096 };
typedef struct node_chunk {
    struct node_chunk *next;
    size_t used;
    rec_node n[CHUNK];
} node_chunk;

/* An index entry: a record's key, and where it is in the data file. */
typedef struct idx_ent {
    uint64_t key;
    uint32_t off, whole;
} idx_ent;

struct jit_cache {
    int fd;    /* the data file, appended to */
    char path[1200];
    uint32_t hdr[4];
    long size; /* of the data file, as far as this run knows */
    uint8_t *map; /* the data file as opened (mapped) */
    size_t map_len;
    /* The index as opened: entries, the first of each top 16 bits of key
     * (FIRST + 1), and a bit per entry once made a node. */
    uint8_t *imap;
    size_t imap_len;
    const uint32_t *first;
    const idx_ent *ents;
    uint32_t nents;
    uint8_t *faulted;
    /* Records the index doesn't hold (read past its end, or added). */
    idx_ent *extra;
    size_t nextra, capextra, indexed_extra;
    /* Records added, not yet written: written together when WBUF bytes
     * have gathered, when the cache is closed, and when the process exits
     * (a run that ends in the middle of them loses those). */
    uint8_t *wbuf;
    size_t wlen, wcap, wfirst; /* wfirst: the first extra entry they hold */
    uint32_t covered; /* every record before here is in the index or extra */
    bool gap;         /* another run's records came between ours */
    uint64_t records;
    node_chunk *chunks;
    rec_node *buckets[BUCKETS];
};

static unsigned bucket(uint64_t key) { return (unsigned)(key * 0x9E3779B97F4A7C15ull >> 48); }
static uint32_t pad4(uint32_t n) { return (n + 3) & ~3u; }

/* A hash of n bytes (n a multiple of 4), a word at a time: the records'
 * checks cover their host code too, kilobytes. */
static uint64_t words_hash(const uint8_t *p, size_t n, uint64_t h)
{
    for (size_t i = 0; i < n; i += 4) {
        uint32_t w;
        memcpy(&w, p + i, 4);
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 31;
    }
    return h;
}

static uint64_t rec_check(const jit_cache_rec *r)
{
    uint32_t f[5] = { r->pc, r->ninsn, r->guest_len, r->body_len, r->flags };
    uint64_t h = words_hash((const uint8_t *)f, sizeof f, r->key);
    h = jit_hash(r->guest, r->guest_len, h);
    return words_hash(r->body, r->body_len & ~3u, h ^ r->body_len);
}

static void insert(jit_cache *c, const jit_cache_rec *r, bool owned, uint64_t check)
{
    if (!c->chunks || c->chunks->used == CHUNK) {
        node_chunk *k = bb_host_malloc(sizeof *k);
        if (!k) {
            if (owned)
                bb_host_free((void *)(r->guest - REC_HDR));
            return;
        }
        k->next = c->chunks;
        k->used = 0;
        c->chunks = k;
    }
    rec_node *n = &c->chunks->n[c->chunks->used++];
    unsigned b = bucket(r->key);
    n->r = *r;
    n->owned = owned;
    n->state = owned ? 1 : 0;
    n->check = check;
    n->next = c->buckets[b];
    c->buckets[b] = n;
}

/* The record at off in the mapped data file (whole bytes), as a node;
 * false if what is there isn't one. */
static bool insert_mapped(jit_cache *c, uint32_t off, uint32_t whole, uint64_t want_key, bool any_key)
{
    if ((size_t)off + REC_HDR > c->map_len || (size_t)off + whole > c->map_len)
        return false;
    const uint8_t *p = c->map + off;
    uint32_t f[6];
    uint64_t key, check;
    memcpy(f, p, sizeof f);
    memcpy(&key, p + 24, 8);
    memcpy(&check, p + 32, 8);
    if (f[0] != REC_MAGIC || f[3] > 0x10000 || f[4] > 0x100000 || REC_HDR + pad4(f[3]) + f[4] != whole ||
        (!any_key && key != want_key))
        return false;
    jit_cache_rec r = { key, f[1], f[2], f[3], f[5], f[4], p + REC_HDR, p + REC_HDR + pad4(f[3]) };
    insert(c, &r, false, check);
    return true;
}

static void add_extra(jit_cache *c, uint64_t key, uint32_t off, uint32_t whole)
{
    if (c->nextra == c->capextra) {
        size_t cap = c->capextra ? 2 * c->capextra : 1024;
        idx_ent *e = bb_host_realloc(c->extra, cap * sizeof *e);
        if (!e)
            return;
        c->extra = e;
        c->capextra = cap;
    }
    c->extra[c->nextra++] = (idx_ent){ key, off, whole };
    c->records++;
}

static void mkdirs(const char *dir)
{
    char path[1024];
    snprintf(path, sizeof path, "%s", dir);
    for (char *p = path + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(path, 0755);
            *p = '/';
        }
    mkdir(path, 0755);
}

/* Put a file's bytes (two pieces) in place at path, through a new file
 * renamed over it (another run may have the old one mapped: it keeps that). */
static bool replace_file(const char *path, const void *head, size_t hlen, const void *rest, size_t rlen)
{
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return false;
    bool ok = write(fd, head, hlen) == (ssize_t)hlen && (!rlen || write(fd, rest, rlen) == (ssize_t)rlen);
    close(fd);
    if (ok && rename(tmp, path) == 0)
        return true;
    unlink(tmp);
    return false;
}

static int cmp_ent(const void *a, const void *b)
{
    uint64_t x = ((const idx_ent *)a)->key, y = ((const idx_ent *)b)->key;
    return x < y ? -1 : x > y;
}

/* Write the index again: the one opened and the records it didn't hold,
 * up to where every record is known.  It names the data file by its inode,
 * so an index left from a file since replaced is not used. */
static void flush_writes(jit_cache *c);
static void track_open(jit_cache *c, jit_cache *was);

static void write_index(jit_cache *c)
{
    flush_writes(c);
    struct stat sb;
    if (c->fd < 0 || fstat(c->fd, &sb) != 0)
        return;
    size_t n = 0;
    for (size_t i = 0; i < c->nextra; i++)
        n += (size_t)c->extra[i].off + c->extra[i].whole <= c->covered;
    idx_ent *add = bb_host_malloc((n ? n : 1) * sizeof *add);
    size_t total = (size_t)c->nents + n, bytes = IDX_HDR + 4 * (FIRST + 1) + total * sizeof(idx_ent);
    uint8_t *out = bb_host_malloc(bytes);
    if (!add || !out) {
        bb_host_free(add);
        bb_host_free(out);
        return;
    }
    n = 0;
    for (size_t i = 0; i < c->nextra; i++)
        if ((size_t)c->extra[i].off + c->extra[i].whole <= c->covered)
            add[n++] = c->extra[i];
    qsort(add, n, sizeof *add, cmp_ent);
    idx_ent *ents = (idx_ent *)(void *)(out + IDX_HDR + 4 * (FIRST + 1));
    size_t i = 0, j = 0, k = 0;
    while (i < c->nents || j < n)
        ents[k++] = j >= n || (i < c->nents && c->ents[i].key <= add[j].key) ? c->ents[i++] : add[j++];
    uint32_t *first = (uint32_t *)(void *)(out + IDX_HDR);
    for (size_t t = 0, e = 0; t <= FIRST; t++) {
        while (e < total && (ents[e].key >> 48) < t)
            e++;
        first[t] = (uint32_t)e;
    }
    uint64_t ino = (uint64_t)sb.st_ino;
    uint32_t h[8] = { IDX_MAGIC, CACHE_FORMAT, c->hdr[2], c->hdr[3], (uint32_t)ino, (uint32_t)(ino >> 32), c->covered,
                      (uint32_t)total };
    memcpy(out, h, sizeof h);
    char ipath[1300];
    snprintf(ipath, sizeof ipath, "%s.idx", c->path);
    replace_file(ipath, out, bytes, NULL, 0);
    c->indexed_extra = c->nextra;
    bb_host_free(add);
    bb_host_free(out);
}

/* The index beside the data file, if it is that file's (ino) and whole. */
static void open_index(jit_cache *c, uint64_t ino)
{
    char ipath[1300];
    snprintf(ipath, sizeof ipath, "%s.idx", c->path);
    int fd = open(ipath, O_RDONLY);
    struct stat sb;
    if (fd < 0)
        return;
    if (fstat(fd, &sb) == 0 && sb.st_size >= IDX_HDR + 4 * (FIRST + 1)) {
        size_t len = (size_t)sb.st_size;
        uint8_t *m = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) {
            uint32_t h[8];
            memcpy(h, m, sizeof h);
            const uint32_t *first = (const uint32_t *)(const void *)(m + IDX_HDR);
            if (h[0] == IDX_MAGIC && h[1] == CACHE_FORMAT && h[2] == c->hdr[2] && h[3] == c->hdr[3] &&
                ((uint64_t)h[5] << 32 | h[4]) == ino && h[6] <= c->map_len && h[6] >= 16 &&
                len == IDX_HDR + 4 * (FIRST + 1) + (size_t)h[7] * sizeof(idx_ent) && first[FIRST] == h[7]) {
                c->imap = m;
                c->imap_len = len;
                c->first = first;
                c->ents = (const idx_ent *)(const void *)(first + FIRST + 1);
                c->nents = h[7];
                c->covered = h[6];
                c->faulted = bb_host_calloc((c->nents + 7) / 8 + 1, 1);
                c->records = c->nents;
            } else {
                munmap(m, len);
            }
        }
    }
    close(fd);
}

jit_cache *jit_cache_open(const char *dir, const char *name, uint64_t build)
{
    jit_cache *c = bb_host_calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->fd = -1;
    mkdirs(dir);
    snprintf(c->path, sizeof c->path, "%s/%s", dir, name);
    uint32_t hdr[4] = { HDR_MAGIC, CACHE_FORMAT, (uint32_t)build, (uint32_t)(build >> 32) };
    memcpy(c->hdr, hdr, sizeof hdr);
    bool fresh = true;
    int in = open(c->path, O_RDONLY);
    struct stat sb;
    if (in >= 0 && fstat(in, &sb) == 0 && sb.st_size > (off_t)sizeof hdr && sb.st_size <= CACHE_MAX) {
        size_t size = (size_t)sb.st_size;
        uint8_t *m = mmap(NULL, size, PROT_READ, MAP_PRIVATE, in, 0);
        if (m != MAP_FAILED && !memcmp(m, hdr, sizeof hdr)) {
            c->map = m;
            c->map_len = size;
            fresh = false;
            c->covered = sizeof hdr;
            open_index(c, (uint64_t)sb.st_ino);
            /* The records past the index's end. */
            size_t at = c->covered;
            while (at + REC_HDR <= size) {
                uint32_t f[6];
                memcpy(f, m + at, sizeof f);
                size_t whole = REC_HDR + (size_t)pad4(f[3]) + f[4];
                if (f[0] != REC_MAGIC || f[3] > 0x10000 || f[4] > 0x100000 || at + whole > size ||
                    !insert_mapped(c, (uint32_t)at, (uint32_t)whole, 0, true))
                    break;
                uint64_t key;
                memcpy(&key, m + at + 24, 8);
                add_extra(c, key, (uint32_t)at, (uint32_t)whole);
                at += whole;
            }
            c->covered = (uint32_t)at;
            c->size = (long)at;
            /* Whatever followed the last whole record is dropped. */
            if (at < size && !replace_file(c->path, m, at, NULL, 0))
                c->size = CACHE_MAX; /* (used as read, never added to) */
        } else if (m != MAP_FAILED) {
            munmap(m, size);
        }
    }
    if (in >= 0)
        close(in);
    if (fresh) {
        char ipath[1300];
        snprintf(ipath, sizeof ipath, "%s.idx", c->path);
        unlink(ipath);
        if (!replace_file(c->path, hdr, sizeof hdr, NULL, 0))
            return c;
        c->size = (long)sizeof hdr;
        c->covered = sizeof hdr;
    }
    c->fd = open(c->path, O_WRONLY | O_APPEND);
    c->wfirst = c->nextra;
    track_open(c, NULL);
    if (c->nextra >= REINDEX || (c->nextra && fresh == false && c->size < (long)sb.st_size))
        write_index(c);
    return c;
}

/* The index's records with this key made nodes (once). */
static void fault_in(jit_cache *c, uint64_t key)
{
    if (!c->nents)
        return;
    uint32_t lo = c->first[key >> 48], hi = c->first[(key >> 48) + 1];
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (c->ents[mid].key < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (uint32_t i = lo; i < c->nents && c->ents[i].key == key; i++)
        if (!(c->faulted[i / 8] & (1 << (i % 8)))) {
            c->faulted[i / 8] |= (uint8_t)(1 << (i % 8));
            if (c->ents[i].off + (size_t)c->ents[i].whole <= c->covered)
                insert_mapped(c, c->ents[i].off, c->ents[i].whole, key, false);
        }
}

const jit_cache_rec *jit_cache_next(jit_cache *c, uint64_t key, const jit_cache_rec *prev)
{
    if (!prev)
        fault_in(c, key);
    rec_node *n = prev ? ((const rec_node *)(const void *)prev)->next : c->buckets[bucket(key)];
    for (; n; n = n->next) {
        if (n->r.key != key)
            continue;
        if (!n->state)
            n->state = rec_check(&n->r) == n->check ? 1 : -1;
        if (n->state > 0)
            return &n->r;
    }
    return NULL;
}

enum { WBUF = 256 << 10, MAX_OPEN = 8 };
BB_HOST static jit_cache *open_caches[MAX_OPEN];
BB_HOST static bool flush_at_exit;

/* Write the records gathered; each gets its place in the file (another
 * run may have added to it meanwhile). */
static void flush_writes(jit_cache *c)
{
    if (!c->wlen)
        return;
    if (c->fd < 0 || write(c->fd, c->wbuf, c->wlen) != (ssize_t)c->wlen) {
        if (c->fd >= 0)
            close(c->fd);
        c->fd = -1;
        c->nextra = c->wfirst; /* (not in the file) */
        c->wlen = 0;
        return;
    }
    off_t start = lseek(c->fd, 0, SEEK_CUR) - (off_t)c->wlen;
    for (size_t i = c->wfirst; i < c->nextra; i++) {
        c->extra[i].off += (uint32_t)start;
        if (!c->gap && c->extra[i].off == c->covered)
            c->covered += c->extra[i].whole;
        else
            c->gap = true;
    }
    c->wfirst = c->nextra;
    c->wlen = 0;
}

static void flush_all(void)
{
    for (int i = 0; i < MAX_OPEN; i++)
        if (open_caches[i])
            flush_writes(open_caches[i]);
}

static void track_open(jit_cache *c, jit_cache *was)
{
    for (int i = 0; i < MAX_OPEN; i++)
        if (open_caches[i] == was) {
            open_caches[i] = c;
            break;
        }
    if (c && !flush_at_exit) {
        flush_at_exit = true;
        atexit(flush_all);
    }
}

void jit_cache_add(jit_cache *c, const jit_cache_rec *rec)
{
    size_t whole = REC_HDR + pad4(rec->guest_len) + rec->body_len;
    if (c->fd < 0 || c->size + (long)whole > CACHE_MAX)
        return;
    uint8_t *w = bb_host_calloc(1, whole);
    if (!w)
        return;
    jit_cache_rec r = *rec;
    r.guest = w + REC_HDR;
    r.body = w + REC_HDR + pad4(rec->guest_len);
    memcpy((uint8_t *)r.guest, rec->guest, rec->guest_len);
    memcpy((uint8_t *)r.body, rec->body, rec->body_len);
    uint32_t f[6] = { REC_MAGIC, r.pc, r.ninsn, r.guest_len, r.body_len, r.flags };
    uint64_t check = rec_check(&r);
    memcpy(w, f, sizeof f);
    memcpy(w + 24, &r.key, 8);
    memcpy(w + 32, &check, 8);
    if (c->wlen + whole > c->wcap) {
        flush_writes(c);
        if (whole > c->wcap) {
            size_t cap = whole > WBUF ? whole : WBUF;
            uint8_t *b = bb_host_realloc(c->wbuf, cap);
            if (!b) {
                bb_host_free(w);
                return;
            }
            c->wbuf = b;
            c->wcap = cap;
        }
    }
    memcpy(c->wbuf + c->wlen, w, whole);
    add_extra(c, r.key, (uint32_t)c->wlen, (uint32_t)whole); /* (made a file offset when written) */
    c->wlen += whole;
    c->size += (long)whole;
    insert(c, &r, true, check);
}

void jit_cache_counts(const jit_cache *c, uint64_t *records, uint64_t *bytes)
{
    *records = c ? c->records : 0;
    *bytes = c ? (uint64_t)c->size : 0;
}

void jit_cache_close(jit_cache *c)
{
    if (!c)
        return;
    flush_writes(c);
    track_open(NULL, c);
    bb_host_free(c->wbuf);
    /* Many records added: the index again, so the next run needn't read them. */
    if (c->nextra - c->indexed_extra >= REINDEX)
        write_index(c);
    if (c->fd >= 0)
        close(c->fd);
    for (node_chunk *k = c->chunks, *next; k; k = next) {
        next = k->next;
        for (size_t i = 0; i < k->used; i++)
            if (k->n[i].owned)
                bb_host_free((void *)(k->n[i].r.guest - REC_HDR));
        bb_host_free(k);
    }
    if (c->map)
        munmap(c->map, c->map_len);
    if (c->imap)
        munmap(c->imap, c->imap_len);
    bb_host_free(c->faulted);
    bb_host_free(c->extra);
    bb_host_free(c);
}

/* ------------------------------------------------------------------ */
/* The block engine */

#if defined(JIT_A64_HOST) || defined(JIT_X64_HOST)

#include "a64.h"
#include "mem.h"

BB_HOST static jit_engine *engines[2]; /* by code map bit */

BB_HOST uint32_t g_a64_pair_lo, g_a64_pair_len;

/* Constants near pc in movz/movk pairs (a64_mov32) while a block that may
 * go in the cache is translated; none when len is 0. */
enum { PAIR_NEAR = 8 << 20 };
static void pair_window(uint32_t pc, bool on)
{
    g_a64_pair_lo = pc - PAIR_NEAR;
    g_a64_pair_len = on ? 2u * PAIR_NEAR : 0;
}

static unsigned pc_bucket(const jit_engine *e, uint32_t pc)
{
    return (pc >> e->align_shift) * 2654435761u >> 16;
}
static unsigned rg_bucket(uint32_t r) { return r * 2654435761u >> 16; }
static jit_fast *fast_slot(jit_engine *e, uint32_t pc)
{
    return &e->fast[(pc >> e->align_shift) & ((1u << JIT_FAST_BITS) - 1)];
}

jit_block *jit_lookup(jit_engine *e, uint32_t pc)
{
    for (jit_block *b = e->pcs[pc_bucket(e, pc)]; b; b = b->next)
        if (b->pc == pc) {
            if (b->ninsn) {
                jit_fast *f = fast_slot(e, pc);
                f->pc = pc;
                f->entry = b->entry;
            }
            return b;
        }
    return NULL;
}

/* Point the jump at `at` (an exit's head, a block's entry) at `to`. */
static void patch_jump(jit_engine *e, uint32_t *at, const uint32_t *to)
{
#if defined(JIT_X64_HOST)
    jit_code_write_begin(&e->code, at, 5);
    jit_x64_jump(at, to);
    jit_code_write_end(&e->code, at, 5);
#else
    jit_code_write_begin(&e->code, at, 4);
    *at = a64_b_word((int32_t)(to - at));
    jit_code_write_end(&e->code, at, 4);
#endif
}

/* How often the block at each pc has been killed by stores into its code:
 * a program that writes its own code as it runs (Vu-Mac's PowerPC loops
 * patch their own instructions) had each block translated again for every
 * pass, 33 million times in 200 million instructions, a hundred times the
 * interpreter's time.  Past CHURN kills the pc is left to the interpreter,
 * by a marker linked to no code, which no store takes away. */
/* Kills count only as they come in a run with few other blocks made between
 * them (WINDOW): code a program loads at the same place now and then (a
 * segment unloaded and loaded again) stays translated. */
enum { NCHURN = 4096, CHURN = 8, WINDOW = 64 };
BB_HOST static struct {
    uint32_t pc;
    uint16_t kills;
    uint8_t map;
    uint64_t at; /* installs at the last kill */
} churn[NCHURN];
BB_HOST static uint64_t installs; /* blocks made, every engine */
BB_HOST static bool churn_off;   /* ppc_jit_selftest's blocks, one after another at one place */

static unsigned churn_slot(uint32_t pc) { return (pc >> 1) * 2654435761u >> 20 & (NCHURN - 1); }

bool jit_churning(const jit_engine *e, uint32_t pc)
{
    if (e->shadow)
        return false;
    unsigned s = churn_slot(pc);
    return !churn_off && churn[s].pc == pc && churn[s].map == e->map_bit && churn[s].kills >= CHURN;
}

void jit_churn_watch(bool on) { churn_off = !on; }

/* Take a block out of use: no more lookups find it, and code that still
 * branches to it (chained exits) is sent back to the dispatcher. */
static void kill(jit_engine *e, jit_block *b)
{
    if (!b->live)
        return;
    if (b->ninsn) {
        unsigned s = churn_slot(b->pc);
        if (churn[s].pc != b->pc || churn[s].map != e->map_bit || installs - churn[s].at > WINDOW)
            churn[s].pc = b->pc, churn[s].map = (uint8_t)e->map_bit, churn[s].kills = 0;
        if (churn[s].kills < 0xFFFF)
            churn[s].kills++;
        churn[s].at = installs;
    }
    b->live = false;
    for (jit_block **p = &e->pcs[pc_bucket(e, b->pc)]; *p; p = &(*p)->next)
        if (*p == b) {
            *p = b->next;
            break;
        }
    jit_fast *f = fast_slot(e, b->pc);
    if (f->pc == b->pc) {
        f->pc = 1; /* never a guest pc: those are aligned */
        f->entry = NULL;
    }
    if (b->ninsn)
        patch_jump(e, b->entry, b->dead);
    e->invalidated++;
    e->ctx.killed = 1;
}

/* mem.h: a store of [lo, hi) touched regions holding translated code.
 * The blocks it overlaps go; a region with none left is unmarked, so
 * stores to data sharing it stop coming here. */
static uint32_t on_bus(const jit_engine *e, uint32_t a) { return e->addr_mask ? a & e->addr_mask : a; }

bool jit_inside(jit_engine *e, uint32_t pc)
{
    uint32_t r = on_bus(e, pc) >> CODE_MAP_SHIFT;
    for (jit_region_link *l = e->regions[rg_bucket(r)]; l; l = l->next) {
        const jit_block *b = l->b;
        if (l->region == r && b->live && b->ninsn && pc - b->pc - 1 < b->len - 1)
            return true;
    }
    return false;
}

static void code_written(jit_engine *e, gaddr lo, gaddr hi)
{
    uint64_t wlo = lo, whi = hi > lo ? hi : (uint64_t)lo + 1;
    for (uint32_t r = lo >> CODE_MAP_SHIFT;; r++) {
        bool left = false;
        for (jit_region_link **p = &e->regions[rg_bucket(r)]; *p;) {
            jit_region_link *l = *p;
            if (l->region != r) {
                p = &l->next;
                continue;
            }
            jit_block *b = l->b;
            uint64_t at = on_bus(e, b->pc);
            bool hit = at < whi && at + b->len > wlo;
            for (int d = 0; d < b->ndeps && !hit; d++) {
                uint64_t dep = on_bus(e, b->deps[d].lo);
                hit = dep < whi && dep + b->deps[d].len > wlo;
            }
            if (b->live && hit)
                kill(e, b);
            if (!b->live) {
                *p = l->next;
            } else {
                left = true;
                p = &l->next;
            }
        }
        if (!left)
            mem_code_unmark(r << CODE_MAP_SHIFT, (r << CODE_MAP_SHIFT) + 1, e->map_bit);
        if (r == (uint32_t)((whi - 1) >> CODE_MAP_SHIFT))
            break;
    }
}
static void written_ppc(gaddr lo, gaddr hi) { code_written(engines[0], lo, hi); }
static void written_68k(gaddr lo, gaddr hi) { code_written(engines[1], lo, hi); }

void jit_flush(jit_engine *e)
{
    for (size_t i = 0; i < e->npool; i++) {
        jit_block *b = e->pool[i];
        if (b->live && b->len)
            mem_code_unmark(on_bus(e, b->pc), on_bus(e, b->pc) + b->len, e->map_bit);
        bb_host_free(b);
    }
    e->npool = 0;
    memset(e->pcs, 0, sizeof e->pcs);
    memset(e->regions, 0, sizeof e->regions);
    for (size_t i = 0; i < (1u << JIT_FAST_BITS); i++)
        e->fast[i] = (jit_fast){ 1, 0, NULL };
    e->code.used = e->code_start;
    e->generation++;
    e->flushes++;
}

/* Link b to the regions of [lo, lo+len) (and the one just before). */
static void link_regions(jit_engine *e, jit_block *b, uint32_t lo, uint32_t len)
{
    uint32_t end = lo + len;
    uint32_t r0 = (lo >= 8 ? lo - 8 : 0) >> CODE_MAP_SHIFT, r1 = (end - 1) >> CODE_MAP_SHIFT;
    for (uint32_t r = r0; r <= r1 && b->nlinks < (int)(sizeof b->links / sizeof b->links[0]); r++) {
        jit_region_link *l = &b->links[b->nlinks++];
        l->region = r;
        l->b = b;
        l->next = e->regions[rg_bucket(r)];
        e->regions[rg_bucket(r)] = l;
    }
    mem_code_mark(lo, end, e->map_bit);
}

static jit_block *new_block(jit_engine *e, uint32_t pc, uint32_t ninsn, uint32_t len, const jit_dep *deps,
                            int ndeps)
{
    if (e->npool == e->cappool) {
        size_t cap = e->cappool ? 2 * e->cappool : 4096;
        jit_block **p = bb_host_realloc(e->pool, cap * sizeof *p);
        if (!p)
            return NULL;
        e->pool = p;
        e->cappool = cap;
    }
    jit_block *b = bb_host_calloc(1, sizeof *b);
    if (!b)
        return NULL;
    installs++;
    b->pc = pc;
    b->ninsn = ninsn;
    b->len = len;
    b->live = true;
    e->pool[e->npool++] = b;
    b->next = e->pcs[pc_bucket(e, pc)];
    e->pcs[pc_bucket(e, pc)] = b;
    if (len) /* (a churning pc's marker is linked to no code: it stays) */
        link_regions(e, b, on_bus(e, pc), len);
    for (int d = 0; d < ndeps && d < JIT_MAX_DEPS; d++)
        if (deps[d].len) {
            b->deps[b->ndeps++] = deps[d];
            link_regions(e, b, on_bus(e, deps[d].lo), deps[d].len);
        }
    return b;
}

jit_block *jit_marker(jit_engine *e, uint32_t pc, uint32_t len)
{
    pair_window(0, false);
    return e->shadow ? NULL : new_block(e, pc, 0, len, NULL, 0);
}

/* The cache's second translation: kept for jit_remember, not installed. */
static void keep_shadow(jit_engine *e, uint32_t ninsn, uint32_t len, const uint32_t *code, uint32_t nwords,
                        uint32_t dead_at, const jit_dep *deps, int ndeps)
{
    if (nwords > e->shadow_cap) {
        uint32_t *p = bb_host_realloc(e->shadow_code, 4 * (size_t)nwords);
        if (!p)
            return;
        e->shadow_code = p;
        e->shadow_cap = nwords;
    }
    memcpy(e->shadow_code, code, 4 * (size_t)nwords);
    e->shadow_nwords = nwords;
    e->shadow_dead_at = dead_at;
    e->shadow_ninsn = ninsn;
    e->shadow_len = len;
    e->shadow_ndeps = ndeps < JIT_MAX_DEPS ? ndeps : JIT_MAX_DEPS;
    for (int d = 0; d < e->shadow_ndeps; d++)
        e->shadow_deps[d] = deps[d];
    e->shadow_got = true;
}

jit_block *jit_install(jit_engine *e, uint32_t pc, uint32_t ninsn, uint32_t len, const uint32_t *code,
                       uint32_t nwords, uint32_t dead_at, const jit_dep *deps, int ndeps)
{
    pair_window(0, false);
    if (e->shadow) {
        keep_shadow(e, ninsn, len, code, nwords, dead_at, deps, ndeps);
        return NULL;
    }
#if defined(JIT_X64_HOST)
    /* The arm64 code lowered to x86-64 (jit_x64.c); what the lowering
     * doesn't know is left to the interpreter. */
    uint32_t bytes = 0, dead_off = 0;
    const uint8_t *host = jit_x64_lower(e, code, nwords, dead_at, &bytes, &dead_off);
    if (!host) {
        e->x64_unlowered++;
        if (getenv("BLUEBOX_JIT_X64_DEBUG"))
            fprintf(stderr, "jit x64: block at %08X left to the interpreter: %s\n", pc, g_jit_x64_why);
        return new_block(e, pc, 0, len, NULL, 0);
    }
#else
    const uint32_t *host = code;
    uint32_t bytes = nwords * 4, dead_off = dead_at * 4;
#endif
    uint32_t *at = jit_code_alloc(&e->code, bytes);
    if (!at) {
        jit_flush(e);
        at = jit_code_alloc(&e->code, bytes);
        if (!at)
            return NULL;
    }
    jit_code_write_begin(&e->code, at, bytes);
    memcpy(at, host, bytes);
    jit_code_write_end(&e->code, at, bytes);
    jit_block *b = new_block(e, pc, ninsn, len, deps, ndeps);
    if (!b)
        return NULL;
    b->entry = at;
    b->dead = (uint32_t *)(void *)((uint8_t *)at + dead_off);
    jit_lookup(e, pc); /* into the fast table */
    return b;
}

void jit_chain(jit_engine *e, jit_block *n, uint64_t generation)
{
    uint32_t *stub = e->ctx.last_stub;
    if (!stub || !n || !n->ninsn || !n->live || generation != e->generation)
        return;
    patch_jump(e, stub, n->entry);
    e->chained++;
}

void jit_engine_cache(jit_engine *e, const char *dir, const char *name)
{
    if (e->cache) {
        jit_cache_close(e->cache);
        e->cache = NULL;
    }
    e->cache_tried = false;
    snprintf(e->cache_dir, sizeof e->cache_dir, "%s", dir ? dir : "");
    snprintf(e->cache_name, sizeof e->cache_name, "%s", name ? name : "");
}

static jit_cache *cache_of(jit_engine *e)
{
    if (g_jit_store_pcs)
        return NULL; /* translations of another shape: not the cache's */
    if (!e->cache_tried) {
        e->cache_tried = true;
        if (e->cache_dir[0] && e->cache_name[0])
            e->cache = jit_cache_open(e->cache_dir, e->cache_name, e->build);
    }
    return e->cache;
}

/* A cache record's body: the host code (nwords words), its relocations
 * (two words each: the index of a movz/movk pair and the value it loads
 * less the block's address), its dependencies (five words each: address,
 * or offset from the block's, length, hash, whether an offset), then
 * dead_at, nwords, the number of relocations and of dependencies. */
enum { REL_WORDS = 2, DEP_WORDS = 5, TRAILER = 4, MAX_RELOCS = 512 };
#define DEP_REL 1u

BB_HOST uint32_t g_jit_read_bias;
/* While the second translation is made: where it is (the block moved by
 * the bias), and the first translation's dependencies.  Code it reads near
 * there is the block's and what follows it, moved; elsewhere (a JMP to an
 * absolute address, the code the first translation looked at there) it is
 * where it is.  A read taken the wrong way only makes the translations
 * differ, and the block is kept for its own address. */
enum { SHADOW_NEAR = 8 << 20 };
BB_HOST static jit_dep shadow_fixed[JIT_MAX_DEPS];
BB_HOST static int nshadow_fixed;
BB_HOST static uint32_t shadow_at, shadow_mask; /* (addresses compared as the bus sees them) */

gaddr jit_shadow_addr(gaddr a)
{
    for (int d = 0; d < nshadow_fixed; d++)
        if (((a - shadow_fixed[d].lo) & shadow_mask) < shadow_fixed[d].len)
            return a;
    return ((a - shadow_at + SHADOW_NEAR) & shadow_mask) < 2u * SHADOW_NEAR ? a - g_jit_read_bias : a;
}

static uint64_t code_key(const uint8_t *p, uint32_t len, uint64_t seed)
{
    return jit_hash(p, len, seed ^ (uint64_t)len << 32 ^ 0x4B45594Bull);
}
static uint64_t dep_hash(const uint8_t *p, uint32_t len, uint64_t seed)
{
    return jit_hash(p, len, seed ^ (uint64_t)len << 32 ^ 0x44455053ull);
}

/* movz wd, #imm (no shift) and movk wd, #imm, lsl 16 */
static bool is_movz0(uint32_t w) { return (w & 0xFFE00000u) == 0x52800000u; }
static bool is_movk1(uint32_t w) { return (w & 0xFFE00000u) == 0x72A00000u; }
static uint32_t pair_value(const uint32_t *w) { return (w[1] >> 5 & 0xFFFF) << 16 | (w[0] >> 5 & 0xFFFF); }
static void set_pair(uint32_t *w, uint32_t v)
{
    w[0] = (w[0] & ~(0xFFFFu << 5)) | (v & 0xFFFF) << 5;
    w[1] = (w[1] & ~(0xFFFFu << 5)) | (v >> 16) << 5;
}

/* Whether moving a value by delta keeps it where the bus puts it (in
 * 24-bit mode, the top byte the processor keeps). */
static bool moves(const jit_engine *e, uint32_t v, uint32_t delta)
{
    return !e->addr_mask || !((v ^ (v + delta)) & ~e->addr_mask);
}

jit_block *jit_from_cache(jit_engine *e, uint32_t pc, uint32_t len, uint64_t seed)
{
    if (e->shadow || !len)
        return NULL;
    e->pending = NULL;
    jit_cache *c = cache_of(e);
    /* (A miss is translated next, for the cache.) */
    pair_window(pc, c != NULL);
    if (!c)
        return NULL;
    const uint8_t *here = g_mem + on_bus(e, pc);
    uint64_t key = code_key(here, len, seed);
    for (const jit_cache_rec *r = jit_cache_next(c, key, NULL); r; r = jit_cache_next(c, key, r)) {
        if (r->guest_len != len || !r->ninsn || memcmp(r->guest, here, len))
            continue;
        if ((r->flags & JIT_REC_UNCHECKED) && r->pc != pc && !e->pending) {
            e->pending = r; /* compared with the translation made now (jit_remember) */
            e->pending_pc = pc;
        }
        if ((r->flags & (JIT_REC_FIXED | JIT_REC_UNCHECKED)) && r->pc != pc)
            continue;
        uint32_t delta = pc - r->pc;
        if (!moves(e, r->pc, delta))
            continue;
        const uint32_t *w = (const uint32_t *)(const void *)r->body;
        uint32_t total = r->body_len / 4;
        if (total < TRAILER)
            continue;
        const uint32_t *t = w + total - TRAILER;
        uint32_t dead_at = t[0], nwords = t[1], nrel = t[2], ndeps = t[3];
        if (ndeps > JIT_MAX_DEPS || nrel > MAX_RELOCS || dead_at >= nwords ||
            (uint64_t)nwords + REL_WORDS * nrel + DEP_WORDS * ndeps + TRAILER != total)
            continue;
        const uint32_t *rel = w + nwords, *dp = rel + REL_WORDS * nrel;
        jit_dep deps[JIT_MAX_DEPS];
        bool ok = true;
        for (uint32_t d = 0; d < ndeps && ok; d++) {
            const uint32_t *q = dp + DEP_WORDS * d;
            deps[d] = (jit_dep){ q[4] & DEP_REL ? pc + q[0] : q[0], q[1] };
            ok = dep_hash(g_mem + on_bus(e, deps[d].lo), deps[d].len, seed) == ((uint64_t)q[3] << 32 | q[2]);
        }
        if (!ok)
            continue;
        pair_window(0, false);
        if (!nrel)
            return jit_install(e, pc, r->ninsn, len, w, nwords, dead_at, deps, (int)ndeps);
        /* Its own address put in where it went. */
        if (nwords > e->shadow_cap) {
            uint32_t *p = bb_host_realloc(e->shadow_code, 4 * (size_t)nwords);
            if (!p)
                return NULL;
            e->shadow_code = p;
            e->shadow_cap = nwords;
        }
        uint32_t *code = e->shadow_code;
        memcpy(code, w, 4 * (size_t)nwords);
        for (uint32_t k = 0; k < nrel && ok; k++) {
            uint32_t at = rel[2 * k], v = r->pc + rel[2 * k + 1];
            ok = at + 1 < nwords && moves(e, v, delta);
            if (ok)
                set_pair(code + at, v + delta);
        }
        if (!ok)
            continue;
        if (delta)
            e->cache_moved++;
        return jit_install(e, pc, r->ninsn, len, code, nwords, dead_at, deps, (int)ndeps);
    }
    return NULL;
}

/* A record's translation (made at its own address) as the second one to
 * compare with: what find_relocs reads.  Its dependencies are addresses
 * (an unchecked record has no offsets). */
static bool shadow_from_record(jit_engine *e, const jit_cache_rec *r)
{
    const uint32_t *w = (const uint32_t *)(const void *)r->body;
    uint32_t total = r->body_len / 4;
    if (total < TRAILER)
        return false;
    const uint32_t *t = w + total - TRAILER;
    uint32_t dead_at = t[0], nwords = t[1], nrel = t[2], ndeps = t[3];
    if (nrel || ndeps > JIT_MAX_DEPS || dead_at >= nwords || (uint64_t)nwords + DEP_WORDS * ndeps + TRAILER != total)
        return false;
    if (nwords > e->shadow_cap) {
        uint32_t *p = bb_host_realloc(e->shadow_code, 4 * (size_t)nwords);
        if (!p)
            return false;
        e->shadow_code = p;
        e->shadow_cap = nwords;
    }
    memcpy(e->shadow_code, w, 4 * (size_t)nwords);
    e->shadow_nwords = nwords;
    e->shadow_dead_at = dead_at;
    e->shadow_ninsn = r->ninsn;
    e->shadow_len = r->guest_len;
    e->shadow_ndeps = (int)ndeps;
    for (uint32_t d = 0; d < ndeps; d++)
        e->shadow_deps[d] = (jit_dep){ w[nwords + DEP_WORDS * d], w[nwords + DEP_WORDS * d + 1] };
    e->shadow_got = true;
    return true;
}

/* Which words of a translation hold its own address: those that differ
 * from a second translation made as if the block were `bias` further on
 * (reading the same bytes), each a movz/movk pair whose value moved by
 * just that.  rel gets index and value less pc; false if anything else
 * differs (the translation depends on its address in other ways). */
static bool find_relocs(jit_engine *e, uint32_t pc, uint32_t bias, uint32_t ninsn, uint32_t len,
                        const uint32_t *a, uint32_t nwords, uint32_t dead_at, const jit_dep *deps, int ndeps,
                        uint32_t *rel, uint32_t *nrel, uint32_t *dep_rel)
{
    if (!e->shadow_got || e->shadow_nwords != nwords || e->shadow_dead_at != dead_at || e->shadow_ninsn != ninsn ||
        e->shadow_len != len || e->shadow_ndeps != ndeps)
        return false;
    for (int d = 0; d < ndeps; d++) {
        const jit_dep *x = &deps[d], *y = &e->shadow_deps[d];
        if (x->len != y->len)
            return false;
        if (y->lo == x->lo + bias)
            dep_rel[d] = DEP_REL;
        else if (y->lo == x->lo)
            dep_rel[d] = 0;
        else
            return false;
    }
    const uint32_t *b = e->shadow_code;
    *nrel = 0;
    for (uint32_t i = 0; i < nwords; i++) {
        if (i + 1 < nwords && is_movz0(a[i]) && is_movk1(a[i + 1]) && (a[i] & 31) == (a[i + 1] & 31) &&
            (a[i] != b[i] || a[i + 1] != b[i + 1])) {
            if (!is_movz0(b[i]) || !is_movk1(b[i + 1]) || (a[i] ^ b[i]) & 31 || (a[i + 1] ^ b[i + 1]) & 31)
                return false;
            uint32_t va = pair_value(a + i), vb = pair_value(b + i);
            if (vb - va != bias || *nrel >= MAX_RELOCS)
                return false;
            rel[2 * *nrel] = i;
            rel[2 * *nrel + 1] = va - pc;
            ++*nrel;
            i++;
            continue;
        }
        if (a[i] != b[i])
            return false;
    }
    return true;
}

void jit_remember(jit_engine *e, uint32_t pc, uint32_t ninsn, uint32_t len, uint64_t seed, const uint32_t *code,
                  uint32_t nwords, uint32_t dead_at, const jit_dep *deps, int ndeps)
{
    if (e->shadow)
        return;
    jit_cache *c = cache_of(e);
    if (!c || !len || ndeps > JIT_MAX_DEPS)
        return;
    BB_HOST static uint32_t rel[2 * MAX_RELOCS];
    uint32_t total = nwords + REL_WORDS * MAX_RELOCS + DEP_WORDS * (uint32_t)ndeps + TRAILER;
    uint32_t *body = bb_host_malloc(4 * (size_t)total);
    if (!body)
        return;
    memcpy(body, code, 4 * (size_t)nwords); /* (code is the translator's buffer, which translating again reuses) */

    /* Compared with the same code translated elsewhere: a record of it
     * found unchecked, or (ahead of time) a second translation as if the
     * block were moved by a bias moving both halves of an address, away
     * from the end of the address space.  Else kept unchecked: a first
     * run pays for one translation of each block. */
    uint32_t nrel = 0, dep_rel[JIT_MAX_DEPS] = { 0 };
    bool fixed = true;
    uint32_t flags = JIT_REC_UNCHECKED;
    const jit_cache_rec *other = e->pending && e->pending_pc == pc && e->pending->guest_len == len ? e->pending : NULL;
    e->pending = NULL;
    if (other && shadow_from_record(e, other)) {
        /* The same code translated elsewhere before: the differences are
         * what depends on the address. */
        fixed = !find_relocs(e, pc, other->pc - pc, ninsn, len, body, nwords, dead_at, deps, ndeps, rel, &nrel,
                             dep_rel);
        flags = fixed ? JIT_REC_FIXED : 0;
    } else if (e->translate && e->relocate_now) {
        uint32_t span = e->addr_mask ? e->addr_mask : 0xFFFFFFFFu;
        uint32_t bias = (on_bus(e, pc) & span) > span / 2 ? (uint32_t)-0x12340 : 0x12340;
        e->shadow = true;
        e->shadow_got = false;
        shadow_at = pc + bias;
        shadow_mask = e->addr_mask ? e->addr_mask : 0xFFFFFFFFu;
        nshadow_fixed = ndeps;
        for (int d = 0; d < ndeps; d++)
            shadow_fixed[d] = deps[d];
        g_jit_read_bias = bias;
        pair_window(pc + bias, true);
        e->translate(pc + bias);
        g_jit_read_bias = 0;
        nshadow_fixed = 0;
        e->shadow = false;
        fixed = !find_relocs(e, pc, bias, ninsn, len, body, nwords, dead_at, deps, ndeps, rel, &nrel, dep_rel);
        flags = fixed ? JIT_REC_FIXED : 0;
    }
    pair_window(0, false);
    if (fixed) {
        nrel = 0;
        memset(dep_rel, 0, sizeof dep_rel);
        if (flags & JIT_REC_FIXED)
            e->cache_fixed++;
    }
    uint32_t *t = body + nwords;
    memcpy(t, rel, 4 * REL_WORDS * (size_t)nrel);
    t += REL_WORDS * nrel;
    for (int d = 0; d < ndeps; d++, t += DEP_WORDS) {
        uint64_t h = dep_hash(g_mem + on_bus(e, deps[d].lo), deps[d].len, seed);
        t[0] = dep_rel[d] ? deps[d].lo - pc : deps[d].lo;
        t[1] = deps[d].len;
        t[2] = (uint32_t)h;
        t[3] = (uint32_t)(h >> 32);
        t[4] = dep_rel[d];
    }
    t[0] = dead_at;
    t[1] = nwords;
    t[2] = nrel;
    t[3] = (uint32_t)ndeps;
    t += TRAILER;
    const uint8_t *guest = g_mem + on_bus(e, pc);
    jit_cache_rec r = { code_key(guest, len, seed), pc, ninsn, len, flags,
                        (uint32_t)(4 * (t - body)), guest, (const uint8_t *)body };
    jit_cache_add(c, &r);
    bb_host_free(body);
}

void jit_engine_cache_counts(jit_engine *e, uint64_t *records, uint64_t *bytes)
{
    jit_cache_counts(cache_of(e), records, bytes);
}

#define CTX(f) ((uint32_t)offsetof(jit_ctx, f))

#if defined(JIT_A64_HOST)
/* Load (or store) the pinned registers from (to) the CPU structure in
 * x19: neighbours of a kind as pairs where the offsets allow. */
static void pins_move(a64_buf *b, const jit_engine *e, bool load)
{
    for (int i = 0; i < e->npins; i++) {
        const jit_pin *p = &e->pins[i], *q = i + 1 < e->npins ? &e->pins[i + 1] : NULL;
        uint32_t size = p->kind == JIT_PIN_W ? 4 : 8;
        if (q && q->kind == p->kind && q->off == p->off + size && p->off <= 63 * size) {
            if (p->kind == JIT_PIN_W)
                (load ? a64_ldpw : a64_stpw)(b, p->host, q->host, 19, p->off);
            else if (p->kind == JIT_PIN_D)
                (load ? a64_ldpd : a64_stpd)(b, p->host, q->host, 19, p->off);
            else
                (load ? a64_ldp : a64_stp)(b, p->host, q->host, 19, p->off);
            i++;
        } else if (p->kind == JIT_PIN_W) {
            a64_ldst(b, load ? A64_LDRW : A64_STRW, p->host, 19, p->off);
        } else if (p->kind == JIT_PIN_D) {
            a64_fldst(b, load ? A64_LDRD : A64_STRD, p->host, 19, p->off);
        } else {
            a64_ldst(b, load ? A64_LDRX : A64_STRX, p->host, 19, p->off);
        }
    }
}
#endif

bool jit_engine_init(jit_engine *e, int map_bit, int align_shift, size_t code_size)
{
    if (e->ready)
        return true;
    if (!jit_code_init(&e->code, code_size))
        return false;
    e->map_bit = map_bit;
    e->align_shift = align_shift;
#if defined(JIT_X64_HOST)
    if (!jit_x64_init(e))
        return false;
#else
    uint32_t words[256];
    a64_buf b = { words, 0, 256, false };
    /* enter(cpu x0, ctx x1, budget x2, entry x3) -> budget left; the
     * callee-saved registers kept (d8-d15 hold pinned doubles). */
    a64_stp_pre(&b, 29, 30, A64_SP, -160);
    a64_stp(&b, 19, 20, A64_SP, 16);
    a64_stp(&b, 21, 22, A64_SP, 32);
    a64_stp(&b, 23, 24, A64_SP, 48);
    a64_stp(&b, 25, 26, A64_SP, 64);
    a64_stp(&b, 27, 28, A64_SP, 80);
    a64_stpd(&b, 8, 9, A64_SP, 96);
    a64_stpd(&b, 10, 11, A64_SP, 112);
    a64_stpd(&b, 12, 13, A64_SP, 128);
    a64_stpd(&b, 14, 15, A64_SP, 144);
    a64_addsub_imm(&b, A64_ADDI, true, 29, A64_SP, 0);
    a64_mov(&b, true, 19, 0);
    a64_mov(&b, true, 21, 1);
    a64_mov(&b, true, 22, 2);
    a64_mov(&b, true, 16, 3); /* (x0-x15 may be pinned) */
    a64_ldst(&b, A64_LDRX, 20, 21, CTX(mem));
    a64_ldst(&b, A64_LDRX, 23, 21, CTX(map));
    pins_move(&b, e, true);
    a64_br(&b, 16);
    uint32_t exit_at = b.n;
    a64_ldst(&b, A64_STRX, 1, 21, CTX(last_stub));
    pins_move(&b, e, false);
    a64_mov(&b, true, 0, 22);
    a64_ldpd(&b, 14, 15, A64_SP, 144);
    a64_ldpd(&b, 12, 13, A64_SP, 128);
    a64_ldpd(&b, 10, 11, A64_SP, 112);
    a64_ldpd(&b, 8, 9, A64_SP, 96);
    a64_ldp(&b, 27, 28, A64_SP, 80);
    a64_ldp(&b, 25, 26, A64_SP, 64);
    a64_ldp(&b, 23, 24, A64_SP, 48);
    a64_ldp(&b, 21, 22, A64_SP, 32);
    a64_ldp(&b, 19, 20, A64_SP, 16);
    a64_ldp_post(&b, 29, 30, A64_SP, 160);
    a64_ret(&b);
    /* sync: call x16 with the pinned registers in the structure, then
     * take them back from it (what the helper changed included).  A frame
     * of its own keeps the return into the block and the frame chain. */
    uint32_t sync_at = b.n;
    a64_stp_pre(&b, 29, 30, A64_SP, -16);
    a64_addsub_imm(&b, A64_ADDI, true, 29, A64_SP, 0);
    pins_move(&b, e, false);
    a64_blr(&b, 16);
    pins_move(&b, e, true);
    a64_ldp_post(&b, 29, 30, A64_SP, 16);
    a64_ret(&b);
    if (b.full)
        return false;
    uint32_t *at = jit_code_alloc(&e->code, b.n * 4);
    jit_code_write_begin(&e->code, at, b.n * 4);
    memcpy(at, words, b.n * 4);
    jit_code_write_end(&e->code, at, b.n * 4);
    e->enter = (uint64_t (*)(void *, jit_ctx *, int64_t, uint32_t *))(void *)at;
    e->ctx.exit = at + exit_at;
    e->ctx.sync = at + sync_at;
#endif
    e->code_start = e->code.used;
    e->ctx.mem = g_mem;
    e->ctx.fast = e->fast;
    for (size_t i = 0; i < (1u << JIT_FAST_BITS); i++)
        e->fast[i] = (jit_fast){ 1, 0, NULL };
    /* The code map, made now so translated code can rely on it. */
    if (!mem_code_mark(0, 4, 0))
        return false;
    e->ctx.map = g_code_map;
    int t = map_bit == CODE_PPC ? 0 : 1;
    engines[t] = e;
    g_code_written[t] = t == 0 ? written_ppc : written_68k;
    e->ready = true;
    return true;
}

#endif
