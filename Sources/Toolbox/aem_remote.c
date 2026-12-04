/*
 * Apple Events between Blue Box processes, and from the host (`bluebox
 * send`).
 *
 * Each run that listens has a Unix socket named for its process ID and
 * its application's signature ("1234.54455854"), in a folder kept per user
 * and home folder ($TMPDIR/bluebox-ae-XXXXXXXX), so runs with another home
 * don't meet.  Events travel flattened (aem_flatten): a message is its
 * length (4 bytes, big-endian), the send mode (4 bytes) and the event; the
 * reply comes back on the same connection framed the same way, the
 * handler's result in place of the mode.  High-level events other than
 * Apple Events (PostHighLevelEvent) go the same way with no reply, in a
 * flattened form of their own (aem.c, raw_flatten).
 */
#include <errno.h>
#include <dirent.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "forks.h"
#include "machine.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

enum { kAENoReply = 1, kAEQueueReply = 2, kAEWaitReply = 3 };
enum { procNotFound = -600, errAETimeout = -1712, errAEEventNotHandled = -1708 };
enum { MAX_MESSAGE = 16 << 20 };

extern uint32_t g_app_creator;
extern uint16_t g_app_size_flags;

/* The send mode of a control message between runs (process_control). */
#define CONTROL_MODE 0x42426374u /* 'BBct' */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* The folder of sockets, made if need be.  BLUEBOX_AE_FOLDER names
 * another (a run that is to meet others with another home folder: a
 * test's). */
BB_HOST static char folder_path[512];

/* The usual folder, when this run made it: removed at exit if no run is
 * left in it (the folder is per home folder, so scratch homes left one each). */
BB_HOST static char usual_path[512];
bool sharedheap_unused_unlink(const char *folder);
void sharedheap_release(void);

static void remove_usual_folder(void)
{
    if (!usual_path[0])
        return;
    sharedheap_release();
    DIR *d = opendir(usual_path);
    if (!d)
        return;
    char names[64][64];
    int n = 0;
    bool busy = false;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2])))
            continue;
        int pid = atoi(e->d_name);
        if (!strncmp(e->d_name, "shared-heap", 11))
            pid = 0;
        else if (pid <= 0 || pid == (int)getpid() || (kill(pid, 0) != 0 && errno == ESRCH))
            pid = 0; /* ours, or left by a run that ended badly */
        else
            busy = true; /* another run's */
        if (!pid && n < 64 && strlen(e->d_name) < 64)
            strcpy(names[n++], e->d_name);
    }
    closedir(d);
    /* Another run in the folder, or sharing the system heap: it stays. */
    if (busy || !sharedheap_unused_unlink(usual_path))
        return;
    for (int i = 0; i < n; i++) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s", usual_path, names[i]);
        unlink(path);
    }
    rmdir(usual_path); /* not if something is left */
}

static const char *folder(void)
{
    char *path = folder_path;
    if (path[0])
        return path;
    const char *given = getenv("BLUEBOX_AE_FOLDER");
    if (given && *given && strlen(given) < sizeof folder_path) {
        snprintf(folder_path, sizeof folder_path, "%s", given);
        mkdir(path, 0700);
        return path;
    }
    const char *tmp = getenv("TMPDIR"), *home = getenv("HOME");
    if (!tmp || !*tmp)
        tmp = "/tmp/";
    uint32_t h = 2166136261u; /* FNV-1a of the home folder */
    for (const char *p = home ? home : ""; *p; p++)
        h = (h ^ (uint8_t)*p) * 16777619u;
    bool slash = tmp[strlen(tmp) - 1] == '/';
    snprintf(path, sizeof folder_path, "%s%sbluebox-ae-%08x", tmp, slash ? "" : "/", h);
    mkdir(path, 0700);
    if (!usual_path[0]) {
        snprintf(usual_path, sizeof usual_path, "%s", path);
        atexit(remove_usual_folder);
    }
    return path;
}

/* The folder of sockets, for tests that stand in for another run. */
const char *aem_socket_folder(void) { return folder(); }

/* Another folder of runs from now on (NULL: the usual one), for tests
 * that must not meet the user's own runs; a socket this run made stays
 * where it is. */
