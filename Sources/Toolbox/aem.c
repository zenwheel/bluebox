/*
 * Apple Event Manager.
 *
 * The host queues events (oapp, odoc, pdoc, quit, do script, or an event
 * another process sent); the app receives a kHighLevelEvent from
 * WaitNextEvent and calls AEProcessAppleEvent, which builds the AppleEvent
 * in guest memory and dispatches it to the installed handler.  Events an
 * application sends itself go straight to its handler.
 *
 * Descriptor data is private to us (apps only use the API), tagged so any
 * descriptor type can hold a list or a record ('obj ', 'rang' and the other
 * object-model records are records coerced to their types):
 *   lists:              'BLst', u32 count, then entries
 *   records and events: 'BRec', u32 nattr, u32 nparam, then entries
 *   entry:              keyword(4) type(4) length(4) data (padded to even)
 * Attributes come first in events.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "forks.h"
#include "machine.h"
#include "ppc.h"
#include "lw.h"
#include "tb_internal.h"
#include "trap.h"

enum {
    errAECoercionFail = -1700, errAEDescNotFound = -1701, errAEWrongDataType = -1703, errAENotAEDesc = -1704,
    errAEBadListItem = -1705, errAEEventNotHandled = -1708, errAENoUserInteraction = -1713,
    errAEHandlerNotFound = -1717, errAEIllegalIndex = -1719,
};

enum { kAENoReply = 1, kAEQueueReply = 2, kAEWaitReply = 3 };
enum { kAEDontExecute = 0x2000 };
enum { kAENeverInteract = 0x10, kAECanInteract = 0x20, kAEAlwaysInteract = 0x30 };
enum { kAEDirectCall = 1, kAESameProcess = 2, kAELocalProcess = 3, kAERemoteProcess = 4 };
enum { kAEInteractWithSelf = 0, kAEInteractWithLocal = 1, kAEInteractWithAll = 2 };

#define T(s) fourcc(s)

static uint32_t rd32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

enum { LIST_TAG = 0x424C7374 /* 'BLst' */, RECO_TAG = 0x42526563 /* 'BRec' */ };

static void grow(uint8_t **buf, uint32_t *cap, uint32_t need)
{
    if (need <= *cap)
        return;
    while (*cap < need)
        *cap = *cap ? *cap * 2 : 256;
    *buf = bb_realloc(*buf, *cap, BB_BYTES);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* An entry on a host buffer. */
static void host_entry(uint8_t **buf, uint32_t *n, uint32_t *cap, uint32_t key, uint32_t type, const void *data,
                       uint32_t len)
{
    grow(buf, cap, *n + 12 + len + 1);
    put32(*buf + *n, key);
    put32(*buf + *n + 4, type);
    put32(*buf + *n + 8, len);
    if (len)
        memcpy(*buf + *n + 12, data, len);
    *n += 12 + len;
    if (len & 1)
        (*buf)[(*n)++] = 0;
}

/* An event from the host (as from the Finder), flattened as aem_flatten
 * does, without guest memory: files as host paths, text in MacRoman with
 * Mac line ends.  malloc'd. */
uint8_t *aem_build_flat(uint32_t cls, uint32_t id, const char *const *files, int nfiles, const char *text,
                        bool reply, uint32_t *len_out)
{
    uint8_t *buf = NULL, v[4] = { 0 };
    uint32_t n = 12, cap = 0;
    grow(&buf, &cap, n);
    put32(buf, RECO_TAG);
    put32(buf + 4, reply ? 6 : 5);
    put32(buf + 8, nfiles || text ? 1 : 0);
    put32(v, cls);
    host_entry(&buf, &n, &cap, T("evcl"), T("type"), v, 4);
    put32(v, id);
    host_entry(&buf, &n, &cap, T("evid"), T("type"), v, 4);
    put32(v, T("MACS")); /* from the Finder, as it were */
    host_entry(&buf, &n, &cap, T("addr"), T("sign"), v, 4);
    v[0] = v[1] = 0;
    host_entry(&buf, &n, &cap, T("rtid"), T("shor"), v, 2);
    v[1] = kAELocalProcess;
    host_entry(&buf, &n, &cap, T("esrc"), T("shor"), v, 2);
    if (reply) {
        v[0] = 1;
        host_entry(&buf, &n, &cap, T("repq"), T("bool"), v, 1);
    }
    if (nfiles) {
        /* Direct object: a list of files ('bbfp': aliases to be, as the
         * Finder sends them; Mac OS 8's Finder takes a folder named by an
         * alias where it refuses one named by an FSSpec, as Synchronize
         * Folders does with the folders dropped on it). */
        uint8_t *list = NULL;
        uint32_t ln = 8, lcap = 0;
        grow(&list, &lcap, ln);
        put32(list, LIST_TAG);
        put32(list + 4, (uint32_t)nfiles);
        for (int i = 0; i < nfiles; i++) {
            size_t plen = strlen(files[i]);
            uint8_t *item = bb_malloc(4 + plen, BB_BYTES);
            put32(item, T("alis"));
            memcpy(item + 4, files[i], plen);
            host_entry(&list, &ln, &lcap, 0, T("bbfp"), item, (uint32_t)(4 + plen));
            bb_free(item);
        }
        host_entry(&buf, &n, &cap, T("----"), T("list"), list, ln);
        bb_free(list);
    } else if (text) {
        /* Direct object: the text, MacRoman with Mac line ends. */
        size_t tn = strlen(text);
        uint8_t *mac = bb_malloc(tn + 1, BB_BYTES);
        size_t m = utf8_to_macroman(text, mac, tn + 1);
        for (size_t i = 0; i < m; i++)
            if (mac[i] == '\n')
                mac[i] = '\r';
        host_entry(&buf, &n, &cap, T("----"), T("TEXT"), mac, (uint32_t)m);
        bb_free(mac);
    }
    *len_out = n;
    return buf;
}

/* ---------------------------------------------------------------------- */
/* Host queue */

typedef struct {
    uint32_t cls, id;
    uint8_t *flat;       /* the event, as aem_flatten makes them; a raw event's message */
    uint32_t flatlen;
    machine_ae_reply_fn reply;  /* who wants the reply, if anyone */
    void *reply_ctx;
    /* A high-level event other than an Apple Event (PostHighLevelEvent):
     * its message is the program's own bytes, read with
     * AcceptHighLevelEvent, perhaps a piece at a time. */
    bool raw;
    bool self;           /* posted by this program to itself */
    bool accepted;       /* AcceptHighLevelEvent has taken (some of) it */
    bool receipt;        /* a return receipt, its result in modifiers */
    uint16_t modifiers;
    uint32_t taken;      /* the bytes of the message accepted so far */
    uint32_t refcon, options;
    int sender_pid;      /* the sender, for its TargetID and its receipt */
    uint32_t sender_sig;
    uint8_t sender_name[32];
} pending_ae;

enum { procNotFound = -600, bufferIsSmall = -607, noOutstandingHLE = -608, connectionInvalid = -609 };
enum {
    nAttnMsg = 0x0001, nReturnReceipt = 0x0200, receiverIDMask = 0xF000, receiverIDisTargetID = 0x5000,
    receiverIDisSessionID = 0x6000, receiverIDisSignature = 0x7000, receiverIDisPSN = 0x8000,
};
enum { msgWasNotAccepted = 0, msgWasFullyAccepted = 1, msgWasPartiallyAccepted = 2 };

BB_HOST static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pending_ae queue[16];
static int qn;
static pending_ae current; /* delivered to the app, waiting for AEProcessAppleEvent */

/* Return receipts owed for raw events that are done with.  Events are
 * freed with and without the queue's lock held, so the receipts wait here
 * (under a lock of their own) and go out once the queue's lock is free. */
BB_HOST static pthread_mutex_t outbox_lock = PTHREAD_MUTEX_INITIALIZER;
static pending_ae outbox[16];
static int nout;

/* Resumed in another process (reattach.c): whoever waited for a reply to
 * a pending event waited in the process that hibernated (its context is
 * that process's memory), so the event goes on with no reply owed. */
void aem_after_resume(void)
{
    pthread_mutex_lock(&lock);
    for (int i = 0; i < qn; i++)
        queue[i].reply = NULL, queue[i].reply_ctx = NULL;
    current.reply = NULL;
    current.reply_ctx = NULL;
    pthread_mutex_unlock(&lock);
}

static void free_event(pending_ae *e, bool unanswered)
{
    if (unanswered && e->reply)
        e->reply(e->reply_ctx, NULL, 0, errAEEventNotHandled);
    if (e->raw && (e->options & nReturnReceipt)) {
        /* The receipt says how much of the message the receiver took. */
        uint16_t result = !e->accepted ? msgWasNotAccepted
                          : e->taken >= e->flatlen ? msgWasFullyAccepted
                                                   : msgWasPartiallyAccepted;
        pthread_mutex_lock(&outbox_lock);
        if (nout < 16)
            outbox[nout++] = (pending_ae){ .cls = e->cls, .id = e->id, .refcon = e->refcon,
                                           .modifiers = result, .sender_pid = e->sender_pid,
                                           .sender_sig = e->sender_sig };
        pthread_mutex_unlock(&outbox_lock);
    }
    bb_free(e->flat);
    memset(e, 0, sizeof *e);
}

/* Into the queue, an urgent event (nAttnMsg) at its head; false if it is
 * full, and the event is then dropped. */
static bool enqueue(pending_ae *e)
{
    pthread_mutex_lock(&lock);
    bool full = qn >= 16;
    if (!full) {
        if (e->raw && (e->options & nAttnMsg)) {
            memmove(queue + 1, queue, (size_t)qn * sizeof *queue);
            queue[0] = *e;
            qn++;
        } else
            queue[qn++] = *e;
    }
    pthread_mutex_unlock(&lock);
    if (full)
        free_event(e, true);
    void ev_wake(void);
    ev_wake();
    return !full;
}

static void send_receipts(void);

/* From a thread of the host's as a rule: the event built and queued with
 * the blocks held from a restore (bb_hold_begin). */
static void queue_event(uint32_t cls, uint32_t id, const char *const *files, int n, const char *text,
                        machine_ae_reply_fn reply, void *ctx)
{
    bb_hold_begin();
    uint32_t len;
    uint8_t *flat = aem_build_flat(cls, id, files, n, text, reply != NULL, &len);
    aem_queue_flat(flat, len, reply, ctx);
    bb_free(flat);
    bb_hold_end();
}

void machine_open_documents(const char *const *paths, int n, bool print)
{
    queue_event(T("aevt"), print ? T("pdoc") : T("odoc"), paths, n, NULL, NULL, NULL);
}

void machine_send_open_application(void) { queue_event(T("aevt"), T("oapp"), NULL, 0, NULL, NULL, NULL); }
void machine_send_quit(void) { queue_event(T("aevt"), T("quit"), NULL, 0, NULL, NULL, NULL); }

void machine_send_apple_event(uint32_t cls, uint32_t id, const char *const *files, int nfiles, const char *text,
                              machine_ae_reply_fn reply, void *ctx)
{
    queue_event(cls, id, files, nfiles, text, reply, ctx);
}

void machine_send_flat_apple_event(const uint8_t *event, uint32_t len, machine_ae_reply_fn reply, void *ctx)
{
    aem_queue_flat(event, len, reply, ctx);
}

static uint32_t pad(uint32_t n);
static gaddr desc_handle(gaddr desc);
static uint32_t find_entry(gaddr h, uint32_t key, bool attrs);

/* A return ID: an event's keyReturnIDAttr as it was put, its type and up
 * to four bytes (Mac OS 8's Finder puts a long, 'shut' or 'rest'). */
typedef struct {
    uint32_t type, len;
    uint8_t data[4];
} return_id;

static return_id event_return_id(gaddr evt)
{
    return_id r = { T("shor"), 2, { 0 } };
    gaddr h = desc_handle(evt);
    uint32_t off = h ? find_entry(h, T("rtid"), true) : 0;
    if (off) {
        gaddr p = rd32(h) + off;
        uint32_t n = rd32(p + 8);
        if (n <= sizeof r.data) {
            r.type = rd32(p + 4);
            r.len = n;
            gget(r.data, p + 12, n);
        }
    }
    return r;
}

/* The Process Manager's answer to Quit All Applications, once the others
 * have quit: an 'ansr' with no error and the event's own return ID, which
 * the sender waits for (its kAEQueueReply).  Mac OS 8's and 9's Finders
 * send it at Shut Down and Restart with the return ID 'shut' or 'rest',
 * and on that answer call ShutDwnPower or ShutDwnStart themselves. */
static void queue_quit_all_answer(return_id rtid)
{
    uint32_t len;
    uint8_t *flat = aem_build_flat(T("aevt"), T("ansr"), NULL, 0, NULL, false, &len);
    /* Its return ID (aem_build_flat's, a short 0, the fifth attribute and
     * the last but one) replaced by the event's: the attributes after it
     * moved along. */
    uint32_t off = 12;
    for (uint32_t i = 0, na = rd32be(flat + 4); i < na && off + 12 <= len; i++) {
        uint32_t n = rd32be(flat + off + 8);
        if (rd32be(flat + off) == T("rtid"))
            break;
        off += 12 + pad(n);
    }
    uint32_t old = 12 + pad(rd32be(flat + off + 8)), now = 12 + pad(rtid.len);
    uint8_t *out = bb_calloc(1, len - old + now, BB_BYTES);
    memcpy(out, flat, off);
    put32(out + off, T("rtid"));
    put32(out + off + 4, rtid.type);
    put32(out + off + 8, rtid.len);
    memcpy(out + off + 12, rtid.data, rtid.len);
    memcpy(out + off + now, flat + off + old, len - off - old);
    bb_free(flat);
    flat = out;
    len = len - old + now;
    uint32_t cap = len;
    uint8_t err[2] = { 0, 0 };
    host_entry(&flat, &len, &cap, T("errn"), T("shor"), err, 2);
    put32(flat + 8, 1); /* that parameter */
    aem_queue_flat(flat, len, NULL, NULL);
    bb_free(flat);
}

/* The Finder's Quit All: the other runs asked to quit and waited for on
 * a thread of its own (the Finder goes on meanwhile, as it waited for
 * the Process Manager), then the Finder answered.  Mac OS 8's and 9's
 * Finders, which send it as an Apple event, then shut down or restart
 * themselves; sending them Quit instead tore down their windows and the
 * folders they were still reading (a disk's first desktop rebuild),
 * whose tasks then ran on freed objects (8.1's Shut Down with its CD
 * mounted).  System 7's, which posts it as a high-level event (no
 * return ID: rtid NULL), is told to quit, as before. */
static void *quit_all_thread(void *arg)
{
    return_id *rtid = arg;
    if (machine_quit_other_runs(60000)) {
        if (rtid)
            queue_quit_all_answer(*rtid);
        else
            machine_send_quit();
    } else {
        shutdown_finder_asked(0); /* cancelled: the Finder goes on */
    }
    bb_free(rtid);
    return NULL;
}

static void quit_all_then_finder(const return_id *rtid)
{
    pthread_t t;
    return_id *arg = NULL;
    if (rtid) {
        arg = bb_malloc(sizeof *arg, BB_BYTES);
        *arg = *rtid;
    }
    if (pthread_create(&t, NULL, quit_all_thread, arg) == 0)
        pthread_detach(t);
    else
        bb_free(arg);
}

/* A raw high-level event between processes: a header, then the message.
 *   'BHLE', class, ID, refCon, posting options, the sender's process ID
 *   and signature (4 bytes each), a receipt's result (2), 0 (2), the
 *   sender's name (Str31, 32 bytes) */
enum { RAW_TAG = 0x42484C45 /* 'BHLE' */, RAW_HEAD = 64 };

static uint8_t *raw_flatten(const pending_ae *e, const uint8_t *msg, uint32_t len, uint32_t *len_out)
{
    uint8_t *buf = bb_calloc(1, RAW_HEAD + len, BB_BYTES);
    put32(buf, RAW_TAG);
    put32(buf + 4, e->cls);
    put32(buf + 8, e->id);
    put32(buf + 12, e->refcon);
    put32(buf + 16, e->options);
    put32(buf + 20, (uint32_t)e->sender_pid);
    put32(buf + 24, e->sender_sig);
    buf[28] = (uint8_t)(e->modifiers >> 8), buf[29] = (uint8_t)e->modifiers;
    buf[30] = e->receipt;
    memcpy(buf + 32, e->sender_name, 32);
    if (len)
        memcpy(buf + RAW_HEAD, msg, len);
    *len_out = RAW_HEAD + len;
    return buf;
}

static void queue_raw(const uint8_t *data, uint32_t len)
{
    pending_ae e = { .cls = rd32be(data + 4), .id = rd32be(data + 8), .raw = true,
                     .refcon = rd32be(data + 12), .options = rd32be(data + 16),
                     .sender_pid = (int)rd32be(data + 20), .sender_sig = rd32be(data + 24),
                     .modifiers = (uint16_t)(data[28] << 8 | data[29]), .receipt = data[30] != 0 };
    memcpy(e.sender_name, data + 32, 32);
    e.sender_name[0] = e.sender_name[0] > 31 ? 31 : e.sender_name[0];
    e.flatlen = len - RAW_HEAD;
    e.flat = bb_malloc(e.flatlen ? e.flatlen : 1, BB_BYTES); /* never NULL: an empty message is still an event */
    memcpy(e.flat, data + RAW_HEAD, e.flatlen);
    enqueue(&e);
}

static void queue_flat(const uint8_t *data, uint32_t len, machine_ae_reply_fn reply, void *ctx);

/* An event from another process, flattened (aem_flatten), or a raw
 * high-level event (raw_flatten).  Also from the host's threads (its Apple
 * events, a socket's listener, a reply awaited): the copy made and queued
 * held from a restore. */
void aem_queue_flat(const uint8_t *data, uint32_t len, machine_ae_reply_fn reply, void *ctx)
{
    bb_hold_begin();
    queue_flat(data, len, reply, ctx);
    bb_hold_end();
}

static void queue_flat(const uint8_t *data, uint32_t len, machine_ae_reply_fn reply, void *ctx)
{
    if (len >= RAW_HEAD && rd32be(data) == RAW_TAG) {
        queue_raw(data, len);
        if (reply) /* nothing answers a raw event */
            reply(ctx, NULL, 0, noErr);
        return;
    }
    if (len < 12 || rd32be(data) != RECO_TAG) {
        if (reply)
            reply(ctx, NULL, 0, -1704);
        return;
    }
    uint32_t cls = 0, id = 0;
    /* The class and ID, for the event record's message and where. */
    uint32_t na = rd32be(data + 4), off = 12;
    for (uint32_t i = 0; i < na && off + 12 <= len; i++) {
        uint32_t key = rd32be(data + off), elen = rd32be(data + off + 8);
        if (elen == 4 && off + 16 <= len) {
            if (key == T("evcl"))
                cls = rd32be(data + off + 12);
            else if (key == T("evid"))
                id = rd32be(data + off + 12);
        }
        off += 12 + ((elen + 1) & ~1u);
    }
    pending_ae e = { .cls = cls, .id = id, .flat = bb_malloc(len, BB_BYTES), .flatlen = len, .reply = reply, .reply_ctx = ctx };
    memcpy(e.flat, data, len);
    enqueue(&e);
}

/* Ask the app to quit as the System 7 Finder did: a Quit Application event
 * if it takes high-level events, otherwise its own Quit menu item.  One
 * whose SIZE says it takes them but that installed handlers for others
 * and none for Quit Application couldn't act on it: a Director 4
 * projector (Total Distortion) handles only Do Script and Evaluate, and
 * reads no events through WaitNextEvent while a movie plays, but quits
 * on Command-Q. */
static bool has_handler(uint32_t cls, uint32_t id);
/* The screen changed size: a program that handles the Display Manager's
 * Display Notice is sent one, as the Display Manager did (it moves its own
 * windows; the others' were moved for them). */
bool aem_handles_display_notice(void) { return has_handler(T("aevt"), T("dspl")); }

void aem_display_notice(void)
{
    if (has_handler(T("aevt"), T("dspl")))
        queue_event(T("aevt"), T("dspl"), NULL, 0, NULL, NULL, NULL);
}

static bool app_has_handlers(void);

void machine_request_quit(void)
{
    bool aware = has_handler(T("aevt"), T("quit")) || ((g_app_size_flags & 0x0040) && !app_has_handlers());
    if (aware) {
        machine_send_quit();
        return;
    }
    static machine_menu menus[32];
    int n = machine_menus(menus, 32);
    for (int i = 0; i < n; i++)
        for (int k = 0; k < menus[i].nitems; k++)
            if (!strncasecmp(menus[i].items[k].text, "Quit", 4) && menus[i].items[k].enabled) {
                machine_choose_menu(menus[i].id, (int16_t)(k + 1));
                return;
            }
    machine_post_key('q', 12, 0x0100, 1, 0); /* Command-Q */
    machine_post_key('q', 12, 0x0100, 0, 0);
}

/* For the Event Manager: take the next queued event (true if one was
 * waiting), with the modifiers a return receipt carries (else -1). */

bool aem_next_event(uint32_t *cls, uint32_t *id, int32_t *modifiers, bool remove)
{
    /* At every event call: the locks are taken only with something there
     * (another process's event, queued under the lock meanwhile, is seen
     * at the next call). */
    if (!(remove && current.raw) && !__atomic_load_n(&qn, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&nout, __ATOMIC_ACQUIRE))
        return false;
    /* A raw event the program asked for the next one without accepting is
     * gone, its sender told so (perhaps itself, in time for this call) if
     * it wanted a receipt. */
    pthread_mutex_lock(&lock);
    if (remove && current.raw)
        free_event(&current, false);
    pthread_mutex_unlock(&lock);
    send_receipts();
    pthread_mutex_lock(&lock);
    /* High-level events go to apps that say they take them (SIZE) or that
     * installed a handler.  Others got their documents at launch
     * (AppParmHandle), as with the System 7 Finder; drop the rest.  A
     * program that posts itself events takes them, whatever its SIZE says. */
    bool aware = (g_app_size_flags & 0x0040) != 0;
    while (qn > 0 && !aware && !(queue[0].raw ? queue[0].self : has_handler(queue[0].cls, queue[0].id))) {
        free_event(&queue[0], true);
        memmove(queue, queue + 1, (size_t)(qn - 1) * sizeof *queue);
        memset(&queue[--qn], 0, sizeof *queue); /* no copy left of a block it now owns */
    }
    bool have = qn > 0;
    if (have) {
        *cls = queue[0].cls;
        *id = queue[0].id;
        if (modifiers)
            *modifiers = queue[0].receipt ? queue[0].modifiers : -1;
        if (remove) {
            free_event(&current, true);
            current = queue[0];
            memmove(queue, queue + 1, (size_t)(qn - 1) * sizeof *queue);
            memset(&queue[--qn], 0, sizeof *queue);
        }
    }
    pthread_mutex_unlock(&lock);
    send_receipts();
    return have;
}

static void forget_suspended(void);

static void handler_frames_reset(void);

void aem_reset(void)
{
    handler_frames_reset();
    pthread_mutex_lock(&lock);
    for (int i = 0; i < qn; i++)
        free_event(&queue[i], true);
    qn = 0;
    free_event(&current, true);
    pthread_mutex_unlock(&lock);
    pthread_mutex_lock(&outbox_lock);
    nout = 0; /* the program that was owed them is gone */
    pthread_mutex_unlock(&outbox_lock);
    forget_suspended();
}

/* ---------------------------------------------------------------------- */
/* Descriptor data */

static uint32_t pad(uint32_t n) { return (n + 1) & ~1u; }

static gaddr desc_handle(gaddr desc) { return AEDesc_dataHandle(desc); }
static uint32_t desc_type(gaddr desc) { return (uint32_t)AEDesc_descriptorType(desc); }

static void set_desc(gaddr desc, uint32_t type, gaddr h)
{
    AEDesc_set_descriptorType(desc, (int32_t)type);
    AEDesc_set_dataHandle(desc, h);
}

static gaddr new_handle_with(const void *data, uint32_t n)
{
    gaddr h = tb_NewHandle((int32_t)n, false, false);
    if (h && data && n)
        gput(rd32(h), data, n);
    return h;
}

/* A copy of guest bytes in a new handle (the source may be in a handle
 * that moves when the new one is made, so it goes through the host). */
static gaddr handle_from_guest(gaddr src, uint32_t n)
{
    uint8_t *tmp = bb_malloc(n ? n : 1, BB_BYTES);
    if (n)
        gget(tmp, src, n);
    gaddr h = new_handle_with(tmp, n);
    bb_free(tmp);
    return h;
}

enum { PLAIN, LIST, RECORD };

/* What a descriptor's data holds. */
static int shape(gaddr h)
{
    if (!h || !rd32(h))
        return PLAIN;
    int32_t n = tb_GetHandleSize(h);
    uint32_t tag = n >= 8 ? rd32(rd32(h)) : 0;
    if (tag == LIST_TAG)
        return LIST;
    return tag == RECO_TAG && n >= 12 ? RECORD : PLAIN;
}

static gaddr new_container(bool record)
{
    gaddr h = tb_NewHandle(record ? 12 : 8, false, true);
    if (h)
        wr32(rd32(h), record ? RECO_TAG : LIST_TAG);
    return h;
}

/* The offset of the first entry (attributes or parameters) and how many. */
static uint32_t first_entry(gaddr h, uint32_t *count, bool attrs)
{
    gaddr p = rd32(h);
    if (shape(h) == RECORD) {
        uint32_t na = rd32(p + 4), np = rd32(p + 8);
        uint32_t off = 12;
        if (!attrs) { /* skip the attributes */
            for (uint32_t i = 0; i < na; i++)
                off += 12 + pad(rd32(p + off + 8));
        }
        *count = attrs ? na : np;
        return off;
    }
    *count = shape(h) == LIST ? rd32(p + 4) : 0;
    return 8;
}

/* Entry walking. Returns offset of the entry with keyword (or index), 0 if none. */
static uint32_t find_entry(gaddr h, uint32_t key, bool attrs)
{
    if (shape(h) != RECORD)
        return 0;
    uint32_t n, off = first_entry(h, &n, attrs);
    gaddr p = rd32(h);
    for (uint32_t i = 0; i < n; i++) {
        if (rd32(p + off) == key)
            return off;
        off += 12 + pad(rd32(p + off + 8));
    }
    return 0;
}

static uint32_t nth_entry(gaddr h, int32_t index)
{
    if (shape(h) == PLAIN)
        return 0;
    uint32_t n, off = first_entry(h, &n, false);
    gaddr p = rd32(h);
    if (index < 1 || (uint32_t)index > n)
        return 0;
    for (int32_t i = 1; i < index; i++)
        off += 12 + pad(rd32(p + off + 8));
    return off;
}

static void bump_count(gaddr h, bool attr, int delta)
{
    gaddr p = rd32(h);
    gaddr at = p + (shape(h) == RECORD ? (attr ? 4 : 8) : 4);
    wr32(at, rd32(at) + (uint32_t)delta);
}

/* Insert an entry at `at` (an entry's offset, or the end of its part);
 * its data from the guest (data) or the host (host_data). */
static bool insert_entry(gaddr h, uint32_t at, bool attr, uint32_t key, uint32_t etype, gaddr data, uint32_t len,
                         const void *host_data)
{
    uint8_t *tmp = NULL;
    if (!host_data && len) { /* data may live in a handle that moves */
        tmp = bb_malloc(len, BB_BYTES);
        gget(tmp, data, len);
        host_data = tmp;
    }
    int32_t size = tb_GetHandleSize(h);
    uint32_t entry = 12 + pad(len);
    tb_SetHandleSize(h, size + (int32_t)entry);
    if (tb_GetHandleSize(h) != size + (int32_t)entry) {
        bb_free(tmp);
        return false;
    }
    gaddr p = rd32(h);
    gmemcpy(p + at + entry, p + at, (uint32_t)size - at);
    wr32(p + at, key);
    wr32(p + at + 4, etype);
    wr32(p + at + 8, len);
    if (len)
        gput(p + at + 12, host_data, len);
    if (pad(len) != len)
        wr8(p + at + 12 + len, 0);
    bump_count(h, attr, 1);
    bb_free(tmp);
    return true;
}

/* The end of the attributes (attr) or of everything. */
static uint32_t end_of(gaddr h, bool attr)
{
    if (attr) {
        uint32_t n, off = first_entry(h, &n, true);
        for (uint32_t i = 0; i < n; i++)
            off += 12 + pad(rd32(rd32(h) + off + 8));
        return off;
    }
    return (uint32_t)tb_GetHandleSize(h);
}

static bool append_entry(gaddr h, bool attr, uint32_t key, uint32_t etype, gaddr data, uint32_t len,
                         const void *host_data)
{
    return insert_entry(h, end_of(h, attr), attr, key, etype, data, len, host_data);
}

static void remove_entry(gaddr h, uint32_t off, bool attr)
{
    gaddr p = rd32(h);
    uint32_t len = 12 + pad(rd32(p + off + 8));
    int32_t size = tb_GetHandleSize(h);
    gmemcpy(p + off, p + off + len, (uint32_t)size - off - len);
    bump_count(h, attr, -1);
    tb_SetHandleSize(h, size - (int32_t)len);
}

static uint32_t attr_long(gaddr evt, uint32_t key)
{
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, key, true);
    return off ? rd32(rd32(h) + off + 12) : 0;
}

