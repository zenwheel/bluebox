/*
 * The native SDK's runtime (docs/SDK.md): BBRun boots a machine with a
 * stub application in place of a program, initialises the managers and
 * calls the native program's main on this thread, which owns the machine
 * from then on; or, windowed, hands the stub to the shell's host, whose
 * emulator thread calls main.  Also here: the shims' guest frames, the
 * callback slots and the headless input script (the steps `bluebox run
 * --keys` takes).
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bbmem.h"
#include "forks.h"
#include "log.h"
#include "machine.h"
#include "sdk_internal.h"

static pthread_t owner;
static bool running, quit_called;
static gaddr qd_globals; /* &thePort */
static char app_dir[1024], app_path[1200];
static char signature[5] = "????"; /* the program's creator (--signature) */
static uint64_t start_count;
/* A windowed run: the shell's host (BBSetWindowedHost), the program's
 * main and its arguments for the emulator thread, and main's result. */
static BBWindowedHostProc windowed_host;
static bool windowed;
static bool realtime; /* headless on the wall's clock (--realtime) */
static BBMainProc windowed_main;
static int windowed_argc, windowed_result;
static char **windowed_argv;
static int depth;            /* Toolbox calls in progress (callbacks nest them) */
static uint64_t last_slice; /* windowed: when the last call's slice work was done */

void screen_dirty_machine_thread(void); /* this thread publishes the screen (dirty.c) */

/* ---------------------------------------------------------------------- */
/* Frames: a shim's guest copies */

void sdk_enter(sdk_frame *f, const char *name)
{
    if (!running || !g_cpu) {
        fprintf(stderr, "BlueBoxSDK: %s called with no machine running (call it from BBRun's main)\n", name);
        abort();
    }
    if (!pthread_equal(pthread_self(), owner)) {
        fprintf(stderr, "BlueBoxSDK: %s called from a thread other than the machine's\n", name);
        abort();
    }
    if (!depth) /* the programmer's switch: MacsBug, here */
        machine_debug_native_point(name);
    f->sp = g_cpu->a[7];
    f->nblocks = 0;
    f->name = name;
    depth++;
}

/* Each call takes the machine's clock on by a 68k program's call's time
 * (20 microseconds, 200 instructions at the headless clock's rate): a
 * native program runs no instructions of its own, and a loop of its own
 * polling the mouse (StillDown, GetMouse) would otherwise never see the
 * scripted input it waits for, nor meet the run's end. */
enum { CALL_NS = 20000 };

/* Windowed, time is the host's: a program busy in a loop of its own
 * (drawing while StillDown) has what the end of an emulated program's
 * slice gives it instead, once a millisecond at most, at its outermost
 * calls: the ticks brought up to date, interrupt-time work, the screen
 * shown, a suspended machine's stop. */
enum { SLICE_NS = 1000000 };

void sdk_leave(sdk_frame *f)
{
    for (int i = 0; i < f->nblocks; i++)
        tb_DisposePtr(f->blocks[i]);
    f->nblocks = 0;
    g_cpu->a[7] = f->sp;
    depth--;
    if (!windowed && !realtime) {
        machine_pass_time(CALL_NS);
    } else if (!depth) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t now = (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
        if (now - last_slice >= SLICE_NS) {
            last_slice = now;
            machine_native_slice();
        }
    }
}

gaddr sdk_alloc(sdk_frame *f, size_t n)
{
    if (n > 4096) {
        /* Large: a block in the application heap. */
        if (f->nblocks == SDK_FRAME_BLOCKS || n > 0x7FFFFFF0u) {
            fprintf(stderr, "BlueBoxSDK: %s: too much to copy for the call\n", f->name);
            abort();
        }
        gaddr p = tb_NewPtr((int32_t)n, false, false);
        if (!p) {
            fprintf(stderr, "BlueBoxSDK: %s: no guest memory for %zu bytes\n", f->name, n);
            abort();
        }
        f->blocks[f->nblocks++] = p;
        return p;
    }
    g_cpu->a[7] -= (uint32_t)((n + 3) & ~(size_t)3);
    return g_cpu->a[7];
}

gaddr sdk_pstr_in(sdk_frame *f, const unsigned char *s)
{
    if (!s)
        return 0;
    gaddr g = sdk_alloc(f, 256);
    gput(g, s, (uint32_t)s[0] + 1);
    return g;
}

void sdk_pstr_out(gaddr g, unsigned char *s)
{
    if (g && s)
        gget(s, g, (uint32_t)rd8(g) + 1);
}

gaddr sdk_buf_in(sdk_frame *f, const void *p, size_t n)
{
    if (!p)
        return 0;
    gaddr g = sdk_alloc(f, n ? n : 1);
    if (n)
        gput(g, p, (uint32_t)n);
    return g;
}