BB_HOST static uint64_t other_gestalt_read; /* when the runs' Gestalt values were read (ms); 0 never */
BB_HOST static bool given_folder;

void aem_set_socket_folder(const char *path)
{
    snprintf(folder_path, sizeof folder_path, "%s", path ? path : "");
    given_folder = path != NULL;
    if (path)
        mkdir(folder_path, 0700);
    process_memory_forget();
    other_gestalt_read = 0;
}

static bool write_all(int fd, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return false;
        p += k;
        n -= (size_t)k;
    }
    return true;
}

/* Read n bytes, waiting at most timeout_ms in all (negative: for ever). */
static bool read_all(int fd, uint8_t *p, size_t n, int timeout_ms)
{
    while (n) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        int r = poll(&pfd, 1, timeout_ms);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        ssize_t k = read(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return false;
        p += k;
        n -= (size_t)k;
    }
    return true;
}

static bool send_message(int fd, uint32_t word, const uint8_t *data, uint32_t len)
{
    uint8_t head[8];
    put32(head, len + 4);
    put32(head + 4, word);
    return write_all(fd, head, 8) && (!len || write_all(fd, data, len));
}

/* A message: its word, and its data (the host's memory: a thread of the
 * host's reads it, which a restore must not free under it). */
static bool read_message(int fd, int timeout_ms, uint32_t *word, uint8_t **data, uint32_t *len)
{
    uint8_t head[8];
    if (!read_all(fd, head, 8, timeout_ms))
        return false;
    uint32_t n = be32(head);
    if (n < 4 || n > MAX_MESSAGE)
        return false;
    *word = be32(head + 4);
    *len = n - 4;
    *data = bb_host_malloc(*len ? *len : 1);
    if (*len && !read_all(fd, *data, *len, timeout_ms)) {
        bb_host_free(*data);
        return false;
    }
    return true;
}

/* ---------------------------------------------------------------------- */
/* Listening */

BB_HOST static char socket_path[600]; /* this process's listener */

/* Beside each socket, "<pid>.<signature>.info": what the run tells the
 * others of itself for GetProcessInformation: its name (a Pascal string),
 * its type ('APPL', or 'FNDR' for a Finder) and its application's host
 * path; then a NUL and its details (machine_ae_run_details), which a
 * reader taking the path as a C string never sees. */
static void info_path(char *out, size_t size, const char *socket)
{
    snprintf(out, size, "%s.info", socket);
}

static void unlink_socket(void)
{
    if (socket_path[0]) {
        char info[620];
        info_path(info, sizeof info, socket_path);
        unlink(socket_path);
        unlink(info);
    }
}

extern char g_app_path[];

/* The memory this run last told the others of (machine_ae_publish_memory). */
BB_HOST static uint32_t told_partition, told_used;

/* The Gestalt values this run registered that mean something elsewhere
 * (machine_ae_publish_gestalt). */
enum { MAX_TOLD_GESTALT = 32 };
BB_HOST static uint32_t told_gestalt[MAX_TOLD_GESTALT][2];
BB_HOST static int told_gestalts;

/* Written before the socket is made, so a run listed is a run described;
 * whole or not at all (renamed into place). */