/* ---------------------------------------------------------------------- */
/* Coercion */

/* The system's built-in coercions between plain data: numbers (shor, long,
 * magn, bool, sing, doub), the four-character types (enum, type, keyw),
 * Boolean and the enumerators true and false, and text to and from all of
 * these.  `len` bytes of `type` at src as `desired`, into out; the length,
 * or -1. */
static int coerce_bytes(uint32_t type, const uint8_t *src, uint32_t len, uint32_t desired, uint8_t out[64])
{
    bool code_in = type == T("enum") || type == T("type") || type == T("keyw");
    bool code_out = desired == T("enum") || desired == T("type") || desired == T("keyw");
    if (type == T("TEXT") && code_out) {
        if (len != 4)
            return -1;
        memcpy(out, src, 4);
        return 4;
    }
    if (code_in && len == 4 && (code_out || desired == T("TEXT"))) {
        memcpy(out, src, 4);
        return 4;
    }
    uint32_t code = len == 4 ? (uint32_t)src[0] << 24 | (uint32_t)src[1] << 16 | (uint32_t)src[2] << 8 | src[3] : 0;
    if (type == T("bool") && len >= 1 && desired == T("enum")) {
        memcpy(out, src[0] ? "true" : "fals", 4);
        return 4;
    }
    if (type == T("enum") && desired == T("bool") && (code == T("true") || code == T("fals"))) {
        out[0] = code == T("true");
        return 1;
    }
    double v;
    if (type == T("shor") && len == 2)
        v = (int16_t)(src[0] << 8 | src[1]);
    else if ((type == T("long") || type == T("magn")) && len == 4)
        v = type == T("long") ? (double)(int32_t)code : (double)code;
    else if (type == T("bool") && len >= 1)
        v = src[0] != 0;
    else if (type == T("sing") && len == 4) {
        float f;
        memcpy(&f, &code, 4);
        v = f;
    } else if (type == T("doub") && len == 8) {
        uint64_t b = 0;
        for (int i = 0; i < 8; i++)
            b = b << 8 | src[i];
        memcpy(&v, &b, 8);
    } else if (type == T("TEXT") && len > 0 && len < 64) {
        char s[64], *end;
        memcpy(s, src, len);
        s[len] = 0;
        v = strtod(s, &end);
        while (*end == ' ')
            end++;
        if (end == s || *end || isnan(v))
            return -1;
    } else
        return -1;
    if (desired == T("TEXT")) {
        if (type == T("bool"))
            return snprintf((char *)out, 64, "%s", v ? "true" : "false");
        if (v == (double)(int64_t)v && fabs(v) < 1e15)
            return snprintf((char *)out, 64, "%lld", (long long)v);
        return snprintf((char *)out, 64, "%.15g", v);
    }
    if (desired == T("shor") || desired == T("long") || desired == T("magn") || desired == T("bool")) {
        if (v != (double)(int64_t)v)
            return -1; /* not a whole number */
        int64_t n = (int64_t)v;
        if (desired == T("shor")) {
            if (n < -32768 || n > 32767)
                return -1;
            out[0] = (uint8_t)(n >> 8), out[1] = (uint8_t)n;
            return 2;
        }
        if (desired == T("bool")) {
            if (n != 0 && n != 1)
                return -1;
            out[0] = (uint8_t)n;
            return 1;
        }
        if (desired == T("long") ? (n < INT32_MIN || n > INT32_MAX) : (n < 0 || n > UINT32_MAX))
            return -1;
        for (int i = 0; i < 4; i++)
            out[i] = (uint8_t)((uint64_t)n >> (24 - 8 * i));
        return 4;
    }
    if (desired == T("sing")) {
        float f = (float)v;
        uint32_t b;
        memcpy(&b, &f, 4);
        for (int i = 0; i < 4; i++)
            out[i] = (uint8_t)(b >> (24 - 8 * i));
        return 4;
    }
    if (desired == T("doub")) {
        uint64_t b;
        memcpy(&b, &v, 8);
        for (int i = 0; i < 8; i++)
            out[i] = (uint8_t)(b >> (56 - 8 * i));
        return 8;
    }
    return -1;
}

/* Coercion handlers, the application's [0] and the system's [1]. */
typedef struct {
    uint32_t from, to;
    gaddr handler;
    int32_t refcon;
    bool from_desc;
} coercion_entry;

static coercion_entry *coercions[2];
static int ncoercions[2], coercion_room[2];

/* Room in a table for one more entry: the Apple Event Manager's tables
 * grow as handlers are installed (iCab installs 65 event handlers, and
 * one refused made it give up building what its 'oapp' handler uses). */
static bool table_room(void **table, int n, int *room, size_t size, const bb_type *t)
{
    if (n < *room)
        return true;
    int more = *room ? *room * 2 : 64;
    void *grown = bb_realloc(*table, (size_t)more * size, t);
    if (!grown)
        return false;
    *table = grown;
    *room = more;
    return true;
}

static const coercion_entry *find_coercion(uint32_t from, uint32_t to)
{
    const uint32_t any = T("****");
    const uint32_t tries[4][2] = { { from, to }, { from, any }, { any, to }, { any, any } };
    for (int sys = 0; sys < 2; sys++)
        for (int t = 0; t < 4; t++)
            for (int i = 0; i < ncoercions[sys]; i++)
                if (coercions[sys][i].from == tries[t][0] && coercions[sys][i].to == tries[t][1])
                    return &coercions[sys][i];
    return NULL;
}

/* A universal procedure pointer: a routine descriptor, 68k code, or (from
 * PowerPC code that skipped NewRoutineDescriptor) a transition vector.
 * Blue Box's own handlers (the applet shell's, installed while a Carbon
 * applet's PowerPC code runs) are 68k stubs in the ROM, and those 68k
 * code installed (gist's, run through CallUniversalProc) 68k code too. */
uint32_t aem_call_proc(gaddr upp, uint32_t procinfo, const uint32_t *args, int n)
{
    if (!upp)
        return 0;
    if (!mm_is_descriptor(upp) && !mm_is_native(upp) && !mm_is_68k_proc(upp) && g_ppc_mode)
        return ppc_call(upp, args, n);
    return mm_call(upp, procinfo, args, n);
}

static int16_t coerce_to_app_parameters(gaddr evt, gaddr desc_out);

