/*
 * Open Transport for native programs (BlueBoxSDK_OT.h, docs/SDK.md): the
 * same implementation PowerPC and 68k programs call (opentransport.c and
 * the ot_*.c files, each call a function on a PowerPC register frame),
 * with the records copied between the host's layout and the guest's.
 *
 * Providers are opened as a 68k program's are, so the Toolbox calls their
 * notifiers as 68k code: every native notifier is reached through one
 * native of ours, whose context is the index of an entry here holding the
 * program's function, its own context pointer, and what an asynchronous
 * call left to be copied back when it completes (the cookie it names).
 */
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "ppc_bridge.h"
#include "sdk_internal.h"

extern bool ot_from_68k; /* ot_util.c: the call comes from 68k code (notifiers are 68k) */
bool ot_option_value_is_longs(uint32_t level, uint32_t name); /* ot_options.c */
uint32_t mm_call(gaddr upp, uint32_t pi, const uint32_t *args, int nargs);

/* ---------------------------------------------------------------------- */
/* Calling the implementation */

typedef void (*ot_impl)(ppc_cpu *);

static uint32_t ot_call(const char *name, const uint32_t *args, int n)
{
    ot_impl fn = cfm_export_fn(name);
    if (!fn)
        return (uint32_t)kOTNotSupportedErr;
    ppc_cpu *regs = calloc(1, sizeof *regs);
    if (!regs)
        return (uint32_t)kOTOutOfMemoryErr;
    for (int i = 0; i < n; i++)
        regs->gpr[3 + i] = args[i];
    bool was = ot_from_68k;
    ot_from_68k = true;
    fn(regs);
    ot_from_68k = was;
    uint32_t r = regs->gpr[3];
    free(regs);
    return r;
}

#define CALL(name, ...)                                                                                     \
    ot_call(name, (const uint32_t[]){ __VA_ARGS__ }, (int)(sizeof((uint32_t[]){ __VA_ARGS__ }) / 4))

/* ---------------------------------------------------------------------- */
/* Guest copies: on the call's frame, or kept until an asynchronous call
 * completes (freed then). */

enum { KEEP_BLOCKS = 8 };
typedef struct {
    sdk_frame *f;
    bool keep;
    int n;
    gaddr blocks[KEEP_BLOCKS];
} ot_mem;

static gaddr mem_alloc(ot_mem *m, size_t n)
{
    if (!m->keep) {
        gaddr g = sdk_alloc(m->f, n ? n : 1);
        gmemset(g, 0, (uint32_t)(n ? n : 1));
        return g;
    }
    if (m->n == KEEP_BLOCKS)
        return 0;
    gaddr g = tb_NewPtr((int32_t)(n ? n : 1), false, true);
    if (g)
        m->blocks[m->n++] = g;
    return g;
}

static void mem_free(ot_mem *m)
{
    for (int i = 0; i < m->n; i++)
        tb_DisposePtr(m->blocks[i]);
    m->n = 0;
}

/* An address's bytes, host order to guest: an InetAddress's or a
 * DNSAddress's fields; for other kinds the type, the rest as it is. */
static void addr_in(gaddr g, const UInt8 *h, uint32_t len)
{
    if (!len)
        return;
    gput(g, h, len);
    if (len < 2)
        return;
    OTAddressType type;
    memcpy(&type, h, 2);
    wr16(g, type);
    if (type == AF_INET_OT && len >= 8) {
        InetAddress a;
        memcpy(&a, h, len < sizeof a ? len : sizeof a);
        wr16(g + 2, a.fPort);
        wr32(g + 4, a.fHost);
    }
}

static void addr_out(UInt8 *h, gaddr g, uint32_t len)
{
    if (!len)
        return;
    gget(h, g, len);
    if (len < 2)
        return;
    OTAddressType type = rd16(g);
    memcpy(h, &type, 2);
    if (type == AF_INET_OT && len >= 8) {
        InetPort port = rd16(g + 2);
        InetHost host = rd32(g + 4);
        memcpy(h + offsetof(InetAddress, fPort), &port, 2);
        memcpy(h + offsetof(InetAddress, fHost), &host, 4);
    }
}

/* Options, host order to guest: each option's header and, when its value
 * is longs (ot_options.c's table says), each long of the value; bytes
 * otherwise, and whatever follows a malformed option. */
enum { OPT_HEADER = 16 };

static void opts_in(gaddr g, const UInt8 *h, uint32_t len)
{
    gput(g, h, len);
    for (uint32_t at = 0; at + OPT_HEADER <= len;) {
        UInt32 w[4];
        memcpy(w, h + at, sizeof w);
        for (int i = 0; i < 4; i++)
            wr32(g + at + 4 * (uint32_t)i, w[i]);
        uint32_t olen = w[0];
        if (olen < OPT_HEADER || olen > len - at)
            break;
        if (ot_option_value_is_longs(w[1], w[2]))
            for (uint32_t v = OPT_HEADER; v + 4 <= olen; v += 4) {
                UInt32 x;
                memcpy(&x, h + at + v, 4);
                wr32(g + at + v, x);
            }
        at += T_ALIGN(olen);
    }
}

static void opts_out(UInt8 *h, gaddr g, uint32_t len)
{
    gget(h, g, len);
    for (uint32_t at = 0; at + OPT_HEADER <= len;) {
        UInt32 w[4];
        for (int i = 0; i < 4; i++)
            w[i] = rd32(g + at + 4 * (uint32_t)i);
        memcpy(h + at, w, sizeof w);
        uint32_t olen = w[0];
        if (olen < OPT_HEADER || olen > len - at)
            break;
        if (ot_option_value_is_longs(w[1], w[2]))
            for (uint32_t v = OPT_HEADER; v + 4 <= olen; v += 4) {
                UInt32 x = rd32(g + at + v);
                memcpy(h + at + v, &x, 4);
            }
        at += T_ALIGN(olen);
    }
}

/* TNetbuf: maxlen, len, buf (12 bytes). */
enum { NB_BYTES, NB_ADDR, NB_OPTS };

static void netbuf_in(ot_mem *m, gaddr g, const TNetbuf *h, int kind)
{
    uint32_t max = h->maxlen > h->len ? h->maxlen : h->len;
    gaddr b = h->buf && max ? mem_alloc(m, max) : 0;
    if (b && h->len) {
        if (kind == NB_ADDR)
            addr_in(b, h->buf, h->len);
        else if (kind == NB_OPTS)
            opts_in(b, h->buf, h->len);
        else
            gput(b, h->buf, h->len);
    }
    wr32(g, h->maxlen);
    wr32(g + 4, h->len);
    wr32(g + 8, b);
}

static void netbuf_out(TNetbuf *h, gaddr g, int kind)
{
    uint32_t len = rd32(g + 4), b = rd32(g + 8);
    uint32_t n = len < h->maxlen ? len : h->maxlen;
    if (h->buf && b && n) {
        if (kind == NB_ADDR)
            addr_out(h->buf, b, n);
        else if (kind == NB_OPTS)
            opts_out(h->buf, b, n);
        else
            gget(h->buf, b, n);
    }
    h->len = len;
}

