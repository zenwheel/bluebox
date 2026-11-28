#include "mem.h"

#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

uint8_t *g_mem;
bool g_mem_24bit;
gaddr g_rom_base = GA_ROM_32, g_rom_size = GA_ROM_SIZE_32, g_screen_base = GA_SCREEN_32;
gaddr g_screen_size = 0u - GA_SCREEN_32, g_low_top = 0x01000000u;
gaddr g_mem_top = GA_ROM_32, g_sysheap_end = 0x00400000u, g_appheap = 0x00400000u, g_stack_24 = 0x00100000u;
int g_mem_layout = MEM_LAYOUT_32;
gaddr g_watch_lo, g_watch_len;
/* Told before pages of the arena are mapped again (a GPU reading the
 * screen in place lets go of them first). */
BB_HOST void (*g_mem_remap_fn)(void *lo, size_t len);
void (*g_watch_fn)(gaddr a, uint32_t len);

uint8_t g_hw_map[4096];
uint32_t (*g_hw_read)(gaddr a, int size);
void (*g_hw_write)(gaddr a, int size, uint32_t v);

BB_HOST uint8_t *g_code_map;
BB_HOST void (*g_code_written[CODE_OWNERS])(gaddr lo, gaddr hi);
BB_HOST void (*g_code_restored[CODE_OWNERS])(void);

/* 4 GB plus slack so a multi-byte access at the very top cannot run off. */
#define ARENA_SIZE ((size_t)1 << 32)
#define ARENA_SLACK ((size_t)1 << 16)

#define CODE_REGION ((gaddr)1 << CODE_MAP_SHIFT)
#define CODE_MAP_SIZE ((size_t)1 << (32 - CODE_MAP_SHIFT))

bool mem_code_mark(gaddr lo, gaddr hi, int bit)
{
    if (!g_code_map) {
        /* Reserved whole, committed by the host as regions are marked. */
        void *p = mmap(NULL, CODE_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED)
            return false;
        g_code_map = p;
    }
    uint32_t first = (lo >= 8 ? lo - 8 : 0) >> CODE_MAP_SHIFT, last = (hi - 1) >> CODE_MAP_SHIFT;
    for (uint32_t r = first; r <= last; r++)
        g_code_map[r] |= (uint8_t)bit;
    return true;
}

void mem_code_unmark(gaddr lo, gaddr hi, int bit)
{
    if (!g_code_map)
        return;
    for (uint32_t r = lo >> CODE_MAP_SHIFT; r <= (hi - 1) >> CODE_MAP_SHIFT; r++)
        g_code_map[r] &= (uint8_t)~bit;
}

/* A store touched a marked region: each owner drops what it had
 * translated from the bytes written (and unmarks regions left empty). */
void mem_code_written(gaddr a, uint32_t len)
{
    uint32_t first = a >> CODE_MAP_SHIFT, last = (gaddr)(a + len - 1) >> CODE_MAP_SHIFT;
    uint8_t m = 0;
    /* (A store at the top of the space wraps round to its bottom.) */
    for (uint32_t r = first;; r = (r + 1) & (CODE_MAP_SIZE - 1)) {
        m |= g_code_map[r];
        if (r == last)
            break;
    }
    for (int t = 0; t < CODE_OWNERS; t++)
        if ((m & (1 << t)) && g_code_written[t])
            g_code_written[t](a, a + len);
}

void mem_code_changed(gaddr a, uint32_t len, uint8_t owners)
{
    if (!g_code_map || !len)
        return;
    uint32_t first = a >> CODE_MAP_SHIFT, last = (gaddr)(a + len - 1) >> CODE_MAP_SHIFT;
    uint8_t m = 0;
    for (uint32_t r = first;; r++) {
        m |= g_code_map[r];
        if (r == last)
            break;
    }
    m &= owners;
    for (int t = 0; t < CODE_OWNERS; t++)
        if ((m & (1 << t)) && g_code_written[t])
            g_code_written[t](a, a + len);
}

void mem_code_after_restore(void)
{
    if (g_code_map) {
        uint8_t drop = 0;
        for (int t = 0; t < CODE_OWNERS; t++)
            if (g_code_written[t] && !g_code_restored[t])
                drop |= (uint8_t)(1 << t);
        for (size_t r = 0; drop && r < CODE_MAP_SIZE; r++) {
            uint8_t m = g_code_map[r] & drop;
            if (!m)
                continue;
            gaddr lo = (gaddr)(r << CODE_MAP_SHIFT), hi = r + 1 < CODE_MAP_SIZE ? lo + CODE_REGION : 0xFFFFFFFFu;
            for (int t = 0; t < CODE_OWNERS; t++)
                if (m & (1 << t))
                    g_code_written[t](lo, hi);
        }
    }
    for (int t = 0; t < CODE_OWNERS; t++)
        if (g_code_restored[t])
            g_code_restored[t]();
}

