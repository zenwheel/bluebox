/*
 * The MIDI Manager's host client on Linux's MIDI: an ALSA sequencer
 * client, as CoreMIDI's is on macOS (Sources/BlueBoxHost/MIDI.swift).
 * What programs send goes out of its output port to every destination it
 * connected (the sequencer's MIDI ports that take input: a USB interface,
 * a synthesizer program), and every source it connected plays into its
 * input port; ports that come and go later (the system's announcements)
 * are connected or forgotten as they do.  Midi Through and PipeWire's own
 * bridge ports are not destinations: sending there reaches nothing heard,
 * and with no destination the machine plays on the General MIDI
 * synthesizer instead.
 *
 * libasound is opened when the client is made (dlopen), so a run without
 * it, or without a sequencer (/dev/snd/seq; a container), has no ports.
 * Its headers are needed to build (the event's layout and its macros).
 */
#include "host_sound.h"

#if defined(__linux__) && __has_include(<alsa/asoundlib.h>)
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <alsa/asoundlib.h>

/* The library's calls, found by name when it is opened. */
#define SEQ_CALLS(X) \
    X(snd_seq_open) X(snd_seq_close) X(snd_seq_set_client_name) X(snd_seq_create_simple_port) \
    X(snd_seq_client_id) X(snd_seq_connect_to) X(snd_seq_connect_from) X(snd_seq_disconnect_to) \
    X(snd_seq_disconnect_from) X(snd_seq_nonblock) X(snd_seq_poll_descriptors_count) \
    X(snd_seq_poll_descriptors) X(snd_seq_event_input) X(snd_seq_event_output_direct) \
    X(snd_seq_client_info_malloc) X(snd_seq_client_info_free) X(snd_seq_client_info_set_client) \
    X(snd_seq_client_info_get_client) X(snd_seq_client_info_get_name) X(snd_seq_query_next_client) \
    X(snd_seq_port_info_malloc) X(snd_seq_port_info_free) X(snd_seq_port_info_set_client) \
    X(snd_seq_port_info_set_port) X(snd_seq_port_info_get_port) X(snd_seq_port_info_get_capability) \
    X(snd_seq_port_info_get_type) X(snd_seq_query_next_port) X(snd_midi_event_new) X(snd_midi_event_free) \
    X(snd_midi_event_reset_encode) X(snd_midi_event_reset_decode) X(snd_midi_event_no_status) \
    X(snd_midi_event_encode) X(snd_midi_event_decode) X(snd_strerror) X(snd_lib_error_set_handler)
#define SEQ_DECLARE(name) static __typeof__(name) *p_##name;
SEQ_CALLS(SEQ_DECLARE)

static pthread_mutex_t lib_lock = PTHREAD_MUTEX_INITIALIZER;
static bool lib_tried, lib_ok;
static char lib_failure[160];

static bool open_library(void)
{
    if (lib_tried)
        return lib_ok;
    lib_tried = true;
    void *lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        snprintf(lib_failure, sizeof lib_failure, "no ALSA library (%s)", dlerror());
        return false;
    }