gaddr sdk_qd_globals(void) { return qd_globals; }

/* ---------------------------------------------------------------------- */
/* Callback slots: each a 68k stub in the system heap, MOVE.W #slot,D0;
 * JMP to its kind's native.  A stub is never freed or changed (a JIT's
 * translation of it stays good): a freed slot is taken again only for
 * the same kind. */

enum { MAX_SLOTS = 1024, MAX_KINDS = 48 };
static struct {
    int kind;
    void (*proc)(void);
    void *context; /* BBSetCallbackContext's */
    gaddr stub;
    bool used;
} slots[MAX_SLOTS];
static int nslots;
static gaddr kind_natives[MAX_KINDS];
/* The kinds the hand-written parts add (sdk_sound.c's, sdk_defs.c's ...),
 * numbered after the generated ones. */
static sdk_callback_kind hand_kinds[MAX_KINDS];
static int nhand_kinds;
static void *current_context;

int sdk_callback_kind_add(const char *name, native_fn fn)
{
    for (int i = 0; i < nhand_kinds; i++)
        if (hand_kinds[i].fn == fn)
            return sdk_callback_kind_count + i;
    if (sdk_callback_kind_count + nhand_kinds >= MAX_KINDS)
        return -1;
    hand_kinds[nhand_kinds] = (sdk_callback_kind){ name, fn };
    return sdk_callback_kind_count + nhand_kinds++;
}

static const sdk_callback_kind *kind_of(int kind)
{
    if (kind >= 0 && kind < sdk_callback_kind_count)
        return &sdk_callback_kinds[kind];
    if (kind >= sdk_callback_kind_count && kind < sdk_callback_kind_count + nhand_kinds)
        return &hand_kinds[kind - sdk_callback_kind_count];
    return NULL;
}

gaddr sdk_callback_new(int kind, void (*proc)(void))
{
    const sdk_callback_kind *k = kind_of(kind);
    if (!running || !k)
        return 0;
    for (int i = 0; i < nslots; i++)
        if (!slots[i].used && slots[i].kind == kind) {
            slots[i].used = true;
            slots[i].proc = proc;
            slots[i].context = NULL;
            return slots[i].stub;
        }
    if (nslots == MAX_SLOTS)
        return 0;
    if (!kind_natives[kind])
        kind_natives[kind] = native_register(k->fn, k->name, 0);
    gaddr stub = tb_NewPtr(12, true, false);
    if (!stub)
        return 0;
    int i = nslots++;
    wr16(stub, 0x303C); /* MOVE.W #i,D0 */
    wr16(stub + 2, (uint16_t)i);
    wr16(stub + 4, 0x4EF9); /* JMP (xxx).L */
    wr32(stub + 6, kind_natives[kind]);
    wr16(stub + 10, 0x4E71); /* NOP */
    slots[i].kind = kind;
    slots[i].proc = proc;
    slots[i].context = NULL;
    slots[i].stub = stub;
    slots[i].used = true;
    return stub;
}

void sdk_callback_dispose(int kind, gaddr stub)
{
    for (int i = 0; i < nslots; i++)
        if (slots[i].stub == stub && slots[i].kind == kind) {
            slots[i].used = false;
            slots[i].proc = NULL;
            slots[i].context = NULL;
        }
}

void (*sdk_callback_proc(int kind, int slot))(void)
{
    if (slot < 0 || slot >= nslots || slots[slot].kind != kind || !slots[slot].used)
        return NULL;
    current_context = slots[slot].context;
    return slots[slot].proc;
}

int sdk_callback_slot_of(gaddr stub)
{
    for (int i = 0; i < nslots; i++)
        if (slots[i].stub == stub && slots[i].used)
            return i;
    return -1;
}

/* A procedure's context, for a language whose functions carry their own
 * (a Swift closure): kept with the slot, and current while it is called. */
void BBSetCallbackContext(const void *upp, void *context)
{
    int i = sdk_callback_slot_of(SDK_G(upp));
    if (i >= 0)
        slots[i].context = context;
}

void *BBGetCallbackContext(const void *upp)
{
    int i = sdk_callback_slot_of(SDK_G(upp));
    return i >= 0 ? slots[i].context : NULL;
}

void *BBCallbackContext(void) { return current_context; }

sdk_owner sdk_callback_enter(void)
{
    sdk_owner saved = owner;
    owner = pthread_self();
    return saved;
}

void sdk_callback_leave(sdk_owner saved) { owner = saved; }

/* ---------------------------------------------------------------------- */
/* Refcons: tokens 1, 2 ... for the values given, each value one token
 * (a handler installed again with the same refcon takes no new one).  A
 * value the Toolbox made, not ours (a token out of range), comes back as
 * it is. */