static void write_info(void)
{
    char info[620], tmp[640];
    info_path(info, sizeof info, socket_path);
    snprintf(tmp, sizeof tmp, "%s.%d", info, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return;
    uint8_t name[32], type[4];
    gget(name, LM_CurApName, 32);
    if (name[0] > 31)
        name[0] = 31;
    put32(type, T(g_is_finder ? "FNDR" : "APPL"));
    fwrite(name, 1, 1 + (size_t)name[0], f);
    fwrite(type, 1, 4, f);
    char full[PATH_MAX]; /* the others' current folder is not ours */
    fputs(g_app_path[0] && realpath(g_app_path, full) ? full : g_app_path, f);
    /* The details: who launched it (BLUEBOX_LAUNCHER, a process ID), when
     * (seconds since 1970) and its SIZE flags. */
    uint8_t more[1 + 4 + 4 + 2] = { 0 };
    const char *launcher = getenv("BLUEBOX_LAUNCHER");
    put32(more + 1, launcher ? (uint32_t)atoi(launcher) : 0);
    put32(more + 5, (uint32_t)time(NULL));
    more[9] = (uint8_t)(g_app_size_flags >> 8), more[10] = (uint8_t)g_app_size_flags;
    fwrite(more, 1, sizeof more, f);
    /* Then its partition and what is in use in it, rewritten as they
     * change; a reader of the details alone stops before them. */
    uint8_t mem[8];
    put32(mem, told_partition);
    put32(mem + 4, told_used);
    fwrite(mem, 1, sizeof mem, f);
    /* Then the Gestalt values it registered: a count, and each selector
     * and value. */
    uint8_t g[2 + MAX_TOLD_GESTALT * 8];
    g[0] = 0, g[1] = (uint8_t)told_gestalts;
    for (int i = 0; i < told_gestalts; i++) {
        put32(g + 2 + i * 8, told_gestalt[i][0]);
        put32(g + 6 + i * 8, told_gestalt[i][1]);
    }
    fwrite(g, 1, 2 + (size_t)told_gestalts * 8, f);
    if (fclose(f) != 0 || rename(tmp, info) != 0)
        unlink(tmp);
}

static void reply_to_connection(void *ctx, const uint8_t *data, uint32_t len, int16_t err)
{
    int fd = (int)(intptr_t)ctx;
    send_message(fd, (uint32_t)(int32_t)err, data, data ? len : 0);
    close(fd);
}

static void *listener(void *arg)
{
    int sock = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(sock, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED)
                continue;
            return NULL;
        }
        uint32_t mode, len;
        uint8_t *data;
        if (!read_message(fd, 5000, &mode, &data, &len)) {
            close(fd);
            continue;
        }
        if (mode == CONTROL_MODE) { /* from another run's Process Manager */
            int16_t err = len >= 4 ? process_control(be32(data), len >= 8 ? (int)be32(data + 4) : 0) : paramErr;
            send_message(fd, (uint32_t)(int32_t)err, NULL, 0);
            close(fd);
        } else if ((mode & 3) == kAENoReply) {
            aem_queue_flat(data, len, NULL, NULL);
            close(fd);
        } else
            aem_queue_flat(data, len, reply_to_connection, (void *)(intptr_t)fd);
        bb_host_free(data);
    }
}

bool machine_listen_for_apple_events(void)
{
    if (socket_path[0])
        return true;
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    snprintf(socket_path, sizeof socket_path, "%s/%d.%08X", folder(), (int)getpid(), g_app_creator);
    if (strlen(socket_path) >= sizeof sa.sun_path) {
        socket_path[0] = 0;
        return false;
    }
    strcpy(sa.sun_path, socket_path);
    unlink(socket_path);
    mkdir(folder(), 0700); /* another run's exit may have removed it */
    write_info();
    int sock = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sock < 0 || bind(sock, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(sock, 8) != 0) {
        if (sock >= 0)
            close(sock);
        unlink_socket();
        socket_path[0] = 0;
        return false;
    }
    signal(SIGPIPE, SIG_IGN); /* a sender that went away */
    atexit(unlink_socket);
    pthread_t t;
    pthread_create(&t, NULL, listener, (void *)(intptr_t)sock);
    pthread_detach(t);
    return true;
}

/* ---------------------------------------------------------------------- */
/* Sending */

int machine_ae_processes(machine_ae_process *out, int max)
{
    DIR *d = opendir(folder());
    if (!d)
        return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        int pid;
        unsigned sig;
        char extra;
        if (sscanf(e->d_name, "%d.%8X%c", &pid, &sig, &extra) != 2)
            continue;
        if (kill(pid, 0) != 0 && errno == ESRCH) { /* left by a run that ended badly */
            char path[600], info[620];
            snprintf(path, sizeof path, "%s/%s", folder(), e->d_name);
            info_path(info, sizeof info, path);
            unlink(path);
            unlink(info);
            continue;
        }
        out[n++] = (machine_ae_process){ pid, sig };
    }
    closedir(d);
    return n;
}