static int16_t builtin_coercion(gaddr desc, uint32_t to, gaddr out)
{
    uint32_t from = desc_type(desc);
    gaddr h = desc_handle(desc);
    if (from == T("aevt") && to == T("appa"))
        return coerce_to_app_parameters(desc, out);
    if (to == T("list")) { /* a list of the one item */
        gaddr l = new_container(false);
        if (!l)
            return memFullErr;
        int32_t n = h ? tb_GetHandleSize(h) : 0;
        append_entry(l, false, 0, from, h ? rd32(h) : 0, (uint32_t)n, NULL);
        set_desc(out, to, l);
        return noErr;
    }
    if (from == T("list") && h && shape(h) == LIST) {
        /* AppleScript's own coercions, installed for every process: a
         * list to text joins its items (ACME Script Widgets coerces its
         * direct parameter so), a list of one item is that item */
        uint32_t count;
        first_entry(h, &count, false);
        gaddr item = tb_NewPtr(AEDesc_SIZEOF, false, true);
        int16_t err = errAECoercionFail;
        if (to == T("TEXT")) {
            gaddr text = tb_NewHandle(0, false, true);
            err = noErr;
            for (uint32_t i = 1; i <= count && !err; i++) {
                err = tb_AEGetNthDesc(desc, (int32_t)i, (int32_t)T("TEXT"), 0, item);
                if (!err) {
                    gaddr ih = desc_handle(item);
                    int32_t n = ih ? tb_GetHandleSize(ih) : 0, at = tb_GetHandleSize(text);
                    tb_SetHandleSize(text, at + n);
                    if (n)
                        gmemcpy(rd32(text) + (gaddr)at, rd32(ih), (uint32_t)n);
                    tb_AEDisposeDesc(item);
                }
            }
            if (err)
                tb_DisposeHandle(text);
            else
                set_desc(out, to, text);
        } else if (count == 1 && tb_AEGetNthDesc(desc, 1, (int32_t)to, 0, item) == noErr) {
            err = tb_AEDuplicateDesc(item, out);
            tb_AEDisposeDesc(item);
        }
        tb_DisposePtr(item);
        return err ? errAECoercionFail : noErr;
    }
    if (shape(h) == RECORD) { /* any record is any record type */
        gaddr nh = handle_from_guest(rd32(h), (uint32_t)tb_GetHandleSize(h));
        set_desc(out, to, nh);
        return nh ? noErr : memFullErr;
    }
    if (!h || !rd32(h))
        return errAECoercionFail;
    if (from == T("alis") && to == T("fss ")) {
        gaddr spec = tb_NewHandle(FSSpec_SIZEOF, false, true), changed = tb_NewPtr(2, false, true);
        tb_HLock(spec);
        int16_t err = tb_ResolveAlias(0, h, rd32(spec), changed);
        tb_HUnlock(spec);
        tb_DisposePtr(changed);
        if (err) {
            tb_DisposeHandle(spec);
            return err;
        }
        set_desc(out, to, spec);
        return noErr;
    }
    if (from == T("fss ") && to == T("alis")) {
        gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true), ah = tb_NewPtr(4, false, true);
        gmemcpy(spec, rd32(h), FSSpec_SIZEOF);
        int16_t err = tb_NewAlias(0, spec, ah);
        gaddr alias = rd32(ah);
        tb_DisposePtr(spec);
        tb_DisposePtr(ah);
        if (err)
            return err;
        set_desc(out, to, alias);
        return noErr;
    }
    uint32_t len = (uint32_t)tb_GetHandleSize(h);
    if (len > 64)
        return errAECoercionFail;
    uint8_t in[64], buf[64];
    gget(in, rd32(h), len);
    int n = coerce_bytes(from, in, len, to, buf);
    if (n < 0)
        return errAECoercionFail;
    gaddr nh = new_handle_with(buf, (uint32_t)n);
    set_desc(out, to, nh);
    return nh ? noErr : memFullErr;
}

/* Coerce a descriptor: the same type copies; then the application's and
 * the system's coercion handlers; then the built-in coercions. */
static int16_t coerce_desc(gaddr desc, uint32_t to, gaddr out)
{
    uint32_t from = desc_type(desc);
    set_desc(out, T("null"), 0);
    if (to == from || to == T("****"))
        return tb_AEDuplicateDesc(desc, out);
    const coercion_entry *c = find_coercion(from, to);
    /* A record of any type (an object specifier, a range) is an AERecord
     * without asking a handler that takes it to anything ('****'): Mac
     * OS 8's Finder installs one from 'obj ' (resolving the object) and
     * coerces its object specifiers to 'reco' to read their keys. */
    if (to == T("reco") && c && (c->to != to || c->from != from) && shape(desc_handle(desc)) == RECORD)
        c = NULL;
    if (c) {
        int16_t err;
        if (c->from_desc) {
            uint32_t args[4] = { desc, to, (uint32_t)c->refcon, out };
            err = (int16_t)aem_call_proc(c->handler, 0x00003FE0, args, 4);
        } else {
            gaddr h = desc_handle(desc);
            int8_t state = h ? tb_HGetState(h) : 0;
            if (h)
                tb_HLock(h);
            uint32_t args[6] = { from, h ? rd32(h) : 0, h ? (uint32_t)tb_GetHandleSize(h) : 0, to,
                                 (uint32_t)c->refcon, out };
            err = (int16_t)aem_call_proc(c->handler, 0x0003FFE0, args, 6);
            if (h)
                tb_HSetState(h, state);
        }
        /* A list a handler taken for a wildcard can't make is the Apple
         * Event Manager's own (the one descriptor in a list): Mac OS 9.1's
         * Finder's from 'obj ' to anything makes only aliases, enumerations
         * and text, and coerces its 'every' answers to lists ('get every
         * disk' answered -1700). */
        if (err == errAECoercionFail && to == T("list") && (c->to != to || c->from != from)) {
            tb_AEDisposeDesc(out);
            set_desc(out, T("null"), 0);
            err = builtin_coercion(desc, to, out);
        }
        return err;
    }
    int16_t err = builtin_coercion(desc, to, out);
    /* then the scripting additions' coercions (Akua Sweets' 'CSDSrecoldt ');
     * not from inside one, which may ask for others it hasn't */
    BB_HOST static int in_addition;
    if (err == errAECoercionFail && !in_addition) {
        bool found;
        in_addition++;
        int16_t e = osax_coerce_desc(desc, to, out, &found);
        in_addition--;
        if (found)
            err = e;
    }
    return err;
}

/* Copy an entry's data out to (data, max), or into a new descriptor,
 * coerced as asked. */
static int16_t entry_to_desc(gaddr h, uint32_t off, uint32_t desired, gaddr desc_out)
{
    gaddr p = rd32(h);
    uint32_t type = rd32(p + off + 4), len = rd32(p + off + 8);
    gaddr nh = handle_from_guest(p + off + 12, len);
    if (!nh)
        return memFullErr;
    if (desired == T("****") || desired == type) {
        set_desc(desc_out, type, nh);
        return noErr;
    }
    gaddr tmp = mm_scratch_ptr(AEDesc_SIZEOF, true);
    set_desc(tmp, type, nh);
    int16_t err = coerce_desc(tmp, desired, desc_out);
    tb_AEDisposeDesc(tmp);
    tb_DisposePtr(tmp);
    return err;
}

static int16_t entry_to_ptr(gaddr h, uint32_t off, uint32_t desired, gaddr type_out, gaddr data, int32_t max,
                            gaddr size_out)
{
    gaddr p = rd32(h);
    uint32_t type = rd32(p + off + 4), len = rd32(p + off + 8);
    if (desired != T("****") && desired != type) {
        gaddr d = mm_scratch_ptr(AEDesc_SIZEOF, true);
        int16_t err = entry_to_desc(h, off, desired, d);
        if (!err) {
            gaddr dh = desc_handle(d);
            uint32_t n = dh ? (uint32_t)tb_GetHandleSize(dh) : 0;
            if (type_out)
                wr32(type_out, desc_type(d));
            if (size_out)
                wr32(size_out, n);
            if (data && max > 0 && n)
                gmemcpy(data, rd32(dh), n < (uint32_t)max ? n : (uint32_t)max);
        }
        tb_AEDisposeDesc(d);
        tb_DisposePtr(d);
        return err;
    }
    if (type_out)
        wr32(type_out, type);
    if (size_out)
        wr32(size_out, len);
    if (data && max > 0)
        gmemcpy(data, p + off + 12, len < (uint32_t)max ? len : (uint32_t)max);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Descriptor calls */

int16_t tb_AECreateDesc(int32_t type, gaddr data, int32_t data_size, gaddr desc_out)
{
    gaddr h;
    /* A null descriptor has no data handle, as the Apple Event Manager
     * makes one: Black Night makes one at its start and later disposes of
     * two copies of it, harmless with no handle, but with an empty one the
     * second disposed of whatever had its master pointer by then (its
     * mouse region, which went on being used). */
    if ((uint32_t)type == T("null")) {
        set_desc(desc_out, T("null"), 0);
        return noErr;
    }
    if (data_size == 0 && ((uint32_t)type == T("list") || (uint32_t)type == T("reco") || (uint32_t)type == T("aevt")))
        h = new_container((uint32_t)type != T("list")); /* an empty list or record */
    else
        h = handle_from_guest(data, (uint32_t)data_size);
    set_desc(desc_out, (uint32_t)type, h);
    return h ? noErr : memFullErr;
}

int16_t tb_AEDisposeDesc(gaddr desc)
{
    if (desc_handle(desc))
        tb_DisposeHandle(desc_handle(desc));
    set_desc(desc, T("null"), 0);
    return noErr;
}

int16_t tb_AEDuplicateDesc(gaddr src, gaddr dst)
{
    gaddr h = desc_handle(src);
    uint32_t type = desc_type(src);
    if (!h || !rd32(h)) {
        set_desc(dst, type, 0);
        return noErr;
    }
    gaddr nh = handle_from_guest(rd32(h), (uint32_t)tb_GetHandleSize(h));
    set_desc(dst, type, nh);
    return nh ? noErr : memFullErr;
}

/* An Apple event as Process Manager launch parameters ('appa',
 * AppParameters): a high-level event record (class in the message, ID in
 * where), a refCon, the length, then the event's data as we keep it. */
static int16_t coerce_to_app_parameters(gaddr evt, gaddr desc_out)
{
    gaddr h = desc_handle(evt);
    if (!h || !rd32(h))
        return errAENotAEDesc;
    uint32_t n = (uint32_t)tb_GetHandleSize(h);
    uint32_t cls = attr_long(evt, T("evcl")), id = attr_long(evt, T("evid"));
    gaddr out = tb_NewHandle((int32_t)(24 + n), false, true);
    if (!out)
        return memFullErr;
    gaddr p = rd32(out);
    wr16(p, 23);           /* kHighLevelEvent */
    wr32(p + 2, cls);      /* message */
    wr32(p + 10, id);      /* where */
    wr32(p + 20, n);       /* messageLength (after eventRefCon at 16) */
    gmemcpy(p + 24, rd32(h), n);
    set_desc(desc_out, T("appa"), out);
    return noErr;
}

/* Host paths of an alias, FSSpec or list of them (in a handle, at the
 * entry at off). */
bool alias_host_of_record(gaddr rec, uint32_t len, char *host, size_t hostsize);

static int item_paths(gaddr h, uint32_t off, char ***paths, int count)
{
    gaddr p = rd32(h) + off;
    uint32_t type = rd32(p + 4), len = rd32(p + 8);
    gaddr data = p + 12;
    if (len >= 8 && rd32(data) == LIST_TAG) {
        /* Entries after the tag and count; resolving an alias allocates,
         * so offsets, not addresses, are kept. */
        uint32_t items = rd32(data + 4), at = off + 20;
        for (uint32_t i = 0; i < items && at < off + 12 + len; i++) {
            count = item_paths(h, at, paths, count);
            at += 12 + pad(rd32(rd32(h) + at + 8));
        }
        return count;
    }
    char host[1024];
    bool ok = false;
    if (type == T("fss ") && len >= 70)
        ok = fm_host_path((int16_t)rd16(data), (int32_t)rd32(data + 2), data + 6, true, host, sizeof host);
    else if (type == T("alis"))
        ok = alias_host_of_record(data, len, host, sizeof host);
    if (ok) {
        *paths = bb_realloc(*paths, (size_t)(count + 1) * sizeof **paths, BB_TAG(char *));
        (*paths)[count++] = bb_strdup(host);
    }
    return count;
}

/* The files an Open Documents event in launch parameters names (host paths,
 * malloc'd); the count, or 0. */
int aem_launch_documents(gaddr params, char ***paths_out)
{
    *paths_out = NULL;
    if (!params || rd16(params) != 23 || rd32(params + 2) != T("aevt") || rd32(params + 10) != T("odoc"))
        return 0;
    uint32_t n = rd32(params + 20);
    gaddr h = handle_from_guest(params + 24, n);
    if (!h)
        return 0;
    tb_HLock(h); /* resolving an alias allocates */
    char **paths = NULL;
    uint32_t off = find_entry(h, T("----"), false);
    int count = off ? item_paths(h, off, &paths, 0) : 0;
    tb_DisposeHandle(h);
    *paths_out = paths;
    return count;
}

/* LaunchApplication's parameters (an AppParameters: a high-level event's
 * record, its refCon, the message's length and the message, an Apple
 * event's data) as the flattened event the new run is to get first; NULL
 * if they hold no Apple event. */
static uint8_t *flatten_data(gaddr h, uint32_t *len_out);
uint8_t *aem_launch_event_flat(gaddr params, uint32_t *len)
{
    *len = 0;
    if (!params || rd16(params) != 23)
        return NULL;
    uint32_t n = rd32(params + 20);
    if (n < 12 || n > (16u << 20))
        return NULL;
    gaddr h = handle_from_guest(params + 24, n);
    if (!h)
        return NULL;
    uint8_t *flat = NULL;
    if (shape(h) == RECORD) {
        tb_HLock(h);
        flat = flatten_data(h, len);
    }
    tb_DisposeHandle(h);
    return flat;
}

/* AEGetDescData and AEGetDescDataSize (Carbon's accessors for what a
 * descriptor holds: the data of any descriptor, list and record included,
 * as its flattened bytes). */
int32_t tb_AEGetDescDataSize(gaddr desc)
{
    gaddr h = desc_handle(desc);
    return h ? tb_GetHandleSize(h) : 0;
}

int16_t tb_AEGetDescData(gaddr desc, gaddr data, int32_t max_size)
{
    gaddr h = desc_handle(desc);
    int32_t n = h ? tb_GetHandleSize(h) : 0;
    if (n > max_size)
        n = max_size;
    if (n > 0 && data)
        gmemcpy(data, rd32(h), (uint32_t)n);
    return noErr;
}

/* CarbonLib 1.6's flattened descriptors (AEFlattenDesc and the rest): the
 * type, the data's length and the data as we keep it, lists and records
 * whole within it, so AEUnflattenDesc makes the same descriptor again.  A
 * stream of its own, with a tag and a version first, so a buffer that is
 * not one is refused. */
enum { FLAT_TAG = 0x42466C74 /* 'BFlt' */, FLAT_VERSION = 1, errAEBufferTooSmall = -1741 };

void tb_AEInitializeDesc(gaddr desc) { set_desc(desc, T("null"), 0); }

bool tb_AECheckIsRecord(gaddr desc)
{
    gaddr h = desc && desc_type(desc) != T("list") ? desc_handle(desc) : 0;
    return h && rd32(h) && tb_GetHandleSize(h) >= 12 && rd32(rd32(h)) == RECO_TAG;
}

int32_t tb_AESizeOfFlattenedDesc(gaddr desc)
{
    return desc ? 16 + tb_AEGetDescDataSize(desc) : 0;
}

int16_t tb_AEFlattenDesc(gaddr desc, gaddr buffer, int32_t size, gaddr actual_out)
{
    if (!desc || !buffer)
        return paramErr;
    int32_t n = tb_AEGetDescDataSize(desc), need = 16 + n;
    if (actual_out)
        wr32(actual_out, (uint32_t)(size < need ? 0 : need));
    if (size < need)
        return errAEBufferTooSmall;
    wr32(buffer, FLAT_TAG);
    wr32(buffer + 4, FLAT_VERSION);
    wr32(buffer + 8, desc_type(desc));
    wr32(buffer + 12, (uint32_t)n);
    if (n)
        gmemcpy(buffer + 16, rd32(desc_handle(desc)), (uint32_t)n);
    return noErr;
}

int16_t tb_AEUnflattenDesc(gaddr buffer, gaddr result)
{
    if (!buffer || !result)
        return paramErr;
    if (rd32(buffer) != FLAT_TAG || rd32(buffer + 4) != FLAT_VERSION)
        return errAENotAEDesc;
    uint32_t n = rd32(buffer + 12);
    gaddr h = n ? handle_from_guest(buffer + 16, n) : 0;
    if (n && !h)
        return memFullErr;
    set_desc(result, rd32(buffer + 8), h);
    return noErr;
}

int16_t tb_AECoerceDesc(gaddr desc, int32_t result_type, gaddr desc_out)
{
    int16_t err = coerce_desc(desc, (uint32_t)result_type, desc_out);
    uint32_t from = desc ? rd32(desc) : 0, to = (uint32_t)result_type;
    LOGF(LOG_TRAPS, "  AECoerceDesc '%c%c%c%c' to '%c%c%c%c': %d\n", (char)(from >> 24), (char)(from >> 16), (char)(from >> 8),
         (char)from, (char)(to >> 24), (char)(to >> 16), (char)(to >> 8), (char)to, err);
    return err;
}

int16_t tb_AECoercePtr(int32_t data_type, gaddr data, int32_t data_size, int32_t result_type, gaddr desc_out)
{
    gaddr tmp = tb_NewPtr(AEDesc_SIZEOF, false, true);
    int16_t err = tb_AECreateDesc(data_type, data, data_size, tmp);
    if (!err)
        err = coerce_desc(tmp, (uint32_t)result_type, desc_out);
    tb_AEDisposeDesc(tmp);
    tb_DisposePtr(tmp);
    return err;
}

int16_t tb_AECountItems(gaddr list, gaddr count_out)
{
    gaddr h = desc_handle(list);
    if (!h)
        return errAENotAEDesc;
    if (shape(h) == PLAIN)
        return errAEWrongDataType;
    uint32_t n;
    first_entry(h, &n, false);
    wr32(count_out, n);
    return noErr;
}

int16_t tb_AEGetNthPtr(gaddr list, int32_t index, int32_t desired_type, gaddr keyword_out, gaddr type_out, gaddr data,
                       int32_t max_size, gaddr size_out)
{
    gaddr h = desc_handle(list);
    uint32_t off = nth_entry(h, index);
    if (!off)
        return shape(h) == PLAIN ? errAEWrongDataType : errAEBadListItem;
    if (keyword_out)
        wr32(keyword_out, shape(h) == RECORD ? rd32(rd32(h) + off) : T("****"));
    return entry_to_ptr(h, off, (uint32_t)desired_type, type_out, data, max_size, size_out);
}

int16_t tb_AEGetNthDesc(gaddr list, int32_t index, int32_t desired_type, gaddr keyword_out, gaddr desc_out)
{
    gaddr h = desc_handle(list);
    uint32_t off = nth_entry(h, index);
    if (!off) {
        set_desc(desc_out, T("null"), 0);
        return shape(h) == PLAIN ? errAEWrongDataType : errAEBadListItem;
    }
    if (keyword_out)
        wr32(keyword_out, shape(h) == RECORD ? rd32(rd32(h) + off) : T("****"));
    return entry_to_desc(h, off, (uint32_t)desired_type, desc_out);
}

int16_t tb_AEGetParamPtr(gaddr record, int32_t keyword, int32_t desired_type, gaddr type_out, gaddr data,
                         int32_t max_size, gaddr size_out)
{
    gaddr h = desc_handle(record);
    uint32_t off = find_entry(h, (uint32_t)keyword, false);
    if (!off)
        return errAEDescNotFound;
    return entry_to_ptr(h, off, (uint32_t)desired_type, type_out, data, max_size, size_out);
}

int16_t tb_AEGetParamDesc(gaddr record, int32_t keyword, int32_t desired_type, gaddr desc_out)
{
    gaddr h = desc_handle(record);
    uint32_t off = find_entry(h, (uint32_t)keyword, false);
    if (!off) {
        set_desc(desc_out, T("null"), 0);
        return errAEDescNotFound;
    }
    return entry_to_desc(h, off, (uint32_t)desired_type, desc_out);
}

int16_t tb_AEGetAttributePtr(gaddr evt, int32_t keyword, int32_t desired_type, gaddr type_out, gaddr data,
                             int32_t max_size, gaddr size_out)
{
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, (uint32_t)keyword, true);
    if (!off)
        return errAEDescNotFound; /* e.g. keyMissedKeywordAttr: nothing was missed */
    return entry_to_ptr(h, off, (uint32_t)desired_type, type_out, data, max_size, size_out);
}