static void **refcon_values;
static uint32_t nrefcons, refcon_cap;

uint32_t sdk_refcon_in(const void *v)
{
    if (!v)
        return 0;
    for (uint32_t i = 0; i < nrefcons; i++)
        if (refcon_values[i] == v)
            return i + 1;
    if (nrefcons == refcon_cap) {
        uint32_t cap = refcon_cap ? refcon_cap * 2 : 64;
        void **p = realloc(refcon_values, cap * sizeof *p);
        if (!p)
            return 0;
        refcon_values = p;
        refcon_cap = cap;
    }
    refcon_values[nrefcons++] = (void *)(uintptr_t)v;
    return nrefcons;
}

void *sdk_refcon_out(uint32_t token)
{
    if (!token)
        return NULL;
    if (token <= nrefcons)
        return refcon_values[token - 1];
    return (void *)(uintptr_t)token;
}

/* ---------------------------------------------------------------------- */
/* The program's resources */

typedef struct {
    uint32_t type;
    int16_t id;
    char name[256];
    uint8_t *data;
    uint32_t len;
} added_resource;
static added_resource *added;
static int nadded;

OSErr BBAddResource(ResType type, SInt16 id, const char *name, const void *data, Size len)
{
    if (running || len < 0 || len > 0x7FFFFFF0)
        return paramErr;
    added_resource *a = realloc(added, (size_t)(nadded + 1) * sizeof *added);
    if (!a)
        return memFullErr;
    added = a;
    added_resource *r = &added[nadded];
    memset(r, 0, sizeof *r);
    r->type = type;
    r->id = id;
    if (name)
        snprintf(r->name, sizeof r->name, "%s", name);
    r->data = malloc(len ? (size_t)len : 1);
    if (!r->data)
        return memFullErr;
    if (len)
        memcpy(r->data, data, (size_t)len);
    r->len = (uint32_t)len;
    nadded++;
    return noErr;
}

static void be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void be32(uint8_t *p, uint32_t v) { be16(p, (uint16_t)(v >> 16)); be16(p + 2, (uint16_t)v); }

static bool make_dirs(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *p = buf + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            if (mkdir(buf, 0755) && errno != EEXIST)
                return false;
            *p = '/';
        }
    return !mkdir(buf, 0755) || errno == EEXIST;
}

/* The stub application: a CODE that is never run (ExitToShell if it were),
 * a SIZE, and the program's resources, in a folder of its own. */
static bool write_stub(const char *name, const char *rsrc_file, char *err, size_t errlen)
{
    const char *home = getenv("HOME");
#ifdef __APPLE__
    snprintf(app_dir, sizeof app_dir, "%s/Library/Caches/Blue Box/Native/%s.%d", home ? home : "/tmp", name,
             (int)getpid());
#else
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg)
        snprintf(app_dir, sizeof app_dir, "%s/bluebox/native/%s.%d", xdg, name, (int)getpid());
    else
        snprintf(app_dir, sizeof app_dir, "%s/.cache/bluebox/native/%s.%d", home ? home : "/tmp", name, (int)getpid());