bool machine_ae_process_info(int pid, uint32_t sig, uint8_t name[32], uint32_t *type, char *path, size_t size)
{
    char sock[600], info[620];
    snprintf(sock, sizeof sock, "%s/%d.%08X", folder(), pid, sig);
    info_path(info, sizeof info, sock);
    FILE *f = fopen(info, "rb");
    if (!f)
        return false;
    uint8_t buf[1100];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    if (n < 1 || buf[0] > 31 || n < 1u + buf[0] + 4 || !size)
        return false;
    memcpy(name, buf, 1 + (size_t)buf[0]);
    *type = be32(buf + 1 + buf[0]);
    size_t at = 1 + (size_t)buf[0] + 4, len = n - at;
    if (len >= size)
        len = size - 1;
    memcpy(path, buf + at, len);
    path[len] = 0;
    return true;
}

bool machine_ae_run_details(int pid, uint32_t sig, machine_ae_run_detail *out)
{
    char sock[600], info[620];
    snprintf(sock, sizeof sock, "%s/%d.%08X", folder(), pid, sig);
    info_path(info, sizeof info, sock);
    memset(out, 0, sizeof *out);
    FILE *f = fopen(info, "rb");
    if (!f)
        return false;
    uint8_t buf[1200];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    if (n < 1 || n < 1u + buf[0] + 4)
        return false;
    size_t at = 1 + (size_t)buf[0] + 4;
    const uint8_t *nul = memchr(buf + at, 0, n - at);
    if (!nul || (size_t)(nul - buf) + 11 > n) /* an older run's: no details */
        return false;
    const uint8_t *d = nul + 1;
    out->launcher = (int)be32(d);
    out->started = (int64_t)be32(d + 4);
    out->size_flags = (uint16_t)(d[8] << 8 | d[9]);
    if ((size_t)(d - buf) + 18 <= n) {
        out->partition = be32(d + 10);
        out->used = be32(d + 14);
    }
    return true;
}

void machine_ae_publish_memory(uint32_t partition, uint32_t used)
{
    if (partition == told_partition && used == told_used)
        return;
    told_partition = partition;
    told_used = used;
    if (socket_path[0])
        write_info();
}

void machine_ae_publish_gestalt(uint32_t selector, uint32_t value, bool gone)
{
    int i = 0;
    while (i < told_gestalts && told_gestalt[i][0] != selector)
        i++;
    if (gone) {
        if (i == told_gestalts)
            return;
        memmove(told_gestalt[i], told_gestalt[i + 1], sizeof told_gestalt[0] * (size_t)(told_gestalts - i - 1));
        told_gestalts--;
    } else {
        if (i < told_gestalts && told_gestalt[i][1] == value)
            return;
        if (i == MAX_TOLD_GESTALT)
            return;
        told_gestalt[i][0] = selector;
        told_gestalt[i][1] = value;
        if (i == told_gestalts)
            told_gestalts++;
    }
    if (socket_path[0])
        write_info();
}

int machine_ae_told_gestalt(uint32_t *selectors, uint32_t *values, int max)
{
    int n = 0;
    for (; n < told_gestalts && n < max; n++) {
        selectors[n] = told_gestalt[n][0];
        values[n] = told_gestalt[n][1];
    }
    return n;
}

/* The other runs' Gestalt values, read from their listings at most every
 * half second (a program may ask for a selector nobody has in a loop). */
enum { MAX_OTHER_GESTALT = 128 };
BB_HOST static uint32_t other_gestalt[MAX_OTHER_GESTALT][2];
BB_HOST static int other_gestalts;