#define SEQ_FIND(name) \
    if (!(p_##name = (__typeof__(name) *)dlsym(lib, #name))) { \
        snprintf(lib_failure, sizeof lib_failure, "the ALSA library has no %s", #name); \
        return false; \
    }
    SEQ_CALLS(SEQ_FIND)
    lib_ok = true;
    return true;
}

static bool library(char *why, size_t whylen)
{
    pthread_mutex_lock(&lib_lock);
    bool ok = open_library();
    if (!ok && why && whylen)
        snprintf(why, whylen, "%s", lib_failure);
    pthread_mutex_unlock(&lib_lock);
    return ok;
}

#define MAX_LINKS 64
#define MAX_MESSAGE 4096 /* the machine's longest (System Exclusive) */

typedef struct {
    int client, port;
} addr;

struct hs_midi_host {
    snd_seq_t *seq;
    pthread_mutex_t lock;  /* the sequencer's calls but the input thread's poll */
    int me, in_port, out_port;
    addr dests[MAX_LINKS], sources[MAX_LINKS];
    int ndests, nsources;
    snd_midi_event_t *enc, *dec;
    hs_midi_in_fn got;
    void *ctx;
    pthread_t thread;
    volatile bool stop;
};

static bool has(const addr *list, int n, addr a)
{
    for (int i = 0; i < n; i++)
        if (list[i].client == a.client && list[i].port == a.port)
            return true;
    return false;
}

/* Held: every port there is now looked at; new sources and destinations
 * connected, those gone forgotten. */
static void scan(hs_midi_host *h)
{
    snd_seq_client_info_t *ci;
    snd_seq_port_info_t *pi;
    if (p_snd_seq_client_info_malloc(&ci) < 0)
        return;
    if (p_snd_seq_port_info_malloc(&pi) < 0) {
        p_snd_seq_client_info_free(ci);
        return;
    }
    addr dests[MAX_LINKS], sources[MAX_LINKS];
    int nd = 0, ns = 0;
    p_snd_seq_client_info_set_client(ci, -1);
    while (p_snd_seq_query_next_client(h->seq, ci) >= 0) {
        int client = p_snd_seq_client_info_get_client(ci);
        const char *name = p_snd_seq_client_info_get_name(ci);
        if (client == SND_SEQ_CLIENT_SYSTEM || client == h->me)
            continue;
        /* Through ports and PipeWire's bridge pass things on to nothing heard. */
        bool relay = name && (!strcmp(name, "Midi Through") || !strncmp(name, "PipeWire", 8));
        p_snd_seq_port_info_set_client(pi, client);
        p_snd_seq_port_info_set_port(pi, -1);
        while (p_snd_seq_query_next_port(h->seq, pi) >= 0) {
            unsigned cap = p_snd_seq_port_info_get_capability(pi), type = p_snd_seq_port_info_get_type(pi);
            addr a = { client, p_snd_seq_port_info_get_port(pi) };
            if ((cap & SND_SEQ_PORT_CAP_NO_EXPORT) || !(type & (SND_SEQ_PORT_TYPE_MIDI_GENERIC |
                                                                 SND_SEQ_PORT_TYPE_SYNTH |
                                                                 SND_SEQ_PORT_TYPE_HARDWARE |
                                                                 SND_SEQ_PORT_TYPE_SYNTHESIZER)))
                continue;
            if (!relay && (cap & (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) ==
                              (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE) && nd < MAX_LINKS) {
                if (has(h->dests, h->ndests, a) ||
                    p_snd_seq_connect_to(h->seq, h->out_port, a.client, a.port) >= 0)
                    dests[nd++] = a;
            }
            if (!relay && (cap & (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) ==
                              (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ) && ns < MAX_LINKS) {
                if (has(h->sources, h->nsources, a) ||
                    p_snd_seq_connect_from(h->seq, h->in_port, a.client, a.port) >= 0)
                    sources[ns++] = a;
            }
        }
    }
    memcpy(h->dests, dests, sizeof dests[0] * (size_t)nd);
    memcpy(h->sources, sources, sizeof sources[0] * (size_t)ns);
    h->ndests = nd;
    h->nsources = ns;
    p_snd_seq_port_info_free(pi);
    p_snd_seq_client_info_free(ci);
}

/* The input thread: what the sources play, as MIDI bytes, to `got`; the
 * system's announcements of ports coming and going rescan. */
static void *input(void *arg)
{
    hs_midi_host *h = arg;
    int nfds = p_snd_seq_poll_descriptors_count(h->seq, POLLIN);
    if (nfds < 1 || nfds > 4)
        return NULL;
    struct pollfd fds[4];
    p_snd_seq_poll_descriptors(h->seq, fds, (unsigned)nfds, POLLIN);
    unsigned char bytes[MAX_MESSAGE];
    while (!h->stop) {
        if (poll(fds, (nfds_t)nfds, 200) <= 0)
            continue;
        pthread_mutex_lock(&h->lock);
        snd_seq_event_t *ev;
        bool rescan = false;
        while (p_snd_seq_event_input(h->seq, &ev) >= 0 && ev) {
            switch (ev->type) {
            case SND_SEQ_EVENT_CLIENT_START: case SND_SEQ_EVENT_CLIENT_EXIT:
            case SND_SEQ_EVENT_PORT_START: case SND_SEQ_EVENT_PORT_EXIT: case SND_SEQ_EVENT_PORT_CHANGE:
                rescan = true;
                break;
            default: {
                long n = p_snd_midi_event_decode(h->dec, bytes, sizeof bytes, ev);
                if (n > 0 && h->got) {
                    pthread_mutex_unlock(&h->lock);
                    h->got(bytes, (int)n, h->ctx);
                    pthread_mutex_lock(&h->lock);
                }
                break;
            }
            }
        }
        if (rescan)
            scan(h);
        pthread_mutex_unlock(&h->lock);
    }
    return NULL;
}

bool hs_midi_available(char *why, size_t whylen) { return library(why, whylen); }

/* ALSA's own complaints (no /dev/snd/seq, the common case) kept off stderr:
 * the caller is told why. */
static void quiet(const char *file, int line, const char *function, int err, const char *fmt, ...) {}

hs_midi_host *hs_midi_open(const char *name, hs_midi_in_fn got, void *ctx, char *err, size_t errlen)
{
    if (!library(err, errlen))
        return NULL;
    hs_midi_host *h = calloc(1, sizeof *h);
    if (!h)
        return NULL;
    p_snd_lib_error_set_handler(quiet);
    int r = p_snd_seq_open(&h->seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
    p_snd_lib_error_set_handler(NULL);
    if (r < 0) {
        if (err && errlen)
            snprintf(err, errlen, "no ALSA sequencer (%s)", p_snd_strerror(r));
        free(h);
        return NULL;
    }
    pthread_mutex_init(&h->lock, NULL);
    h->got = got;
    h->ctx = ctx;
    p_snd_seq_set_client_name(h->seq, name && *name ? name : "Blue Box");
    h->me = p_snd_seq_client_id(h->seq);
    unsigned type = SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION;
    h->out_port = p_snd_seq_create_simple_port(h->seq, "Blue Box out",
                                               SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ, type);
    h->in_port = p_snd_seq_create_simple_port(h->seq, "Blue Box in",
                                              SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE, type);
    if (h->out_port < 0 || h->in_port < 0 || p_snd_midi_event_new(MAX_MESSAGE, &h->enc) < 0 ||
        p_snd_midi_event_new(MAX_MESSAGE, &h->dec) < 0) {
        if (err && errlen)
            snprintf(err, errlen, "the ALSA sequencer would not make the client's ports");
        hs_midi_close(h);
        return NULL;
    }
    p_snd_midi_event_no_status(h->dec, 1); /* every message with its status */
    /* The system's announcements: ports coming and going. */
    p_snd_seq_connect_from(h->seq, h->in_port, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
    pthread_mutex_lock(&h->lock);
    scan(h);
    pthread_mutex_unlock(&h->lock);
    if (pthread_create(&h->thread, NULL, input, h) != 0) {
        if (err && errlen)
            snprintf(err, errlen, "no thread for MIDI input");
        hs_midi_close(h);
        return NULL;
    }
    return h;
}

int hs_midi_destinations(hs_midi_host *h)
{
    if (!h)
        return 0;
    pthread_mutex_lock(&h->lock);
    int n = h->ndests;
    pthread_mutex_unlock(&h->lock);
    return n;
}

int hs_midi_sources(hs_midi_host *h)
{
    if (!h)
        return 0;
    pthread_mutex_lock(&h->lock);
    int n = h->nsources;
    pthread_mutex_unlock(&h->lock);
    return n;
}

bool hs_midi_send(hs_midi_host *h, const uint8_t *bytes, int n)
{
    if (!h || !bytes || n <= 0)
        return false;
    pthread_mutex_lock(&h->lock);
    bool any = h->ndests > 0;
    if (any) {
        p_snd_midi_event_reset_encode(h->enc);
        long at = 0;
        while (at < n) {
            snd_seq_event_t ev;
            memset(&ev, 0, sizeof ev);
            long used = p_snd_midi_event_encode(h->enc, bytes + at, n - at, &ev);
            if (used <= 0)
                break;
            at += used;
            if (ev.type == SND_SEQ_EVENT_NONE)
                continue;
            snd_seq_ev_set_source(&ev, h->out_port);
            snd_seq_ev_set_subs(&ev);
            snd_seq_ev_set_direct(&ev);
            p_snd_seq_event_output_direct(h->seq, &ev);
        }
    }
    pthread_mutex_unlock(&h->lock);
    return any;
}

void hs_midi_close(hs_midi_host *h)
{
    if (!h)
        return;
    if (h->thread) {
        h->stop = true;
        pthread_join(h->thread, NULL);
    }
    if (h->enc)
        p_snd_midi_event_free(h->enc);
    if (h->dec)
        p_snd_midi_event_free(h->dec);
    p_snd_seq_close(h->seq);
    pthread_mutex_destroy(&h->lock);
    free(h);
}

int hs_midi_reencode(const uint8_t *bytes, int n, uint8_t *out, int cap)
{
    if (!library(NULL, 0) || !bytes || n <= 0)
        return -1;
    snd_midi_event_t *enc, *dec;
    if (p_snd_midi_event_new(MAX_MESSAGE, &enc) < 0)
        return -1;
    if (p_snd_midi_event_new(MAX_MESSAGE, &dec) < 0) {
        p_snd_midi_event_free(enc);
        return -1;
    }
    p_snd_midi_event_no_status(dec, 1);
    int k = 0;
    long at = 0;
    while (at < n) {
        snd_seq_event_t ev;
        memset(&ev, 0, sizeof ev);
        long used = p_snd_midi_event_encode(enc, bytes + at, n - at, &ev);
        if (used <= 0)
            break;
        at += used;
        if (ev.type == SND_SEQ_EVENT_NONE)
            continue;
        long got = p_snd_midi_event_decode(dec, out + k, cap - k, &ev);
        if (got > 0)
            k += (int)got;
    }
    p_snd_midi_event_free(enc);
    p_snd_midi_event_free(dec);
    return k;
}

#else /* no ALSA here: the host has CoreMIDI (macOS), or no MIDI */

#include <stdio.h>

bool hs_midi_available(char *why, size_t whylen)
{
    if (why && whylen)
        snprintf(why, whylen, "built without ALSA");
    return false;
}

hs_midi_host *hs_midi_open(const char *name, hs_midi_in_fn got, void *ctx, char *err, size_t errlen)
{
    hs_midi_available(err, errlen);
    return NULL;
}

int hs_midi_destinations(hs_midi_host *h) { return 0; }
int hs_midi_sources(hs_midi_host *h) { return 0; }
bool hs_midi_send(hs_midi_host *h, const uint8_t *bytes, int n) { return false; }
void hs_midi_close(hs_midi_host *h) {}
int hs_midi_reencode(const uint8_t *bytes, int n, uint8_t *out, int cap) { return -1; }

#endif