int16_t tb_AEGetAttributeDesc(gaddr evt, int32_t keyword, int32_t desired_type, gaddr desc_out)
{
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, (uint32_t)keyword, true);
    if (!off) {
        set_desc(desc_out, T("null"), 0);
        return errAEDescNotFound;
    }
    return entry_to_desc(h, off, (uint32_t)desired_type, desc_out);
}

static int16_t put_keyed(gaddr record, bool attr, uint32_t keyword, uint32_t type, gaddr data, uint32_t size,
                         const void *host_data)
{
    gaddr h = desc_handle(record);
    if (!h || !rd32(h))
        return errAENotAEDesc;
    if (shape(h) != RECORD)
        return errAEWrongDataType;
    uint32_t off = find_entry(h, keyword, attr);
    if (off) /* replaced in place */
        remove_entry(h, off, attr);
    else
        off = end_of(h, attr);
    return insert_entry(h, off, attr, keyword, type, data, size, host_data) ? noErr : memFullErr;
}

int16_t tb_AEPutParamPtr(gaddr record, int32_t keyword, int32_t type, gaddr data, int32_t data_size)
{
    return put_keyed(record, false, (uint32_t)keyword, (uint32_t)type, data, (uint32_t)data_size, NULL);
}

int16_t tb_AEPutParamDesc(gaddr record, int32_t keyword, gaddr desc)
{
    gaddr dh = desc_handle(desc);
    int32_t n = dh ? tb_GetHandleSize(dh) : 0;
    return put_keyed(record, false, (uint32_t)keyword, desc_type(desc), dh ? rd32(dh) : 0, (uint32_t)n, NULL);
}

/* ---------------------------------------------------------------------- */
/* Handlers: the application's [0] and the system's [1] */

typedef struct {
    uint32_t cls, id;
    gaddr handler;
    int32_t refcon;
} handler_entry;

static handler_entry *handlers[2];
static int nhandlers[2], handler_room[2];
static uint8_t interaction = kAEInteractWithLocal;
static gaddr current_event_desc;

int16_t tb_AEInstallEventHandler(int32_t event_class, int32_t event_id, gaddr hdlr, int32_t refcon, int8_t system_handler_p)
{
    mm_note_proc(hdlr);
    int s = system_handler_p != 0;
    for (int i = 0; i < nhandlers[s]; i++)
        if (handlers[s][i].cls == (uint32_t)event_class && handlers[s][i].id == (uint32_t)event_id) {
            handlers[s][i].handler = hdlr;
            handlers[s][i].refcon = refcon;
            return noErr;
        }
    if (!table_room((void **)&handlers[s], nhandlers[s], &handler_room[s], sizeof handlers[s][0], BB_TAG(handler_entry)))
        return memFullErr;
    handlers[s][nhandlers[s]++] = (handler_entry){ (uint32_t)event_class, (uint32_t)event_id, hdlr, refcon };
    return noErr;
}

int16_t tb_AERemoveEventHandler(int32_t event_class, int32_t event_id, gaddr hdlr, int8_t system_handler_p)
{
    int s = system_handler_p != 0;
    for (int i = 0; i < nhandlers[s]; i++)
        if (handlers[s][i].cls == (uint32_t)event_class && handlers[s][i].id == (uint32_t)event_id) {
            handlers[s][i] = handlers[s][--nhandlers[s]];
            return noErr;
        }
    return errAEHandlerNotFound;
}

int16_t tb_AEGetEventHandler(int32_t event_class, int32_t event_id, gaddr hdlr, gaddr refcon, int8_t system_handler_p)
{
    int s = system_handler_p != 0;
    for (int i = 0; i < nhandlers[s]; i++)
        if (handlers[s][i].cls == (uint32_t)event_class && handlers[s][i].id == (uint32_t)event_id) {
            wr32(hdlr, handlers[s][i].handler);
            wr32(refcon, (uint32_t)handlers[s][i].refcon);
            return noErr;
        }
    return errAEHandlerNotFound;
}

/* The handler for an event in one table: exact, then wildcards. */
static const handler_entry *find_handler_in(int s, uint32_t cls, uint32_t id)
{
    const handler_entry *best = NULL;
    for (int i = 0; i < nhandlers[s]; i++) {
        bool c = handlers[s][i].cls == cls || handlers[s][i].cls == T("****");
        bool d = handlers[s][i].id == id || handlers[s][i].id == T("****");
        if (c && d && (!best || (handlers[s][i].cls == cls && handlers[s][i].id == id)))
            best = &handlers[s][i];
    }
    return best;
}

static bool has_handler(uint32_t cls, uint32_t id)
{
    return find_handler_in(0, cls, id) || find_handler_in(1, cls, id);
}

static bool app_has_handlers(void) { return nhandlers[0] > 0 || nhandlers[1] > 0; }

/* The Apple event handlers the program installed, for the menu walker: a
 * program with nothing on the screen that has some is a server waiting
 * for events (Cron's commands). */
int aem_app_handler_count(void) { return nhandlers[0]; }

/* ---------------------------------------------------------------------- */
/* Coercion and special handlers */

int16_t tb_AEInstallCoercionHandler(int32_t from, int32_t to, gaddr hdlr, int32_t refcon, int8_t from_desc, int8_t sys)
{
    mm_note_proc(hdlr);
    LOGF(LOG_TRAPS, "  AEInstallCoercionHandler '%c%c%c%c' to '%c%c%c%c'%s\n", (char)(from >> 24), (char)(from >> 16),
         (char)(from >> 8), (char)from, (char)(to >> 24), (char)(to >> 16), (char)(to >> 8), (char)to, sys ? " (system)" : "");
    int s = sys != 0;
    coercion_entry e = { (uint32_t)from, (uint32_t)to, hdlr, refcon, from_desc != 0 };
    for (int i = 0; i < ncoercions[s]; i++)
        if (coercions[s][i].from == (uint32_t)from && coercions[s][i].to == (uint32_t)to) {
            coercions[s][i] = e;
            return noErr;
        }
    if (!table_room((void **)&coercions[s], ncoercions[s], &coercion_room[s], sizeof e, BB_TAG(coercion_entry)))
        return memFullErr;
    coercions[s][ncoercions[s]++] = e;
    return noErr;
}

int16_t tb_AERemoveCoercionHandler(int32_t from, int32_t to, gaddr hdlr, int8_t sys)
{
    int s = sys != 0;
    for (int i = 0; i < ncoercions[s]; i++)
        if (coercions[s][i].from == (uint32_t)from && coercions[s][i].to == (uint32_t)to) {
            coercions[s][i] = coercions[s][--ncoercions[s]];
            return noErr;
        }
    return errAEHandlerNotFound;
}

int16_t tb_AEGetCoercionHandler(int32_t from, int32_t to, gaddr hdlr_out, gaddr refcon_out, gaddr from_desc_out,
                                int8_t sys)
{
    int s = sys != 0;
    for (int i = 0; i < ncoercions[s]; i++)
        if (coercions[s][i].from == (uint32_t)from && coercions[s][i].to == (uint32_t)to) {
            if (hdlr_out)
                wr32(hdlr_out, coercions[s][i].handler);
            if (refcon_out)
                wr32(refcon_out, (uint32_t)coercions[s][i].refcon);
            if (from_desc_out)
                wr8(from_desc_out, coercions[s][i].from_desc);
            return noErr;
        }
    return errAEHandlerNotFound;
}

/* Special handlers: the predispatch handler ('phac'), and the Object
 * Support Library's callbacks, which AESetObjectCallbacks installs here. */
static struct {
    uint32_t cls;
    gaddr handler;
} specials[2][16];
static int nspecials[2];

int16_t tb_AEInstallSpecialHandler(int32_t cls, gaddr hdlr, int8_t sys)
{
    mm_note_proc(hdlr);
    int s = sys != 0;
    for (int i = 0; i < nspecials[s]; i++)
        if (specials[s][i].cls == (uint32_t)cls) {
            specials[s][i].handler = hdlr;
            return noErr;
        }
    if (nspecials[s] >= 16)
        return memFullErr;
    specials[s][nspecials[s]].cls = (uint32_t)cls;
    specials[s][nspecials[s]++].handler = hdlr;
    return noErr;
}

int16_t tb_AERemoveSpecialHandler(int32_t cls, gaddr hdlr, int8_t sys)
{
    int s = sys != 0;
    for (int i = 0; i < nspecials[s]; i++)
        if (specials[s][i].cls == (uint32_t)cls) {
            specials[s][i] = specials[s][--nspecials[s]];
            return noErr;
        }
    return errAEHandlerNotFound;
}

int16_t tb_AEGetSpecialHandler(int32_t cls, gaddr hdlr_out, int8_t sys)
{
    int s = sys != 0;
    for (int i = 0; i < nspecials[s]; i++)
        if (specials[s][i].cls == (uint32_t)cls) {
            wr32(hdlr_out, specials[s][i].handler);
            return noErr;
        }
    return errAEHandlerNotFound;
}

/* The application's special handler for key, else the system's; 0 if none. */
gaddr aem_special_handler(uint32_t key)
{
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < nspecials[s]; i++)
            if (specials[s][i].cls == key)
                return specials[s][i].handler;
    return 0;
}

/* AEManagerInfo(keyWord, &result): the Apple Event Manager's version
 * ('vers', a NumVersion: 1.0.3, as in Mac OS 8) or the number of
 * recording processes ('recr': none). */
int16_t tb_AEManagerInfo(int32_t key, gaddr result)
{
    uint32_t v;
    if ((uint32_t)key == fourcc("vers"))
        v = 0x01038000u;
    else if ((uint32_t)key == fourcc("recr"))
        v = 0;
    else
        return errAEDescNotFound;
    if (result)
        wr32(result, v);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Dispatching */

static int16_t call_handler(gaddr upp, gaddr evt, gaddr reply, int32_t refcon)
{
    uint32_t args[3] = { evt, reply, (uint32_t)refcon };
    return (int16_t)aem_call_proc(upp, 0x00000FE0 /* pascal OSErr (ptr, ptr, long) */, args, 3);
}

/* An event nothing handled: the scripting additions', as the Apple Event
 * Manager did with the AppleScript extension in (any program gets an
 * addition's command a script tells it). */
static int16_t addition_fallback(gaddr evt, gaddr reply, uint32_t cls, uint32_t id)
{
    bool found;
    int16_t r = osax_dispatch_event(evt, reply, cls, id, &found);
    return found ? r : errAEEventNotHandled;
}

/* As the Apple Event Manager does: the predispatch handler, then the
 * application's handler, then the system's (also when the application's
 * declines with errAEEventNotHandled), then the scripting additions'. */
static int16_t dispatch(gaddr evt, gaddr reply)
{
    gaddr saved = current_event_desc;
    current_event_desc = evt;
    uint32_t cls = attr_long(evt, T("evcl")), id = attr_long(evt, T("evid"));
    int16_t result = errAEEventNotHandled;
    gaddr pre = aem_special_handler(T("phac"));
    if (pre)
        result = call_handler(pre, evt, reply, 0);
    for (int s = 0; s < 2 && result == errAEEventNotHandled; s++) {
        const handler_entry *hd = find_handler_in(s, cls, id);
        if (hd)
            result = call_handler(hd->handler, evt, reply, hd->refcon);
    }
    if (result == errAEEventNotHandled)
        result = addition_fallback(evt, reply, cls, id);
    current_event_desc = saved;
    return result;
}

/* A reply for an event: an Answer event with its return ID and
 * transaction, or a null descriptor when no reply was asked for. */
static void make_reply(gaddr evt, gaddr reply, bool wanted)
{
    set_desc(reply, T("null"), 0);
    if (!wanted)
        return;
    gaddr h = new_container(true);
    if (!h)
        return;
    set_desc(reply, T("aevt"), h);
    uint32_t cls = __builtin_bswap32(T("aevt")), id = __builtin_bswap32(T("ansr"));
    append_entry(h, true, T("evcl"), T("type"), 0, 4, &cls);
    append_entry(h, true, T("evid"), T("type"), 0, 4, &id);
    gaddr eh = desc_handle(evt);
    static const char *const copied[] = { "rtid", "tran" };
    for (int i = 0; i < 2; i++) {
        uint32_t off = find_entry(eh, T(copied[i]), true);
        if (off) {
            gaddr p = rd32(eh) + off;
            uint32_t len = rd32(p + 8);
            uint8_t buf[8] = { 0 };
            gget(buf, p + 12, len > 8 ? 8 : len);
            append_entry(h, true, rd32(p), rd32(p + 4), 0, len > 8 ? 8 : len, buf);
        }
    }
}

/* A handler's error goes into the reply (keyErrorNumber), unless the
 * handler put one there itself. */
static void note_error(gaddr reply, int16_t err)
{
    gaddr h = desc_handle(reply);
    if (!err || desc_type(reply) != T("aevt") || shape(h) != RECORD || find_entry(h, T("errn"), false))
        return;
    uint32_t v = __builtin_bswap32((uint32_t)(int32_t)err);
    put_keyed(reply, false, T("errn"), T("long"), 0, 4, &v);
}

/* Events whose handler called AESuspendTheCurrentEvent, by their data
 * handle, with whoever waits for the reply. */
typedef struct {
    gaddr data;
    machine_ae_reply_fn reply;
    void *ctx;
} suspended_ae;

static suspended_ae suspended[16];
static int nsuspended;
static gaddr suspending; /* the data handle of the event just suspended */

static void forget_suspended(void)
{
    for (int i = 0; i < nsuspended; i++)
        if (suspended[i].reply)
            suspended[i].reply(suspended[i].ctx, NULL, 0, errAEEventNotHandled);
    nsuspended = 0;
    suspending = 0;
}

/* Resumed in another process (reattach.c): a suspended event's sender
 * waited in the process that hibernated; none is owed a reply now. */
void aem_suspended_after_resume(void)
{
    for (int i = 0; i < nsuspended; i++)
        suspended[i].reply = NULL, suspended[i].ctx = NULL;
}

/* The flattened form of a descriptor's data, for another process: as we
 * keep it, with files as host paths ('bbfp', where FSSpecs and aliases
 * mean nothing to the other side).  malloc'd. */
static uint8_t *flatten_data(gaddr h, uint32_t *len_out);

/* Done with an event: its reply to the process that waits for it, and both
 * disposed of. */
static void finish(gaddr evt, gaddr reply, int16_t result, machine_ae_reply_fn reply_fn, void *ctx)
{
    if (g_is_finder) /* properties Apple's Finder has no answer for: the suite's */
        result = finder_suite_properties(evt, reply, result);
    note_error(reply, result);
    if (reply_fn) {
        uint32_t len = 0;
        uint8_t *data = desc_handle(reply) ? flatten_data(desc_handle(reply), &len) : NULL;
        reply_fn(ctx, data, len, result);
        bb_free(data);
    }
    tb_AEDisposeDesc(evt);
    tb_AEDisposeDesc(reply);
}

/* An event's handlers have run: kept for its reply if a handler
 * suspended it, else done with. */
static void dispatched(gaddr evt, gaddr reply, int16_t result, machine_ae_reply_fn reply_fn, void *ctx)
{
    if (suspending && suspending == desc_handle(evt) && nsuspended < 16) {
        suspended[nsuspended++] = (suspended_ae){ suspending, reply_fn, ctx };
        suspending = 0;
        return;
    }
    suspending = 0;
    finish(evt, reply, result, reply_fn, ctx);
}

/* Dispatch an event received; true if it was suspended (and so not done). */
static int16_t receive(gaddr evt, gaddr reply, machine_ae_reply_fn reply_fn, void *ctx)
{
    suspending = 0;
    int16_t result = dispatch(evt, reply);
    dispatched(evt, reply, result, reply_fn, ctx);
    return result;
}

static gaddr unflatten_data(const uint8_t *data, uint32_t len);

/* Build an event delivered to the app as an AppleEvent descriptor. */
static void build_event(const pending_ae *e, gaddr desc)
{
    set_desc(desc, T("aevt"), unflatten_data(e->flat, e->flatlen));
}

/* The event delivered to the program, taken for AEProcessAppleEvent: its
 * descriptor and reply built in guest memory; false if there is none. */
static bool take_event(pending_ae *e, gaddr *event, gaddr *reply)
{
    pthread_mutex_lock(&lock);
    *e = current;
    /* A raw high-level event is no Apple Event: it stays for
     * AcceptHighLevelEvent. */
    if (e->raw)
        e->flat = NULL;
    else
        memset(&current, 0, sizeof current);
    pthread_mutex_unlock(&lock);
    if (!e->flat)
        return false;
    /* Blue Box's own, disposed of once the handlers are done (the 68k
     * ones run after this call returns): in the program's zone, the
     * descriptor took the place of routine descriptors mrc2M had just
     * disposed of and still called. */
    *event = mm_scratch_ptr(AEDesc_SIZEOF, true);
    *reply = mm_scratch_ptr(AEDesc_SIZEOF, true);
    build_event(e, *event);
    /* Documents from outside of a type the program doesn't open, which a
     * translator makes into one it does: translated first, as Easy Open
     * did when a document was dropped on an application. */
    if (!e->self && e->cls == T("aevt") && (e->id == T("odoc") || e->id == T("pdoc")))
        xlat_open_event(*event);
    /* The sender says in the event whether it wants the reply. */
    bool wanted = e->reply != NULL && (attr_long(*event, T("repq")) >> 24) != 0;
    make_reply(*event, *reply, wanted);
    return true;
}

int16_t tb_AEProcessAppleEvent(gaddr evt)
{
    pending_ae e;
    gaddr event, reply;
    if (!take_event(&e, &event, &reply))
        return errAEEventNotHandled;
    int16_t result = receive(event, reply, e.reply, e.reply_ctx);
    e.reply = NULL; /* answered, or waiting in the suspended list */
    tb_DisposePtr(event);
    tb_DisposePtr(reply);
    free_event(&e, false);
    return result;
}

/* ---- Handlers called on the program's own stack ----
 *
 * A program calling AEProcessAppleEvent itself has its handlers called as
 * a Mac's Apple Event Manager calls them, from the program's own code on
 * its own stack, with nothing of ours under them: the call returns into
 * the handler, whose return address is a stub of ours that goes on with
 * the dispatch (the next handler, or the event done with and the result
 * returned to the program's call).  A program that runs its whole event
 * loop inside a handler (Anthem 1.01 in its Open Application, UnrealFinder
 * and HexaSuper) is then at its own level there, and can be hibernated.
 * A handler of the other ISA, or one of ours, is called from native code
 * as before.  What the dispatch needs meanwhile is on the program's stack
 * (an ae_frame); only whoever waits for the reply is the host's. */

enum {
    AF_EVENT = 0,      /* the event's descriptor (a pointer of ours) */
    AF_REPLY = 4,      /* the reply's */
    AF_SAVED = 8,      /* current_event_desc as it was */
    AF_CLASS = 12,     /* the event's class and ID */
    AF_ID = 16,
    AF_STAGE = 20,     /* handler tables looked in: -1 none yet, 0 the predispatch handler's, 1 the app's, 2 both */
    AF_RESULT = 22,    /* the last handler's result */
    AF_RETURN = 24,    /* where the program's call returns (68k: its return address; PowerPC: lr) */
    AF_TOC = 28,       /* PowerPC: the caller's r2 and r1 */
    AF_SP = 32,
    AF_REGS = 36,      /* 68k: D0-D7, A0-A6 and SR at the call, put back after it as before */
    AF_SIZE = 36,      /* PowerPC's */
    AF_SIZE_68K = 100,
};

/* Who waits for each event's reply, by its descriptor: the host's (a
 * resumed process has none, as for a suspended event). */
BB_HOST static struct {
    gaddr evt;
    machine_ae_reply_fn fn;
    void *ctx;
} waiters[8];

static void note_waiter(gaddr evt, machine_ae_reply_fn fn, void *ctx)
{
    if (!fn)
        return;
    for (int i = 0; i < 8; i++)
        if (!waiters[i].evt) {
            waiters[i].evt = evt, waiters[i].fn = fn, waiters[i].ctx = ctx;
            return;
        }
    fn(ctx, NULL, 0, errAEEventNotHandled); /* no room to wait: no reply */
}

static machine_ae_reply_fn take_waiter(gaddr evt, void **ctx)
{
    *ctx = NULL;
    for (int i = 0; i < 8; i++)
        if (waiters[i].evt == evt) {
            machine_ae_reply_fn fn = waiters[i].fn;
            *ctx = waiters[i].ctx;
            waiters[i].evt = 0;
            return fn;
        }
    return NULL;
}

/* A save point about to be put back in this process (reattach.c): the
 * events of the timeline left behind go with it, so whoever waits for
 * their replies (`bluebox send`, another run, a script) hears now that
 * none is coming, rather than waiting on.  The waiters are the host's
 * and outlive the restore: one left behind would be answered by the
 * put-back program's next event at the same address, with a context
 * its sender may have let go of. */
void aem_before_restore(void)
{
    struct {
        machine_ae_reply_fn fn;
        void *ctx;
    } owed[16 + 1 + 16 + 8];
    int n = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < qn; i++)
        if (queue[i].reply) {
            owed[n].fn = queue[i].reply, owed[n++].ctx = queue[i].reply_ctx;
            queue[i].reply = NULL, queue[i].reply_ctx = NULL;
        }
    if (current.reply) {
        owed[n].fn = current.reply, owed[n++].ctx = current.reply_ctx;
        current.reply = NULL, current.reply_ctx = NULL;
    }
    pthread_mutex_unlock(&lock);
    for (int i = 0; i < nsuspended; i++)
        if (suspended[i].reply) {
            owed[n].fn = suspended[i].reply, owed[n++].ctx = suspended[i].ctx;
            suspended[i].reply = NULL, suspended[i].ctx = NULL;
        }
    for (int i = 0; i < 8; i++)
        if (waiters[i].evt) {
            if (waiters[i].fn)
                owed[n].fn = waiters[i].fn, owed[n++].ctx = waiters[i].ctx;
            waiters[i].evt = 0, waiters[i].fn = NULL, waiters[i].ctx = NULL;
        }
    for (int i = 0; i < n; i++)
        owed[i].fn(owed[i].ctx, NULL, 0, errAEEventNotHandled);
}