static void read_other_gestalts(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000 + 1;
    if (other_gestalt_read && now - other_gestalt_read < 500)
        return;
    other_gestalt_read = now;
    other_gestalts = 0;
    machine_ae_process runs[64];
    int n = machine_ae_processes(runs, 64);
    for (int r = 0; r < n; r++) {
        if (runs[r].pid == (int)getpid())
            continue;
        char sock[600], info[620];
        snprintf(sock, sizeof sock, "%s/%d.%08X", folder(), runs[r].pid, runs[r].signature);
        info_path(info, sizeof info, sock);
        FILE *f = fopen(info, "rb");
        if (!f)
            continue;
        uint8_t buf[1600];
        size_t len = fread(buf, 1, sizeof buf, f);
        fclose(f);
        if (len < 1 || len < 1u + buf[0] + 4)
            continue;
        size_t at = 1 + (size_t)buf[0] + 4;
        const uint8_t *nul = memchr(buf + at, 0, len - at);
        /* the details (11), the memory (8), then the count */
        if (!nul || (size_t)(nul - buf) + 1 + 10 + 8 + 2 > len)
            continue;
        const uint8_t *g = nul + 1 + 10 + 8;
        int count = g[0] << 8 | g[1];
        for (int i = 0; i < count && (size_t)(g + 2 + i * 8 + 8 - buf) <= len && other_gestalts < MAX_OTHER_GESTALT; i++) {
            other_gestalt[other_gestalts][0] = be32(g + 2 + i * 8);
            other_gestalt[other_gestalts][1] = be32(g + 6 + i * 8);
            other_gestalts++;
        }
    }
}

bool machine_ae_other_gestalt(uint32_t selector, uint32_t *value)
{
    /* Only a run listening among the runs it would read, or a test given
     * a folder of its own (not a test or tool otherwise, which would meet
     * the user's own runs). */
    size_t in = strlen(folder());
    bool listening = socket_path[0] && strncmp(socket_path, folder(), in) == 0 && socket_path[in] == '/';
    if (!listening && !given_folder)
        return false;
    read_other_gestalts();
    for (int i = 0; i < other_gestalts; i++)
        if (other_gestalt[i][0] == selector) {
            *value = other_gestalt[i][1];
            return true;
        }
    return false;
}

static int connect_to(int pid, uint32_t sig)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s/%d.%08X", folder(), pid, sig);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int16_t machine_ae_send(int pid, uint32_t sig, const uint8_t *event, uint32_t len, int mode, int timeout_ms,
                        uint8_t **reply, uint32_t *reply_len)
{
    *reply = NULL;
    *reply_len = 0;
    int fd = connect_to(pid, sig);
    if (fd < 0)
        return procNotFound;
    signal(SIGPIPE, SIG_IGN);
    if (!send_message(fd, (uint32_t)mode, event, len)) {
        close(fd);
        return procNotFound;
    }
    if ((mode & 3) == kAENoReply) {
        close(fd);
        return noErr;
    }
    uint32_t err;
    bool ok = read_message(fd, timeout_ms, &err, reply, reply_len);
    close(fd);
    if (!ok)
        return errAETimeout;
    if (!*reply_len) {
        bb_host_free(*reply);
        *reply = NULL;
    }
    return (int16_t)err;
}

int16_t aem_remote_control(int pid, uint32_t sig, uint32_t command, int arg)
{
    int fd = connect_to(pid, sig);
    if (fd < 0)
        return procNotFound;
    signal(SIGPIPE, SIG_IGN);
    uint8_t msg[8];
    put32(msg, command);
    put32(msg + 4, (uint32_t)arg);
    uint32_t err = (uint32_t)procNotFound, len;
    uint8_t *data = NULL;
    if (!send_message(fd, CONTROL_MODE, msg, sizeof msg) || !read_message(fd, 5000, &err, &data, &len))
        err = (uint32_t)(int32_t)procNotFound;
    bb_host_free(data);
    close(fd);
    return (int16_t)err;
}

/* A queued reply: waited for on a thread of its own, then delivered to the
 * program as an Answer event; in the host's memory, as the thread holds
 * it across any restore. */
typedef struct {
    int pid;
    uint32_t sig;
    uint8_t *event;
    uint32_t len;
} queued_send;

static void *await_reply(void *arg)
{
    queued_send *q = arg;
    uint8_t *reply;
    uint32_t len;
    if (machine_ae_send(q->pid, q->sig, q->event, q->len, kAEQueueReply, -1, &reply, &len) == noErr && reply)
        aem_queue_flat(reply, len, NULL, NULL);
    bb_host_free(reply);
    bb_host_free(q->event);
    bb_host_free(q);
    return NULL;
}

/* The process an address names: a signature ('sign'), a process ID
 * ('kpid'), a serial number ('psn ', {1, process ID}: the Process
 * Manager's for other runs) or a target ID ('targ', by its port's
 * creator). */