#endif
    if (!make_dirs(app_dir)) {
        snprintf(err, errlen, "cannot make %s", app_dir);
        return false;
    }
    snprintf(app_path, sizeof app_path, "%s/%s", app_dir, name);

    uint8_t code0[24], code1[6], size[10];
    be32(code0, 40);      /* above A5 */
    be32(code0 + 4, 256); /* below A5 */
    be32(code0 + 8, 8);   /* the jump table's size */
    be32(code0 + 12, 32); /* its offset from A5 */
    be16(code0 + 16, 0);  /* entry: offset 0 of CODE 1, loaded */
    be16(code0 + 18, 0x3F3C);
    be16(code0 + 20, 1);
    be16(code0 + 22, 0xA9F0);
    be16(code1, 0);
    be16(code1 + 2, 1);
    be16(code1 + 4, 0xA9F4); /* _ExitToShell */
    /* 32-bit clean, takes suspend and resume, can run in the background */
    be16(size, 0x5880);
    be32(size + 2, 16u << 20);
    be32(size + 6, 16u << 20);

    rsrc_spec specs[4096];
    size_t n = 0;
    specs[n++] = (rsrc_spec){ .type = 0x434F4445, .id = 0, .data = code0, .len = sizeof code0 };
    specs[n++] = (rsrc_spec){ .type = 0x434F4445, .id = 1, .data = code1, .len = sizeof code1 };
    specs[n++] = (rsrc_spec){ .type = 0x53495A45, .id = -1, .data = size, .len = sizeof size };
    for (int i = 0; i < nadded && n < 4096; i++)
        specs[n++] = (rsrc_spec){ .type = added[i].type, .id = added[i].id, .name = added[i].name,
                                  .data = added[i].data, .len = added[i].len };
    mac_file from = { 0 };
    rsrc_index idx = { 0 };
    const uint8_t *fork = NULL;
    size_t fork_len = 0;
    if (rsrc_file) {
        if (!appledouble_read(rsrc_file, &from, err, errlen))
            return false;
        fork = from.rsrc, fork_len = from.rsrc_len;
        if (!fork_len) /* a bare fork in the data (a .rsrc file) */
            fork = from.data, fork_len = from.data_len;
        if (!rsrc_parse(fork, fork_len, &idx, err, errlen)) {
            mac_file_free(&from);
            return false;
        }
        for (size_t i = 0; i < idx.count && n < 4096; i++) {
            const rsrc_entry *e = &idx.entries[i];
            specs[n++] = (rsrc_spec){ .type = e->type, .id = e->id, .name = e->name, .attrs = e->attrs,
                                      .data = rsrc_data(fork, &idx, e), .len = e->data_len };
        }
    }
    uint8_t *out = NULL;
    size_t out_len = 0;
    bool ok = rsrc_build(specs, n, &out, &out_len);
    if (rsrc_file) {
        rsrc_index_free(&idx);
        mac_file_free(&from);
    }
    if (!ok) {
        snprintf(err, errlen, "cannot build the program's resources");
        return false;
    }
    mac_file f = { 0 };
    uint8_t empty[1];
    f.data = empty;
    f.data_len = 0;
    f.rsrc = out;
    f.rsrc_len = out_len;
    memcpy(f.finder_info, "APPL", 4);
    memcpy(f.finder_info + 4, signature, 4);
    f.has_finder_info = true;
    ok = appledouble_write(app_path, &f, err, errlen);
    bb_free(out); /* ForkStore's tracked allocator */
    return ok;
}

static void remove_stub(void)
{
    if (!app_path[0])
        return;
    char *side = appledouble_sidecar_path(app_path);
    if (side) {
        unlink(side);
        bb_free(side);
    }
    unlink(app_path);
    rmdir(app_dir);
    app_path[0] = 0;
}

/* ---------------------------------------------------------------------- */
/* The headless script: the steps of `bluebox run --keys` (main.swift's
 * queueScript), each due at an instruction count. */

static const char *const key_rows[][2] = {
    { "asdfhgzxcv", "\x00\x01\x02\x03\x04\x05\x06\x07\x08\x09" },
    { "bqweryt123465=97-8", "\x0b\x0c\x0d\x0e\x0f\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a\x1b\x1c" },
    { "0]ou[ip", "\x1d\x1e\x1f\x20\x21\x22\x23" },
    { "lj'k;\\,/nm.", "\x25\x26\x27\x28\x29\x2a\x2b\x2c\x2d\x2e\x2f" },
};

static int char_key(int ch)
{
    if (ch >= 'A' && ch <= 'Z')
        ch += 32;
    if (ch == '`')
        return 50;
    for (size_t r = 0; r < sizeof key_rows / sizeof key_rows[0]; r++) {
        const char *p = strchr(key_rows[r][0], ch);
        if (p && ch)
            return (uint8_t)key_rows[r][1][p - key_rows[r][0]];
    }
    return -1;
}

static const struct {
    const char *name;
    int code, ch;
} named_keys[] = {
    { "return", 36, 13 }, { "tab", 48, 9 }, { "space", 49, 32 }, { "delete", 51, 8 }, { "escape", 53, 27 },
    { "left", 123, 28 }, { "right", 124, 29 }, { "down", 125, 31 }, { "up", 126, 30 }, { "enter", 76, 3 },
    { "kpenter", 76, 3 }, { "home", 115, 1 }, { "end", 119, 4 }, { "pageup", 116, 11 }, { "pagedown", 121, 12 },
    { "fwddelete", 117, 127 }, { "help", 114, 5 },
};

/* The US key a typed character is on, and whether Shift is down for it. */
static int typed_key(int ch, bool *shift)
{
    *shift = false;
    if (ch == 13)
        return 36;
    if (ch == 9)
        return 48;
    if (ch == 32)
        return 49;
    int k = char_key(ch);
    if (k >= 0) {
        *shift = ch >= 'A' && ch <= 'Z';
        return k;
    }
    const char *shifted = "~!@#$%^&*()_+{}|:\"<>?", *plain = "`1234567890-=[]\\;',./";
    const char *p = ch ? strchr(shifted, ch) : NULL;
    if (p) {
        *shift = true;
        k = char_key(plain[p - shifted]);
        return k < 0 ? 0 : k;
    }
    return 0;
}

static bool parse_ints(const char *s, int *v, int n)
{
    for (int i = 0; i < n; i++) {
        char *end;
        long x = strtol(s, &end, 10);
        if (end == s || (i < n - 1 && *end != '/') || (i == n - 1 && *end))
            return false;
        v[i] = (int)x;
        s = end + 1;
    }
    return true;
}