static gaddr bind_in(ot_mem *m, const TBind *h)
{
    if (!h)
        return 0;
    gaddr g = mem_alloc(m, 16);
    netbuf_in(m, g, &h->addr, NB_ADDR);
    wr32(g + 12, h->qlen);
    return g;
}

static void bind_out(TBind *h, gaddr g)
{
    if (!h || !g)
        return;
    netbuf_out(&h->addr, g, NB_ADDR);
    h->qlen = rd32(g + 12);
}

static gaddr call_in(ot_mem *m, const TCall *h)
{
    if (!h)
        return 0;
    gaddr g = mem_alloc(m, 40);
    netbuf_in(m, g, &h->addr, NB_ADDR);
    netbuf_in(m, g + 12, &h->opt, NB_OPTS);
    netbuf_in(m, g + 24, &h->udata, NB_BYTES);
    wr32(g + 36, (uint32_t)h->sequence);
    return g;
}

static void call_out(TCall *h, gaddr g)
{
    if (!h || !g)
        return;
    netbuf_out(&h->addr, g, NB_ADDR);
    netbuf_out(&h->opt, g + 12, NB_OPTS);
    netbuf_out(&h->udata, g + 24, NB_BYTES);
    h->sequence = (OTSequence)rd32(g + 36);
}

static gaddr udata_in(ot_mem *m, const TUnitData *h)
{
    if (!h)
        return 0;
    gaddr g = mem_alloc(m, 36);
    netbuf_in(m, g, &h->addr, NB_ADDR);
    netbuf_in(m, g + 12, &h->opt, NB_OPTS);
    netbuf_in(m, g + 24, &h->udata, NB_BYTES);
    return g;
}

static void udata_out(TUnitData *h, gaddr g)
{
    if (!h || !g)
        return;
    netbuf_out(&h->addr, g, NB_ADDR);
    netbuf_out(&h->opt, g + 12, NB_OPTS);
    netbuf_out(&h->udata, g + 24, NB_BYTES);
}

static void info_out(TEndpointInfo *h, gaddr g)
{
    if (!h || !g)
        return;
    h->addr = (OTDataSize)rd32(g);
    h->options = (OTDataSize)rd32(g + 4);
    h->tsdu = (OTDataSize)rd32(g + 8);
    h->etsdu = (OTDataSize)rd32(g + 12);
    h->connect = (OTDataSize)rd32(g + 16);
    h->discon = (OTDataSize)rd32(g + 20);
    h->servtype = rd32(g + 24);
    h->flags = rd32(g + 28);
}

static void hostinfo_out(InetHostInfo *h, gaddr g)
{
    if (!h || !g)
        return;
    gget(h->name, g, sizeof h->name);
    h->name[sizeof h->name - 1] = 0;
    for (int i = 0; i < kMaxHostAddrs; i++)
        h->addrs[i] = rd32(g + 256 + 4 * (uint32_t)i);
}

static void sysinfo_out(InetSysInfo *h, gaddr g)
{
    if (!h || !g)
        return;
    gget(h->cpuType, g, kMaxSysStringLen);
    gget(h->osType, g + kMaxSysStringLen, kMaxSysStringLen);
}

static void name_out(char *h, gaddr g)
{
    if (h && g) {
        gget(h, g, 256);
        h[255] = 0;
    }
}

enum { MX_SIZE = 258 }; /* preference, name */

static void mx_out(InetMailExchange *h, gaddr g, int n)
{
    for (int i = 0; h && g && i < n; i++) {
        h[i].preference = rd16(g + (uint32_t)i * MX_SIZE);
        gget(h[i].exchange, g + (uint32_t)i * MX_SIZE + 2, 256);
        h[i].exchange[255] = 0;
    }
}

/* TOptMgmt: the options' netbuf, then flags (16 bytes). */
static gaddr optmgmt_in(ot_mem *m, const TOptMgmt *h)
{
    if (!h)
        return 0;
    gaddr g = mem_alloc(m, 16);
    netbuf_in(m, g, &h->opt, NB_OPTS);
    wr32(g + 12, h->flags);
    return g;
}

static void optmgmt_out(TOptMgmt *h, gaddr g)
{
    if (!h || !g)
        return;
    netbuf_out(&h->opt, g, NB_OPTS);
    h->flags = rd32(g + 12);
}

static gaddr cstr_in(ot_mem *m, const char *s)
{
    if (!s)
        return 0;
    size_t n = strnlen(s, 1023);
    gaddr g = mem_alloc(m, n + 1);
    gput(g, s, (uint32_t)n);
    wr8(g + (uint32_t)n, 0);
    return g;
}

/* ---------------------------------------------------------------------- */
/* Notifiers, and what asynchronous calls give back when they complete */

enum { MAX_NOTIFIERS = 64, MAX_PENDING = 64 };
static struct {
    bool used;
    gaddr ref; /* 0 until an asynchronous open completes */
    OTNotifyUPP proc;
    void *context;
    TEndpointInfo *open_info; /* OTAsyncOpenEndpoint's, filled at T_OPENCOMPLETE */
    gaddr open_info_g;
} notifiers[MAX_NOTIFIERS];

typedef enum { PEND_BIND, PEND_CALL, PEND_DISCON, PEND_UDATA, PEND_HOSTINFO, PEND_NAME, PEND_SYSINFO, PEND_OPTMGMT } pend_kind;
static struct {
    bool used;
    gaddr ref, cookie;
    pend_kind kind;
    void *host;
    ot_mem mem;
} pending[MAX_PENDING];

static gaddr notify_native;

static void complete_pending(int i)
{
    void *h = pending[i].host;
    gaddr g = pending[i].cookie;
    switch (pending[i].kind) {
    case PEND_BIND: bind_out(h, g); break;
    case PEND_CALL: call_out(h, g); break;
    case PEND_DISCON:
        if (h) {
            netbuf_out(&((TDiscon *)h)->udata, g, NB_BYTES);
            ((TDiscon *)h)->reason = (OTReason)rd32(g + 12);
            ((TDiscon *)h)->sequence = (OTSequence)rd32(g + 16);
        }
        break;
    case PEND_UDATA: udata_out(h, g); break;
    case PEND_HOSTINFO: hostinfo_out(h, g); break;
    case PEND_NAME: name_out(h, g); break;
    case PEND_SYSINFO: sysinfo_out(h, g); break;
    case PEND_OPTMGMT: optmgmt_out(h, g); break;
    }
    mem_free(&pending[i].mem);
    pending[i].used = false;
}

/* The native every notifier is: Pascal (context, code, result, cookie). */
static void notify(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    uint32_t ret = cpu_pop32(c);
    gaddr cookie = cpu_pop32(c);
    int32_t result = (int32_t)cpu_pop32(c);
    uint32_t code = cpu_pop32(c);
    uint32_t context = cpu_pop32(c);
    int k = (int)context - 1;
    if (k >= 0 && k < MAX_NOTIFIERS && notifiers[k].used && notifiers[k].proc) {
        void *hc = (void *)(uintptr_t)cookie;
        if (code == T_OPENCOMPLETE) {
            notifiers[k].ref = cookie;
            if (notifiers[k].open_info_g) {
                info_out(notifiers[k].open_info, notifiers[k].open_info_g);
                tb_DisposePtr(notifiers[k].open_info_g);
                notifiers[k].open_info_g = 0;
            }
            hc = SDK_N(cookie);
        } else if (cookie) {
            for (int i = 0; i < MAX_PENDING; i++)
                if (pending[i].used && pending[i].cookie == cookie && pending[i].ref == notifiers[k].ref) {
                    hc = pending[i].host;
                    complete_pending(i);
                    break;
                }
        }
        notifiers[k].proc(notifiers[k].context, code, (OTResult)result, hc);
    }
    cpu_push32(c, ret);
}