enum { kM68kISA = 0, kPowerPCISA = 1 };

/* A handler's ISA, as the program's own code can call it: 1 for 68k code
 * (its address in *code), 2 for PowerPC (its transition vector), 0 when
 * native code must call it (a routine of ours, or a descriptor's other
 * routine). */
static int handler_isa(gaddr upp, gaddr *code)
{
    *code = upp;
    if (!upp || mm_is_native(upp) || native_index_for(upp) >= 0)
        return 0;
    if (mm_is_descriptor(upp)) {
        uint32_t pi;
        int isa;
        if (!mm_descriptor_routine(upp, g_ppc_mode ? kPowerPCISA : kM68kISA, &pi, &isa, code) || !*code)
            return 0;
        if (isa == kPowerPCISA)
            return 2;
        return native_index_for(*code) >= 0 || mm_is_native(*code) ? 0 : 1;
    }
    if (g_ppc_mode)
        return mm_is_68k_proc(upp) ? 1 : 2;
    return 1;
}

/* The next handler to call (dispatch's order), or false when done. */
static bool next_handler(gaddr f, gaddr *upp, int32_t *refcon)
{
    int stage = (int16_t)rd16(f + AF_STAGE);
    if (stage < 0) {
        wr16(f + AF_STAGE, 0);
        gaddr pre = aem_special_handler(T("phac"));
        if (pre) {
            *upp = pre, *refcon = 0;
            return true;
        }
        stage = 0;
    }
    while (stage < 2 && (int16_t)rd16(f + AF_RESULT) == errAEEventNotHandled) {
        const handler_entry *hd = find_handler_in(stage, rd32(f + AF_CLASS), rd32(f + AF_ID));
        wr16(f + AF_STAGE, (uint16_t)++stage);
        if (hd) {
            *upp = hd->handler, *refcon = hd->refcon;
            return true;
        }
    }
    return false;
}

/* The 68k stub a handler returns to (aem_reset).  Saved: a snapshot's
 * guest stacks return to the stub it had, which another build's boot may
 * have registered at another place among the natives. */
static gaddr return_68k;
static void handler_returned_68k(cpu68k *c, uint16_t tw);
static void handler_returned_ppc(ppc_cpu *c);

/* A new machine: the stub registered, and no one waits. */
static void handler_frames_reset(void)
{
    return_68k = native_register(handler_returned_68k, "Apple Event handler return", 0);
    memset(waiters, 0, sizeof waiters);
}

/* Go on with the dispatch whose frame is at f, for code of the ISA isa
 * (1, 2): call the next handler (the program's own code from its own call,
 * so that the machine goes on into it, or one of the other kind from here
 * at once); true if the program's code goes on into one, false when the
 * event is done with, its result in the frame. */
static bool go_on(gaddr f, int isa)
{
    gaddr upp, code;
    int32_t refcon;
    gaddr evt = rd32(f + AF_EVENT), reply = rd32(f + AF_REPLY);
    while (next_handler(f, &upp, &refcon)) {
        if (handler_isa(upp, &code) != isa) {
            wr16(f + AF_RESULT, (uint16_t)call_handler(upp, evt, reply, refcon));
            continue;
        }
        if (isa == 1) {
            cpu68k *c = g_cpu;
            /* A6 at the frame, as the Apple Event Manager's own A6 frame:
             * found again by it when the handler returns, wherever the
             * handler left the stack (see handler_returned_68k). */
            c->a[7] = f;
            c->a[6] = f;
            cpu_push16(c, 0); /* pascal OSErr (AppleEvent *, AppleEvent *, long) */
            cpu_push32(c, evt);
            cpu_push32(c, reply);
            cpu_push32(c, (uint32_t)refcon);
            cpu_push32(c, return_68k);
            c->pc = code;
        } else {
            ppc_cpu *c = &g_ppc;
            gaddr rtv = cfm_native_tvector(handler_returned_ppc, "Apple Event handler return");
            c->gpr[1] = f - 64;
            c->gpr[3] = evt;
            c->gpr[4] = reply;
            c->gpr[5] = (uint32_t)refcon;
            c->gpr[2] = rd32(code + 4);
            c->gpr[12] = code;
            c->lr = rtv ? rd32(rtv) : 0;
            c->pc = rd32(code);
        }
        return true;
    }
    if ((int16_t)rd16(f + AF_RESULT) == errAEEventNotHandled)
        wr16(f + AF_RESULT, (uint16_t)addition_fallback(evt, reply, rd32(f + AF_CLASS), rd32(f + AF_ID)));
    return false;
}

/* The dispatch done with: the event's reply sent, its descriptors gone,
 * current_event_desc as it was; the result. */
static int16_t done(gaddr f)
{
    gaddr evt = rd32(f + AF_EVENT), reply = rd32(f + AF_REPLY);
    int16_t result = (int16_t)rd16(f + AF_RESULT);
    current_event_desc = rd32(f + AF_SAVED);
    void *ctx;
    machine_ae_reply_fn fn = take_waiter(evt, &ctx);
    dispatched(evt, reply, result, fn, ctx);
    tb_DisposePtr(evt);
    tb_DisposePtr(reply);
    return result;
}

/* A dispatch begun: its frame at f, the event current. */
static void begin(gaddr f, const pending_ae *e, gaddr event, gaddr reply)
{
    wr32(f + AF_EVENT, event);
    wr32(f + AF_REPLY, reply);
    wr32(f + AF_SAVED, current_event_desc);
    wr32(f + AF_CLASS, attr_long(event, T("evcl")));
    wr32(f + AF_ID, attr_long(event, T("evid")));
    wr16(f + AF_STAGE, (uint16_t)-1);
    wr16(f + AF_RESULT, (uint16_t)errAEEventNotHandled);
    note_waiter(event, e->reply, e->reply_ctx);
    current_event_desc = event;
    suspending = 0;
}

/* A 68k program's call returns: its registers as they were, the frame
 * gone and the result in its room. */
static void returned_68k(cpu68k *c, gaddr f, int16_t result)
{
    for (int i = 0; i < 8; i++)
        c->d[i] = rd32(f + AF_REGS + 4 * (uint32_t)i);
    for (int i = 0; i < 7; i++)
        c->a[i] = rd32(f + AF_REGS + 32 + 4 * (uint32_t)i);
    c->sr = rd16(f + AF_REGS + 60);
    c->a[7] = f + AF_SIZE_68K;
    wr16(c->a[7], (uint16_t)result);
}

/* _Pack8 AEProcessAppleEvent from 68k code (trap.c's hand-written
 * selectors): the stack as the glue finds it, the return address on top
 * of the event and the result's room.  The dispatcher returns to whatever
 * is on top afterwards: the handler, or the caller. */
void aem_trap_ProcessAppleEvent(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = cpu_pop32(c);
    (void)cpu_pop32(c); /* the event: the one delivered */
    pending_ae e;
    gaddr event, reply;
    if (!take_event(&e, &event, &reply)) {
        wr16(c->a[7], (uint16_t)errAEEventNotHandled);
        cpu_push32(c, ret);
        return;
    }
    c->a[7] -= AF_SIZE_68K;
    gaddr f = c->a[7];
    wr32(f + AF_RETURN, ret);
    for (int i = 0; i < 8; i++)
        wr32(f + AF_REGS + 4 * (uint32_t)i, c->d[i]);
    for (int i = 0; i < 7; i++)
        wr32(f + AF_REGS + 32 + 4 * (uint32_t)i, c->a[i]);
    wr16(f + AF_REGS + 60, c->sr);
    begin(f, &e, event, reply);
    e.reply = NULL; /* the waiter's now */
    free_event(&e, false);
    if (go_on(f, 1)) {
        cpu_push32(c, c->pc); /* into the handler */
        return;
    }
    returned_68k(c, f, done(f));
    cpu_push32(c, ret);
}

/* A 68k handler returned: its frame at A6, which it kept (as compiled code
 * keeps its caller's), and its result in the word under the frame.  A
 * handler declared with the wrong arguments leaves the stack elsewhere:
 * Char11ToReturn's and Personal eCard's Open Application handlers take one
 * argument and pop four bytes of the twelve.  The Apple Event Manager went
 * on from its own A6 frame and read the result where it had made room for
 * it, and so does this. */
static void handler_returned_68k(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr f = c->a[6];
    if (rd32(f + AF_EVENT) != current_event_desc) /* a snapshot from before A6 held it: on top of the stack */
        f = c->a[7] + 2;
    int16_t r = (int16_t)rd16(f - 2);
    c->a[7] = f;
    wr16(f + AF_RESULT, (uint16_t)r);
    if (go_on(f, 1))
        return;
    returned_68k(c, f, done(f));
    c->pc = rd32(f + AF_RETURN);
}

/* AEProcessAppleEvent from PowerPC code (cfm.c's hand-written exports):
 * the frame below the caller's stack, as ppc_call leaves room. */
void aem_ppc_ProcessAppleEvent(ppc_cpu *c)
{
    pending_ae e;
    gaddr event, reply;
    if (!take_event(&e, &event, &reply)) {
        c->gpr[3] = (uint32_t)(int32_t)errAEEventNotHandled;
        c->pc = c->lr;
        return;
    }
    gaddr sp = (c->gpr[1] - 512) & ~15u;
    wr32(sp, c->gpr[1]); /* the back chain */
    gaddr f = sp + 64;   /* above the handler's linkage and parameter area */
    wr32(f + AF_RETURN, c->lr);
    wr32(f + AF_TOC, c->gpr[2]);
    wr32(f + AF_SP, c->gpr[1]);
    begin(f, &e, event, reply);
    e.reply = NULL;
    free_event(&e, false);
    if (go_on(f, 2))
        return;
    c->gpr[3] = (uint32_t)(int32_t)done(f);
    c->pc = c->lr;
}

/* A PowerPC handler returned (its stack pointer back at the frame's). */
static void handler_returned_ppc(ppc_cpu *c)
{
    gaddr f = c->gpr[1] + 64;
    wr16(f + AF_RESULT, (uint16_t)c->gpr[3]);
    if (go_on(f, 2))
        return;
    c->gpr[3] = (uint32_t)(int32_t)done(f);
    c->gpr[2] = rd32(f + AF_TOC);
    c->gpr[1] = rd32(f + AF_SP);
    c->pc = rd32(f + AF_RETURN);
}

int16_t tb_AEGetTheCurrentEvent(gaddr return_evt)
{
    if (current_event_desc)
        gmemcpy(return_evt, current_event_desc, AEDesc_SIZEOF);
    else
        set_desc(return_evt, T("null"), 0);
    return noErr;
}

int16_t tb_AESetTheCurrentEvent(gaddr evt)
{
    current_event_desc = evt;
    return noErr;
}

/* The handler keeps the event (and its reply) to finish later with
 * AEResumeTheCurrentEvent: nothing is disposed of or answered yet. */
int16_t tb_AESuspendTheCurrentEvent(gaddr evt)
{
    suspending = evt ? desc_handle(evt) : 0;
    return noErr;
}

/* kAEUseStandardDispatch (-1) dispatches the event as usual, kAENoDispatch
 * (0) takes it as handled, and anything else is an event handler to call;
 * then the reply goes back and both are disposed of, as for any event. */
int16_t tb_AEResumeTheCurrentEvent(gaddr evt, gaddr reply, gaddr dispatcher, int32_t refcon)
{
    suspended_ae s = { 0 };
    for (int i = 0; i < nsuspended; i++)
        if (suspended[i].data == desc_handle(evt)) {
            s = suspended[i];
            suspended[i] = suspended[--nsuspended];
            break;
        }
    int16_t result = noErr;
    suspending = 0;
    if (dispatcher == 0xFFFFFFFF)
        result = dispatch(evt, reply);
    else if (dispatcher) {
        gaddr saved = current_event_desc;
        current_event_desc = evt;
        result = call_handler(dispatcher, evt, reply, refcon);
        current_event_desc = saved;
    }
    if (suspending && suspending == desc_handle(evt) && nsuspended < 16) { /* suspended again */
        suspended[nsuspended++] = (suspended_ae){ suspending, s.reply, s.ctx };
        suspending = 0;
        return noErr;
    }
    suspending = 0;
    finish(evt, reply, result, s.reply, s.ctx);
    return noErr;
}

/* Whether the handler of the current event may talk to the user: not if
 * the sender said never; otherwise as the interaction level allows for
 * where the event came from (kAEInteractWithLocal: anything on this Mac). */
int16_t tb_AEInteractWithUser(int32_t timeout, gaddr nm_req, gaddr idle_proc)
{
    gaddr evt = current_event_desc;
    if (!evt || !desc_handle(evt))
        return noErr;
    uint32_t inte = 0, source = kAESameProcess;
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, T("inte"), true);
    if (off)
        inte = rd8(rd32(h) + off + 12) & 0x30;
    off = find_entry(h, T("esrc"), true);
    if (off)
        source = rd16(rd32(h) + off + 12);
    if (inte == kAENeverInteract)
        return errAENoUserInteraction;
    if (source <= kAESameProcess || inte == kAEAlwaysInteract)
        return noErr;
    if (interaction == kAEInteractWithSelf || (source == kAERemoteProcess && interaction != kAEInteractWithAll))
        return errAENoUserInteraction;
    return noErr;
}

int16_t tb_AESetInteractionAllowed(uint8_t level)
{
    interaction = level;
    return noErr;
}