static bool queue_script(const char *script, uint64_t start, char *err, size_t errlen)
{
    uint64_t at = start;
    int held = 0;
    char *copy = strdup(script), *save = NULL;
    if (!copy)
        return false;
    bool ok = true;
#define ADD(kind, a, b, c, gap) (machine_script_add(at, (kind), (a), (b), (c)), at += (gap))
    for (char *step = strtok_r(copy, ",", &save); step && ok; step = strtok_r(NULL, ",", &save)) {
        int v[4];
        if (!strncmp(step, "wait:", 5)) {
            at += strtoull(step + 5, NULL, 10);
        } else if (!strncmp(step, "at:", 3)) {
            at = start + strtoull(step + 3, NULL, 10);
        } else if (!strncmp(step, "menu:", 5) && parse_ints(step + 5, v, 2)) {
            ADD(2, v[0], v[1], 0, 200000);
        } else if (!strncmp(step, "snap:", 5)) {
            machine_script_add_snap(at, step + 5);
        } else if (!strcmp(step, "sync")) {
            ADD(10, 0, 0, 0, 0);
        } else if (!strncmp(step, "drag:", 5) && parse_ints(step + 5, v, 4)) {
            ADD(1, v[0], v[1], 1, 0);
            ADD(1, v[2], v[3], -1, 0);
            ADD(1, v[2], v[3], 0, 400000);
        } else if (!strncmp(step, "click:", 6) && parse_ints(step + 6, v, 2)) {
            ADD(1, v[0], v[1], 1, 100000);
            ADD(1, v[0], v[1], 0, 0);
            at += 100000;
        } else if ((!strncmp(step, "down:", 5) || !strncmp(step, "move:", 5)) && parse_ints(step + 5, v, 2)) {
            ADD(1, v[0], v[1], step[0] == 'd' ? 1 : -1, 200000);
        } else if (!strncmp(step, "up:", 3) && parse_ints(step + 3, v, 2)) {
            ADD(1, v[0], v[1], 0, 200000);
        } else if (!strncmp(step, "rclick:", 7) && parse_ints(step + 7, v, 2)) {
            /* the secondary button, a Control-click */
            ADD(15, v[0], v[1], 1, 100000);
            ADD(15, v[0], v[1], 0, 0);
            at += 100000;
        } else if ((!strncmp(step, "rdown:", 6) || !strncmp(step, "rup:", 4)) && parse_ints(strchr(step, ':') + 1, v, 2)) {
            ADD(15, v[0], v[1], step[1] == 'd' ? 1 : 0, 200000);
        } else if (!strncmp(step, "wheel:", 6) && parse_ints(step + 6, v, 3)) {
            ADD(7, v[0], v[1], v[2], 200000);
        } else if (!strncmp(step, "keydown:", 8) || !strncmp(step, "keyup:", 6)) {
            bool down = step[3] == 'd';
            const char *name = strchr(step, ':') + 1;
            static const struct { const char *name; int code, bit; } mods[] = {
                { "shift", 56, 0x200 }, { "option", 58, 0x800 }, { "control", 59, 0x1000 },
                { "command", 55, 0x100 }, { "capslock", 57, 0x400 },
            };
            bool done = false;
            for (size_t i = 0; i < sizeof mods / sizeof mods[0] && !done; i++)
                if (!strcmp(name, mods[i].name)) {
                    held = down ? held | mods[i].bit : held & ~mods[i].bit;
                    ADD(down ? 3 : 4, -1, held, mods[i].code, 50000);
                    done = true;
                }
            for (size_t i = 0; i < sizeof named_keys / sizeof named_keys[0] && !done; i++)
                if (!strcmp(name, named_keys[i].name)) {
                    ADD(down ? 3 : 4, named_keys[i].ch, held, named_keys[i].code, 50000);
                    done = true;
                }
            if (!done && strlen(name) == 1 && char_key((uint8_t)name[0]) >= 0) {
                ADD(down ? 3 : 4, (uint8_t)name[0], held, char_key((uint8_t)name[0]), 50000);
                done = true;
            }
            if (!done) {
                snprintf(err, errlen, "unknown key: %s", step);
                ok = false;
            }
        } else if (!strncmp(step, "cmd-", 4) || !strncmp(step, "text:", 5) || !strcmp(step, "return") ||
                   !strcmp(step, "tab")) {
            int mods = !strncmp(step, "cmd-", 4) ? 0x100 : 0;
            const char *chars = mods ? step + 4 : !strncmp(step, "text:", 5) ? step + 5 : step[0] == 'r' ? "\r" : "\t";
            for (const char *p = chars; *p; p++) {
                bool shift;
                int code = typed_key((uint8_t)*p, &shift);
                ADD(0, (uint8_t)*p, held << 16 | mods | held | (shift ? 0x200 : 0), code, 50000);
            }
        } else if (*step) {
            bool done = false;
            for (size_t i = 0; i < sizeof named_keys / sizeof named_keys[0] && !done; i++)
                if (!strcmp(step, named_keys[i].name)) {
                    ADD(0, named_keys[i].ch, held << 16 | held, named_keys[i].code, 50000);
                    done = true;
                }
            if (!done && strlen(step) == 1 && char_key((uint8_t)step[0]) >= 0) {
                ADD(0, (uint8_t)step[0], held << 16 | held, char_key((uint8_t)step[0]), 50000);
                done = true;
            }
            if (!done) {
                snprintf(err, errlen, "unknown --keys step: %s", step);
                ok = false;
            }
        }
    }
#undef ADD
    free(copy);
    return ok;
}