static int notifier_new(OTNotifyUPP proc, void *context)
{
    if (!notify_native)
        notify_native = native_register(notify, "native OTNotifyProc", 0);
    for (int i = 0; i < MAX_NOTIFIERS; i++)
        if (!notifiers[i].used) {
            memset(&notifiers[i], 0, sizeof notifiers[i]);
            notifiers[i].used = true;
            notifiers[i].proc = proc;
            notifiers[i].context = context;
            return i;
        }
    return -1;
}

static void notifiers_drop(gaddr ref)
{
    for (int i = 0; i < MAX_NOTIFIERS; i++)
        if (notifiers[i].used && notifiers[i].ref == ref) {
            if (notifiers[i].open_info_g)
                tb_DisposePtr(notifiers[i].open_info_g);
            notifiers[i].used = false;
        }
    for (int i = 0; i < MAX_PENDING; i++)
        if (pending[i].used && pending[i].ref == ref) {
            mem_free(&pending[i].mem);
            pending[i].used = false;
        }
}

/* A call on a provider in asynchronous mode: its guest records are kept,
 * and copied back when the notifier hears the completion. */
static bool is_async(gaddr ref) { return ref && !CALL("OTIsSynchronous", ref); }

static int pend_new(gaddr ref)
{
    for (int i = 0; i < MAX_PENDING; i++)
        if (!pending[i].used) {
            memset(&pending[i], 0, sizeof pending[i]);
            pending[i].used = true;
            pending[i].ref = ref;
            pending[i].mem.keep = true;
            return i;
        }
    return -1;
}

/* A call's copies: on its frame when synchronous, else in a pending entry
 * (whose cookie the call fills in). */
typedef struct {
    sdk_frame fr;
    ot_mem local;
    int pend;
} ot_call_ctx;

static ot_mem *begin(ot_call_ctx *x, const char *name, gaddr ref, bool may_pend)
{
    sdk_enter(&x->fr, name);
    x->local = (ot_mem){ .f = &x->fr };
    x->pend = may_pend && is_async(ref) ? pend_new(ref) : -1;
    return x->pend >= 0 ? &pending[x->pend].mem : &x->local;
}

/* Done: an asynchronous call that was accepted waits for its completion
 * with cookie (and its host record); anything else is let go. */
static void end(ot_call_ctx *x, OSStatus result, gaddr cookie, pend_kind kind, void *host)
{
    if (x->pend >= 0) {
        if (result == kOTNoError && cookie) {
            pending[x->pend].cookie = cookie;
            pending[x->pend].kind = kind;
            pending[x->pend].host = host;
        } else {
            mem_free(&pending[x->pend].mem);
            pending[x->pend].used = false;
        }
    }
    sdk_leave(&x->fr);
}

static bool pended(ot_call_ctx *x) { return x->pend >= 0; }

/* ---------------------------------------------------------------------- */
/* Starting, configurations, providers */

OSStatus InitOpenTransport(void) { return kOTNoError; }

OSStatus InitOpenTransportInContext(UInt32 flags, OTClientContextPtr *outClientContext)
{
    (void)flags;
    if (outClientContext)
        *outClientContext = NULL;
    return kOTNoError;
}

void CloseOpenTransport(void) {}
void CloseOpenTransportInContext(OTClientContextPtr clientContext) { (void)clientContext; }

OTConfigurationRef OTCreateConfiguration(const char *path)
{
    sdk_frame f;
    sdk_enter(&f, "OTCreateConfiguration");
    ot_mem m = { .f = &f };
    uint32_t r = CALL("OTCreateConfiguration", cstr_in(&m, path ? path : ""));
    sdk_leave(&f);
    return (OTConfigurationRef)SDK_N(r);
}

OTConfigurationRef OTCloneConfiguration(OTConfigurationRef cfig)
{
    sdk_frame f;
    sdk_enter(&f, "OTCloneConfiguration");
    uint32_t r = CALL("OTCloneConfiguration", SDK_G(cfig));
    sdk_leave(&f);
    return (OTConfigurationRef)SDK_N(r);
}

void OTDestroyConfiguration(OTConfigurationRef cfig)
{
    sdk_frame f;
    sdk_enter(&f, "OTDestroyConfiguration");
    CALL("OTDestroyConfiguration", SDK_G(cfig));
    sdk_leave(&f);
}

EndpointRef OTOpenEndpoint(OTConfigurationRef config, OTOpenFlags oflag, TEndpointInfo *info, OSStatus *err)
{
    sdk_frame f;
    sdk_enter(&f, "OTOpenEndpoint");
    ot_mem m = { .f = &f };
    gaddr gi = info ? mem_alloc(&m, 32) : 0, ge = mem_alloc(&m, 4);
    uint32_t ref = CALL("OTOpenEndpoint", SDK_G(config), oflag, gi, ge);
    info_out(info, gi);
    if (err)
        *err = (OSStatus)rd32(ge);
    sdk_leave(&f);
    return (EndpointRef)SDK_N(ref);
}

EndpointRef OTOpenEndpointInContext(OTConfigurationRef config, OTOpenFlags oflag, TEndpointInfo *info, OSStatus *err,
                                    OTClientContextPtr clientContext)
{
    (void)clientContext;
    return OTOpenEndpoint(config, oflag, info, err);
}

OSStatus OTAsyncOpenEndpoint(OTConfigurationRef config, OTOpenFlags oflag, TEndpointInfo *info, OTNotifyUPP proc,
                             void *contextPtr)
{
    sdk_frame f;
    sdk_enter(&f, "OTAsyncOpenEndpoint");
    int k = notifier_new(proc, contextPtr);
    OSStatus r = kOTOutOfMemoryErr;
    if (k >= 0) {
        if (info) {
            notifiers[k].open_info = info;
            notifiers[k].open_info_g = tb_NewPtr(32, false, true);
        }
        r = (OSStatus)CALL("OTAsyncOpenEndpoint", SDK_G(config), oflag, notifiers[k].open_info_g, notify_native,
                           (uint32_t)k + 1);
        if (r != kOTNoError) {
            if (notifiers[k].open_info_g)
                tb_DisposePtr(notifiers[k].open_info_g);
            notifiers[k].used = false;
        }
    }
    sdk_leave(&f);
    return r;
}

OSStatus OTAsyncOpenEndpointInContext(OTConfigurationRef config, OTOpenFlags oflag, TEndpointInfo *info,
                                      OTNotifyUPP proc, void *contextPtr, OTClientContextPtr clientContext)
{
    (void)clientContext;
    return OTAsyncOpenEndpoint(config, oflag, info, proc, contextPtr);
}