void mem_code_range(gaddr a, uint32_t n)
{
    if (n < 0x01000000u)
        a = mem_strip(a); /* as code_store */
    uint32_t first = a >> CODE_MAP_SHIFT, last = (gaddr)(a + n - 1) >> CODE_MAP_SHIFT;
    for (uint32_t r = first;; r++) {
        if (g_code_map[r]) {
            gaddr lo = r << CODE_MAP_SHIFT, hi = lo + CODE_REGION;
            if (lo < a)
                lo = a;
            if (hi - 1 > a + n - 1)
                hi = a + n;
            mem_code_written(lo, hi - lo);
        }
        if (r == last)
            break;
    }
}

/* A copy one of whose ranges wraps round the top of the space: a byte at
 * a time, in the direction an overlap needs. */
void mem_copy_wrapping(gaddr dst, gaddr src, uint32_t n)
{
    uint32_t k = mem_below_top(dst, n);
    if (g_code_map && n) {
        if (k)
            mem_code_range(dst, k);
        if (n - k)
            mem_code_range(0, n - k);
    }
    if ((gaddr)(dst - src) < n) {
        for (uint32_t i = n; i-- > 0;)
            g_mem[(gaddr)(dst + i)] = g_mem[(gaddr)(src + i)];
    } else {
        for (uint32_t i = 0; i < n; i++)
            g_mem[(gaddr)(dst + i)] = g_mem[(gaddr)(src + i)];
    }
}

/* 24-bit mode's one 16 MB space and its mirrors. */
#define SPACE_24 ((size_t)1 << 24)

/* What a snapshot saves of the arena: in 24-bit mode the one space (the
 * rest mirrors it). */
static size_t arena_extent(void)
{
    return g_mem_24bit ? SPACE_24 : ARENA_SIZE;
}

bool mem_init(void)
{
    if (g_mem)
        return true;
    void *p = mmap(NULL, ARENA_SIZE + ARENA_SLACK, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        perror("mem_init: mmap");
        return false;
    }
    g_mem = p;
    bb_region_add("guest", g_mem, ARENA_SIZE + ARENA_SLACK, arena_extent);
    return true;
}
BB_HOST static int space_fd = -1;

/* A fresh (zeroed) space mapped at every 16 MB of the arena, and over the
 * slack too, so an access running off the top wraps to address 0 as it
 * did on a 24-bit bus.  A new object each time: the old pages go back to
 * the host, and macOS sizes a shared memory object only once. */
static bool map_space(void)
{
    char name[48];
    snprintf(name, sizeof name, "/bluebox24.%ld", (long)getpid());
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        perror("mem_set_layout: shm_open");
        return false;
    }
    shm_unlink(name);
    if (ftruncate(fd, (off_t)SPACE_24) != 0) {
        perror("mem_set_layout: ftruncate");
        close(fd);
        return false;
    }
    if (g_mem_remap_fn)
        g_mem_remap_fn(g_mem, ARENA_SIZE + ARENA_SLACK);
    for (size_t off = 0; off < ARENA_SIZE + ARENA_SLACK; off += SPACE_24) {
        size_t n = ARENA_SIZE + ARENA_SLACK - off < SPACE_24 ? ARENA_SIZE + ARENA_SLACK - off : SPACE_24;
        if (mmap(g_mem + off, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) {
            perror("mem_set_layout: mmap");
            close(fd);
            return false;
        }
    }
    if (space_fd >= 0)
        close(space_fd);
    space_fd = fd;
    return true;
}

static bool map_flat(void)
{
    if (g_mem_remap_fn)
        g_mem_remap_fn(g_mem, ARENA_SIZE + ARENA_SLACK);
    void *p = mmap(g_mem, ARENA_SIZE + ARENA_SLACK, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        perror("mem_set_layout: mmap");
        return false;
    }
    if (space_fd >= 0)
        close(space_fd);
    space_fd = -1;
    return true;
}

/* Each layout: ROM, its size, screen, the room the screen has, MemTop,
 * the partition top below 16 MB, the system heap's end, the application
 * heap's start and the stack under a low partition. */