/* ---------------------------------------------------------------------- */
/* Running */

static unsigned log_mask(const char *list)
{
    static const struct { const char *name; unsigned bit; } names[] = {
        { "traps", LOG_TRAPS }, { "unimpl", LOG_UNIMPL }, { "seg", LOG_SEG }, { "rsrc", LOG_RSRC },
        { "mem", LOG_MEM }, { "speech", LOG_SPEECH },
    };
    unsigned m = LOG_UNIMPL | LOG_DEBUGGER;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strstr(list, names[i].name))
            m |= names[i].bit;
    return m;
}

/* --file-answer: the paths the next open and save dialogs are answered
 * with, in turn (as `bluebox run --file-answer` answers them). */
enum { MAX_ANSWERS = 16, MAX_DOCS = 64 };
static char *answers[MAX_ANSWERS];
static int nanswers, next_answer;
/* --open and --print: the documents the program is to open or print first
 * (Open Documents, Print Documents), in place of Open Application. */
static const char *docs[MAX_DOCS];
static bool doc_print[MAX_DOCS];
static int ndocs;

/* The program's first events, as the Finder sends them at a launch: its
 * documents to open, then to print, or Open Application. */
static void send_first_events(void)
{
    const char *list[MAX_DOCS];
    for (int pass = 0; pass < 2; pass++) {
        int n = 0;
        for (int i = 0; i < ndocs; i++)
            if (doc_print[i] == (pass == 1))
                list[n++] = docs[i];
        if (n)
            machine_open_documents(list, n, pass == 1);
    }
    if (!ndocs)
        machine_send_open_application();
}

static bool answer_file(const machine_file_request *rq, char *path, size_t pathsize, void *ctx)
{
    (void)rq;
    (void)ctx;
    if (next_answer >= nanswers || !path || !pathsize)
        return false;
    snprintf(path, pathsize, "%s", answers[next_answer]);
    fprintf(stderr, "BlueBoxSDK: file dialog answered with %s\n", answers[next_answer]);
    next_answer++;
    return true;
}

/* --print-to: every document printed to this file (or folder) as PDF,
 * through the host's renderer, or as PostScript for a .ps file. */
static const char *print_to;
static BBPrintToFileProc print_host;
static bool print_installed;

void BBSetPrintToFileHost(BBPrintToFileProc proc) { print_host = proc; }

static bool print_to_file(const machine_print_job *job, void *ctx)
{
    (void)ctx;
    if (!print_to)
        return false;
    size_t n = strlen(print_to);
    if (n > 3 && !strcmp(print_to + n - 3, ".ps")) {
        size_t len = 0;
        char *ps = machine_postscript(job, &len);
        FILE *f = ps ? fopen(print_to, "wb") : NULL;
        if (f) {
            fwrite(ps, 1, len, f);
            fclose(f);
            printf("printed %d page(s) to %s\n", job->npages, print_to);
        }
        bb_free(ps);
        return f != NULL;
    }
    if (!print_host) {
        fprintf(stderr, "BlueBoxSDK: %d page(s) not printed: PDF needs the host's renderer (link "
                        "BlueBoxSDKWindowed), or give --print-to a .ps file\n", job->npages);
        return false;
    }
    return print_host(job, print_to);
}

Boolean BBQuitRequested(void) { return quit_called || !running || machine_halted(); }

static void finish(int result)
{
    if (!running)
        return;
    uint64_t n = machine_instruction_count() - start_count;
    if (machine_halted())
        printf("stopped: %s after %llu instructions\n", machine_halt_reason(), (unsigned long long)n);
    else
        printf("ended: main returned %d after %llu instructions\n", result, (unsigned long long)n);
    fflush(stdout);
    running = false;
    windowed = false;
    if (nanswers)
        machine_set_file_handler(NULL, NULL);
    nanswers = next_answer = 0;
    if (print_installed)
        machine_set_print_handlers(NULL, NULL, NULL);
    print_installed = false;
    print_to = NULL;
    ndocs = 0;
    /* The machine is left as a host that goes on with it finds it: no
     * limit, no script (Blue Box's tests run one after another). */
    machine_set_instruction_limit(0);
    machine_script_clear();
    remove_stub();
}