InetSvcRef OTOpenInternetServices(OTConfigurationRef config, OTOpenFlags oflag, OSStatus *err)
{
    sdk_frame f;
    sdk_enter(&f, "OTOpenInternetServices");
    ot_mem m = { .f = &f };
    gaddr ge = mem_alloc(&m, 4);
    uint32_t ref = CALL("OTOpenInternetServices", SDK_G(config), oflag, ge);
    if (err)
        *err = (OSStatus)rd32(ge);
    sdk_leave(&f);
    return (InetSvcRef)SDK_N(ref);
}

InetSvcRef OTOpenInternetServicesInContext(OTConfigurationRef config, OTOpenFlags oflag, OSStatus *err,
                                           OTClientContextPtr clientContext)
{
    (void)clientContext;
    return OTOpenInternetServices(config, oflag, err);
}

OSStatus OTAsyncOpenInternetServices(OTConfigurationRef config, OTOpenFlags oflag, OTNotifyUPP proc, void *contextPtr)
{
    sdk_frame f;
    sdk_enter(&f, "OTAsyncOpenInternetServices");
    int k = notifier_new(proc, contextPtr);
    OSStatus r = kOTOutOfMemoryErr;
    if (k >= 0) {
        r = (OSStatus)CALL("OTAsyncOpenInternetServices", SDK_G(config), oflag, notify_native, (uint32_t)k + 1);
        if (r != kOTNoError)
            notifiers[k].used = false;
    }
    sdk_leave(&f);
    return r;
}

OSStatus OTAsyncOpenInternetServicesInContext(OTConfigurationRef config, OTOpenFlags oflag, OTNotifyUPP proc,
                                              void *contextPtr, OTClientContextPtr clientContext)
{
    (void)clientContext;
    return OTAsyncOpenInternetServices(config, oflag, proc, contextPtr);
}

/* A call taking only the provider (and perhaps a value), its result. */
static uint32_t simple(const char *name, ProviderRef ref)
{
    sdk_frame f;
    sdk_enter(&f, name);
    uint32_t r = CALL(name, SDK_G(ref));
    sdk_leave(&f);
    return r;
}

OSStatus OTCloseProvider(ProviderRef ref)
{
    OSStatus r = (OSStatus)simple("OTCloseProvider", ref);
    notifiers_drop(SDK_G(ref));
    return r;
}

OSStatus OTSetSynchronous(ProviderRef ref) { return (OSStatus)simple("OTSetSynchronous", ref); }
OSStatus OTSetAsynchronous(ProviderRef ref) { return (OSStatus)simple("OTSetAsynchronous", ref); }
OSStatus OTSetBlocking(ProviderRef ref) { return (OSStatus)simple("OTSetBlocking", ref); }
OSStatus OTSetNonBlocking(ProviderRef ref) { return (OSStatus)simple("OTSetNonBlocking", ref); }
Boolean OTIsSynchronous(ProviderRef ref) { return simple("OTIsSynchronous", ref) != 0; }
Boolean OTIsBlocking(ProviderRef ref) { return simple("OTIsBlocking", ref) != 0; }

OSStatus OTInstallNotifier(ProviderRef ref, OTNotifyUPP proc, void *contextPtr)
{
    sdk_frame f;
    sdk_enter(&f, "OTInstallNotifier");
    notifiers_drop(SDK_G(ref));
    int k = notifier_new(proc, contextPtr);
    OSStatus r = kOTOutOfMemoryErr;
    if (k >= 0) {
        notifiers[k].ref = SDK_G(ref);
        r = (OSStatus)CALL("OTInstallNotifier", SDK_G(ref), notify_native, (uint32_t)k + 1);
        if (r != kOTNoError)
            notifiers[k].used = false;
    }
    sdk_leave(&f);
    return r;
}

void OTRemoveNotifier(ProviderRef ref)
{
    simple("OTRemoveNotifier", ref);
    for (int i = 0; i < MAX_NOTIFIERS; i++)
        if (notifiers[i].used && notifiers[i].ref == SDK_G(ref))
            notifiers[i].used = false;
}

OSStatus OTCancelSynchronousCalls(ProviderRef ref, OSStatus err)
{
    sdk_frame f;
    sdk_enter(&f, "OTCancelSynchronousCalls");
    OSStatus r = (OSStatus)CALL("OTCancelSynchronousCalls", SDK_G(ref), (uint32_t)err);
    sdk_leave(&f);
    return r;
}

Boolean OTCanMakeSyncCall(void)
{
    sdk_frame f;
    sdk_enter(&f, "OTCanMakeSyncCall");
    Boolean r = ot_call("OTCanMakeSyncCall", NULL, 0) != 0;
    sdk_leave(&f);
    return r;
}

Boolean OTEnterNotifier(ProviderRef ref)
{
    (void)ref;
    return true;
}

void OTLeaveNotifier(ProviderRef ref) { (void)ref; }

void OTIdle(void)
{
    sdk_frame f;
    sdk_enter(&f, "OTIdle");
    ot_call("OTIdle", NULL, 0);
    sdk_leave(&f);
}

/* ---------------------------------------------------------------------- */
/* Endpoints */

OSStatus OTGetEndpointInfo(EndpointRef ref, TEndpointInfo *info)
{
    sdk_frame f;
    sdk_enter(&f, "OTGetEndpointInfo");
    ot_mem m = { .f = &f };
    gaddr gi = info ? mem_alloc(&m, 32) : 0;
    OSStatus r = (OSStatus)CALL("OTGetEndpointInfo", SDK_G(ref), gi);
    info_out(info, gi);
    sdk_leave(&f);
    return r;
}

OTResult OTGetEndpointState(EndpointRef ref) { return (OTResult)simple("OTGetEndpointState", ref); }
OTResult OTLook(EndpointRef ref) { return (OTResult)simple("OTLook", ref); }

OSStatus OTCountDataBytes(EndpointRef ref, OTByteCount *countPtr)
{
    sdk_frame f;
    sdk_enter(&f, "OTCountDataBytes");
    ot_mem m = { .f = &f };
    gaddr gc = mem_alloc(&m, 4);
    OSStatus r = (OSStatus)CALL("OTCountDataBytes", SDK_G(ref), gc);
    if (countPtr)
        *countPtr = rd32(gc);
    sdk_leave(&f);
    return r;
}

OSStatus OTGetProtAddress(EndpointRef ref, TBind *boundAddr, TBind *peerAddr)
{
    sdk_frame f;
    sdk_enter(&f, "OTGetProtAddress");
    ot_mem m = { .f = &f };
    gaddr gb = bind_in(&m, boundAddr), gp = bind_in(&m, peerAddr);
    OSStatus r = (OSStatus)CALL("OTGetProtAddress", SDK_G(ref), gb, gp);
    bind_out(boundAddr, gb);
    bind_out(peerAddr, gp);
    sdk_leave(&f);
    return r;
}

OSStatus OTBind(EndpointRef ref, TBind *reqAddr, TBind *retAddr)
{
    ot_call_ctx x;
    ot_mem *m = begin(&x, "OTBind", SDK_G(ref), retAddr != NULL);
    gaddr greq = bind_in(m, reqAddr), gret = bind_in(m, retAddr);
    OSStatus r = (OSStatus)CALL("OTBind", SDK_G(ref), greq, gret);
    if (!pended(&x))
        bind_out(retAddr, gret);
    end(&x, r, gret, PEND_BIND, retAddr);
    return r;
}