int16_t tb_AEGetInteractionAllowed(gaddr return_level)
{
    wr8(return_level, interaction);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Building lists, records and events */

int16_t tb_AECreateList(gaddr prefix, int32_t prefix_size, int8_t is_record, gaddr list_out)
{
    gaddr h = new_container(is_record != 0);
    set_desc(list_out, is_record ? T("reco") : T("list"), h);
    return h ? noErr : memFullErr;
}

/* index 0 (or one past the end) appends; otherwise the item is replaced. */
static int16_t put_nth(gaddr list, int32_t index, uint32_t type, gaddr data, uint32_t size)
{
    gaddr h = desc_handle(list);
    if (!h || !rd32(h))
        return errAENotAEDesc;
    if (shape(h) == PLAIN)
        return errAEWrongDataType;
    uint32_t n;
    first_entry(h, &n, false);
    if (index < 0 || (uint32_t)index > n + 1)
        return errAEBadListItem;
    if (index == 0 || (uint32_t)index == n + 1)
        return append_entry(h, false, 0, type, data, size, NULL) ? noErr : memFullErr;
    uint32_t off = nth_entry(h, index);
    uint32_t key = rd32(rd32(h) + off);
    remove_entry(h, off, false);
    return insert_entry(h, off, false, key, type, data, size, NULL) ? noErr : memFullErr;
}

int16_t tb_AEPutPtr(gaddr list, int32_t index, int32_t type, gaddr data, int32_t size)
{
    return put_nth(list, index, (uint32_t)type, data, (uint32_t)size);
}

int16_t tb_AEPutDesc(gaddr list, int32_t index, gaddr desc)
{
    gaddr dh = desc_handle(desc);
    int32_t n = dh ? tb_GetHandleSize(dh) : 0;
    return put_nth(list, index, desc_type(desc), dh ? rd32(dh) : 0, (uint32_t)n);
}

int16_t tb_AEDeleteItem(gaddr list, int32_t index)
{
    gaddr h = desc_handle(list);
    uint32_t off = nth_entry(h, index);
    if (!off)
        return errAEBadListItem;
    remove_entry(h, off, false);
    return noErr;
}

int16_t tb_AEDeleteParam(gaddr record, int32_t keyword)
{
    gaddr h = desc_handle(record);
    uint32_t off = find_entry(h, (uint32_t)keyword, false);
    if (!off)
        return errAEDescNotFound;
    remove_entry(h, off, false);
    return noErr;
}

static int16_t size_of(gaddr h, uint32_t off, gaddr type_out, gaddr size_out)
{
    if (!off)
        return errAEDescNotFound;
    if (type_out)
        wr32(type_out, rd32(rd32(h) + off + 4));
    if (size_out)
        wr32(size_out, rd32(rd32(h) + off + 8));
    return noErr;
}

int16_t tb_AESizeOfNthItem(gaddr list, int32_t index, gaddr type_out, gaddr size_out)
{
    gaddr h = desc_handle(list);
    uint32_t off = nth_entry(h, index);
    return off ? size_of(h, off, type_out, size_out) : errAEBadListItem;
}

int16_t tb_AESizeOfParam(gaddr record, int32_t keyword, gaddr type_out, gaddr size_out)
{
    gaddr h = desc_handle(record);
    return size_of(h, find_entry(h, (uint32_t)keyword, false), type_out, size_out);
}

int16_t tb_AESizeOfAttribute(gaddr evt, int32_t keyword, gaddr type_out, gaddr size_out)
{
    gaddr h = desc_handle(evt);
    return size_of(h, find_entry(h, (uint32_t)keyword, true), type_out, size_out);
}

int16_t tb_AEPutAttributePtr(gaddr evt, int32_t keyword, int32_t type, gaddr data, int32_t size)
{
    if (desc_type(evt) != T("aevt"))
        return errAENotAEDesc;
    return put_keyed(evt, true, (uint32_t)keyword, (uint32_t)type, data, (uint32_t)size, NULL);
}

int16_t tb_AEPutAttributeDesc(gaddr evt, int32_t keyword, gaddr desc)
{
    gaddr dh = desc_handle(desc);
    int32_t n = dh ? tb_GetHandleSize(dh) : 0;
    return tb_AEPutAttributePtr(evt, keyword, (int32_t)desc_type(desc), dh ? rd32(dh) : 0, n);
}

static int16_t next_return_id = 1;

int16_t tb_AECreateAppleEvent(int32_t cls, int32_t id, gaddr target, int16_t return_id, int32_t transaction,
                              gaddr evt)
{
    gaddr h = new_container(true);
    if (!h)
        return memFullErr;
    set_desc(evt, T("aevt"), h);
    if (return_id == -1) /* kAutoGenerateReturnID */
        return_id = next_return_id++ & 0x7FFF;
    uint32_t c = __builtin_bswap32((uint32_t)cls), i = __builtin_bswap32((uint32_t)id);
    uint16_t rid = __builtin_bswap16((uint16_t)return_id);
    uint32_t tid = __builtin_bswap32((uint32_t)transaction);
    append_entry(h, true, T("evcl"), T("type"), 0, 4, &c);
    append_entry(h, true, T("evid"), T("type"), 0, 4, &i);
    append_entry(h, true, T("rtid"), T("shor"), 0, 2, &rid);
    append_entry(h, true, T("tran"), T("long"), 0, 4, &tid);
    if (target && desc_handle(target))
        tb_AEPutAttributeDesc(evt, (int32_t)T("addr"), target);
    return noErr;
}

/* Arrays (AEArrayType): kAEDataArray and kAEPackedArray hold items of one
 * type and size; kAEHandleArray handles; kAEDescArray descriptors;
 * kAEKeyDescArray keyword and descriptor pairs (for records). */
enum { kAEDataArray, kAEPackedArray, kAEHandleArray, kAEDescArray, kAEKeyDescArray };

int16_t tb_AEPutArray(gaddr list, uint8_t type, gaddr data, int32_t item_type, int32_t item_size, int32_t count)
{
    gaddr h = desc_handle(list);
    if (!h || !rd32(h))
        return errAENotAEDesc;
    if (shape(h) == PLAIN || (type == kAEKeyDescArray) != (shape(h) == RECORD))
        return errAEWrongDataType;
    for (int32_t i = 0; i < count; i++) {
        int16_t err;
        switch (type) {
        case kAEDataArray:
        case kAEPackedArray:
            err = put_nth(list, 0, (uint32_t)item_type, data + (uint32_t)(i * item_size), (uint32_t)item_size);
            break;
        case kAEHandleArray: {
            gaddr ih = rd32(data + 4 * (uint32_t)i);
            err = put_nth(list, 0, (uint32_t)item_type, ih ? rd32(ih) : 0, ih ? (uint32_t)tb_GetHandleSize(ih) : 0);
            break;
        }
        case kAEDescArray:
            err = tb_AEPutDesc(list, 0, data + 8 * (uint32_t)i);
            break;
        case kAEKeyDescArray:
            err = tb_AEPutParamDesc(list, (int32_t)rd32(data + 12 * (uint32_t)i), data + 12 * (uint32_t)i + 4);
            break;
        default:
            return paramErr;
        }
        if (err)
            return err;
    }
    return noErr;
}

int16_t tb_AEGetArray(gaddr list, uint8_t array_type, gaddr array_ptr, int32_t max_size, gaddr item_type,
                      gaddr item_size, gaddr item_count)
{
    gaddr h = desc_handle(list);
    if (!h || !rd32(h))
        return errAENotAEDesc;
    if (shape(h) == PLAIN || (array_type == kAEKeyDescArray) != (shape(h) == RECORD))
        return errAEWrongDataType;
    uint32_t n, got = 0, at = 0;
    first_entry(h, &n, false);
    uint32_t want = item_type ? rd32(item_type) : T("****");
    uint32_t size = item_size ? rd32(item_size) : 0;
    for (uint32_t i = 1; i <= n; i++) {
        uint32_t off = nth_entry(h, (int32_t)i);
        gaddr p = rd32(h);
        uint32_t len = rd32(p + off + 8);
        if (array_type == kAEDataArray || array_type == kAEPackedArray) {
            /* The first item's type and size unless the caller named them. */
            if (want == T("****"))
                want = rd32(p + off + 4);
            if (!size)
                size = array_type == kAEDataArray ? pad(len) : len;
            if (at + size > (uint32_t)max_size)
                break;
            gaddr tsize = tb_NewPtr(4, false, true);
            int16_t err = entry_to_ptr(h, off, want, 0, array_ptr + at, (int32_t)size, tsize);
            tb_DisposePtr(tsize);
            if (err)
                return err;
            at += size;
        } else if (array_type == kAEHandleArray) {
            if (at + 4 > (uint32_t)max_size)
                break;
            gaddr d = tb_NewPtr(AEDesc_SIZEOF, false, true);
            int16_t err = entry_to_desc(h, off, want, d);
            if (!err)
                wr32(array_ptr + at, desc_handle(d));
            tb_DisposePtr(d);
            if (err)
                return err;
            at += 4;
        } else if (array_type == kAEDescArray || array_type == kAEKeyDescArray) {
            uint32_t step = array_type == kAEDescArray ? 8 : 12;
            if (at + step > (uint32_t)max_size)
                break;
            gaddr d = array_ptr + at + (step - 8);
            if (step == 12)
                wr32(array_ptr + at, rd32(p + off));
            int16_t err = entry_to_desc(h, off, T("****"), d);
            if (err)
                return err;
            at += step;
        } else
            return paramErr;
        got++;
    }
    if (item_type)
        wr32(item_type, want);
    if (item_size)
        wr32(item_size, size);
    if (item_count)
        wr32(item_count, got);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Sending */

extern uint32_t g_app_creator;

/* Whether an address is this process: none, kCurrentProcess or our serial
 * number, or our signature. */
static bool to_self(gaddr evt)
{
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, T("addr"), true);
    if (!off)
        return true;
    gaddr p = rd32(h);
    uint32_t type = rd32(p + off + 4);
    if (type == T("psn ")) /* other runs are {1, process ID} */
        return process_is_us(rd32(p + off + 12), rd32(p + off + 16));
    if (type == T("sign"))
        return rd32(p + off + 12) == g_app_creator;
    if (type == T("kpid"))
        return rd32(p + off + 12) == (uint32_t)getpid();
    return false;
}

/* ---- The Finder ----
 * The Finder is only a name in the Process Manager's list, so the events
 * applications send it to open things (Open Documents, and the Finder's own
 * Open Selection from file browsers such as Greg's Browser) are carried out
 * here: applications are launched, documents opened with their creator's
 * application. */

static bool to_finder(gaddr evt)
{
    if (g_is_finder) /* the run is the Finder: its events are its own */
        return false;
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, T("addr"), true);
    if (!off)
        return false;
    gaddr p = rd32(h) + off;
    if (rd32(p + 4) == T("psn ")) /* the serial number the Process Manager lists it under */
        return process_is_finder(rd32(p + 12), rd32(p + 16));
    return rd32(p + 4) == T("sign") && rd32(p + 12) == T("MACS");
}

/* Whether a run of the Finder (signature 'MACS') takes Apple events. */
static bool finder_listening(void)
{
    machine_ae_process procs[64];
    int n = machine_ae_processes(procs, 64);
    for (int i = 0; i < n; i++)
        if (procs[i].signature == T("MACS") && procs[i].pid != getpid() &&
            !process_other_run_quit_by_us(procs[i].pid))
            return true;
    return false;
}

/* Open one item as the Finder would. */
static int16_t finder_open(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return -43; /* fnfErr */
    if (S_ISDIR(st.st_mode))
        return noErr; /* a folder: there is no Finder window to open */
    char spec[400], name[64];
    if (dtp_of_file(path, spec, sizeof spec, name, sizeof name)) /* a desktop printer: its queue */
        return printmonitor_open_desktop(spec, name) ? noErr : -600;
    uint32_t type = fm_type_of_path(path);
    if (type == T("APPL") || type == T("APPC") || type == T("APPD") || type == T("appe"))
        return process_launch(path, NULL, 0) ? noErr : -600;
    char app[1024];
    const char *docs[1] = { path };
    if (!fm_app_for_document(path, app, sizeof app)) {
        /* Easy Open's: an application there is, opening the document
         * translated (the user choosing when there are several). */
        char converted[1024];
        int16_t err = xlat_open_without_app(path, app, sizeof app, converted, sizeof converted);
        if (err == -128 /* userCanceledErr */)
            return noErr;
        if (err)
            return -35; /* the Finder's "application not found" */
        docs[0] = converted;
        return process_launch(app, docs, 1) ? noErr : -600;
    }
    return process_launch(app, docs, 1) ? noErr : -600;
}

int16_t finder_suite_event(gaddr evt, gaddr reply, int16_t (*open_one)(const char *path)); /* finder_suite.c */

/* The Finder's events when no run of the Finder takes them: Quit, Open
 * (its own paths, or the suite's specifiers) and the Finder's suite on
 * the guest's files (finder_suite.c); the reply, when one is wanted. */
static int16_t finder_event(gaddr evt, gaddr reply)
{
    uint32_t cls = attr_long(evt, T("evcl")), id = attr_long(evt, T("evid"));
    if (reply)
        make_reply(evt, reply, true);
    /* Quit: the Finder leaves the Process Manager's list, as a System 7
     * Finder quits (installers wait for it to go). */
    if (cls == T("aevt") && id == T("quit")) {
        process_finder_quit();
        return noErr;
    }
    bool open = (cls == T("aevt") && id == T("odoc")) || (cls == T("FNDR") && id == T("sope"));
    if (!open)
        return cls == T("aevt") && id == T("oapp") ? noErr : finder_suite_event(evt, reply, finder_open);
    gaddr h = desc_handle(evt);
    /* Open Selection names the items in 'fsel' (its direct object is their
     * folder); Open Documents in the direct object. */
    uint32_t off = cls == T("FNDR") ? find_entry(h, T("fsel"), false) : 0;
    if (!off)
        off = find_entry(h, T("----"), false);
    if (!off)
        return errAEDescNotFound;
    char **paths = NULL;
    int n = item_paths(h, off, &paths, 0);
    if (!n && cls == T("aevt")) /* the suite's specifiers: items of folders, by name */
        return finder_suite_event(evt, reply, finder_open);
    int16_t err = noErr;
    for (int i = 0; i < n; i++) {
        int16_t e = finder_open(paths[i]);
        if (e && !err)
            err = e;
        bb_free(paths[i]);
    }
    bb_free(paths);
    return err;
}

static int16_t send_to_self(gaddr evt, gaddr reply, int32_t send_mode)
{
    int mode = send_mode & 3;
    gaddr r = mm_scratch_ptr(AEDesc_SIZEOF, true);
    make_reply(evt, r, mode != kAENoReply);
    uint16_t source = kAEDirectCall;
    put_keyed(evt, true, T("esrc"), T("shor"), 0, 2, &(uint16_t){ __builtin_bswap16(source) });
    uint32_t cls = attr_long(evt, T("evcl")), id = attr_long(evt, T("evid"));
    int16_t result;
    if (!find_handler_in(0, cls, id) && !find_handler_in(1, cls, id) && !aem_special_handler(T("phac"))) {
        /* no handler of the program's: a scripting addition's, or none */
        result = addition_fallback(evt, r, cls, id);
        if (result == errAEEventNotHandled) {
            tb_AEDisposeDesc(r);
            tb_DisposePtr(r);
            return errAEEventNotHandled;
        }
    } else {
        result = dispatch(evt, r);
    }
    note_error(r, result);
    if (mode == kAEWaitReply && reply)
        gmemcpy(reply, r, AEDesc_SIZEOF);
    else if (mode == kAEQueueReply && desc_handle(r)) {
        /* The reply comes back later as an Answer event. */
        uint32_t len;
        uint8_t *data = flatten_data(desc_handle(r), &len);
        aem_queue_flat(data, len, NULL, NULL);
        bb_free(data);
        tb_AEDisposeDesc(r);
    } else
        tb_AEDisposeDesc(r);
    tb_DisposePtr(r);
    return result;
}

/* Whether an event to this program is dispatched straight to its handler:
 * addressed to kCurrentProcess (or not at all), as Inside Macintosh:
 * Interapplication Communication's "Addressing an Apple Event for Direct
 * Dispatching" has it.  By its own serial number or signature it goes
 * through the event queue, as from another process. */
static bool direct_dispatch(gaddr evt)
{
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, T("addr"), true);
    if (!off)
        return true;
    gaddr p = rd32(h) + off;
    return rd32(p + 4) == T("psn ") && rd32(p + 12) == 0 && rd32(p + 16) == 2; /* kCurrentProcess */
}

/* An event this program sends itself through its queue (no reply wanted):
 * handled when it next takes a high-level event, after the code that sent
 * it has gone on (Fractal Designer's window destructor sends itself its
 * update-the-menus event; run at once, the handler found the window half
 * destroyed). */
static int16_t queue_to_self(gaddr evt)
{
    put_keyed(evt, true, T("esrc"), T("shor"), 0, 2, &(uint16_t){ __builtin_bswap16(kAESameProcess) });
    uint32_t len;
    uint8_t *data = flatten_data(desc_handle(evt), &len);
    if (!data)
        return memFullErr;
    aem_queue_flat(data, len, NULL, NULL);
    bb_free(data);
    return noErr;
}

/* The answer to a Quit another run was sent, as a program that quit
 * gives it: no error, by the reply or as an Answer event later. */
static void answer_quit(gaddr evt, gaddr reply, int mode)
{
    if (mode == kAEWaitReply && reply)
        make_reply(evt, reply, true);
    else if (mode == kAEQueueReply) {
        gaddr r = tb_NewPtr(AEDesc_SIZEOF, false, true);
        make_reply(evt, r, true);
        if (desc_handle(r)) {
            uint32_t len;
            uint8_t *data = flatten_data(desc_handle(r), &len);
            aem_queue_flat(data, len, NULL, NULL);
            bb_free(data);
        }
        tb_AEDisposeDesc(r);
        tb_DisposePtr(r);
    }
}

/* The Apple Event at the head of the queue (not a raw high-level event):
 * its class, ID, return ID and transaction. */
static bool queued_apple_event(uint32_t *cls, uint32_t *id, int16_t *rtid, int32_t *tran)
{
    pthread_mutex_lock(&lock);
    bool have = qn > 0 && !queue[0].raw && queue[0].flat;
    *rtid = 0;
    *tran = 0;
    if (have) {
        *cls = queue[0].cls;
        *id = queue[0].id;
        const uint8_t *p = queue[0].flat;
        uint32_t na = queue[0].flatlen >= 12 ? rd32be(p + 4) : 0, off = 12;
        for (uint32_t i = 0; i < na && off + 12 <= queue[0].flatlen; i++) {
            uint32_t key = rd32be(p + off), n = rd32be(p + off + 8);
            if (key == T("rtid") && n >= 2)
                *rtid = (int16_t)(p[off + 12] << 8 | p[off + 13]);
            else if (key == T("tran") && n >= 4)
                *tran = (int32_t)rd32be(p + off + 12);
            off += 12 + pad(n);
        }
    }
    pthread_mutex_unlock(&lock);
    return have;
}

enum { errAEWaitCanceled = -1711, errAETimeout = -1712 };
enum { kHighLevelEvent = 23 };

/* AESend waiting for a reply from another run with the program's idle
 * procedure (given update, activate, operating-system and null events,
 * the time to sleep and the mouse region, and able to cancel the wait)
 * and filter procedure (which high-level events for this program are
 * handled meanwhile: those it accepts are dispatched at once). */