static const struct {
    gaddr rom, rom_size, screen, screen_size, mem_top, low_top, sysheap_end, appheap, stack;
} layouts[] = {
    [MEM_LAYOUT_32] = { GA_ROM_32, GA_ROM_SIZE_32, GA_SCREEN_32, 0u - GA_SCREEN_32, GA_ROM_32, 0x01000000u,
                        0x00400000u, 0x00400000u, 0x00100000u },
    [MEM_LAYOUT_24] = { GA24_ROM, GA24_ROM_SIZE, GA24_SCREEN, GA24_SCREEN_SIZE, GA24_TOP, GA24_TOP,
                        0x00400000u, 0x00400000u, 0x00100000u },
    /* A Mac II in 24-bit mode: 8 MB of RAM (all it addressed so), its ROM
     * at $800000, a video card's 1 MB of slot space at $900000 (slot 9) and
     * the I/O at $F00000; the system heap 2 MB of it. */
    [MEM_LAYOUT_MACII] = { 0x00800000u, GA24_ROM_SIZE, 0x00900000u, 0x00100000u, 0x00800000u, 0x00800000u,
                           0x00200000u, 0x00200000u, 0x00040000u },
    /* A compact Mac with 4 MB: the system heap is the first megabyte (a
     * booted Blue Box uses under 100K of it), the partition ends under the
     * alternate screen page. */
    [MEM_LAYOUT_COMPACT] = { GAC_ROM, GA24_ROM_SIZE, GAC_SCREEN, GAC_SOUND - GAC_SCREEN, GAC_MEMTOP,
                             GAC_SCREEN - 0x8000u, 0x00100000u, 0x00100000u, 0x00040000u },
};

/* Where everything is in each layout: a snapshot's guest memory is laid
 * out so (hibernate.c's fingerprint). */
static uint64_t layouts_hash(void) { return bb_layout_hash(0, layouts, sizeof layouts); }
BB_LAYOUT_FN("mem.c layouts", layouts_hash);

bool mem_set_layout(int layout)
{
    if (layout < MEM_LAYOUT_32 || layout > MEM_LAYOUT_COMPACT)
        layout = MEM_LAYOUT_32;
    bool on = layout != MEM_LAYOUT_32;
    if (!mem_init())
        return false;
    if (on ? !map_space() : g_mem_24bit && !map_flat())
        return false;
    g_mem_24bit = on;
    g_mem_layout = layout;
    g_rom_base = layouts[layout].rom;
    g_rom_size = layouts[layout].rom_size;
    g_screen_base = layouts[layout].screen;
    g_screen_size = layouts[layout].screen_size;
    g_mem_top = layouts[layout].mem_top;
    g_low_top = layouts[layout].low_top;
    g_sysheap_end = layouts[layout].sysheap_end;
    g_appheap = layouts[layout].appheap;
    g_stack_24 = layouts[layout].stack;
    if (g_code_map) /* whatever was translated is gone with the memory */
        mem_code_range(0, 0xFFFFFFFFu);
    return true;
}

void mem_discard(gaddr addr, uint32_t len)
{
    if (g_code_map && len)
        mem_code_range(addr, len);
    if (g_mem_24bit) { /* within the one space, which wraps */
        if (len >= SPACE_24) {
            map_space();
            return;
        }
        gaddr a = addr & (SPACE_24 - 1);
        uint32_t first = (uint32_t)(SPACE_24 - a) < len ? (uint32_t)(SPACE_24 - a) : len;
        memset(g_mem + a, 0, first);
        memset(g_mem, 0, len - first);
        return;
    }
    /* Only whole pages can go back to the host; zero the ragged edges. */
    const uintptr_t page = 16384;
    uintptr_t start = (uintptr_t)(g_mem + addr);
    uintptr_t end = start + len;
    uintptr_t pstart = (start + page - 1) & ~(page - 1);
    uintptr_t pend = end & ~(page - 1);
    if (pend <= pstart) {
        memset((void *)start, 0, len);
        return;
    }
    memset((void *)start, 0, pstart - start);
    memset((void *)pend, 0, end - pend);
    /* MAP_FIXED over the range: fresh zero pages, old ones released. */
    if (g_mem_remap_fn)
        g_mem_remap_fn((void *)pstart, pend - pstart);
    void *p = mmap((void *)pstart, pend - pstart, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
        memset((void *)pstart, 0, pend - pstart);
}

void mem_reset(void)
{
    if (g_mem)
        mem_discard(0, 0xFFFFFFFFu);
}

void pstr_to_c(gaddr s, char *buf, size_t bufsize)
{
    size_t n = rd8(s);
    if (bufsize == 0)
        return;
    if (n > bufsize - 1)
        n = bufsize - 1;
    memcpy(buf, g_mem + s + 1, n);
    buf[n] = 0;
}

void pstr_from_c(gaddr dst, const char *s)
{
    size_t n = strlen(s);
    if (n > 255)
        n = 255;
    wr8(dst, (uint8_t)n);
    gput(dst + 1, s, (uint32_t)n);
}

const char *fourcc_str(uint32_t code, char buf[5])
{
    for (int i = 0; i < 4; i++) {
        uint8_t ch = (uint8_t)(code >> (24 - 8 * i));
        buf[i] = (ch >= 0x20 && ch < 0x7F) ? (char)ch : '?';
    }
    buf[4] = 0;
    return buf;
}