OSStatus OTUnbind(EndpointRef ref) { return (OSStatus)simple("OTUnbind", ref); }

OSStatus OTConnect(EndpointRef ref, TCall *sndCall, TCall *rcvCall)
{
    sdk_frame f;
    sdk_enter(&f, "OTConnect");
    ot_mem m = { .f = &f };
    gaddr gs = call_in(&m, sndCall), gr = call_in(&m, rcvCall);
    OSStatus r = (OSStatus)CALL("OTConnect", SDK_G(ref), gs, gr);
    call_out(rcvCall, gr);
    sdk_leave(&f);
    return r;
}

OSStatus OTRcvConnect(EndpointRef ref, TCall *call)
{
    sdk_frame f;
    sdk_enter(&f, "OTRcvConnect");
    ot_mem m = { .f = &f };
    gaddr gc = call_in(&m, call);
    OSStatus r = (OSStatus)CALL("OTRcvConnect", SDK_G(ref), gc);
    call_out(call, gc);
    sdk_leave(&f);
    return r;
}

OSStatus OTListen(EndpointRef ref, TCall *call)
{
    sdk_frame f;
    sdk_enter(&f, "OTListen");
    ot_mem m = { .f = &f };
    gaddr gc = call_in(&m, call);
    OSStatus r = (OSStatus)CALL("OTListen", SDK_G(ref), gc);
    call_out(call, gc);
    sdk_leave(&f);
    return r;
}

OSStatus OTAccept(EndpointRef listener, EndpointRef worker, TCall *call)
{
    ot_call_ctx x;
    ot_mem *m = begin(&x, "OTAccept", SDK_G(listener), call != NULL);
    gaddr gc = call_in(m, call);
    OSStatus r = (OSStatus)CALL("OTAccept", SDK_G(listener), SDK_G(worker), gc);
    if (!pended(&x))
        call_out(call, gc);
    end(&x, r, gc, PEND_CALL, call);
    return r;
}

OSStatus OTSndDisconnect(EndpointRef ref, TCall *call)
{
    sdk_frame f;
    sdk_enter(&f, "OTSndDisconnect");
    ot_mem m = { .f = &f };
    gaddr gc = call_in(&m, call);
    OSStatus r = (OSStatus)CALL("OTSndDisconnect", SDK_G(ref), gc);
    sdk_leave(&f);
    return r;
}

OSStatus OTSndOrderlyDisconnect(EndpointRef ref) { return (OSStatus)simple("OTSndOrderlyDisconnect", ref); }
OSStatus OTRcvOrderlyDisconnect(EndpointRef ref) { return (OSStatus)simple("OTRcvOrderlyDisconnect", ref); }

OSStatus OTRcvDisconnect(EndpointRef ref, TDiscon *discon)
{
    sdk_frame f;
    sdk_enter(&f, "OTRcvDisconnect");
    ot_mem m = { .f = &f };
    gaddr gd = 0;
    if (discon) {
        gd = mem_alloc(&m, 20);
        netbuf_in(&m, gd, &discon->udata, NB_BYTES);
    }
    OSStatus r = (OSStatus)CALL("OTRcvDisconnect", SDK_G(ref), gd);
    if (discon) {
        netbuf_out(&discon->udata, gd, NB_BYTES);
        discon->reason = (OTReason)rd32(gd + 12);
        discon->sequence = (OTSequence)rd32(gd + 16);
    }
    sdk_leave(&f);
    return r;
}

/* Data goes through a guest buffer this big at a time. */
enum { IO_CHUNK = 65536 };

OTResult OTSnd(EndpointRef ref, void *buf, OTByteCount nbytes, OTFlags flags)
{
    uint8_t *gathered = NULL;
    if (nbytes == kNetbufDataIsOTData) { /* a chain of OTData, in one piece */
        size_t n = 0;
        for (const OTData *d = buf; d; d = d->fNext)
            n += d->fLen;
        gathered = malloc(n ? n : 1);
        if (!gathered)
            return kOTOutOfMemoryErr;
        size_t at = 0;
        for (const OTData *d = buf; d; d = d->fNext) {
            memcpy(gathered + at, d->fData, d->fLen);
            at += d->fLen;
        }
        buf = gathered;
        nbytes = (OTByteCount)n;
    }
    OTResult total = 0;
    do {
        sdk_frame f;
        sdk_enter(&f, "OTSnd");
        uint32_t n = nbytes - (OTByteCount)total < IO_CHUNK ? nbytes - (OTByteCount)total : IO_CHUNK;
        gaddr g = sdk_alloc(&f, n ? n : 1);
        if (n)
            gput(g, (uint8_t *)buf + total, n);
        OTResult r = (OTResult)CALL("OTSnd", SDK_G(ref), g, n, flags);
        sdk_leave(&f);
        if (r < 0) {
            if (!total)
                total = r;
            break;
        }
        total += r;
        if ((uint32_t)r < n)
            break;
    } while ((OTByteCount)total < nbytes);
    free(gathered);
    return total;
}

/* ---- No-copy buffers ---- */

/* The marker in fLink2 of a block of ours (OTReleaseBuffer frees only
 * those). */
static char buffer_mark;

/* A guest OTBuffer chain (28 bytes a buffer: fNext +8, fData +12, fLen
 * +16, fBand +24, fType +25) as host records, each in one block with its
 * bytes after it, and the guest's given back. */
static OTBuffer *chain_in(gaddr head)
{
    OTBuffer *first = NULL, **link = &first;
    for (gaddr b = head; b; b = rd32(b + 8)) {
        uint32_t n = rd32(b + 16);
        OTBuffer *h = calloc(1, sizeof *h + n);
        if (!h) {
            OTReleaseBuffer(first);
            first = NULL;
            break;
        }
        h->fLink2 = &buffer_mark;
        h->fData = (UInt8 *)(h + 1);
        h->fLen = n;
        h->fBand = rd8(b + 24);
        h->fType = rd8(b + 25);
        if (n)
            gget(h->fData, rd32(b + 12), n);
        *link = h;
        link = &h->fNext;
    }
    if (head)
        CALL("OTReleaseBuffer", head);
    return first;
}

void OTReleaseBuffer(OTBuffer *buffer)
{
    for (OTBuffer *b = buffer, *next; b; b = next) {
        next = b->fNext;
        if (b->fLink2 == &buffer_mark)
            free(b);
    }
}

OTByteCount OTBufferDataSize(OTBuffer *buffer)
{
    OTByteCount n = 0;
    for (OTBuffer *b = buffer; b; b = b->fNext)
        n += b->fLen;
    return n;
}

void OTInitBufferInfo(OTBufferInfo *info, OTBuffer *buffer)
{
    if (!info)
        return;
    info->fBuffer = buffer;
    info->fOffset = 0;
    info->fPad = 0;
}