static int16_t wait_with_procs(const uint8_t *addr, uint32_t atype, uint32_t alen, const uint8_t *data, uint32_t len,
                               int32_t timeout, gaddr idle, gaddr filter, uint8_t **answer, uint32_t *answer_len)
{
    int16_t err;
    int fd = aem_remote_start(addr, atype, alen, data, len, kAEWaitReply, &err);
    if (fd < 0)
        return err;
    /* kAEDefaultTimeout (-1) about a minute; kNoTimeOut (-2) for ever. */
    int64_t left = timeout == -2 ? -1 : timeout == -1 ? 60000 : (int64_t)timeout * 1000 / 60;
    gaddr er = mm_scratch_ptr(EventRecord_SIZEOF, true), sleep = mm_scratch_ptr(4, true),
          rgn = mm_scratch_ptr(4, true), sender = mm_scratch_ptr(AEDesc_SIZEOF, true);
    int result;
    for (;;) {
        int ms = idle && rd32(sleep) ? (int)(rd32(sleep) * 1000 / 60) : 50;
        if (ms < 10)
            ms = 10;
        if (ms > 250)
            ms = 250;
        if (left >= 0 && ms > left)
            ms = (int)left;
        if ((result = aem_remote_await(fd, ms, answer, answer_len, &err)) != 0)
            break;
        if (left >= 0 && (left -= ms) <= 0) {
            close(fd);
            err = errAETimeout;
            break;
        }
        uint32_t cls, id;
        int16_t rtid;
        int32_t tran;
        if (filter && queued_apple_event(&cls, &id, &rtid, &tran)) {
            gmemset(er, 0, EventRecord_SIZEOF);
            wr16(er, kHighLevelEvent);
            wr32(er + 2, cls);
            wr32(er + 10, id);
            set_desc(sender, T("null"), 0);
            /* pascal Boolean (EventRecord *, long returnID, long transactionID, const AEAddressDesc *) */
            uint32_t args[4] = { er, (uint32_t)(int32_t)rtid, (uint32_t)tran, sender };
            if (aem_call_proc(filter, 0x00003FD0, args, 4) & 0xFF) {
                uint32_t c2, i2;
                if (aem_next_event(&c2, &i2, NULL, true))
                    tb_AEProcessAppleEvent(er);
            }
        }
        if (idle) {
            if (!tb_GetNextEvent(0x0040 | 0x0100 | (int16_t)0x8000, er)) { /* update, activate, os */
                gmemset(er, 0, EventRecord_SIZEOF); /* a null event */
                wr32(er + 6, rd32(LM_Ticks));
            }
            /* pascal Boolean (EventRecord *, long *sleepTime, RgnHandle *mouseRgn) */
            uint32_t args[3] = { er, sleep, rgn };
            if (aem_call_proc(idle, 0x00000FD0, args, 3) & 0xFF) {
                close(fd);
                err = errAEWaitCanceled;
                break;
            }
        }
    }
    tb_DisposePtr(er);
    tb_DisposePtr(sleep);
    tb_DisposePtr(rgn);
    tb_DisposePtr(sender);
    return err;
}

int16_t tb_AESend(gaddr evt, gaddr reply, int32_t send_mode, int16_t priority, int32_t timeout, gaddr idle,
                  gaddr filter)
{
    if (reply)
        set_desc(reply, T("null"), 0);
    if (desc_type(evt) != T("aevt") || shape(desc_handle(evt)) != RECORD)
        return errAENotAEDesc;
    /* A program's own events go to the runs recording them too. */
    if (to_self(evt))
        as_record_sent(evt, send_mode);
    /* Sent for a recording process only: nothing records here, and it is
     * never executed.  PowerPlant's windows send Close this way and then
     * delete themselves; executing it deleted them twice. */
    if (send_mode & kAEDontExecute)
        return noErr;
    /* The Finder: a run of Apple's Finder takes its events (open, print,
     * reveal and the rest of its suite), or Blue Box carries them out. */
    /* Quit to another run (an installer making way quits every process
     * it lists) never reaches it: the runs are the user's programs, and
     * only this program's own (those it launched) are its to end.  The
     * run leaves this program's list as if it had quit, and the sender is
     * answered as it would be (aem_remote_quit); a run of the Finder goes
     * as the Finder's stand-in does. */
    bool quit = attr_long(evt, T("evcl")) == T("aevt") && attr_long(evt, T("evid")) == T("quit");
    /* To the system process ({0, kSystemProcess}), as PostHighLevelEvent's
     * below: Mac OS 8's Finder sends its Quit All Applications so at Shut
     * Down and Restart. */
    {
        gaddr hh = desc_handle(evt);
        uint32_t o = find_entry(hh, T("addr"), true);
        if (o && rd32(rd32(hh) + o + 4) == T("psn ") && rd32(rd32(hh) + o + 8) >= 8 &&
            rd32(rd32(hh) + o + 12) == 0 && rd32(rd32(hh) + o + 16) == 1) {
            LOGF(LOG_TRAPS, "  AESend %08X %08X to the system process\n", attr_long(evt, T("evcl")),
                 attr_long(evt, T("evid")));
            if (attr_long(evt, T("evcl")) == T("aevt") && attr_long(evt, T("evid")) == T("quia")) {
                return_id rtid = event_return_id(evt);
                if (g_is_finder)
                    quit_all_then_finder(&rtid);
                else
                    queue_quit_all_answer(rtid);
            }
            return noErr;
        }
    }
    bool finder_run = false;
    if (to_finder(evt)) {
        if (!finder_listening() || quit)
            return finder_event(evt, (send_mode & 3) == kAEWaitReply ? reply : 0);
        finder_run = true;
    }
    if (!finder_run && to_self(evt)) {
        if ((send_mode & 3) == kAENoReply && !direct_dispatch(evt))
            return queue_to_self(evt);
        return send_to_self(evt, reply, send_mode);
    }
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, T("addr"), true);
    gaddr p = rd32(h) + off;
    uint32_t atype = rd32(p + 4), alen = rd32(p + 8);
    uint8_t addr[64] = { 0 };
    gget(addr, p + 12, alen > 64 ? 64 : alen);
    if (finder_run) { /* by its signature, however it was addressed */
        atype = T("sign");
        alen = 4;
        put32(addr, T("MACS"));
    }
    int mode = send_mode & 3;
    int16_t quit_err;
    if (quit && aem_remote_quit(addr, atype, alen > 64 ? 64 : alen, &quit_err)) {
        if (quit_err == noErr)
            answer_quit(evt, reply, mode);
        return quit_err;
    }
    uint8_t repq = mode != kAENoReply, inte = (uint8_t)(send_mode & 0x30);
    put_keyed(evt, true, T("repq"), T("bool"), 0, 1, &repq);
    put_keyed(evt, true, T("inte"), T("byte"), 0, 1, &inte);
    uint32_t len;
    uint8_t *data = flatten_data(h, &len);
    uint8_t *answer = NULL;
    uint32_t answer_len = 0;
    int16_t err = mode == kAEWaitReply && (idle || filter)
                      ? wait_with_procs(addr, atype, alen > 64 ? 64 : alen, data, len, timeout, idle, filter, &answer,
                                        &answer_len)
                      : aem_remote_send(addr, atype, alen > 64 ? 64 : alen, data, len, mode, timeout, &answer,
                                        &answer_len);
    bb_free(data);
    if (answer && mode == kAEWaitReply && reply) {
        gaddr rh = unflatten_data(answer, answer_len);
        set_desc(reply, T("aevt"), rh);
    }
    bb_host_free(answer);
    return err;
}

int16_t tb_AEResetTimer(gaddr evt) { return noErr; }

/* An event a script our AppleScript runs sends (tell application), waiting
 * for the reply: to the program itself, or to another Blue Box run by its
 * signature, and nowhere else.  Unlike AESend, it never goes to the host
 * (the Finder's stand-in here opens things on it) whatever AESend comes
 * to do: a script must not reach the host's applications. */
int16_t aem_script_send(gaddr evt, gaddr reply)
{
    if (reply)
        set_desc(reply, T("null"), 0);
    if (desc_type(evt) != T("aevt") || shape(desc_handle(evt)) != RECORD)
        return errAENotAEDesc;
    /* the Finder: a run of it, by its signature, or Blue Box's stand-in */
    if (to_finder(evt) && !finder_listening())
        return finder_event(evt, reply);
    if (to_self(evt))
        return send_to_self(evt, reply, kAEWaitReply);
    gaddr h = desc_handle(evt);
    uint32_t off = find_entry(h, T("addr"), true);
    gaddr p = rd32(h) + off;
    uint32_t atype = rd32(p + 4), alen = rd32(p + 8);
    if (!off || atype != T("sign"))
        return procNotFound;
    uint8_t addr[4] = { 0 };
    gget(addr, p + 12, alen > 4 ? 4 : alen);
    int16_t quit_err;
    if (attr_long(evt, T("evcl")) == T("aevt") && attr_long(evt, T("evid")) == T("quit") &&
        aem_remote_quit(addr, atype, 4, &quit_err)) { /* as AESend's */
        if (quit_err == noErr)
            answer_quit(evt, reply, kAEWaitReply);
        return quit_err;
    }
    uint8_t repq = 1, inte = (uint8_t)kAENeverInteract;
    put_keyed(evt, true, T("repq"), T("bool"), 0, 1, &repq);
    put_keyed(evt, true, T("inte"), T("byte"), 0, 1, &inte);
    uint32_t len;
    uint8_t *data = flatten_data(h, &len);
    uint8_t *answer = NULL;
    uint32_t answer_len = 0;
    int16_t err = aem_remote_send(addr, atype, 4, data, len, kAEWaitReply, -1, &answer, &answer_len);
    bb_free(data);
    if (answer && reply)
        set_desc(reply, T("aevt"), unflatten_data(answer, answer_len));
    bb_host_free(answer);
    return err;
}

void aem_reset_handlers(void)
{
    for (int s = 0; s < 2; s++)
        nhandlers[s] = ncoercions[s] = nspecials[s] = 0;
    interaction = kAEInteractWithLocal;
    current_event_desc = 0;
    osl_reset();
}

/* ---------------------------------------------------------------------- */
/* Flattening, for other processes */

/* Data at p (len bytes) flattened onto buf at *n.  Lists and records
 * recurse; FSSpecs and aliases become host paths. */
static void flatten_into(gaddr p, uint32_t len, uint8_t **buf, uint32_t *n, uint32_t *cap)
{
    uint32_t tag = len >= 8 ? rd32(p) : 0;
    if ((tag == LIST_TAG || (tag == RECO_TAG && len >= 12))) {
        uint32_t head = tag == LIST_TAG ? 8 : 12;
        uint32_t count = tag == LIST_TAG ? rd32(p + 4) : rd32(p + 4) + rd32(p + 8);
        grow(buf, cap, *n + head);
        gget(*buf + *n, p, head);
        *n += head;
        uint32_t off = head;
        for (uint32_t i = 0; i < count && off + 12 <= len; i++) {
            uint32_t key = rd32(p + off), type = rd32(p + off + 4), elen = rd32(p + off + 8);
            gaddr data = p + off + 12;
            uint32_t at = *n;
            grow(buf, cap, at + 12);
            *n += 12;
            char host[1024];
            bool path = false;
            if (type == T("fss ") && elen >= 70)
                path = fm_host_path((int16_t)rd16(data), (int32_t)rd32(data + 2), data + 6, true, host, sizeof host);
            else if (type == T("alis"))
                path = alias_host_of_record(data, elen, host, sizeof host);
            if (path) {
                /* 'bbfp': the original type, then the path. */
                uint32_t plen = (uint32_t)strlen(host);
                grow(buf, cap, *n + 4 + plen + 1);
                put32(*buf + *n, type);
                memcpy(*buf + *n + 4, host, plen);
                *n += 4 + plen;
                type = T("bbfp");
            } else
                flatten_into(data, elen, buf, n, cap);
            uint32_t flen = *n - at - 12;
            put32(*buf + at, key);
            put32(*buf + at + 4, type);
            put32(*buf + at + 8, flen);
            if (flen & 1) {
                grow(buf, cap, *n + 1);
                (*buf)[(*n)++] = 0;
            }
            off += 12 + pad(elen);
        }
        return;
    }
    grow(buf, cap, *n + len);
    gget(*buf + *n, p, len);
    *n += len;
}

static uint8_t *flatten_data(gaddr h, uint32_t *len_out)
{
    uint8_t *buf = NULL;
    uint32_t n = 0, cap = 0;
    int8_t state = tb_HGetState(h);
    tb_HLock(h); /* aliases resolve with memory allocated */
    flatten_into(rd32(h), (uint32_t)tb_GetHandleSize(h), &buf, &n, &cap);
    tb_HSetState(h, state);
    *len_out = n;
    return buf;
}

uint8_t *aem_flatten(gaddr desc, uint32_t *len_out)
{
    gaddr h = desc_handle(desc);
    *len_out = 0;
    return h && rd32(h) ? flatten_data(h, len_out) : NULL;
}

/* The other way: into a new handle, with host paths made FSSpecs (or
 * aliases) of ours again. */
static void unflatten_into(gaddr h, const uint8_t *p, uint32_t len)
{
    uint32_t tag = len >= 8 ? rd32be(p) : 0;
    int32_t base = tb_GetHandleSize(h);
    if (tag == LIST_TAG || (tag == RECO_TAG && len >= 12)) {
        uint32_t head = tag == LIST_TAG ? 8 : 12;
        uint32_t count = tag == LIST_TAG ? rd32be(p + 4) : rd32be(p + 4) + rd32be(p + 8);
        tb_SetHandleSize(h, base + (int32_t)head);
        gput(rd32(h) + (uint32_t)base, p, head);
        uint32_t off = head;
        for (uint32_t i = 0; i < count && off + 12 <= len; i++) {
            uint32_t key = rd32be(p + off), type = rd32be(p + off + 4), elen = rd32be(p + off + 8);
            const uint8_t *data = p + off + 12;
            if (off + 12 + elen > len)
                break;
            int32_t at = tb_GetHandleSize(h);
            tb_SetHandleSize(h, at + 12);
            if (type == T("bbfp") && elen >= 4) {
                char path[1024];
                uint32_t plen = elen - 4 < sizeof path - 1 ? elen - 4 : (uint32_t)sizeof path - 1;
                memcpy(path, data + 4, plen);
                path[plen] = 0;
                type = rd32be(data);
                fm_grant(path, false); /* documents named by the user or another program */
                gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
                fm_spec_for_path(path, spec);
                gaddr ah = tb_NewPtr(4, false, true);
                if (type == T("alis") && alias_new_for_host(path, ah) == noErr) {
                    gaddr alias = rd32(ah);
                    int32_t an = tb_GetHandleSize(alias);
                    int32_t end = tb_GetHandleSize(h);
                    tb_SetHandleSize(h, end + an);
                    gmemcpy(rd32(h) + (uint32_t)end, rd32(alias), (uint32_t)an);
                    tb_DisposeHandle(alias);
                } else {
                    type = T("fss ");
                    int32_t end = tb_GetHandleSize(h);
                    tb_SetHandleSize(h, end + FSSpec_SIZEOF);
                    gmemcpy(rd32(h) + (uint32_t)end, spec, FSSpec_SIZEOF);
                }
                tb_DisposePtr(ah);
                tb_DisposePtr(spec);
            } else
                unflatten_into(h, data, elen);
            uint32_t ulen = (uint32_t)(tb_GetHandleSize(h) - at - 12);
            gaddr q = rd32(h) + (uint32_t)at;
            wr32(q, key);
            wr32(q + 4, type);
            wr32(q + 8, ulen);
            if (ulen & 1) {
                int32_t end = tb_GetHandleSize(h);
                tb_SetHandleSize(h, end + 1);
                wr8(rd32(h) + (uint32_t)end, 0);
            }
            off += 12 + pad(elen);
        }
        return;
    }
    tb_SetHandleSize(h, base + (int32_t)len);
    if (len)
        gput(rd32(h) + (uint32_t)base, p, len);
}

static gaddr unflatten_data(const uint8_t *data, uint32_t len)
{
    gaddr h = tb_NewHandle(0, false, false);
    if (h)
        unflatten_into(h, data, len);
    return h;
}

/* ---------------------------------------------------------------------- */
/* Raw high-level events.  Early System 7 apps (TeachText) accept the
 * message themselves and walk the Apple Event's wire format:
 *   'aevt' 0x00010001
 *   attributes: keyword(4) type(4) size(4) data, ...   ';;;;'
 *   parameters: keyword(4) type(4) size(4) data, ...
 * A list's data is count(4), 0(4), then items: type(4) size(4) data
 * (a record's items with their keywords first).  Documents travel as
 * aliases. */

static void wire_entry(uint8_t **buf, uint32_t *n, uint32_t *cap, bool keyed, uint32_t key, uint32_t type, gaddr data,
                       uint32_t len);

static void wire_value(uint8_t **buf, uint32_t *n, uint32_t *cap, gaddr p, uint32_t len)
{
    uint32_t tag = len >= 8 ? rd32(p) : 0;
    if (tag == LIST_TAG || (tag == RECO_TAG && len >= 12)) {
        bool rec = tag == RECO_TAG;
        uint32_t count = rec ? rd32(p + 8) : rd32(p + 4), off = rec ? 12 : 8;
        if (rec) /* a record's attributes are left out */
            for (uint32_t i = 0; i < rd32(p + 4); i++)
                off += 12 + pad(rd32(p + off + 8));
        grow(buf, cap, *n + 8);
        put32(*buf + *n, count);
        put32(*buf + *n + 4, 0);
        *n += 8;
        for (uint32_t i = 0; i < count; i++) {
            wire_entry(buf, n, cap, rec, rd32(p + off), rd32(p + off + 4), p + off + 12, rd32(p + off + 8));
            off += 12 + pad(rd32(p + off + 8));
        }
        return;
    }
    grow(buf, cap, *n + len);
    gget(*buf + *n, p, len);
    *n += len;
}

static void wire_entry(uint8_t **buf, uint32_t *n, uint32_t *cap, bool keyed, uint32_t key, uint32_t type, gaddr data,
                       uint32_t len)
{
    uint32_t at = *n, head = keyed ? 12 : 8;
    grow(buf, cap, at + head);
    *n += head;
    char host[1024];
    gaddr ah = 0;
    if (type == T("fss ") && len >= 70 &&
        fm_host_path((int16_t)rd16(data), (int32_t)rd32(data + 2), data + 6, true, host, sizeof host)) {
        ah = tb_NewPtr(4, false, true);
        if (alias_new_for_host(host, ah) == noErr) {
            gaddr alias = rd32(ah);
            uint32_t size = (uint32_t)tb_GetHandleSize(alias);
            grow(buf, cap, *n + size);
            gget(*buf + *n, rd32(alias), size);
            *n += size;
            type = T("alis");
            tb_DisposeHandle(alias);
        } else
            wire_value(buf, n, cap, data, len);
        tb_DisposePtr(ah);
    } else
        wire_value(buf, n, cap, data, len);
    if (keyed)
        put32(*buf + at, key);
    put32(*buf + at + head - 8, type);
    put32(*buf + at + head - 4, *n - at - head);
}