/* The machine stopped as a classic program's quit stops it: a windowed
 * host sees that and ends the process. */
static void halt_quit(const char *why)
{
    if (!machine_halted())
        cpu_halt(g_cpu, "%s", why);
}

void ExitToShell(void)
{
    quit_called = true;
    bool was_windowed = windowed;
    finish(0);
    if (was_windowed) {
        halt_quit("ExitToShell");
        for (;;) /* until the host's main thread ends the process */
            pause();
    }
    exit(0);
}

/* The managers, as a program's start made them (InitGraf on globals of
 * the SDK's own, as the program has no A5 world of its own). */
static void init_managers(void)
{
    gaddr globals = tb_NewPtr(512, false, true);
    qd_globals = globals + 400;
    tb_InitGraf(qd_globals);
    tb_InitFonts();
    tb_InitWindows();
    tb_InitMenus();
    tb_TEInit();
    tb_InitDialogs(0);
    tb_InitCursor();
}

/* This thread owns the machine from now on. */
static void attach_here(void)
{
    owner = pthread_self();
    running = true;
    quit_called = false;
    depth = 0;
    nslots = 0; /* a new machine: the old stubs are gone */
    memset(kind_natives, 0, sizeof kind_natives);
    start_count = machine_instruction_count();
}

void BBAttachToMachine(void)
{
    attach_here();
    init_managers();
}

void BBDetachFromMachine(void) { running = false; }

static void usage(const char *why)
{
    fprintf(stderr, "BlueBoxSDK: %s\n", why);
    exit(2);
}

void BBSetWindowedHost(BBWindowedHostProc host) { windowed_host = host; }

/* The emulator thread's body in a windowed run: main on a thread of the
 * SDK's own with a main thread's stack (the host's threads have half a
 * megabyte), which owns the machine until main returns. */
static void *windowed_thread(void *arg)
{
    (void)arg;
    attach_here();
    screen_dirty_machine_thread();
    init_managers();
    const char *printing[MAX_DOCS];
    int np = 0;
    for (int i = 0; i < ndocs; i++)
        if (doc_print[i])
            printing[np++] = docs[i];
    if (np)
        machine_open_documents(printing, np, true);
    windowed_result = windowed_main(windowed_argc, windowed_argv);
    finish(windowed_result);
    halt_quit("ExitToShell (main returned)");
    return NULL;
}

static void windowed_body(void)
{
    pthread_attr_t attr;
    pthread_t t;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, (size_t)8 << 20);
    if (pthread_create(&t, &attr, windowed_thread, NULL)) {
        fprintf(stderr, "BlueBoxSDK: the program's thread did not start\n");
        halt_quit("the native program's thread did not start");
    } else {
        pthread_join(t, NULL);
    }
    pthread_attr_destroy(&attr);
}