Boolean OTReadBuffer(OTBufferInfo *info, void *dest, OTByteCount *len)
{
    if (!info || !len)
        return true;
    OTByteCount want = *len, done = 0;
    OTBuffer *b = info->fBuffer;
    while (b && done < want) {
        OTByteCount avail = b->fLen > info->fOffset ? b->fLen - info->fOffset : 0;
        OTByteCount n = avail < want - done ? avail : want - done;
        if (n && dest)
            memcpy((UInt8 *)dest + done, b->fData + info->fOffset, n);
        done += n;
        info->fOffset += n;
        if (info->fOffset >= b->fLen) {
            b = b->fNext;
            info->fOffset = 0;
        }
    }
    /* empty buffers at the end are read already */
    while (b && b->fLen == 0)
        b = b->fNext;
    info->fBuffer = b;
    *len = done;
    return b == NULL;
}

OTResult OTRcv(EndpointRef ref, void *buf, OTByteCount nbytes, OTFlags *flags)
{
    if (nbytes == kOTNetbufDataIsOTBufferStar) {
        /* the Toolbox fills a chain, which is copied to host records */
        sdk_frame f;
        sdk_enter(&f, "OTRcv");
        gaddr g = sdk_alloc(&f, 4), gf = sdk_alloc(&f, 4);
        wr32(g, 0);
        wr32(gf, 0);
        OTResult r = (OTResult)CALL("OTRcv", SDK_G(ref), g, nbytes, flags ? gf : 0);
        if (buf)
            *(OTBuffer **)buf = r > 0 ? chain_in(rd32(g)) : NULL;
        if (r > 0 && buf && !*(OTBuffer **)buf)
            r = kOTOutOfMemoryErr;
        if (flags)
            *flags = rd32(gf);
        sdk_leave(&f);
        return r;
    }
    if (nbytes >= 0xFFFFFFF0u)
        return kOTBadDataErr; /* the OTData form is for sending */
    sdk_frame f;
    sdk_enter(&f, "OTRcv");
    uint32_t n = nbytes < IO_CHUNK ? nbytes : IO_CHUNK;
    gaddr g = sdk_alloc(&f, n ? n : 1), gf = sdk_alloc(&f, 4);
    wr32(gf, 0);
    OTResult r = (OTResult)CALL("OTRcv", SDK_G(ref), g, n, flags ? gf : 0);
    if (r > 0 && buf)
        gget(buf, g, (uint32_t)r);
    if (flags)
        *flags = rd32(gf);
    sdk_leave(&f);
    return r;
}

OSStatus OTSndUData(EndpointRef ref, TUnitData *udata)
{
    sdk_frame f;
    sdk_enter(&f, "OTSndUData");
    ot_mem m = { .f = &f };
    gaddr g = udata_in(&m, udata);
    OSStatus r = (OSStatus)CALL("OTSndUData", SDK_G(ref), g);
    sdk_leave(&f);
    return r;
}

OSStatus OTRcvUData(EndpointRef ref, TUnitData *udata, OTFlags *flags)
{
    if (udata && udata->udata.maxlen == kOTNetbufDataIsOTBufferStar) {
        /* a copy with no data buffer; the data's netbuf asks for a chain */
        OTBuffer **slot = (OTBuffer **)udata->udata.buf;
        TUnitData tmp = *udata;
        tmp.udata.maxlen = 0;
        tmp.udata.len = 0;
        tmp.udata.buf = NULL;
        sdk_frame f;
        sdk_enter(&f, "OTRcvUData");
        ot_mem m = { .f = &f };
        gaddr g = udata_in(&m, &tmp), gf = mem_alloc(&m, 4), cell = mem_alloc(&m, 4);
        wr32(g + 24, kOTNetbufDataIsOTBufferStar);
        wr32(g + 32, cell);
        OSStatus r = (OSStatus)CALL("OTRcvUData", SDK_G(ref), g, flags ? gf : 0);
        udata_out(&tmp, g);
        udata->addr.len = tmp.addr.len;
        udata->opt.len = tmp.opt.len;
        udata->udata.len = r == kOTNoError ? rd32(g + 28) : 0;
        if (slot)
            *slot = r == kOTNoError ? chain_in(rd32(cell)) : NULL;
        if (flags)
            *flags = rd32(gf);
        sdk_leave(&f);
        return r;
    }
    sdk_frame f;
    sdk_enter(&f, "OTRcvUData");
    ot_mem m = { .f = &f };
    gaddr g = udata_in(&m, udata), gf = mem_alloc(&m, 4);
    OSStatus r = (OSStatus)CALL("OTRcvUData", SDK_G(ref), g, flags ? gf : 0);
    udata_out(udata, g);
    if (flags)
        *flags = rd32(gf);
    sdk_leave(&f);
    return r;
}

OSStatus OTRcvUDErr(EndpointRef ref, TUDErr *uderr)
{
    sdk_frame f;
    sdk_enter(&f, "OTRcvUDErr");
    ot_mem m = { .f = &f };
    gaddr g = 0;
    if (uderr) {
        g = mem_alloc(&m, 28);
        netbuf_in(&m, g, &uderr->addr, NB_ADDR);
        netbuf_in(&m, g + 12, &uderr->opt, NB_OPTS);
    }
    OSStatus r = (OSStatus)CALL("OTRcvUDErr", SDK_G(ref), g);
    if (uderr && r == kOTNoError) {
        netbuf_out(&uderr->addr, g, NB_ADDR);
        netbuf_out(&uderr->opt, g + 12, NB_OPTS);
        uderr->error = (SInt32)rd32(g + 24);
    }
    sdk_leave(&f);
    return r;
}

OSStatus OTAckSends(EndpointRef ref) { return (OSStatus)simple("OTAckSends", ref); }
OSStatus OTDontAckSends(EndpointRef ref) { return (OSStatus)simple("OTDontAckSends", ref); }
Boolean OTIsAckingSends(EndpointRef ref)
{
    (void)ref;
    return false; /* the data is copied at the call: nothing waits to be acknowledged */
}

/* ---------------------------------------------------------------------- */
/* OTAlloc: host records with host buffers, sized as opentransport.c's
 * OTAlloc sizes a guest program's */

/* A record's size and where its TNetbufs are, each with the field that
 * asks for it. */
typedef struct {
    size_t size;
    struct {
        size_t at;
        OTFieldsType field;
    } bufs[3];
} alloc_def;

static const alloc_def *alloc_def_of(OTStructType type)
{
#define NB(rec, f, fld) { offsetof(rec, f), fld }
    static const alloc_def defs[] = {
        [T_BIND] = { sizeof(TBind), { NB(TBind, addr, T_ADDR) } },
        [T_OPTMGMT] = { sizeof(TOptMgmt), { NB(TOptMgmt, opt, T_OPT) } },
        [T_CALL] = { sizeof(TCall), { NB(TCall, addr, T_ADDR), NB(TCall, opt, T_OPT), NB(TCall, udata, T_UDATA) } },
        [T_DIS] = { sizeof(TDiscon), { NB(TDiscon, udata, T_UDATA) } },
        [T_UNITDATA] = { sizeof(TUnitData),
                         { NB(TUnitData, addr, T_ADDR), NB(TUnitData, opt, T_OPT), NB(TUnitData, udata, T_UDATA) } },
        [T_UDERROR] = { sizeof(TUDErr), { NB(TUDErr, addr, T_ADDR), NB(TUDErr, opt, T_OPT) } },
        [T_INFO] = { sizeof(TEndpointInfo), { { 0, 0 } } },
        [T_REPLYDATA] = { sizeof(TReply), { NB(TReply, data, T_UDATA), NB(TReply, opt, T_OPT) } },
        [T_REQUESTDATA] = { sizeof(TRequest), { NB(TRequest, data, T_UDATA), NB(TRequest, opt, T_OPT) } },
        [T_UNITREQUEST] = { sizeof(TUnitRequest), { NB(TUnitRequest, addr, T_ADDR), NB(TUnitRequest, opt, T_OPT),
                                                    NB(TUnitRequest, udata, T_UDATA) } },
        [T_UNITREPLY] = { sizeof(TUnitReply), { NB(TUnitReply, opt, T_OPT), NB(TUnitReply, udata, T_UDATA) } },
    };
#undef NB
    return type >= T_BIND && type <= T_UNITREPLY ? &defs[type] : NULL;
}