static bool find_target(const uint8_t *addr, uint32_t type, uint32_t len, machine_ae_process *found)
{
    uint32_t sig = 0;
    int pid = 0;
    if (type == T("sign") && len >= 4)
        sig = be32(addr);
    else if (type == T("kpid") && len >= 4)
        pid = (int)be32(addr);
    else if (type == T("psn ") && len >= 8 && be32(addr) == 1)
        pid = (int)be32(addr + 4);
    else if (type == T("targ") && len >= TargetID_SIZEOF)
        sig = be32(addr + TargetID_name_off + PPCPortRec_u_port_creator_off);
    else
        return false;
    /* A run just launched is waited for: the event is the program's
     * first, as a launched process's queue holds it on a Mac. */
    for (int tries = 0; tries < 2; tries++) {
        machine_ae_process procs[64];
        int n = machine_ae_processes(procs, 64);
        for (int i = 0; i < n; i++)
            if (procs[i].pid != getpid() && !process_other_run_quit_by_us(procs[i].pid) &&
                (pid ? procs[i].pid == pid : procs[i].signature == sig)) {
                *found = procs[i];
                return true;
            }
        if (!pid || !process_await_launched(pid))
            break;
    }
    return false;
}

/* For AESend: an event to another Blue Box process.  The timeout is in
 * ticks (kAEDefaultTimeout, -1, about a minute; kNoTimeOut, -2). */
int16_t aem_remote_send(const uint8_t *addr, uint32_t addr_type, uint32_t addr_len, const uint8_t *event,
                        uint32_t len, int mode, int32_t timeout, uint8_t **reply, uint32_t *reply_len)
{
    *reply = NULL;
    *reply_len = 0;
    machine_ae_process p;
    if (!find_target(addr, addr_type, addr_len, &p))
        return procNotFound;
    if (mode == kAEQueueReply) {
        queued_send *q = bb_host_malloc(sizeof *q);
        *q = (queued_send){ p.pid, p.signature, bb_host_malloc(len), len };
        memcpy(q->event, event, len);
        pthread_t t;
        pthread_create(&t, NULL, await_reply, q);
        pthread_detach(t);
        return noErr;
    }
    int ms = timeout == -2 ? -1 : timeout == -1 ? 60000 : timeout * 1000 / 60;
    int16_t err = machine_ae_send(p.pid, p.signature, event, len, mode, ms, reply, reply_len);
    /* Delivered: the handler's error is in the reply (keyErrorNumber). */
    return *reply ? noErr : err;
}

/* For AESend's wait with an idle or filter procedure: the event sent, and
 * the connection its reply comes back on (aem_remote_await); -1 if it
 * could not be sent, *err saying why. */
int aem_remote_start(const uint8_t *addr, uint32_t addr_type, uint32_t addr_len, const uint8_t *event, uint32_t len,
                     int mode, int16_t *err)
{
    machine_ae_process p;
    *err = procNotFound;
    if (!find_target(addr, addr_type, addr_len, &p))
        return -1;
    int fd = connect_to(p.pid, p.signature);
    if (fd < 0)
        return -1;
    signal(SIGPIPE, SIG_IGN);
    if (!send_message(fd, (uint32_t)mode, event, len)) {
        close(fd);
        return -1;
    }
    *err = noErr;
    return fd;
}

/* The reply, if it comes within ms: 1 when it has (the connection then
 * closed, *reply and *err set as aem_remote_send's), 0 if not yet, -1 if
 * the connection failed (closed; *err errAETimeout). */
int aem_remote_await(int fd, int ms, uint8_t **reply, uint32_t *reply_len, int16_t *err)
{
    *reply = NULL;
    *reply_len = 0;
    struct pollfd pfd = { fd, POLLIN, 0 };
    int r = poll(&pfd, 1, ms);
    if (r == 0 || (r < 0 && errno == EINTR))
        return 0;
    uint32_t word;
    bool ok = r > 0 && read_message(fd, 60000, &word, reply, reply_len);
    close(fd);
    if (!ok) {
        *err = errAETimeout;
        return -1;
    }
    if (!*reply_len) {
        bb_host_free(*reply);
        *reply = NULL;
    }
    *err = *reply ? noErr : (int16_t)word; /* delivered: the handler's error is in the reply */
    return 1;
}