static uint8_t *wire_event(gaddr evt, uint32_t *len_out)
{
    uint8_t *buf = NULL;
    uint32_t n = 0, cap = 0;
    grow(&buf, &cap, 8);
    put32(buf, T("aevt"));
    put32(buf + 4, 0x00010001);
    n = 8;
    gaddr h = desc_handle(evt);
    tb_HLock(h); /* aliases are made as we go */
    for (int attrs = 1; attrs >= 0; attrs--) {
        uint32_t count, off = first_entry(h, &count, attrs);
        gaddr p = rd32(h);
        for (uint32_t i = 0; i < count; i++) {
            wire_entry(&buf, &n, &cap, true, rd32(p + off), rd32(p + off + 4), p + off + 12, rd32(p + off + 8));
            off += 12 + pad(rd32(p + off + 8));
        }
        if (attrs) {
            grow(&buf, &cap, n + 4);
            memcpy(buf + n, ";;;;", 4);
            n += 4;
        }
    }
    tb_HUnlock(h);
    *len_out = n;
    return buf;
}

/* The event AcceptHighLevelEvent takes: the one WaitNextEvent returned
 * last (-1), or the queued one a GetSpecificHighLevelEvent filter is
 * looking at (its index). */
static int examining = -1;
static bool examined_gone; /* the filter accepted all of it */

static pending_ae *accepting(void)
{
    if (examining >= 0)
        return examining < qn ? &queue[examining] : NULL;
    return current.flat ? &current : NULL;
}

/* An event's message: a raw event's own bytes, or an Apple Event in its
 * wire format.  *owned when the caller frees it. */
static uint8_t *event_message(const pending_ae *e, uint32_t *len, bool *owned)
{
    *owned = !e->raw;
    if (e->raw) {
        *len = e->flatlen;
        return e->flat;
    }
    gaddr evt = mm_scratch_ptr(AEDesc_SIZEOF, true);
    build_event(e, evt);
    uint8_t *buf = wire_event(evt, len);
    tb_AEDisposeDesc(evt);
    tb_DisposePtr(evt);
    return buf;
}

static void our_name(uint8_t name[32])
{
    gget(name, LM_CurApName, 32);
    if (name[0] > 31)
        name[0] = 31;
}

/* The sender's TargetID: its session (Blue Box's are process IDs), and its
 * port as the Process Manager names them (GetPortNameFromProcessSerialNumber),
 * on this machine.  Apple Events from the host come from no one. */
static void put_sender(gaddr target, const pending_ae *e)
{
    gmemset(target, 0, TargetID_SIZEOF);
    if (!e->raw)
        return;
    gaddr port = target + TargetID_name_off;
    wr32(target + TargetID_sessionID_off, (uint32_t)e->sender_pid);
    gput(port + PPCPortRec_name_off, e->sender_name, 32);
    PPCPortRec_set_portKindsSelector(port, 1); /* ppcByCreatorAndType */
    wr32(port + PPCPortRec_u_port_creator_off, e->sender_sig);
    wr32(port + PPCPortRec_u_port_type_off, T("ep01"));
}

/* Take the event out of the queue once it is accepted in full: a raw
 * event, or an Apple Event a filter took (one WaitNextEvent returned stays
 * for AEProcessAppleEvent, which Blue Box does not route through here). */
static void accepted_in_full(pending_ae *p)
{
    if (p == &current) {
        if (p->raw)
            free_event(p, false);
        return;
    }
    int i = (int)(p - queue);
    free_event(p, true);
    memmove(queue + i, queue + i + 1, (size_t)(qn - i - 1) * sizeof *queue);
    memset(&queue[--qn], 0, sizeof *queue);
    examined_gone = true;
}

int16_t tb_AcceptHighLevelEvent(gaddr sender_id_return, gaddr refcon_return, gaddr msg_buf, gaddr msg_length_return)
{
    pthread_mutex_lock(&lock);
    pending_ae *p = accepting();
    pending_ae e = p ? *p : (pending_ae){ 0 };
    pthread_mutex_unlock(&lock);
    if (!p)
        return noOutstandingHLE;
    if (refcon_return)
        wr32(refcon_return, e.refcon);
    if (sender_id_return)
        put_sender(sender_id_return, &e);
    /* As much as the buffer holds; with bufferIsSmall, msgLen is what is
     * left, for another call to take. */
    bool owned;
    uint32_t len;
    uint8_t *msg = event_message(&e, &len, &owned);
    uint32_t at = e.taken < len ? e.taken : len, rest = len - at;
    uint32_t room = msg_buf && msg_length_return ? rd32(msg_length_return) : 0;
    uint32_t n = rest < room ? rest : room;
    if (n)
        gput(msg_buf, msg + at, n);
    int16_t err = n < rest ? bufferIsSmall : noErr;
    if (msg_length_return)
        wr32(msg_length_return, err ? rest - n : n);
    if (owned)
        bb_free(msg);
    pthread_mutex_lock(&lock);
    p = accepting(); /* the queue may have grown meanwhile; entries stay put */
    if (p) {
        p->accepted = true;
        p->taken = at + n;
        if (!err)
            accepted_in_full(p);
    }
    pthread_mutex_unlock(&lock);
    send_receipts();
    return err;
}

/* The filter sees each event in the queue (the one WaitNextEvent returned
 * first) as a HighLevelEventMsg and the sender's TargetID; it may accept
 * the event it is looking at. */
int8_t tb_GetSpecificHighLevelEvent(gaddr fn, gaddr data, gaddr err_return)
{
    if (err_return)
        wr16(err_return, noErr);
    pthread_mutex_lock(&lock);
    bool any = current.flat || qn > 0;
    pthread_mutex_unlock(&lock);
    if (!any) {
        if (err_return)
            wr16(err_return, noOutstandingHLE);
        return 0;
    }
    gaddr msg = mm_scratch_ptr(HighLevelEventMsg_SIZEOF, true), sender = mm_scratch_ptr(TargetID_SIZEOF, true);
    bool found = false;
    for (int i = current.flat ? -1 : 0; !found; ) {
        pthread_mutex_lock(&lock);
        bool have = i < 0 ? current.flat != NULL : i < qn;
        pending_ae e = have ? i < 0 ? current : queue[i] : (pending_ae){ 0 };
        pthread_mutex_unlock(&lock);
        if (!have)
            break;
        bool owned;
        uint32_t len;
        uint8_t *bytes = event_message(&e, &len, &owned);
        if (owned)
            bb_free(bytes);
        gmemset(msg, 0, HighLevelEventMsg_SIZEOF);
        HighLevelEventMsg_set_HighLevelEventMsgHeaderlength(msg, HighLevelEventMsg_SIZEOF);
        gaddr ev = msg + HighLevelEventMsg_theMsgEvent_off;
        wr16(ev, 23); /* kHighLevelEvent */
        wr32(ev + EventRecord_message_off, e.cls);
        wr32(ev + EventRecord_when_off, rd32(LM_Ticks));
        wr32(ev + EventRecord_where_off, e.id);
        wr16(ev + EventRecord_modifiers_off, e.receipt ? e.modifiers : 0);
        HighLevelEventMsg_set_userRefCon(msg, (int32_t)e.refcon);
        HighLevelEventMsg_set_postingOptions(msg, (int32_t)e.options);
        HighLevelEventMsg_set_msgLength(msg, (int32_t)(len - (e.taken < len ? e.taken : len)));
        put_sender(sender, &e);
        examining = i;
        examined_gone = false;
        uint32_t args[3] = { data, msg, sender };
        found = (aem_call_proc(fn, 0x00000FD0 /* pascal Boolean (ptr, ptr, ptr) */, args, 3) & 0xFF) != 0;
        examining = -1;
        if (!examined_gone || i < 0)
            i++;
    }
    tb_DisposePtr(msg);
    tb_DisposePtr(sender);
    return found;
}

/* Our serial number: kCurrentProcess or the one GetCurrentProcess gives. */
static bool psn_is_us(uint32_t hi, uint32_t lo) { return process_is_us(hi, lo); }

/* The other run an event goes to, by an address as AESend's ('sign',
 * 'kpid', 'psn '); procNotFound if none listens. */
static int16_t post_to_run(const pending_ae *e, uint32_t atype, uint32_t a0, uint32_t a1, gaddr msg_buf,
                           uint32_t msg_len)
{
    uint8_t addr[8];
    put32(addr, a0);
    put32(addr + 4, a1);
    int16_t quit_err;
    if (e->cls == T("aevt") && e->id == T("quit") &&
        aem_remote_quit(addr, atype, atype == T("psn ") ? 8 : 4, &quit_err)) /* as AESend's */
        return quit_err;
    uint8_t *msg = bb_malloc(msg_len ? msg_len : 1, BB_BYTES);
    if (msg_len)
        gget(msg, msg_buf, msg_len);
    uint32_t len;
    uint8_t *flat = raw_flatten(e, msg, msg_len, &len);
    bb_free(msg);
    uint8_t *reply = NULL;
    uint32_t reply_len = 0;
    int16_t err = aem_remote_send(addr, atype, atype == T("psn ") ? 8 : 4, flat, len, kAENoReply, 0, &reply,
                                  &reply_len);
    bb_host_free(reply);
    bb_free(flat);
    return err;
}

/* To this program itself, into its own queue (a common use), or to
 * another Blue Box run through the Apple Events' sockets, addressed by
 * serial number ({1, its process ID}), signature, session (a process ID,
 * as the sender's TargetID gives it) or a TargetID's port (by creator).
 * There are no other machines to reach. */
int16_t tb_PostHighLevelEvent(gaddr evt, gaddr receiver_id, int32_t refcon, gaddr msg_buf, int32_t msg_length,
                              int32_t post_options)
{
    if (!evt || msg_length < 0 || (msg_length && !msg_buf))
        return paramErr;
    uint32_t options = (uint32_t)post_options;
    pending_ae e = { .cls = rd32(evt + EventRecord_message_off), .id = rd32(evt + EventRecord_where_off),
                     .raw = true, .refcon = (uint32_t)refcon, .options = options, .sender_pid = getpid(),
                     .sender_sig = g_app_creator };
    our_name(e.sender_name);
    bool self = false;
    uint32_t atype = 0, a0 = 0, a1 = 0;
    int16_t missing = procNotFound;
    switch (options & receiverIDMask) {
    case receiverIDisPSN:
        a0 = rd32(receiver_id), a1 = rd32(receiver_id + 4);
        self = psn_is_us(a0, a1);
        atype = T("psn ");
        break;
    case receiverIDisSignature:
        a0 = receiver_id;
        self = a0 == g_app_creator;
        atype = T("sign");
        break;
    case receiverIDisSessionID:
        a0 = receiver_id;
        self = a0 == (uint32_t)getpid();
        atype = T("kpid");
        missing = connectionInvalid;
        break;
    case receiverIDisTargetID: {
        gaddr port = receiver_id + TargetID_name_off;
        if (PPCPortRec_portKindsSelector(port) != 1 /* ppcByCreatorAndType */)
            return procNotFound;
        a0 = rd32(port + PPCPortRec_u_port_creator_off);
        self = a0 == g_app_creator;
        atype = T("sign");
        break;
    }
    default:
        return paramErr;
    }
    /* To the system process ({0, kSystemProcess}): Quit All Applications,
     * which the Finder's Shut Down and Restart post.  The Process Manager
     * sends each application but the sender Quit: here each other run is
     * asked to quit, and once all have gone the Finder is told to quit (it
     * then shuts down); one whose user cancelled leaves the Finder going.
     * Another program (an installer or updater making way: At Ease 2.0.3
     * Updater) goes on, and is answered when all have quit: the runs are
     * the user's own programs. */
    if (atype == T("psn ") && a0 == 0 && a1 == 1) {
        if (e.cls == T("aevt") && e.id == T("quia")) {
            LOGF(LOG_TRAPS, "  PostHighLevelEvent quia to the system process, refcon %08X\n", e.refcon);
            return_id none = { T("shor"), 2, { 0 } };
            if (g_is_finder) {
                shutdown_finder_asked(e.refcon == T("rest") || e.refcon == T("shut") ? e.refcon : 0);
                quit_all_then_finder(NULL);
            }
            else
                queue_quit_all_answer(none);
        }
        return noErr;
    }
    if (!self) {
        int16_t err = post_to_run(&e, atype, a0, a1, msg_buf, (uint32_t)msg_length);
        return err == procNotFound ? missing : err;
    }
    e.self = true;
    e.flatlen = (uint32_t)msg_length;
    e.flat = bb_malloc(e.flatlen ? e.flatlen : 1, BB_BYTES); /* never NULL: an empty message is still an event */
    if (e.flatlen)
        gget(e.flat, msg_buf, e.flatlen);
    pthread_mutex_lock(&lock);
    bool full = qn >= 16;
    pthread_mutex_unlock(&lock);
    if (full) {
        bb_free(e.flat);
        return memFullErr;
    }
    enqueue(&e);
    return noErr;
}

/* The receipts owed, to their senders: as a 'jaym' 'rtrn' event with the
 * original's refCon and the result in its modifiers. */
static void send_receipts(void)
{
    if (!__atomic_load_n(&nout, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&outbox_lock);
    pending_ae owed[16];
    int n = nout;
    memcpy(owed, outbox, (size_t)n * sizeof *owed);
    nout = 0;
    pthread_mutex_unlock(&outbox_lock);
    for (int i = 0; i < n; i++) {
        pending_ae r = { .cls = T("jaym"), .id = T("rtrn"), .raw = true, .receipt = true,
                         .modifiers = owed[i].modifiers, .refcon = owed[i].refcon, .sender_pid = getpid(),
                         .sender_sig = g_app_creator };
        our_name(r.sender_name);
        if (owed[i].sender_pid == getpid()) {
            r.self = true;
            r.flat = bb_malloc(1, BB_BYTES);
            enqueue(&r);
            continue;
        }
        uint32_t len, reply_len;
        uint8_t *flat = raw_flatten(&r, NULL, 0, &len), *reply = NULL;
        machine_ae_send(owed[i].sender_pid, owed[i].sender_sig, flat, len, kAENoReply, 0, &reply, &reply_len);
        bb_host_free(reply);
        bb_free(flat);
    }
}

/* ---------------------------------------------------------------------- */
/* The Apple Event Manager's private handler tables, which applications
 * that link ObjectSupportLib call directly: a handle holding a count and
 * then entries of an 8-byte selector (class and ID) and an 8-byte handler
 * (routine and refCon). */
enum { HDLR_ENTRY = 16 };

int16_t tb__AE_hdlr_table_alloc(int32_t a, int32_t b, int32_t c, int8_t sys, gaddr tablep)
{
    gaddr h = tb_NewHandle(4, false, true);
    if (!h)
        return memFullErr;
    if (tablep)
        wr32(tablep, h);
    return noErr;
}

static int hdlr_find(gaddr table, gaddr selector)
{
    if (!table || !rd32(table) || !selector)
        return -1;
    int n = (int)rd32(rd32(table));
    for (int i = 0; i < n; i++) {
        gaddr e = rd32(table) + 4 + (uint32_t)i * HDLR_ENTRY;
        if (rd32(e) == rd32(selector) && rd32(e + 4) == rd32(selector + 4))
            return i;
    }
    return -1;
}

int16_t tb__AE_hdlr_install(gaddr table, int32_t unused, gaddr selector, gaddr hdlr)
{
    if (!table || !rd32(table) || !selector || !hdlr)
        return paramErr;
    int i = hdlr_find(table, selector);
    if (i < 0) {
        i = (int)rd32(rd32(table));
        tb_SetHandleSize(table, 4 + (i + 1) * HDLR_ENTRY);
        if (tb_GetHandleSize(table) < 4 + (i + 1) * HDLR_ENTRY)
            return memFullErr;
        wr32(rd32(table), (uint32_t)(i + 1));
    }
    gaddr e = rd32(table) + 4 + (uint32_t)i * HDLR_ENTRY;
    gmemcpy(e, selector, 8);
    gmemcpy(e + 8, hdlr, 8);
    return noErr;
}

int16_t tb__AE_hdlr_insert(gaddr table, int32_t unused, gaddr selector, gaddr hdlr)
{
    return tb__AE_hdlr_install(table, unused, selector, hdlr);
}

int16_t tb__AE_hdlr_lookup(gaddr table, int32_t unused, gaddr selector, gaddr hdlr_return)
{
    int i = hdlr_find(table, selector);
    if (i < 0)
        return errAEHandlerNotFound;
    if (hdlr_return)
        gmemcpy(hdlr_return, rd32(table) + 4 + (uint32_t)i * HDLR_ENTRY + 8, 8);
    return noErr;
}

int16_t tb__AE_hdlr_delete(gaddr table, int32_t unused, gaddr selector)
{
    int i = hdlr_find(table, selector);
    if (i < 0)
        return errAEHandlerNotFound;
    int n = (int)rd32(rd32(table));
    gaddr e = rd32(table) + 4 + (uint32_t)i * HDLR_ENTRY;
    gmemcpy(e, e + HDLR_ENTRY, (uint32_t)(n - i - 1) * HDLR_ENTRY);
    wr32(rd32(table), (uint32_t)(n - 1));
    tb_SetHandleSize(table, 4 + (n - 1) * HDLR_ENTRY);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* For the Apple event helpers (carbonrest_ae.c): what a descriptor holds
 * and its entries, one at a time. */

/* 0 for data, 1 for a list, 2 for a record or event. */
int aem_desc_shape(gaddr desc) { return shape(desc_handle(desc)); }

/* How many attributes (attr) or items, parameters or keyed items. */
uint32_t aem_entry_count(gaddr desc, bool attr)
{
    gaddr h = desc_handle(desc);
    if (shape(h) == PLAIN || (attr && shape(h) != RECORD))
        return 0;
    uint32_t n;
    first_entry(h, &n, attr);
    return n;
}

/* Entry i (from 0) as a descriptor of its own (a copy); its keyword. */
int16_t aem_entry_desc(gaddr desc, bool attr, uint32_t i, uint32_t *key, gaddr out)
{
    gaddr h = desc_handle(desc);
    uint32_t n, off = first_entry(h, &n, attr);
    if (shape(h) == PLAIN || i >= n)
        return errAEIllegalIndex;
    for (uint32_t k = 0; k < i; k++)
        off += 12 + pad(rd32(rd32(h) + off + 8));
    gaddr p = rd32(h) + off;
    if (key)
        *key = rd32(p);
    gaddr data = handle_from_guest(p + 12, rd32(p + 8));
    set_desc(out, rd32(p + 4), data);
    return data || !rd32(p + 8) ? noErr : memFullErr;
}