/* A field's buffer size from the endpoint's limits (an address 16 bytes,
 * options 1 KB, data 1 KB, when it has none to say). */
static OTByteCount alloc_size(const TEndpointInfo *info, OTFieldsType field)
{
    OTDataSize v = !info ? 0 : field == T_ADDR ? info->addr : field == T_OPT ? info->options : info->tsdu;
    OTByteCount size = field == T_ADDR ? 16 : 1024;
    if (info && field == T_UDATA && v <= 0) /* a stream or no limit: a page's worth */
        v = 4096;
    if (info && v > 0)
        size = v > 65536 ? 65536 : (OTByteCount)v;
    return size;
}

void *OTAlloc(EndpointRef ref, OTStructType structType, OTFieldsType fields, OSStatus *err)
{
    const alloc_def *d = alloc_def_of(structType);
    if (!d) {
        if (err)
            *err = kOTNoStructureTypeErr;
        return NULL;
    }
    TEndpointInfo info, *ip = NULL;
    if (ref && (fields & (T_ADDR | T_OPT | T_UDATA)) && OTGetEndpointInfo(ref, &info) == kOTNoError)
        ip = &info;
    UInt8 *rec = calloc(1, d->size);
    for (int i = 0; rec && i < 3 && d->bufs[i].field; i++) {
        if (!(fields & d->bufs[i].field))
            continue;
        TNetbuf *nb = (TNetbuf *)(rec + d->bufs[i].at);
        OTByteCount n = alloc_size(ip, d->bufs[i].field);
        nb->buf = calloc(1, n);
        if (!nb->buf) {
            OTFree(rec, structType);
            rec = NULL;
            break;
        }
        nb->maxlen = n;
    }
    if (err)
        *err = rec ? kOTNoError : kOTOutOfMemoryErr;
    return rec;
}

void *OTAllocInContext(EndpointRef ref, OTStructType structType, UInt32 fields, OSStatus *err,
                       OTClientContextPtr clientContext)
{
    (void)clientContext;
    return OTAlloc(ref, structType, fields, err);
}

OTResult OTFree(void *ptr, OTStructType structType)
{
    const alloc_def *d = alloc_def_of(structType);
    if (!d)
        return kOTNoStructureTypeErr;
    if (!ptr)
        return kOTNoError;
    for (int i = 0; i < 3 && d->bufs[i].field; i++)
        free(((TNetbuf *)((UInt8 *)ptr + d->bufs[i].at))->buf);
    free(ptr);
    return kOTNoError;
}

/* ---------------------------------------------------------------------- */
/* Options */

OSStatus OTOptionManagement(EndpointRef ref, TOptMgmt *req, TOptMgmt *ret)
{
    ot_call_ctx x;
    ot_mem *m = begin(&x, "OTOptionManagement", SDK_G(ref), ret != NULL);
    gaddr greq = optmgmt_in(m, req), gret = optmgmt_in(m, ret);
    OSStatus r = (OSStatus)CALL("OTOptionManagement", SDK_G(ref), greq, gret);
    if (!pended(&x))
        optmgmt_out(ret, gret);
    end(&x, r, gret, PEND_OPTMGMT, ret);
    return r;
}

/* The buffer's options are the program's, in host order: walked here as
 * Open Transport walks them. */
OSStatus OTNextOption(UInt8 *buffer, UInt32 buflen, TOption **prevOptPtr)
{
    if (!buffer || !prevOptPtr)
        return kOTBadOptionErr;
    UInt8 *at = (UInt8 *)*prevOptPtr, *end = buffer + buflen;
    if (at && (at < buffer || at + OPT_HEADER > end))
        return kOTNoDataErr;
    UInt8 *next = at ? at + T_ALIGN(((TOption *)at)->len) : buffer;
    if (next >= end)
        return kOTNoDataErr;
    if (next + OPT_HEADER > end || ((TOption *)next)->len < OPT_HEADER ||
        ((TOption *)next)->len > (UInt32)(end - next))
        return kOTBadOptionErr;
    *prevOptPtr = (TOption *)next;
    return kOTNoError;
}

TOption *OTFindOption(UInt8 *buffer, UInt32 buflen, OTXTILevel level, OTXTIName name)
{
    TOption *opt = NULL;
    while (OTNextOption(buffer, buflen, &opt) == kOTNoError)
        if (opt->level == level && opt->name == name)
            return opt;
    return NULL;
}

OSStatus OTCreateOptions(const char *endPtName, char **strPtr, TNetbuf *buf)
{
    if (!strPtr || !*strPtr || !buf)
        return kOTBadOptionErr;
    sdk_frame f;
    sdk_enter(&f, "OTCreateOptions");
    ot_mem m = { .f = &f };
    gaddr gn = cstr_in(&m, endPtName ? endPtName : ""), gs = cstr_in(&m, *strPtr), gp = mem_alloc(&m, 4);
    wr32(gp, gs);
    gaddr gb = mem_alloc(&m, 12);
    netbuf_in(&m, gb, buf, NB_OPTS);
    OSStatus r = (OSStatus)CALL("OTCreateOptions", gn, gp, gb);
    netbuf_out(buf, gb, NB_OPTS);
    gaddr stop = rd32(gp);
    if (stop >= gs)
        *strPtr += stop - gs;
    sdk_leave(&f);
    return r;
}

OSStatus OTCreateOptionString(const char *endPtName, TOption **opt, void *bufEnd, char *str, OTByteCount stringSize)
{
    if (!opt || !*opt || !bufEnd || (UInt8 *)bufEnd < (UInt8 *)*opt + OPT_HEADER)
        return kOTNoDataErr;
    if (!str || !stringSize)
        return kOTNoDataErr;
    sdk_frame f;
    sdk_enter(&f, "OTCreateOptionString");
    ot_mem m = { .f = &f };
    UInt8 *start = (UInt8 *)*opt;
    uint32_t n = (uint32_t)((UInt8 *)bufEnd - start);
    uint32_t len = (*opt)->len;
    if (len < OPT_HEADER || len > n) {
        sdk_leave(&f);
        return kOTBadOptionErr;
    }
    /* This option alone, converted; where the next one would start is
     * kept so the guest says whether there is one. */
    gaddr gn = cstr_in(&m, endPtName ? endPtName : ""), go = mem_alloc(&m, n), gp = mem_alloc(&m, 4);
    opts_in(go, start, len);
    wr32(gp, go);
    gaddr gstr = mem_alloc(&m, stringSize);
    OSStatus r = (OSStatus)CALL("OTCreateOptionString", gn, gp, go + n, gstr, stringSize);
    if (r == kOTNoError) {
        gget(str, gstr, stringSize);
        str[stringSize - 1] = 0;
        gaddr next = rd32(gp);
        *opt = next ? (TOption *)(start + (next - go)) : NULL;
    }
    sdk_leave(&f);
    return r;
}