/* Quit from a program to another run: the run is the user's, so it is
 * not told; it leaves this program's process list, as a run that quit.
 * One the program launched is its own, and is told. */
bool aem_remote_quit(const uint8_t *addr, uint32_t addr_type, uint32_t addr_len, int16_t *err)
{
    machine_ae_process p;
    *err = procNotFound;
    if (!find_target(addr, addr_type, addr_len, &p))
        return true;
    if (process_launched_by_us(p.pid))
        return false;
    process_other_run_quit(p.pid);
    *err = noErr;
    return true;
}

/* ---------------------------------------------------------------------- */
/* Replies, read on the host */

/* The parameter `key` of a flattened record: its type, data and length. */
static bool flat_param(const uint8_t *p, uint32_t len, uint32_t key, uint32_t *type, const uint8_t **data,
                       uint32_t *dlen)
{
    if (len < 12 || be32(p) != 0x42526563 /* 'BRec' */)
        return false;
    uint32_t na = be32(p + 4), np = be32(p + 8), off = 12;
    for (uint32_t i = 0; i < na + np && off + 12 <= len; i++) {
        uint32_t k = be32(p + off), t = be32(p + off + 4), n = be32(p + off + 8);
        if (off + 12 + n > len)
            break;
        if (i >= na && k == key) {
            *type = t;
            *data = p + off + 12;
            *dlen = n;
            return true;
        }
        off += 12 + ((n + 1) & ~1u);
    }
    return false;
}

static void render(uint32_t type, const uint8_t *d, uint32_t n, char *out, size_t size)
{
    if (type == T("TEXT") || type == T("cstr")) {
        size_t k = macroman_to_utf8(d, n, out, size);
        for (size_t i = 0; i < k; i++)
            if (out[i] == '\r')
                out[i] = '\n';
    } else if (type == T("long") && n == 4)
        snprintf(out, size, "%d", (int32_t)be32(d));
    else if (type == T("shor") && n == 2)
        snprintf(out, size, "%d", (int16_t)(d[0] << 8 | d[1]));
    else if (type == T("bool") && n >= 1)
        snprintf(out, size, "%s", d[0] ? "true" : "false");
    else if ((type == T("enum") || type == T("type")) && n == 4)
        snprintf(out, size, "%.4s", (const char *)d);
    else
        snprintf(out, size, "«%.4s» (%u bytes)", (const char *)&(uint32_t){ __builtin_bswap32(type) }, n);
}

bool machine_ae_reply_result(const uint8_t *reply, uint32_t len, char *text, size_t size, int32_t *errn)
{
    uint32_t type, n;
    const uint8_t *d;
    *errn = 0;
    if (size)
        text[0] = 0;
    if (flat_param(reply, len, T("errn"), &type, &d, &n) && (type == T("long") || type == T("shor")))
        *errn = type == T("long") ? (int32_t)be32(d) : (int16_t)(d[0] << 8 | d[1]);
    if (flat_param(reply, len, T("----"), &type, &d, &n)) {
        render(type, d, n, text, size);
        return true;
    }
    if (flat_param(reply, len, T("errs"), &type, &d, &n)) /* the error's message */
        render(type, d, n, text, size);
    return false;
}

int16_t machine_ae_send_to(int pid, uint32_t sig, uint32_t cls, uint32_t id, const char *const *files, int nfiles,
                           const char *text, bool wait, char *result, size_t size, int32_t *errn)
{
    uint32_t len, rlen;
    uint8_t *event = aem_build_flat(cls, id, files, nfiles, text, wait, &len), *reply;
    int16_t err = machine_ae_send(pid, sig, event, len, wait ? kAEWaitReply : kAENoReply, 120000, &reply, &rlen);
    bb_free(event);
    *errn = 0;
    if (size)
        result[0] = 0;
    if (reply)
        machine_ae_reply_result(reply, rlen, result, size, errn);
    bb_host_free(reply);
    return err;
}