int BBRun(int argc, char **argv, BBMainProc main_proc)
{
    bool headless = false, screen_given = false;
    const char *keys = NULL, *rsrc_file = NULL, *speech = NULL, *logs = NULL, *debugger = NULL;
    char name[64];
    const char *base = argc > 0 && argv[0] ? strrchr(argv[0], '/') : NULL;
    snprintf(name, sizeof name, "%s", base ? base + 1 : argc > 0 && argv[0] ? argv[0] : "Native");
    uint64_t budget = 200000000;
    int width = 640, height = 480;
    print_to = NULL;
    ndocs = 0;
    realtime = false;
    char **rest = calloc((size_t)argc + 1, sizeof *rest);
    if (!rest)
        return 1;
    int nrest = 0;
    if (argc > 0)
        rest[nrest++] = argv[0];
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--headless")) {
            headless = true;
        } else if (!strcmp(a, "--keys") && next) {
            keys = argv[++i];
        } else if (!strcmp(a, "--instructions") && next) {
            budget = strtoull(argv[++i], NULL, 10);
        } else if (!strcmp(a, "--screen") && next) {
            if (sscanf(argv[++i], "%dx%d", &width, &height) != 2 || width < 64 || height < 64)
                usage("--screen takes WxH");
            screen_given = true;
        } else if (!strcmp(a, "--speech-record") && next) {
            speech = argv[++i];
        } else if (!strcmp(a, "--resources") && next) {
            rsrc_file = argv[++i];
        } else if (!strcmp(a, "--name") && next) {
            snprintf(name, sizeof name, "%s", argv[++i]);
        } else if (!strcmp(a, "--log") && next) {
            logs = argv[++i];
        } else if (!strcmp(a, "--realtime")) {
            realtime = true;
        } else if (!strcmp(a, "--signature") && next) {
            if (strlen(argv[i + 1]) != 4)
                usage("--signature takes four characters (a creator code)");
            memcpy(signature, argv[++i], 5);
        } else if (!strcmp(a, "--debugger") && next) {
            debugger = argv[++i];
        } else if (!strcmp(a, "--print-to") && next) {
            print_to = argv[++i];
        } else if ((!strcmp(a, "--open") || !strcmp(a, "--print")) && next) {
            if (ndocs == MAX_DOCS)
                usage("too many --open and --print documents");
            docs[ndocs] = argv[++i];
            doc_print[ndocs++] = a[2] == 'p';
        } else if (!strcmp(a, "--file-answer") && next) {
            if (nanswers == MAX_ANSWERS)
                usage("too many --file-answer paths");
            answers[nanswers++] = argv[++i];
        } else {
            rest[nrest++] = argv[i];
        }
    }
    char err[512] = "";
    if (!headless) {
        if (!windowed_host)
            usage("this program runs headless only (--headless): windows need it linked with BlueBoxSDKWindowed");
        if (!write_stub(name, rsrc_file, err, sizeof err))
            usage(err);
        /* The options as `bluebox run` takes them. */
        char screen[32], speech_opt[1100];
        const char *opts[20 + 2 * MAX_ANSWERS + MAX_DOCS];
        int nopts = 0;
        /* Documents to open come first (the shell sends Open Documents for
         * them); to print, Print Documents once main runs. */
        for (int i = 0; i < ndocs; i++)
            if (!doc_print[i])
                opts[nopts++] = docs[i];
        if (print_to)
            opts[nopts++] = "--print-to", opts[nopts++] = print_to;
        if (debugger)
            opts[nopts++] = "--debugger", opts[nopts++] = debugger;
        if (keys)
            opts[nopts++] = "--keys", opts[nopts++] = keys;
        if (screen_given) {
            snprintf(screen, sizeof screen, "%dx%d", width, height);
            opts[nopts++] = "--screen", opts[nopts++] = screen;
        }
        if (logs)
            opts[nopts++] = "--log", opts[nopts++] = logs;
        if (speech) {
            snprintf(speech_opt, sizeof speech_opt, "record:%s", speech);
            opts[nopts++] = "--speech", opts[nopts++] = speech_opt;
        }
        for (int i = 0; i < nanswers; i++)
            opts[nopts++] = "--file-answer", opts[nopts++] = answers[i];
        nanswers = next_answer = 0; /* the shell's to answer */
        windowed = true;
        windowed_main = main_proc;
        windowed_argc = nrest;
        windowed_argv = rest;
        windowed_result = 0;
        last_slice = 0;
        windowed_host(app_path, nopts, opts, windowed_body);
        /* A host that returns (a test's): the run is over. */
        windowed = false;
        remove_stub();
        free(rest);
        return windowed_result;
    }

    machine_set_screen(width, height);
    if (!machine_boot(false))
        usage("the machine did not start");
    machine_set_log(logs ? log_mask(logs) : LOG_UNIMPL | LOG_DEBUGGER);
    if (speech && !machine_set_speech_record(speech))
        usage("--speech-record: cannot write there");
    if (!write_stub(name, rsrc_file, err, sizeof err))
        usage(err);
    if (!machine_launch(app_path, err, sizeof err)) {
        remove_stub();
        usage(err);
    }
    owner = pthread_self();
    running = true;
    quit_called = false;
    nslots = 0;
    memset(kind_natives, 0, sizeof kind_natives);
    start_count = machine_instruction_count();
    machine_set_instruction_limit(start_count + budget);
    if (keys && !queue_script(keys, start_count, err, sizeof err)) {
        remove_stub();
        usage(err);
    }

    if (nanswers)
        machine_set_file_handler(answer_file, NULL);
    machine_set_realtime(realtime);
    if (print_to) {
        machine_set_print_handlers(print_to_file, NULL, NULL);
        print_installed = true;
    }
    if (debugger)
        machine_set_debugger(!strcmp(debugger, "halt") ? DEBUGGER_HALT : !strcmp(debugger, "quiet") ? DEBUGGER_QUIET
                             : !strcmp(debugger, "stop") ? DEBUGGER_STOP : DEBUGGER_LOG);
    sdk_install_launcher(true);
    /* Other runs (bluebox send, a classic program's AESend) reach it. */
    machine_listen_for_apple_events();
    init_managers();
    send_first_events();
    int result = main_proc(nrest, rest);
    finish(result);
    free(rest);
    return result;
}