/* ---------------------------------------------------------------------- */
/* TCP/IP's addresses and names */

void OTInitInetAddress(InetAddress *addr, InetPort port, InetHost host)
{
    if (!addr)
        return;
    memset(addr, 0, sizeof *addr);
    addr->fAddressType = AF_INET_OT;
    addr->fPort = port;
    addr->fHost = host;
}

OTByteCount OTInitDNSAddress(DNSAddress *addr, char *str)
{
    size_t n = str ? strnlen(str, sizeof addr->fName - 1) : 0;
    if (addr) {
        addr->fAddressType = AF_DNS;
        memcpy(addr->fName, str ? str : "", n);
        addr->fName[n] = 0;
    }
    return (OTByteCount)(2 + n);
}

OSStatus OTInetStringToHost(const char *str, InetHost *host)
{
    sdk_frame f;
    sdk_enter(&f, "OTInetStringToHost");
    ot_mem m = { .f = &f };
    gaddr gh = mem_alloc(&m, 4);
    OSStatus r = (OSStatus)CALL("OTInetStringToHost", cstr_in(&m, str), gh);
    if (host && r == kOTNoError)
        *host = rd32(gh);
    sdk_leave(&f);
    return r;
}

void OTInetHostToString(InetHost host, char *str)
{
    sdk_frame f;
    sdk_enter(&f, "OTInetHostToString");
    ot_mem m = { .f = &f };
    gaddr g = mem_alloc(&m, 32);
    CALL("OTInetHostToString", host, g);
    if (str) {
        gget(str, g, 16);
        str[15] = 0;
    }
    sdk_leave(&f);
}

OSStatus OTInetStringToAddress(InetSvcRef ref, char *name, InetHostInfo *hinfo)
{
    ot_call_ctx x;
    ot_mem *m = begin(&x, "OTInetStringToAddress", SDK_G(ref), hinfo != NULL);
    gaddr gn = cstr_in(m, name), gh = mem_alloc(m, 256 + 4 * kMaxHostAddrs);
    OSStatus r = (OSStatus)CALL("OTInetStringToAddress", SDK_G(ref), gn, gh);
    if (!pended(&x) && r == kOTNoError)
        hostinfo_out(hinfo, gh);
    end(&x, r, gh, PEND_HOSTINFO, hinfo);
    return r;
}

OSStatus OTInetAddressToName(InetSvcRef ref, InetHost addr, InetDomainName name)
{
    ot_call_ctx x;
    ot_mem *m = begin(&x, "OTInetAddressToName", SDK_G(ref), name != NULL);
    gaddr gn = mem_alloc(m, 256);
    OSStatus r = (OSStatus)CALL("OTInetAddressToName", SDK_G(ref), addr, gn);
    if (!pended(&x) && r == kOTNoError)
        name_out(name, gn);
    end(&x, r, gn, PEND_NAME, name);
    return r;
}

OSStatus OTInetSysInfo(InetSvcRef ref, char *name, InetSysInfo *sysinfo)
{
    ot_call_ctx x;
    ot_mem *m = begin(&x, "OTInetSysInfo", SDK_G(ref), sysinfo != NULL);
    gaddr gn = cstr_in(m, name ? name : ""), gs = mem_alloc(m, 2 * kMaxSysStringLen);
    OSStatus r = (OSStatus)CALL("OTInetSysInfo", SDK_G(ref), gn, gs);
    if (!pended(&x) && r == kOTNoError)
        sysinfo_out(sysinfo, gs);
    end(&x, r, gs, PEND_SYSINFO, sysinfo);
    return r;
}

/* Synchronous only: the count and the records come back together. */
OSStatus OTInetMailExchange(InetSvcRef ref, char *name, UInt16 *num, InetMailExchange *mx)
{
    if (is_async(SDK_G(ref)))
        return kOTNotSupportedErr;
    sdk_frame f;
    sdk_enter(&f, "OTInetMailExchange");
    ot_mem m = { .f = &f };
    int max = num ? *num : 0;
    gaddr gn = cstr_in(&m, name), gc = mem_alloc(&m, 2), gm = mem_alloc(&m, (size_t)(max ? max : 1) * MX_SIZE);
    wr16(gc, (uint16_t)max);
    OSStatus r = (OSStatus)CALL("OTInetMailExchange", SDK_G(ref), gn, gc, gm);
    int got = rd16(gc);
    if (num)
        *num = (UInt16)got;
    mx_out(mx, gm, got < max ? got : max);
    sdk_leave(&f);
    return r;
}

/* ---------------------------------------------------------------------- */
/* Utilities: the host's memory and clock */

void *OTAllocMem(OTByteCount size) { return malloc(size ? size : 1); }
void OTFreeMem(void *mem) { free(mem); }
void OTMemcpy(void *dest, const void *src, OTByteCount nBytes) { memmove(dest, src, nBytes); }
void OTMemmove(void *dest, const void *src, OTByteCount nBytes) { memmove(dest, src, nBytes); }
void OTMemzero(void *dest, OTByteCount nBytes) { memset(dest, 0, nBytes); }
void OTMemset(void *dest, UInt8 toSet, OTByteCount nBytes) { memset(dest, toSet, nBytes); }
Boolean OTMemcmp(const void *mem1, const void *mem2, OTByteCount nBytes) { return !memcmp(mem1, mem2, nBytes); }
OTByteCount OTStrLength(const char *str) { return str ? (OTByteCount)strlen(str) : 0; }
void OTStrCopy(char *dest, const char *src) { strcpy(dest, src); }
void OTStrCat(char *dest, const char *src) { strcat(dest, src); }
Boolean OTStrEqual(const char *s1, const char *s2) { return !strcmp(s1, s2); }

static UInt64 micros(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (UInt64)tv.tv_sec * 1000000u + (UInt64)tv.tv_usec;
}

void OTGetTimeStamp(OTTimeStamp *currentTime)
{
    if (currentTime)
        *currentTime = micros();
}

UInt32 OTElapsedMicroseconds(OTTimeStamp *startTime) { return startTime ? (UInt32)(micros() - *startTime) : 0; }
UInt32 OTElapsedMilliseconds(OTTimeStamp *startTime) { return OTElapsedMicroseconds(startTime) / 1000; }
UInt32 OTTimeStampInMilliseconds(OTTimeStamp *delta) { return delta ? (UInt32)(*delta / 1000) : 0; }
UInt32 OTGetClockTimeInSecs(void) { return (UInt32)(micros() / 1000000u); }
UInt32 OTTimeStampInMicroseconds(OTTimeStamp *delta) { return delta ? (UInt32)*delta : 0; }

OTTimeStamp *OTSubtractTimeStamps(OTTimeStamp *result, OTTimeStamp *startTime, OTTimeStamp *endEnd)
{
    if (result && startTime && endEnd)
        *result = *startTime - *endEnd;
    return result;
}
