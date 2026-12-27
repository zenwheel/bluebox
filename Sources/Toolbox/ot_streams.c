/*
 * Open Transport's raw STREAMS interface (OTNativeClientLib; for 68k code
 * the glue's OTClnt$NtvClient set): streams opened by a driver's name or a
 * configuration, the STREAMS head's ioctls, messages in and out, polling,
 * pipes, OTBuffer reads, notifiers, and the state machines built on them.
 *
 * Open Transport ran Mentat's STREAMS inside the Mac; here the network is
 * the host's sockets, which have no STREAMS below them.  A stream is a
 * provider (ot_internal.h) of kind P_STREAM with a head of its own: its
 * read queue, read and write modes, signals and the modules pushed on it.
 * The drivers behave as far as a stream with no network under it can:
 * "echo" sends every message back up, "nuls" swallows them, a pipe's two
 * ends carry them to each other; the transport drivers (tcp, udp, ip, ddp
 * ...) answer T_INFO_REQ with what their endpoints report and any other
 * TPI request with T_ERROR_ACK TNOTSUPPORT, and take no ioctl of their
 * own (EINVAL, as a STREAMS driver that doesn't know a command answers).
 * Open Transport's own modules (timod, tirdwr ...) pass messages as they
 * are; a module or driver a program brings along (OTModl$<name>) runs in
 * the STREAMS kernel (ot_kernel.c), which a stream then goes through.
 * "sad" keeps the modules to push on a device's streams (autopush), ip
 * answers the named-parameter ioctls for its tunables from the host's, and
 * ip, tcp, udp and arp the socket ioctls on IP's interfaces (ot_ipif.c).
 * Endpoints for a stream's transport come from OTOpenEndpointOnStream.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

#include "machine.h"
#include "ot_internal.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

void machine_pass_tick(void); /* trap.c: time passes while waiting */

#define R(n) (c->gpr[3 + (n)])
#define RETURN(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; } while (0)

enum {
    kEINVALErr = -3221, kENXIOErr = -3205, kEBADFErr = -3208, kEAGAINErr = -3210, kENOSRErr = -3271,
    kEBADMSGErr = -3272, kENODATAErr = -3275, kERANGEErr = -3233, kEPIPEErr = -3231, kENOSTRErr = -3274,
    kEEXISTErr = -3216, kENOENTErr = -3201,
};
enum {
    kGetmsgEvent = 0x21000002, kStreamReadEvent = 0x21000003, kStreamWriteEvent = 0x21000004,
    kStreamIoctlEvent = 0x21000005, kStreamOpenEvent = 0x21000007, kPollEvent = 0x21000008,
    kSIGNALEVENT = 0x22000000, kSIGHUP = 1, kSIGPOLL = 30,
};
enum { M_DATA = 0x00, M_PROTO = 0x01, M_PCPROTO = 0x83 };
enum {
    I_NREAD = 0x4101, I_PUSH, I_POP, I_LOOK, I_FLUSH, I_SRDOPT, I_GRDOPT, I_STR, I_SETSIG, I_GETSIG, I_FIND, I_LINK,
    I_UNLINK, I_PEEK = 0x410F, I_FDINSERT, I_SENDFD, I_RECVFD, I_FLUSHBAND, I_SWROPT, I_GWROPT, I_LIST, I_ATMARK,
    I_CKBAND, I_GETBAND, I_CANPUT, I_SETCLTIME, I_GETCLTIME, I_PLINK, I_PUNLINK,
    I_GETMSG = 0x4128, I_PUTMSG, I_POLL, I_SETDELAY, I_GETDELAY, I_RUN_QUEUES, I_GETPMSG, I_PUTPMSG, I_AUTOPUSH,
    I_PIPE, I_HEAP_REPORT, I_FIFO,
    I_OTGetMiscellaneousEvents = 0x4F01, I_OTSetFramingType, I_OTSetRawMode, I_OTConnect, I_OTDisconnect, I_OTScript,
};
enum { RS_HIPRI = 1, MSG_HIPRI = 1, MSG_BAND = 2, MSG_ANY = 4, MORECTL = 1, MOREDATA = 2 };
enum { FLUSHR = 1, FLUSHW = 2, ANYMARK = 1, LASTMARK = 2, SNDZERO = 1 };
enum { RNORM = 0x01, RMSGD = 0x02, RMSGN = 0x04, RPROTNORM = 0x10, RPROTDIS = 0x20, RPROTDAT = 0x40 };
enum { S_INPUT = 0x01, S_HIPRI = 0x02, S_RDNORM = 0x10, S_RDBAND = 0x20 };
enum {
    POLLIN = 0x001, POLLPRI = 0x002, POLLOUT = 0x004, POLLERR = 0x008, POLLHUP = 0x010, POLLNVAL = 0x020,
    POLLRDNORM = 0x040, POLLRDBAND = 0x080, POLLWRBAND = 0x100,
};
enum { T_INFO_REQ = 107, T_ERROR_ACK = 127, T_INFO_ACK = 129, TNOTSUPPORT = 18, T_DATA_REQ = 104, T_EXDATA_REQ = 106 };
enum { T_OPTMGMT_REQ = 108, T_OPTMGMT_ACK = 131, T_SUCCESS = 0x20, T_CURRENT = 0x80 };
/* OpenTransportKernel.h's kernel-level TPI additions */
enum { T_MIB_REQ = 81, T_MIB_ACK = 82 };
enum { MAX_QUEUE = 128, MAX_MODS = 8, NAMESZ = 32 };

typedef enum { D_ECHO, D_NULS, D_PIPE, D_TPI, D_SAD, D_OTHER, D_GUEST } drv_kind;

typedef struct {
    uint8_t *ctl, *data;
    int32_t clen, dlen;  /* -1: the part isn't there */
    uint8_t band;
    bool hipri;
} smsg;

struct ot_stream {
    char driver[NAMESZ];
    drv_kind drv;
    provider_kind tpi;            /* the transport, for D_TPI */
    char mods[MAX_MODS][NAMESZ];  /* pushed, the one under the head first */
    int nmods;
    smsg q[MAX_QUEUE];
    int nq;
    int32_t rdopt, wropt, sigs, cltime;
    uint32_t ctlmask;
    bool hangup, syncidle, misc_events;
    int peer;                     /* a pipe's other end, -1 */
    /* an asynchronous getmsg waiting for a message */
    bool get_pending;
    gaddr get_ctl, get_data, get_flags, get_band;
    bool get_any_band;
    /* an endpoint on a program's own TPI driver (OTOpenEndpoint("Proxy")):
     * its TPI state */
    bool tpi_ep;
    int32_t tpi_state;
};

/* ---- Streams as providers ---- */

static provider *stream_of(gaddr ref)
{
    provider *p = ot_provider_of(ref);
    return p && p->kind == P_STREAM && p->st ? p : NULL;
}

#define STREAM(p)                                      \
    provider *p = stream_of(R(0));                     \
    if (!p) {                                          \
        RETURN((uint32_t)kEBADFErr);                   \
        return;                                        \
    }
#define STREAM_VOID(p)                                 \
    provider *p = stream_of(R(0));                     \
    if (!p) {                                          \
        c->pc = c->lr;                                 \
        return;                                        \
    }

static const char *const tpi_names[] = { "tcp", "udp", "rawip", "ip", "ddp", "atp", "adsp", "pap", "asp", "nbp", "zip",
                                         "aarp", "arp", "dnr", "atlk", "ltlk", NULL };
/* The modules Open Transport shipped that a stream may have pushed. */
static const char *const known_modules[] = { "timod", "tirdwr", "pipemod", "tilisten", "sockmod", "tmod", "arpm", "tcpm", "udpm", "ipm",
                                             NULL };

static bool in_list(const char *const *list, const char *s)
{
    for (int i = 0; list[i]; i++)
        if (!strcmp(list[i], s))
            return true;
    return false;
}

/* A module a stream can have pushed: Open Transport's, or one of the
 * program's that the kernel finds (its library loaded). */
static bool module_known(const char *name)
{
    bool driver = false;
    return in_list(known_modules, name) || (ot_kernel_module(name, &driver) && !driver);
}

static provider_kind tpi_kind(const char *name)
{
    provider_kind k;
    if (ota_kind(name, &k))
        return k;
    return !strcmp(name, "udp") ? P_UDP : P_TCP;
}

/* The name of the driver at the bottom of a configuration's string: its
 * first element, without options ("tcp(Port=enet)", "tilisten,tcp"). */
static void top_name(const char *path, char out[NAMESZ])
{
    size_t n = 0;
    while (path[n] && path[n] != '(' && path[n] != ',' && path[n] != ':' && n < NAMESZ - 1)
        n++;
    memcpy(out, path, n);
    out[n] = 0;
}

static void cstr_at(gaddr a, char *out, size_t size)
{
    size_t i = 0;
    for (; a && i < size - 1 && rd8(a + (gaddr)i); i++)
        out[i] = (char)rd8(a + (gaddr)i);
    out[i] = 0;
}

/* A device the program may open by name: a driver Open Transport has, or a
 * port (enet, enet1 ...). */
static bool driver_known(const char *name, drv_kind *kind)
{
    if (!strcmp(name, "echo"))
        *kind = D_ECHO;
    else if (!strcmp(name, "nuls"))
        *kind = D_NULS;
    else if (in_list(tpi_names, name))
        *kind = D_TPI;
    else if (!strcmp(name, "sad"))
        *kind = D_SAD;
    else if (!strcmp(name, "log") || !strcmp(name, "sc") || !strcmp(name, "loop") ||
             !strncmp(name, "enet", 4) || !strncmp(name, "fenet", 5) || !strncmp(name, "tokn", 4) ||
             !strncmp(name, "fddi", 4) || !strncmp(name, "ppp", 3) || !strncmp(name, "slip", 4))
        *kind = D_OTHER;
    else
        return false;
    return true;
}

static void free_msg(smsg *m)
{
    bb_free(m->ctl);
    bb_free(m->data);
    m->ctl = m->data = NULL;
}

static bool resetting; /* streams closing with the machine: none of the program's routines run */

static void stream_free(provider *p)
{
    struct ot_stream *s = p->st;
    if (!s)
        return;
    ot_kernel_close((int)(p - ot_providers), !resetting);
    for (int i = 0; i < s->nq; i++)
        free_msg(&s->q[i]);
    if (s->peer >= 0 && ot_providers[s->peer].used && ot_providers[s->peer].st) {
        struct ot_stream *o = ot_providers[s->peer].st;
        o->peer = -1;
        o->hangup = true; /* the other end of the pipe is gone */
        ot_post(&ot_providers[s->peer], kSIGNALEVENT + kSIGHUP, 0, 0);
    }
    bb_free(s);
    p->st = NULL;
}

void ot_stream_close(provider *p)
{
    ot_link_close((int)(p - ot_providers));
    stream_free(p);
}

/* ---- Autopush (the "sad" driver): modules pushed on every stream opened
 * on a device, by the device's name as Open Transport keeps them. ---- */

enum { MAX_AUTOPUSH = 16, kAutopushMax = 8, kSAP_ONE = 1, kSAP_RANGE, kSAP_ALL, kSAP_CLEAR };
enum { I_SAD_SAP = 0x6701, I_SAD_GAP, I_SAD_VML, kENODEVErr = -3218 };
static struct {
    char device[NAMESZ];
    int32_t minor, lastminor, cmd;
    int npush;
    char list[kAutopushMax][NAMESZ];
} autopush[MAX_AUTOPUSH];

static int autopush_of(const char *device)
{
    for (int i = 0; i < MAX_AUTOPUSH; i++)
        if (autopush[i].device[0] && !strcmp(autopush[i].device, device))
            return i;
    return -1;
}

/* OTAutopushInfo: sap_cmd, sap_device_name[32], sap_minor, sap_lastminor,
 * sap_npush, sap_list[8][32]. */
static int32_t sad_ioctl(uint32_t cmd, gaddr info)
{
    if (!info)
        return kEINVALErr;
    if (cmd == I_SAD_VML) { /* str_list: sl_nmods, sl_modlist */
        int32_t n = (int32_t)rd32(info);
        gaddr list = rd32(info + 4);
        if (n < 1 || !list)
            return kEINVALErr;
        for (int32_t i = 0; i < n; i++) {
            char m[NAMESZ];
            cstr_at(list + 32 * (uint32_t)i, m, sizeof m);
            if (!module_known(m))
                return 1;
        }
        return 0;
    }
    char device[NAMESZ];
    cstr_at(info + 4, device, sizeof device);
    int at = autopush_of(device);
    if (cmd == I_SAD_GAP) {
        if (at < 0)
            return kENODEVErr;
        wr32(info, (uint32_t)autopush[at].cmd);
        wr32(info + 36, (uint32_t)autopush[at].minor);
        wr32(info + 40, (uint32_t)autopush[at].lastminor);
        wr32(info + 44, (uint32_t)autopush[at].npush);
        gmemset(info + 48, 0, kAutopushMax * 32);
        for (int i = 0; i < autopush[at].npush; i++)
            gput(info + 48 + 32 * (uint32_t)i, autopush[at].list[i], (uint32_t)strlen(autopush[at].list[i]));
        return 0;
    }
    if (cmd != I_SAD_SAP)
        return kEINVALErr;
    int32_t sap = (int32_t)rd32(info);
    if (sap == kSAP_CLEAR) {
        if (at < 0)
            return kENODEVErr;
        autopush[at].device[0] = 0;
        return 0;
    }
    int32_t npush = (int32_t)rd32(info + 44);
    if (sap < kSAP_ONE || sap > kSAP_ALL || npush < 1 || npush > kAutopushMax || !device[0])
        return kEINVALErr;
    char list[kAutopushMax][NAMESZ];
    for (int32_t i = 0; i < npush; i++) {
        cstr_at(info + 48 + 32 * (uint32_t)i, list[i], NAMESZ);
        if (!module_known(list[i]))
            return kEINVALErr; /* a module Open Transport can't load */
    }
    if (at >= 0)
        return kEEXISTErr;
    for (at = 0; at < MAX_AUTOPUSH && autopush[at].device[0]; at++)
        ;
    if (at == MAX_AUTOPUSH)
        return kENOSRErr;
    snprintf(autopush[at].device, NAMESZ, "%s", device);
    autopush[at].cmd = sap;
    autopush[at].minor = (int32_t)rd32(info + 36);
    autopush[at].lastminor = (int32_t)rd32(info + 40);
    autopush[at].npush = (int)npush;
    memcpy(autopush[at].list, list, sizeof list);
    return 0;
}

/* ---- Named parameters (ND_GET, ND_SET: Mentat's "nd" ioctls, by I_STR to
 * ip, tcp, udp or arp, or to ip with OT's tcpm, udpm and arpm pushed on it,
 * as OT Advanced Tuner does): the stack's tunables, from the host's where
 * it has the same one, else Mentat's defaults (as Solaris kept them; the
 * values are guesses where Open Transport's own aren't known).  Setting one
 * changes what this run's programs see, never the host. ---- */

enum { ND_GET = 0x6300, ND_SET = 0x6301 };
#define ND_PARAMS(X) \
    X("ip_forwarding", "net.inet.ip.forwarding", 0) \
    X("ip_def_ttl", "net.inet.ip.ttl", 64) \
    X("ip_forward_directed_broadcasts", NULL, 1) \
    X("ip_forward_src_routed", NULL, 1) \
    X("ip_respond_to_echo_broadcast", NULL, 1) \
    X("ip_respond_to_address_mask_broadcast", NULL, 0) \
    X("ip_respond_to_timestamp", NULL, 0) \
    X("ip_respond_to_timestamp_broadcast", NULL, 0) \
    X("ip_send_redirects", "net.inet.ip.redirect", 1) \
    X("ip_send_source_quench", NULL, 1) \
    X("ip_ignore_redirect", NULL, 0) \
    X("ip_path_mtu_discovery", NULL, 1) \
    X("ip_icmp_return_data_bytes", NULL, 64) \
    X("ip_broadcast_ttl", NULL, 1) \
    X("ip_ire_cleanup_interval", NULL, 30000) \
    X("ip_ire_flush_interval", NULL, 1200000) \
    X("ip_ire_redirect_interval", NULL, 60000) \
    X("ip_ire_pathmtu_interval", NULL, 600000) \
    X("ip_strict_dst_multihoming", NULL, 0) \
    X("ip_wroff_extra", NULL, 32) \
    X("ip_debug", NULL, 0) \
    X("tcp_close_wait_interval", NULL, 240000) \
    X("tcp_close_wait_rtt_multiplier", NULL, 3) \
    X("tcp_conn_grace_period", NULL, 0) \
    X("tcp_conn_request_max", "kern.ipc.somaxconn", 32) \
    X("tcp_deferred_ack_interval", NULL, 50) \
    X("tcp_dupack_fast_retransmit", NULL, 3) \
    X("tcp_ignore_path_mtu", NULL, 0) \
    X("tcp_ip_abort_cinterval", NULL, 180000) \
    X("tcp_ip_abort_interval", NULL, 480000) \
    X("tcp_ip_notify_cinterval", NULL, 10000) \
    X("tcp_ip_notify_interval", NULL, 10000) \
    X("tcp_ip_ttl", "net.inet.ip.ttl", 64) \
    X("tcp_keepalive_detached_interval", NULL, 7200000) \
    X("tcp_keepalive_interval", "net.inet.tcp.keepidle", 7200000) \
    X("tcp_keepalives_kill", NULL, 1) \
    X("tcp_smallest_nonpriv_port", NULL, 1024) \
    X("tcp_smallest_anon_port", "net.inet.ip.portrange.first", 49152) \
    X("tcp_largest_anon_port", "net.inet.ip.portrange.last", 65535) \
    X("tcp_mss_def", "net.inet.tcp.mssdflt", 536) \
    X("tcp_mss_max", NULL, 65495) \
    X("tcp_mss_min", "net.inet.tcp.minmss", 1) \
    X("tcp_naglim_def", NULL, 65535) \
    X("tcp_rcv_push_wait", NULL, 16) \
    X("tcp_rexmit_interval_initial", NULL, 3000) \
    X("tcp_rexmit_interval_max", NULL, 60000) \
    X("tcp_rexmit_interval_min", NULL, 200) \
    X("tcp_rwin_credit_pct", NULL, 50) \
    X("tcp_rwin_mss_multiplier", NULL, 4) \
    X("tcp_snd_lowat_fraction", NULL, 0) \
    X("tcp_send_lowat_fraction", NULL, 0) \
    X("tcp_sth_rcv_hiwat", "net.inet.tcp.recvspace", 8192) \
    X("tcp_sth_rcv_lowat", NULL, 0) \
    X("tcp_syn_rcvd_max", NULL, 64) \
    X("tcp_text_in_resets", NULL, 1) \
    X("tcp_wroff_xtra", NULL, 32) \
    X("tcp_xmit_hiwat", "net.inet.tcp.sendspace", 8192) \
    X("tcp_recv_hiwat", "net.inet.tcp.recvspace", 8192) \
    X("udp_smallest_nonpriv_port", NULL, 1024) \
    X("udp_smallest_anon_port", "net.inet.ip.portrange.first", 49152) \
    X("udp_largest_anon_port", "net.inet.ip.portrange.last", 65535) \
    X("udp_def_ttl", "net.inet.ip.ttl", 64) \
    X("udp_do_checksum", "net.inet.udp.checksum", 1) \
    X("udp_xmit_hiwat", "net.inet.udp.maxdgram", 8192) \
    X("udp_recv_hiwat", "net.inet.udp.recvspace", 8192) \
    X("udp_wroff_extra", NULL, 32) \
    X("arp_cleanup_interval", NULL, 300000) \
    X("arp_publish_count", NULL, 3) \
    X("arp_publish_interval", NULL, 2000) \
    X("arp_debug", NULL, 0)
#define ND_ENTRY(name, sysctl, value) { name, sysctl, value, false },
#define ND_DEFAULT(name, sysctl, value) value,
static struct {
    const char *name;
    const char *sysctl; /* the host's, or NULL */
    int32_t value;      /* the default */
    bool set;
} nd_params[] = { ND_PARAMS(ND_ENTRY) };
/* The values a run starts with (ot_streams_reset puts them back: Linux
 * has no sysctl to read them from again). */
static const int32_t nd_defaults[] = { ND_PARAMS(ND_DEFAULT) };

static int32_t nd_value(int i)
{
    if (!nd_params[i].set) {
        nd_params[i].set = true;
#ifdef __APPLE__
        int v;
        size_t len = sizeof v;
        if (nd_params[i].sysctl && sysctlbyname(nd_params[i].sysctl, &v, &len, NULL, 0) == 0 && len == sizeof v)
            nd_params[i].value = v;
#endif
    }
    return nd_params[i].value;
}

/* A tunable's value as the run's programs set it (ip_forwarding, for
 * ot_link.c), 0 for a name there isn't. */
int32_t ot_nd_param(const char *name)
{
    for (int i = 0; i < (int)(sizeof nd_params / sizeof nd_params[0]); i++)
        if (!strcmp(nd_params[i].name, name))
            return nd_value(i);
    return 0;
}

/* ---- Mentat's named-dispatch reports: lines of text, each ending in a
 * NUL, as ip and arp made them (the layouts are Mentat's as Solaris kept
 * them, the columns checked against IPNetRouter's reading of them; the
 * interface names are the ports' with the unit, "enet0"). ---- */

typedef struct {
    char *p;
    size_t n, cap;
} ndtext;

static void nd_line(ndtext *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void nd_line(ndtext *t, const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    size_t n = strlen(line) + 1;
    if (t->n + n > t->cap) {
        size_t cap = (t->n + n) * 2 + 256;
        char *q = bb_realloc(t->p, cap, BB_BYTES);
        if (!q)
            return;
        t->p = q;
        t->cap = cap;
    }
    memcpy(t->p + t->n, line, n);
    t->n += n;
}

static const char *dotted(uint32_t a, char out[16])
{
    snprintf(out, 16, "%u.%u.%u.%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
    return out;
}

/* The flags as ip_ipif_status names them. */
static void flag_names(uint32_t f, char *out, size_t size)
{
    static const struct {
        uint32_t bit;
        const char *name;
    } names[] = { { OT_IFF_UP, "UP" }, { OT_IFF_BROADCAST, "BROADCAST" }, { OT_IFF_DEBUG, "DEBUG" },
                  { OT_IFF_LOOPBACK, "LOOPBACK" }, { OT_IFF_POINTOPOINT, "POINTOPOINT" },
                  { OT_IFF_NOTRAILERS, "NOTRAILERS" }, { OT_IFF_RUNNING, "RUNNING" }, { OT_IFF_NOARP, "NOARP" },
                  { OT_IFF_PROMISC, "PROMISC" }, { OT_IFF_ALLMULTI, "ALLMULTI" },
                  { OT_IFF_INTELLIGENT, "INTELLIGENT" }, { OT_IFF_MULTICAST, "MULTICAST" },
                  { OT_IFF_MULTI_BCAST, "MULTI_BCAST" }, { OT_IFF_UNNUMBERED, "UNNUMBERED" },
                  { OT_IFF_PRIVATE, "PRIVATE" } };
    out[0] = 0;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (f & names[i].bit) {
            size_t l = strlen(out);
            snprintf(out + l, size - l, "%s%s", l ? " " : "", names[i].name);
        }
}

/* IP's interfaces (ot_ipif.c): the host's that TCP/IP is on, named as Open
 * Transport named them ("enet0", "enet1"), with what the run's programs
 * set, and the programs' own. */
static void ipif_report(ndtext *t)
{
    char a[16], m[16], b[16], sn[16], pp[16], flags[128];
    ot_ipif ifs[OT_MAX_IPIFS];
    int n = ot_ipif_list(ifs, OT_MAX_IPIFS);
    nd_line(t, "IPIF     addr            mask            broadcast       subnet          p-p-dst         mtu   "
               "metric name    flags");
    for (int i = 0; i < n; i++) {
        const ot_ipif *f = &ifs[i];
        flag_names(f->flags, flags, sizeof flags);
        nd_line(t, "%08x %-15s %-15s %-15s %-15s %-15s %05u %04u %-7s %s", 0x00100000u + 0x100u * (uint32_t)i,
                dotted(f->addr, a), dotted(f->mask, m), dotted(f->bcast, b), dotted(f->addr & f->mask, sn),
                dotted(f->dst, pp), f->mtu, f->metric, f->name, flags);
    }
}

static void ire_line(ndtext *t, uint32_t id, uint32_t addr, uint32_t mask, uint32_t src, uint32_t gw, uint32_t mtu,
                     const char *type)
{
    char a[16], s[16], g[16];
    nd_line(t, "%08x %08x %08x %-15s %08x %-15s %-15s %05u %06u %04u %u/%u/%u %s", 0x00200000u + 0x40u * id, 0u, 0u,
            dotted(addr, a), mask, dotted(src, s), dotted(gw, g), mtu, 0u, 1u, 0u, 0u, 0u, type);
}

/* The routes IP has: each interface's own address, its network and
 * broadcast address, loopback, multicast, the host's default route and
 * the routes programs added (ot_ipif.c). */
static void ire_report(ndtext *t)
{
    ot_iproute r[64];
    int n = ot_ipif_routes(r, 64);
    nd_line(t, "IRE      rfq      stq      addr            mask     src             gateway         mxfrg rtt    ref  "
               "in/out/forward type");
    for (int i = 0; i < n; i++)
        ire_line(t, (uint32_t)i, r[i].dst, r[i].mask, r[i].src, r[i].gw, r[i].mtu, r[i].type);
}

/* ARP's cache: the interfaces' own addresses (published), the entries
 * programs set, and the host's. */
static void arp_report(ndtext *t)
{
    char a[16], mac[20];
    ot_iparp e[96];
    int n = ot_ipif_arp(e, 96);
    nd_line(t, "ifname   proto addr      proto mask      hardware addr     flags");
    for (int i = 0; i < n; i++) {
        const uint8_t *m = e[i].mac;
        snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
        const char *fl = (e[i].flags & 0xC) == 0xC ? "PERM PUBLISH" : (e[i].flags & 0x4) ? "PERM"
                                                                       : (e[i].flags & 0x8) ? "PUBLISH" : "";
        nd_line(t, "%-8s %-15s %-15s %-17s %s", e[i].ifname, dotted(e[i].addr, a), "255.255.255.255", mac, fl);
    }
}

static const struct {
    const char *name;
    void (*report)(ndtext *t);
} nd_reports[] = {
    { "ip_ipif_status", ipif_report },
    { "ip_ire_status", ire_report },
    { "arp_cache_report", arp_report },
};

static int find_module(struct ot_stream *s, const char *name);

/* Whether a parameter or report is the stream's to answer: ip's on ip,
 * and each of tcp's, udp's and arp's on its own driver, or on ip with its
 * module (tcpm, udpm, arpm) pushed. */
static bool nd_visible(struct ot_stream *s, const char *name)
{
    static const struct {
        const char *prefix, *driver, *module;
    } owners[] = { { "ip_", "ip", NULL }, { "tcp_", "tcp", "tcpm" }, { "udp_", "udp", "udpm" },
                   { "arp_", "arp", "arpm" } };
    for (size_t i = 0; i < sizeof owners / sizeof owners[0]; i++)
        if (!strncmp(name, owners[i].prefix, strlen(owners[i].prefix)))
            return !strcmp(s->driver, owners[i].driver) ||
                   (owners[i].module && !strcmp(s->driver, "ip") && find_module(s, owners[i].module) >= 0);
    return false;
}

/* ND_GET and ND_SET: the buffer holds the name; ND_GET leaves the value
 * (or report, or for "?" the names) in it as NUL-ended lines, and answers
 * with the length it needs when that is more than len (the program asks
 * again with room); ND_SET has the value after the name's NUL.  *outlen is
 * what the answer holds. */
static int32_t nd_ioctl(struct ot_stream *s, uint32_t cmd, gaddr buf, int32_t len, int32_t *outlen)
{
    if (s->drv != D_TPI || !buf || len <= 0)
        return kEINVALErr;
    char name[64];
    cstr_at(buf, name, sizeof name);
    ndtext t = { 0 };
    int n = (int)(sizeof nd_params / sizeof nd_params[0]);
    int nr = (int)(sizeof nd_reports / sizeof nd_reports[0]);
    if (cmd == ND_GET && !strcmp(name, "?")) {
        for (int i = 0; i < n; i++)
            if (nd_visible(s, nd_params[i].name))
                nd_line(&t, "%s (read and write)", nd_params[i].name);
        for (int i = 0; i < nr; i++)
            if (nd_visible(s, nd_reports[i].name))
                nd_line(&t, "%s (read only)", nd_reports[i].name);
        if (!t.p)
            nd_line(&t, "%s", "");
    } else {
        if (!nd_visible(s, name))
            return kENOENTErr;
        int r = 0;
        while (r < nr && strcmp(nd_reports[r].name, name))
            r++;
        if (r < nr) {
            if (cmd == ND_SET)
                return kEINVALErr; /* EACCES in Mentat's: a report can't be set */
            nd_reports[r].report(&t);
        } else {
            int i = 0;
            while (i < n && strcmp(nd_params[i].name, name))
                i++;
            if (i == n)
                return kENOENTErr;
            if (cmd == ND_SET) {
                size_t at = strlen(name) + 1;
                char val[32];
                cstr_at(buf + (uint32_t)at, val, sizeof val);
                nd_value(i);
                nd_params[i].value = (int32_t)strtol(val, NULL, 0);
                LOGF(LOG_TRAPS, "OT: %s set to %d (this run's)\n", name, nd_params[i].value);
                *outlen = 0;
                return 0;
            }
            nd_line(&t, "%d", nd_value(i));
        }
    }
    if (!t.p)
        return kENOSRErr;
    int32_t r = 0;
    if (t.n > (size_t)len) {
        r = (int32_t)t.n; /* not room for it: how much there is */
        *outlen = 0;
    } else {
        gput(buf, t.p, (uint32_t)t.n);
        *outlen = (int32_t)t.n;
    }
    bb_free(t.p);
    return r;
}

static int open_stream(const char *name, int32_t *err)
{
    drv_kind kind;
    if (!strncmp(name, "/dev/", 5)) /* the Unix path to a device is its name */
        name += 5;
    bool guest = false;
    if (name[0] && !driver_known(name, &kind) && ot_kernel_module(name, &guest) && guest)
        kind = D_GUEST;
    else if (!name[0] || !driver_known(name, &kind)) {
        LOGF(LOG_UNIMPL, "OT: no driver \"%s\" to open a stream on\n", name);
        *err = kENXIOErr;
        return -1;
    }
    LOGF(LOG_TRAPS, "OT: stream on \"%s\"\n", name);
    int i = ot_new_provider(P_STREAM);
    if (i < 0) {
        *err = kENOSRErr;
        return -1;
    }
    struct ot_stream *s = bb_calloc(1, sizeof *s, BB_TAG(struct ot_stream));
    if (!s) {
        ot_close_provider(&ot_providers[i]);
        *err = kENOSRErr;
        return -1;
    }
    snprintf(s->driver, sizeof s->driver, "%s", name);
    s->drv = kind;
    s->tpi = kind == D_TPI ? tpi_kind(name) : P_TCP;
    s->rdopt = RNORM | RPROTNORM;
    s->peer = -1;
    s->cltime = 15 * 1000;
    ot_providers[i].st = s;
    if (kind == D_GUEST) {
        int32_t r = ot_kernel_open_driver(i, name);
        if (r) {
            stream_free(&ot_providers[i]);
            ot_close_provider(&ot_providers[i]);
            *err = r;
            return -1;
        }
    }
    if (kind == D_OTHER && ot_link_device(name))
        ot_link_open(i, name);
    int ap = autopush_of(name);
    if (ap >= 0) { /* the modules set up for the device, the last pushed first under the head */
        for (int k = 0; k < autopush[ap].npush && s->nmods < MAX_MODS; k++) {
            const char *m = autopush[ap].list[k];
            if (!in_list(known_modules, m) && ot_kernel_push(i, m))
                continue; /* the program's module wouldn't open */
            memmove(s->mods[1], s->mods[0], sizeof s->mods[0] * (size_t)s->nmods);
            snprintf(s->mods[0], NAMESZ, "%s", m);
            s->nmods++;
        }
    }
    *err = kOTNoError;
    return i;
}

/* A stream Open Transport opens for itself (TCP/IP's link stream). */
int ots_open_link(const char *driver)
{
    int32_t err;
    return open_stream(driver, &err);
}

/* A module pushed on stream i, as I_PUSH does it. */
int32_t ots_push(int i, const char *name)
{
    if (i < 0 || i >= MAX_PROVIDERS || !ot_providers[i].used || !ot_providers[i].st)
        return kEBADFErr;
    struct ot_stream *s = ot_providers[i].st;
    if (s->nmods >= MAX_MODS || !name[0])
        return kEINVALErr;
    if (!in_list(known_modules, name)) {
        bool driver = false;
        if (!ot_kernel_module(name, &driver) || driver)
            return kEINVALErr;
        int32_t r = ot_kernel_push(i, name);
        if (r)
            return r;
    }
    memmove(s->mods[1], s->mods[0], sizeof s->mods[0] * (size_t)s->nmods);
    snprintf(s->mods[0], NAMESZ, "%s", name);
    s->nmods++;
    return 0;
}

/* ---- The read queue ---- */

static int32_t bytes_of(const smsg *m) { return m->dlen > 0 ? m->dlen : 0; }

/* Whether the notifier is to hear of a message arriving (I_SETSIG). */
static void signal_input(provider *p, const smsg *m)
{
    int32_t want = p->st->sigs, got = 0;
    if (m->hipri)
        got |= S_HIPRI;
    else {
        got |= S_INPUT;
        got |= m->band ? S_RDBAND : S_RDNORM;
    }
    if (want & got)
        ot_post(p, kSIGNALEVENT + kSIGPOLL, want & got, 0);
}

static bool take_msg(provider *p, gaddr ctl, gaddr data, gaddr flagsp, gaddr bandp, bool any_band, int32_t *result);
static void tpi_event(provider *p, const smsg *m);

/* A message for the stream head: queued (a priority one first), and an
 * asynchronous getmsg waiting for it given it. */
static void deliver(provider *p, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                    bool hipri)
{
    struct ot_stream *s = p->st;
    if (ot_link_head_take((int)(p - ot_providers), ctl, clen, data, dlen))
        return; /* TCP/IP's link stream: IP's */
    if (!s || s->nq >= MAX_QUEUE)
        return;
    smsg m = { NULL, NULL, clen, dlen, band, hipri };
    if (clen > 0 && (m.ctl = bb_malloc((size_t)clen, BB_BYTES)) != NULL)
        memcpy(m.ctl, ctl, (size_t)clen);
    if (dlen > 0 && (m.data = bb_malloc((size_t)dlen, BB_BYTES)) != NULL)
        memcpy(m.data, data, (size_t)dlen);
    int at = s->nq;
    if (hipri) {
        at = 0;
        while (at < s->nq && s->q[at].hipri)
            at++;
    } else if (band) {
        at = 0;
        while (at < s->nq && (s->q[at].hipri || s->q[at].band >= band))
            at++;
    }
    memmove(&s->q[at + 1], &s->q[at], sizeof s->q[0] * (size_t)(s->nq - at));
    s->q[at] = m;
    s->nq++;
    if (s->tpi_ep) { /* an endpoint's notifier hears what came, as Open Transport's endpoints say it */
        tpi_event(p, &s->q[at]);
        return;
    }
    if (s->get_pending) {
        int32_t r;
        if (take_msg(p, s->get_ctl, s->get_data, s->get_flags, s->get_band, s->get_any_band, &r)) {
            s->get_pending = false;
            ot_post(p, kGetmsgEvent, r, 0);
            return;
        }
    }
    signal_input(p, &m);
}

/* For the kernel: a message reaching the head through a chain. */
void ots_deliver(int i, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band, bool hipri)
{
    if (i >= 0 && i < MAX_PROVIDERS && ot_providers[i].used && ot_providers[i].st)
        deliver(&ot_providers[i], ctl, clen, data, dlen, band, hipri);
}

/* A message from the driver up the stream: through its modules when it
 * has a kernel chain, else to the head. */
static void up(provider *p, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
               bool hipri)
{
    int i = (int)(p - ot_providers);
    if (ot_kernel_has_chain(i))
        ot_kernel_up(i, ctl, clen, data, dlen, band, hipri);
    else
        deliver(p, ctl, clen, data, dlen, band, hipri);
}

void ots_up(int i, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, bool hipri)
{
    if (i >= 0 && i < MAX_PROVIDERS && ot_providers[i].used && ot_providers[i].st)
        up(&ot_providers[i], ctl, clen, data, dlen, 0, hipri);
}

static void drop_first(struct ot_stream *s)
{
    free_msg(&s->q[0]);
    memmove(&s->q[0], &s->q[1], sizeof s->q[0] * (size_t)--s->nq);
}

/* strbuf: maxlen, len, buf. */
static uint32_t put_part(gaddr sb, const uint8_t *bytes, int32_t len, bool *more)
{
    *more = false;
    if (!sb)
        return 0;
    int32_t maxlen = (int32_t)rd32(sb);
    if (len < 0 || maxlen < 0) {
        if (maxlen >= 0)
            wr32(sb + 4, (uint32_t)-1);
        return 0;
    }
    int32_t n = len < maxlen ? len : maxlen;
    if (n > 0 && rd32(sb + 8))
        gput(rd32(sb + 8), bytes, (uint32_t)n);
    wr32(sb + 4, (uint32_t)n);
    *more = n < len;
    return (uint32_t)n;
}

/* getmsg: the first message that fits the request into the strbufs.  A part
 * that doesn't fit stays for the next call, which MORECTL and MOREDATA say. */
static bool take_msg(provider *p, gaddr ctl, gaddr data, gaddr flagsp, gaddr bandp, bool any_band, int32_t *result)
{
    struct ot_stream *s = p->st;
    int32_t flags = flagsp ? (int32_t)rd32(flagsp) : 0;
    int k = 0;
    if (any_band) {
        uint32_t band = bandp ? rd32(bandp) : 0;
        if (flags & MSG_HIPRI) {
            if (!s->nq || !s->q[0].hipri)
                return false;
        } else if (flags & MSG_BAND) {
            while (k < s->nq && (s->q[k].hipri || s->q[k].band < band))
                k++;
            if (k >= s->nq)
                return false;
        }
    } else if (flags & RS_HIPRI) {
        if (!s->nq || !s->q[0].hipri)
            return false;
    }
    if (k >= s->nq)
        return false;
    smsg *m = &s->q[k];
    bool cmore, dmore;
    uint32_t cn = put_part(ctl, m->ctl, m->clen, &cmore);
    uint32_t dn = put_part(data, m->data, m->dlen, &dmore);
    if (flagsp)
        wr32(flagsp, any_band ? (m->hipri ? MSG_HIPRI : MSG_BAND) : (m->hipri ? RS_HIPRI : 0));
    if (bandp)
        wr32(bandp, m->band);
    *result = (cmore ? MORECTL : 0) | (dmore ? MOREDATA : 0);
    if (!cmore && !dmore) {
        smsg one = s->q[k];
        memmove(&s->q[k], &s->q[k + 1], sizeof s->q[0] * (size_t)(s->nq - k - 1));
        s->nq--;
        free_msg(&one);
        return true;
    }
    /* What's left of the message stays at the head of the queue. */
    if (cmore) {
        memmove(m->ctl, m->ctl + cn, (size_t)(m->clen - (int32_t)cn));
        m->clen -= (int32_t)cn;
    } else if (m->clen >= 0) {
        bb_free(m->ctl);
        m->ctl = NULL;
        m->clen = -1;
    }
    if (dmore) {
        memmove(m->data, m->data + dn, (size_t)(m->dlen - (int32_t)dn));
        m->dlen -= (int32_t)dn;
    } else if (m->dlen >= 0) {
        bb_free(m->data);
        m->data = NULL;
        m->dlen = -1;
    }
    return true;
}

/* Wait for a message in blocking mode; false if there is none (non-blocking,
 * the machine stopped, or the stream hung up with nothing left). */
static bool wait_for_msg(provider *p)
{
    while (p->used && p->st && !p->st->nq) {
        if (!p->blocking || p->st->hangup)
            return false;
        if (drain_give_up()) /* at the program's level: made again when the machine goes on */
            return false;
        if (!ot_wait_slice(p))
            return false;
        opentransport_poll();
    }
    return p->used && p->st && p->st->nq > 0;
}

/* ---- The drivers ---- */

static void be32put(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

static uint32_t be32get(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* TCP/IP's MIB (ot_mib.c): a T_OPTMGMT_REQ for the current values of
 * a MIB-II level on ip (with tcpm and udpm pushed for TCP's and UDP's), tcp
 * or udp is answered with a T_OPTMGMT_ACK a group or table, each module's
 * after the one above it, then one with an empty option. */
typedef struct {
    provider *p;
} mib_ctx;

static void mib_ack(provider *p, uint32_t level, uint32_t name, const uint8_t *data, uint32_t len)
{
    uint8_t ack[32];
    be32put(ack, T_OPTMGMT_ACK);
    be32put(ack + 4, 16);
    be32put(ack + 8, 16);
    be32put(ack + 12, T_SUCCESS);
    be32put(ack + 16, len); /* the option: its data's length, level, name, status */
    be32put(ack + 20, level);
    be32put(ack + 24, name);
    be32put(ack + 28, 0);
    up(p, ack, sizeof ack, data, data && len ? (int32_t)len : -1, 0, false);
}

static void mib_emit(void *ctx, uint32_t level, uint32_t name, const uint8_t *data, uint32_t len)
{
    mib_ack(((mib_ctx *)ctx)->p, level, name, data, len);
}

static bool mib_request(provider *p, const uint8_t *ctl, int32_t clen)
{
    if (clen < 16)
        return false;
    uint32_t olen = be32get(ctl + 4), ooff = be32get(ctl + 8), flags = be32get(ctl + 12);
    if (olen < 12 || ooff > (uint32_t)clen || (uint32_t)clen - ooff < 12 || !(flags & T_CURRENT))
        return false;
    uint32_t level = be32get(ctl + ooff + 4), name = be32get(ctl + ooff + 8);
    if (!ot_mib_level(level))
        return false;
    struct ot_stream *s = p->st;
    bool ip = !strcmp(s->driver, "ip");
    bool tcp = !strcmp(s->driver, "tcp") || (ip && find_module(s, "tcpm") >= 0);
    bool udp = !strcmp(s->driver, "udp") || (ip && find_module(s, "udpm") >= 0);
    if (!ip && !tcp && !udp)
        return false;
    mib_ctx ctx = { p };
    ot_mib_report(ip, tcp, udp, 4096, mib_emit, &ctx);
    mib_ack(p, level, name, NULL, 0);
    return true;
}

/* OpenTransportKernel.h's T_MIB_REQ (81): the kernel asks a module for its
 * MIB.  The module answers with a T_MIB_ACK (82) whose control is the
 * T_MIB_ack { PRIM_type, MIB_length, MIB_offset } and whose MIB follows as
 * M_DATA (MIB_offset past the 12-byte control).  The MIB is the same groups
 * and tables the T_OPTMGMT path emits, each prefixed by its option header
 * (the TOption form: length, level, name, status) and padded to a long, all
 * concatenated into one block.  The kernel header fixes the T_MIB_ack
 * envelope but not the body, so a module describes its MIB the one way it
 * does for OTOptionManagement.  As with T_OPTMGMT, a stream on "ip" (with
 * "tcpm" and "udpm" pushed) carries IP's, ICMP's, TCP's and UDP's; "tcp" and
 * "udp" their own. */
typedef struct {
    uint8_t *buf;
    uint32_t len, cap;
} mib_mod_ctx;

static void mib_mod_emit(void *ctx, uint32_t level, uint32_t name, const uint8_t *data, uint32_t len)
{
    mib_mod_ctx *c = ctx;
    uint32_t padded = (len + 3) & ~3u; /* the next header on a long boundary */
    uint32_t need = c->len + 16 + padded;
    if (need > c->cap) {
        uint32_t cap = c->cap ? c->cap : 1024;
        while (cap < need)
            cap *= 2;
        uint8_t *nb = bb_host_realloc(c->buf, cap);
        if (!nb)
            return; /* out of memory: send what we have */
        c->buf = nb;
        c->cap = cap;
    }
    uint8_t *e = c->buf + c->len;
    be32put(e, len); /* TOption: the data's length, level, name, status */
    be32put(e + 4, level);
    be32put(e + 8, name);
    be32put(e + 12, 0);
    if (data && len)
        memcpy(e + 16, data, len);
    if (padded > len)
        memset(e + 16 + len, 0, padded - len);
    c->len = need;
}

static bool mib_module_request(provider *p, int32_t clen)
{
    if (clen < 4)
        return false;
    struct ot_stream *s = p->st;
    bool ip = !strcmp(s->driver, "ip");
    bool tcp = !strcmp(s->driver, "tcp") || (ip && find_module(s, "tcpm") >= 0);
    bool udp = !strcmp(s->driver, "udp") || (ip && find_module(s, "udpm") >= 0);
    if (!ip && !tcp && !udp)
        return false;
    mib_mod_ctx ctx = { NULL, 0, 0 };
    ot_mib_report(ip, tcp, udp, 0x7FFFFFFF, mib_mod_emit, &ctx); /* the module MIB: tables whole */
    uint8_t ack[12];
    be32put(ack, T_MIB_ACK);
    be32put(ack + 4, ctx.len);                   /* MIB_length */
    be32put(ack + 8, ctx.len ? sizeof ack : 0);  /* MIB_offset: the MIB follows the control */
    up(p, ack, sizeof ack, ctx.buf, ctx.len ? (int32_t)ctx.len : -1, 0, false);
    bb_host_free(ctx.buf);
    return true;
}

/* A transport driver's answer to a TPI request. */
static void tpi_request(provider *p, const uint8_t *ctl, int32_t clen)
{
    if (clen < 4)
        return;
    uint32_t prim = be32get(ctl);
    if (prim == T_DATA_REQ || prim == T_EXDATA_REQ) /* not connected: nowhere to go */
        return;
    if (prim == T_INFO_REQ) {
        gaddr info = tb_NewPtr(40, false, true);
        uint8_t ack[44];
        be32put(ack, T_INFO_ACK);
        if (info) {
            ot_put_info(info, p->st->tpi);
            /* TEndpointInfo: addr, options, tsdu, etsdu, connect, discon, servtype, flags */
            be32put(ack + 4, rd32(info + 8));   /* TSDU_size */
            be32put(ack + 8, rd32(info + 12));  /* ETSDU_size */
            be32put(ack + 12, rd32(info + 16)); /* CDATA_size */
            be32put(ack + 16, rd32(info + 20)); /* DDATA_size */
            be32put(ack + 20, rd32(info + 0));  /* ADDR_size */
            be32put(ack + 24, rd32(info + 4));  /* OPT_size */
            be32put(ack + 28, rd32(info + 8) ? rd32(info + 8) : 1024); /* TIDU_size */
            be32put(ack + 32, rd32(info + 24)); /* SERV_type */
            be32put(ack + 36, T_UNBND);         /* CURRENT_state */
            be32put(ack + 40, rd32(info + 28) & 0x3); /* PROVIDER_flag */
            tb_DisposePtr(info);
        }
        up(p, ack, sizeof ack, NULL, -1, 0, true);
        return;
    }
    if (prim == T_OPTMGMT_REQ && mib_request(p, ctl, clen))
        return;
    if (prim == T_MIB_REQ && mib_module_request(p, clen))
        return;
    uint8_t err[16];
    be32put(err, T_ERROR_ACK);
    be32put(err + 4, prim);
    be32put(err + 8, TNOTSUPPORT);
    be32put(err + 12, 0);
    up(p, err, sizeof err, NULL, -1, 0, true);
}

/* A message reaching the driver, as Open Transport's driver takes it. */
static int32_t driver_put(provider *p, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                          bool hipri)
{
    struct ot_stream *s = p->st;
    switch (s->drv) {
    case D_ECHO: up(p, ctl, clen, data, dlen, band, hipri); break;
    case D_PIPE:
        if (s->peer < 0 || !ot_providers[s->peer].used)
            return kEPIPEErr;
        up(&ot_providers[s->peer], ctl, clen, data, dlen, band, hipri);
        break;
    case D_TPI:
        if (clen >= 0)
            tpi_request(p, ctl, clen);
        break;
    case D_OTHER:
        if (ot_link_device(s->driver))
            ot_link_put((int)(p - ot_providers), ctl, clen, data, dlen);
        break;
    case D_NULS:
    case D_SAD:
    case D_GUEST: break;
    }
    return kOTNoError;
}

void ots_driver_take(int i, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                     bool hipri)
{
    if (i >= 0 && i < MAX_PROVIDERS && ot_providers[i].used && ot_providers[i].st)
        driver_put(&ot_providers[i], ctl, clen, data, dlen, band, hipri);
}

/* A message sent down the stream from its head: through the modules of a
 * kernel chain, else straight to the driver. */
static int32_t send_down(provider *p, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                         bool hipri)
{
    struct ot_stream *s = p->st;
    int i = (int)(p - ot_providers);
    if (s->hangup)
        return s->drv == D_PIPE ? kEPIPEErr : kENXIOErr;
    if (ot_kernel_is_linked(i))
        return kEINVALErr; /* linked under a multiplexor: not the program's to use */
    if (ot_kernel_has_chain(i))
        return ot_kernel_send(i, ctl, clen, data, dlen, band, hipri);
    return driver_put(p, ctl, clen, data, dlen, band, hipri);
}

int32_t ots_send_down(int i, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen)
{
    if (i < 0 || i >= MAX_PROVIDERS || !ot_providers[i].used || !ot_providers[i].st)
        return kEBADFErr;
    return send_down(&ot_providers[i], ctl, clen, data, dlen, 0, false);
}

/* ---- Opening and closing ---- */

/* OTStreamOpen(name, oFlags, &err[, client]): StreamRef */
static void s_StreamOpen(ppc_cpu *c)
{
    char name[NAMESZ * 4];
    cstr_at(R(0), name, sizeof name);
    char drv[NAMESZ];
    top_name(name, drv);
    int32_t err;
    int i = open_stream(drv, &err);
    if (R(2))
        wr32(R(2), (uint32_t)err);
    RETURN(i >= 0 ? ot_providers[i].ref : 0);
}

/* OTAsyncStreamOpen(name, oFlags, proc, context[, client]): kStreamOpenEvent
 * with the StreamRef as cookie. */
static void s_AsyncStreamOpen(ppc_cpu *c)
{
    char name[NAMESZ * 4];
    cstr_at(R(0), name, sizeof name);
    char drv[NAMESZ];
    top_name(name, drv);
    int32_t err;
    int i = open_stream(drv, &err);
    if (i < 0) {
        RETURN((uint32_t)err);
        return;
    }
    provider *p = &ot_providers[i];
    p->async = true;
    p->notifier = R(2);
    p->context = R(3);
    ot_post(p, kStreamOpenEvent, kOTNoError, p->ref);
    RETURN(kOTNoError);
}

/* The driver a configuration names. */
static void config_driver(gaddr cfg, char out[NAMESZ])
{
    char path[256];
    cstr_at(cfg, path, sizeof path);
    top_name(path, out);
}

/* OTCreateStream(cfig, oFlags, &err): StreamRef; the configuration is used up. */
static void s_CreateStream(ppc_cpu *c)
{
    char drv[NAMESZ];
    config_driver(R(0), drv);
    int32_t err;
    int i = open_stream(drv, &err);
    if (R(2))
        wr32(R(2), (uint32_t)err);
    RETURN(i >= 0 ? ot_providers[i].ref : 0);
}

/* OTAsyncCreateStream(cfig, oFlags, proc, context) */
static void s_AsyncCreateStream(ppc_cpu *c)
{
    char drv[NAMESZ];
    config_driver(R(0), drv);
    int32_t err;
    int i = open_stream(drv, &err);
    if (i < 0) {
        RETURN((uint32_t)err);
        return;
    }
    provider *p = &ot_providers[i];
    p->async = true;
    p->notifier = R(2);
    p->context = R(3);
    ot_post(p, kStreamOpenEvent, kOTNoError, p->ref);
    RETURN(kOTNoError);
}

/* OTStreamPipe(StreamRef streams[2][, client]): two streams, each the
 * other's end of a pipe. */
static void s_StreamPipe(ppc_cpu *c)
{
    if (!R(0)) {
        RETURN((uint32_t)kEINVALErr);
        return;
    }
    int32_t err;
    int a = open_stream("nuls", &err);
    int b = a >= 0 ? open_stream("nuls", &err) : -1;
    if (b < 0) {
        if (a >= 0) {
            stream_free(&ot_providers[a]);
            ot_close_provider(&ot_providers[a]);
        }
        RETURN((uint32_t)err);
        return;
    }
    struct ot_stream *sa = ot_providers[a].st, *sb = ot_providers[b].st;
    snprintf(sa->driver, sizeof sa->driver, "pipe");
    snprintf(sb->driver, sizeof sb->driver, "pipe");
    sa->drv = sb->drv = D_PIPE;
    sa->peer = b;
    sb->peer = a;
    wr32(R(0), ot_providers[a].ref);
    wr32(R(0) + 4, ot_providers[b].ref);
    RETURN(kOTNoError);
}

/* OTStreamClose(strm) */
static void s_StreamClose(ppc_cpu *c)
{
    STREAM(p);
    stream_free(p);
    ot_close_provider(p);
    RETURN(kOTNoError);
}

/* ---- Modes and notifiers ---- */

static void s_SetBlocking(ppc_cpu *c) { STREAM_VOID(p); p->blocking = true; c->pc = c->lr; }
static void s_SetNonBlocking(ppc_cpu *c) { STREAM_VOID(p); p->blocking = false; c->pc = c->lr; }
static void s_IsBlocking(ppc_cpu *c) { provider *p = stream_of(R(0)); RETURN(p && p->blocking); }
static void s_SetSynchronous(ppc_cpu *c) { STREAM_VOID(p); p->async = false; c->pc = c->lr; }
static void s_SetAsynchronous(ppc_cpu *c) { STREAM_VOID(p); p->async = true; c->pc = c->lr; }
static void s_IsSynchronous(ppc_cpu *c) { provider *p = stream_of(R(0)); RETURN(p && !p->async); }

/* OTStreamInstallNotifier(strm, proc, context) */
static void s_InstallNotifier(ppc_cpu *c)
{
    STREAM(p);
    if (p->notifier) {
        RETURN((uint32_t)kOTAccessErr);
        return;
    }
    p->notifier = R(1);
    p->context = R(2);
    p->m68k = ot_from_68k;
    RETURN(kOTNoError);
}

static void s_RemoveNotifier(ppc_cpu *c)
{
    STREAM_VOID(p);
    p->notifier = 0;
    c->pc = c->lr;
}

/* OTStreamUseSyncIdleEvents(strm, useEvents) */
static void s_UseSyncIdleEvents(ppc_cpu *c)
{
    STREAM(p);
    p->st->syncidle = (R(1) & 0xFF) != 0;
    RETURN(kOTNoError);
}

/* OTStreamSetControlMask(strm, mask, setClear) */
static void s_SetControlMask(ppc_cpu *c)
{
    STREAM_VOID(p);
    if (R(2) & 0xFF)
        p->st->ctlmask |= R(1);
    else
        p->st->ctlmask &= ~R(1);
    c->pc = c->lr;
}

/* ---- Messages ---- */

/* The part a strbuf describes: its length, -1 for none (no strbuf, or len -1). */
static int32_t get_part(gaddr sb, uint8_t **out)
{
    *out = NULL;
    if (!sb)
        return -1;
    int32_t len = (int32_t)rd32(sb + 4);
    if (len < 0)
        return -1;
    if (len > 0x100000)
        return -2;
    if (len > 0) {
        *out = bb_malloc((size_t)len, BB_BYTES);
        if (*out)
            gget(*out, rd32(sb + 8), (uint32_t)len);
    }
    return len;
}

static int32_t put_message(provider *p, gaddr ctlbuf, gaddr databuf, uint8_t band, bool hipri)
{
    uint8_t *ctl, *data;
    int32_t clen = get_part(ctlbuf, &ctl), dlen = get_part(databuf, &data);
    int32_t r;
    if (clen == -2 || dlen == -2)
        r = kERANGEErr;
    else if (hipri && clen < 0)
        r = kEINVALErr; /* a priority message needs a control part */
    else if (clen < 0 && dlen < 0)
        r = kOTNoError; /* nothing to send */
    else
        r = send_down(p, ctl, clen, data, dlen, band, hipri);
    bb_free(ctl);
    bb_free(data);
    return r;
}

/* OTStreamPutMessage(strm, ctlbuf, databuf, flags) */
static void s_PutMessage(ppc_cpu *c)
{
    STREAM(p);
    int32_t r = put_message(p, R(1), R(2), 0, (R(3) & RS_HIPRI) != 0);
    ot_complete(c, p, kStreamWriteEvent, r, 0);
}

/* OTStreamPutPriorityMessage(strm, ctlbuf, databuf, band, flags) */
static void s_PutPriorityMessage(ppc_cpu *c)
{
    STREAM(p);
    int32_t r = (R(4) & MSG_HIPRI) && R(3) ? kEINVALErr
                                           : put_message(p, R(1), R(2), (uint8_t)R(3), (R(4) & MSG_HIPRI) != 0);
    ot_complete(c, p, kStreamWriteEvent, r, 0);
}

static void get_message(ppc_cpu *c, provider *p, gaddr ctl, gaddr data, gaddr bandp, gaddr flagsp, bool any_band)
{
    int32_t r;
    if (take_msg(p, ctl, data, flagsp, bandp, any_band, &r)) {
        ot_complete(c, p, kGetmsgEvent, r, 0);
        return;
    }
    if (p->async && p->notifier) { /* answered when a message comes */
        struct ot_stream *s = p->st;
        s->get_pending = true;
        s->get_ctl = ctl;
        s->get_data = data;
        s->get_flags = flagsp;
        s->get_band = bandp;
        s->get_any_band = any_band;
        RETURN(kOTNoError);
        return;
    }
    if (wait_for_msg(p) && take_msg(p, ctl, data, flagsp, bandp, any_band, &r)) {
        RETURN((uint32_t)r);
        return;
    }
    RETURN((uint32_t)(p->used && p->st && p->st->hangup ? 0 : kEAGAINErr));
}

/* OTStreamGetMessage(strm, ctlbuf, databuf, &flags) */
static void s_GetMessage(ppc_cpu *c)
{
    STREAM(p);
    get_message(c, p, R(1), R(2), 0, R(3), false);
}

/* OTStreamGetPriorityMessage(strm, ctlbuf, databuf, &band, &flags) */
static void s_GetPriorityMessage(ppc_cpu *c)
{
    STREAM(p);
    get_message(c, p, R(1), R(2), R(3), R(4), true);
}

/* OTStreamRead(strm, buf, len): the stream as bytes, by the read mode. */
static void s_StreamRead(ppc_cpu *c)
{
    STREAM(p);
    struct ot_stream *s = p->st;
    gaddr buf = R(1);
    uint32_t len = R(2), got = 0;
    if (!s->nq && !wait_for_msg(p)) {
        int32_t r = s->hangup ? 0 : kEAGAINErr;
        ot_complete(c, p, kStreamReadEvent, r, 0);
        return;
    }
    while (s->nq && got < len) {
        smsg *m = &s->q[0];
        if (m->clen >= 0) {
            if (s->rdopt & RPROTDIS) {
                bb_free(m->ctl);
                m->ctl = NULL;
                m->clen = -1;
            } else if (s->rdopt & RPROTDAT) {
                /* the control part read as data, before the data part */
                int32_t n = m->clen + bytes_of(m);
                uint8_t *both = bb_malloc(n > 0 ? (size_t)n : 1, BB_BYTES);
                if (!both)
                    break;
                if (m->clen > 0)
                    memcpy(both, m->ctl, (size_t)m->clen);
                if (m->dlen > 0)
                    memcpy(both + m->clen, m->data, (size_t)m->dlen);
                free_msg(m);
                m->data = both;
                m->dlen = n;
                m->clen = -1;
            } else {
                if (!got) {
                    ot_complete(c, p, kStreamReadEvent, kEBADMSGErr, 0);
                    return;
                }
                break;
            }
        }
        uint32_t n = (uint32_t)bytes_of(m);
        if (n > len - got)
            n = len - got;
        if (n && buf)
            gput(buf + got, m->data, n);
        got += n;
        if ((int32_t)n < bytes_of(m) && !(s->rdopt & RMSGD)) {
            memmove(m->data, m->data + n, (size_t)(m->dlen - (int32_t)n));
            m->dlen -= (int32_t)n;
            break;
        }
        drop_first(s);
        if (s->rdopt & (RMSGD | RMSGN))
            break; /* message modes: one message per read */
    }
    ot_complete(c, p, kStreamReadEvent, (int32_t)got, 0);
}

/* OTStreamWrite(strm, buf, len): the bytes as a data message. */
static void s_StreamWrite(ppc_cpu *c)
{
    STREAM(p);
    uint32_t len = R(2);
    if (len > 0x100000) {
        ot_complete(c, p, kStreamWriteEvent, kERANGEErr, 0);
        return;
    }
    if (!len && !(p->st->wropt & SNDZERO)) {
        ot_complete(c, p, kStreamWriteEvent, 0, 0);
        return;
    }
    uint8_t *data = bb_malloc(len ? len : 1, BB_BYTES);
    if (!data) {
        ot_complete(c, p, kStreamWriteEvent, kENOSRErr, 0);
        return;
    }
    if (len)
        gget(data, R(1), len);
    int32_t r = send_down(p, NULL, -1, data, (int32_t)len, 0, false);
    bb_free(data);
    ot_complete(c, p, kStreamWriteEvent, r < 0 ? r : (int32_t)len, 0);
}

/* OTReadInfo: fType, fCommand, fFiller, fBytes, fError. */
static void put_read_info(gaddr ri, const smsg *m)
{
    if (!ri)
        return;
    wr32(ri, m->clen >= 0 ? (m->hipri ? M_PCPROTO : M_PROTO) : M_DATA);
    wr32(ri + 4, m->clen >= 4 ? be32get(m->ctl) : 0);
    wr32(ri + 8, 0);
    wr32(ri + 12, (uint32_t)((m->clen > 0 ? m->clen : 0) + bytes_of(m)));
    wr32(ri + 16, 0);
}

/* OTPeekMessage(strm, &readInfo): what the next message is. */
static void s_PeekMessage(ppc_cpu *c)
{
    STREAM(p);
    if (!p->st->nq) {
        RETURN((uint32_t)kOTNoDataErr);
        return;
    }
    put_read_info(R(1), &p->st->q[0]);
    RETURN(kOTNoError);
}

/* OTReadMessage(strm, &readInfo): the next message as an OTBuffer chain (the
 * control part, then the data), released with OTReleaseBuffer. */
static void s_ReadMessage(ppc_cpu *c)
{
    STREAM(p);
    struct ot_stream *s = p->st;
    if (!s->nq) {
        if (R(1))
            wr32(R(1) + 16, (uint32_t)kOTNoDataErr);
        RETURN(0);
        return;
    }
    smsg *m = &s->q[0];
    put_read_info(R(1), m);
    gaddr first = 0, last = 0;
    for (int part = 0; part < 2; part++) {
        int32_t n = part ? m->dlen : m->clen;
        if (n < 0)
            continue;
        gaddr b = ot_buffer_new(part ? m->data : m->ctl, (uint32_t)n);
        if (!b)
            break;
        wr8(b + 24, m->band);                                                    /* fBand */
        wr8(b + 25, part ? M_DATA : (m->hipri ? M_PCPROTO : M_PROTO));           /* fType */
        if (last)
            wr32(last + 8, b);
        else
            first = b;
        last = b;
    }
    drop_first(s);
    RETURN(first);
}

/* The bytes of an OTBuffer chain from (buffer, offset): fNext +8, fData
 * +12, fLen +16. */
static uint8_t *chain_bytes(gaddr b, uint32_t skip, int32_t *len)
{
    uint32_t total = 0;
    for (gaddr x = b; x; x = rd32(x + 8))
        total += rd32(x + 16);
    total = skip < total ? total - skip : 0;
    uint8_t *out = bb_malloc(total ? total : 1, BB_BYTES);
    uint32_t at = 0;
    for (gaddr x = b; x && out; x = rd32(x + 8)) {
        uint32_t n = rd32(x + 16);
        uint32_t from = skip < n ? skip : n;
        skip -= from;
        if (n > from)
            gget(out + at, rd32(x + 12) + from, n - from);
        at += n - from;
    }
    *len = (int32_t)total;
    return out;
}

static void release_chain(gaddr b)
{
    void (*rel)(ppc_cpu *) = cfm_export_fn("OTReleaseBuffer");
    if (!rel || !b)
        return;
    ppc_cpu t = { 0 };
    t.gpr[3] = b;
    rel(&t);
}

static void put_back(provider *p, gaddr buf, uint32_t skip)
{
    int32_t len;
    uint8_t *bytes = chain_bytes(buf, skip, &len);
    struct ot_stream *s = p->st;
    if (bytes && s->nq < MAX_QUEUE) {
        uint8_t type = buf ? rd8(buf + 25) : M_DATA;
        smsg m = { NULL, NULL, -1, -1, buf ? rd8(buf + 24) : 0, type == M_PCPROTO };
        if (type == M_DATA) {
            m.data = bytes;
            m.dlen = len;
        } else {
            m.ctl = bytes;
            m.clen = len;
        }
        memmove(&s->q[1], &s->q[0], sizeof s->q[0] * (size_t)s->nq);
        s->q[0] = m;
        s->nq++;
    } else {
        bb_free(bytes);
    }
    release_chain(buf);
}

/* OTPutBackBuffer(strm, buffer): the message read put back at the head. */
static void s_PutBackBuffer(ppc_cpu *c)
{
    STREAM_VOID(p);
    put_back(p, R(1), 0);
    c->pc = c->lr;
}

/* OTPutBackPartialBuffer(strm, OTBufferInfo *, buffer): what's left of it
 * from where the OTBufferInfo (fBuffer, fOffset) has got to. */
static void s_PutBackPartialBuffer(ppc_cpu *c)
{
    STREAM_VOID(p);
    gaddr info = R(1), buf = R(2);
    uint32_t skip = 0;
    if (info) {
        /* bytes in the buffers before the current one, then its offset */
        gaddr cur = rd32(info);
        for (gaddr x = buf; x && x != cur; x = rd32(x + 8))
            skip += rd32(x + 16);
        skip += rd32(info + 4);
    }
    put_back(p, buf, skip);
    c->pc = c->lr;
}

/* ---- Polling ---- */

static uint16_t poll_events(provider *p, uint16_t want)
{
    if (!p)
        return POLLNVAL;
    struct ot_stream *s = p->st;
    /* writable unless a module's queue below the head is full */
    uint16_t got = ot_kernel_canput((int)(p - ot_providers), 0) ? POLLOUT : 0;
    if (s->nq) {
        const smsg *m = &s->q[0];
        got |= m->hipri ? POLLPRI : (m->band ? POLLRDBAND : (POLLIN | POLLRDNORM));
        if (m->band && !m->hipri)
            got |= POLLIN;
    }
    if (s->hangup)
        got = (uint16_t)((got & ~POLLOUT) | POLLHUP);
    if (s->drv != D_PIPE || s->peer >= 0)
        got |= POLLWRBAND & want;
    return (uint16_t)(got & (want | POLLHUP | POLLERR | POLLNVAL));
}

/* PollRef: filler (4), events (2), revents (2), ref (4). */
static int32_t poll_once(gaddr fds, uint32_t n)
{
    int32_t ready = 0;
    for (uint32_t i = 0; i < n; i++) {
        gaddr pr = fds + 12 * i;
        gaddr ref = rd32(pr + 8);
        uint16_t got = ref ? poll_events(stream_of(ref), rd16(pr + 4)) : 0;
        wr16(pr + 6, got);
        if (got)
            ready++;
    }
    return ready;
}

/* OTStreamPoll(fds, nfds, timeout ms; -1 forever): the number ready. */
static void s_StreamPoll(ppc_cpu *c)
{
    gaddr fds = R(0);
    uint32_t n = R(1);
    int32_t timeout = (int32_t)R(2);
    if (!fds || n > 1024) {
        RETURN((uint32_t)kEINVALErr);
        return;
    }
    uint32_t start = rd32(LM_Ticks);
    int32_t ready;
    while (!(ready = poll_once(fds, n)) && timeout != 0 && !g_cpu->halted) {
        if (timeout > 0 && (rd32(LM_Ticks) - start) * 50 / 3 >= (uint32_t)timeout)
            break;
        if (drain_give_up()) /* made again when the machine goes on (its timeout starts again) */
            break;
        machine_pass_tick();
        opentransport_poll();
    }
    RETURN((uint32_t)ready);
}

/* OTAsyncStreamPoll(fds, nfds, timeout, proc, context): kPollEvent with
 * what's ready now. */
static void s_AsyncStreamPoll(ppc_cpu *c)
{
    gaddr fds = R(0);
    uint32_t n = R(1);
    if (!fds || n > 1024 || !n || !R(3)) {
        RETURN((uint32_t)kEINVALErr);
        return;
    }
    provider *p = stream_of(rd32(fds + 8));
    if (!p) {
        RETURN((uint32_t)kEBADFErr);
        return;
    }
    int32_t ready = poll_once(fds, n);
    if (!p->notifier) {
        p->notifier = R(3);
        p->context = R(4);
        p->m68k = ot_from_68k;
    }
    ot_post(p, kPollEvent, ready, fds);
    RETURN(kOTNoError);
}

/* ---- ioctl ---- */

static int find_module(struct ot_stream *s, const char *name)
{
    for (int i = 0; i < s->nmods; i++)
        if (!strcmp(s->mods[i], name))
            return i;
    return -1;
}

static void flush(struct ot_stream *s, int32_t how, int band, bool by_band)
{
    if (!(how & FLUSHR))
        return;
    for (int i = 0; i < s->nq;) {
        if (by_band && (s->q[i].hipri || s->q[i].band != band)) {
            i++;
            continue;
        }
        free_msg(&s->q[i]);
        memmove(&s->q[i], &s->q[i + 1], sizeof s->q[0] * (size_t)(s->nq - i - 1));
        s->nq--;
    }
}

/* TCP/IP's drivers, which take the socket ioctls for IP. */
static bool inet_driver(const char *name)
{
    return !strcmp(name, "ip") || !strcmp(name, "tcp") || !strcmp(name, "udp") || !strcmp(name, "rawip") ||
           !strcmp(name, "arp");
}

/* The driver's answer to an ioctl sent down to it (as I_STR's ic_cmd with
 * its data at buf, room bytes of it; or, room -1, a transparent one whose
 * argument is buf): the ioctl's result or an error, *len what the data
 * holds after. */
static int32_t driver_ioctl(provider *p, uint32_t cmd, gaddr buf, int32_t room, int32_t *len)
{
    struct ot_stream *s = p->st;
    if (s->drv == D_OTHER && ot_link_device(s->driver)) {
        int32_t r = ot_link_ioctl((int)(p - ot_providers), cmd, buf, room, len);
        if (r != kEINVALErr)
            return r;
    }
    if (s->drv == D_SAD && (cmd >> 8) == 'g')
        return sad_ioctl(cmd, buf);
    if (room >= 0 && (cmd == ND_GET || cmd == ND_SET))
        return nd_ioctl(s, cmd, buf, room, len);
    if (ot_ipif_sioc(cmd) && (inet_driver(s->driver) || (s->drv == D_OTHER && find_module(s, "ipm") >= 0))) {
        int32_t r = ot_ipif_ioctl(cmd, buf, room, len);
        LOGF(LOG_TRAPS, "OT: socket ioctl %04X on \"%s\" -> %d\n", cmd, s->driver, r);
        return r;
    }
    return kEINVALErr; /* no module or driver here takes it */
}

/* An endpoint's transport answering its named parameters (I_STR ND_GET and
 * ND_SET through OTIoctl): tcp's or udp's, as on a stream of the driver. */
static int32_t endpoint_nd(const provider *p, uint32_t cmd, gaddr buf, int32_t room, int32_t *len)
{
    if ((p->kind == P_TCP || p->kind == P_UDP) && ot_ipif_sioc(cmd))
        return ot_ipif_ioctl(cmd, buf, room, len); /* IP's, through the transport */
    if ((p->kind != P_TCP && p->kind != P_UDP) || room < 0 || (cmd != ND_GET && cmd != ND_SET))
        return kEINVALErr;
    struct ot_stream t;
    memset(&t, 0, sizeof t);
    snprintf(t.driver, sizeof t.driver, "%s", p->kind == P_UDP ? "udp" : "tcp");
    t.drv = D_TPI;
    return nd_ioctl(&t, cmd, buf, room, len);
}

int32_t ots_driver_ioctl(int i, uint32_t cmd, gaddr buf, int32_t room, int32_t *len)
{
    if (i < 0 || i >= MAX_PROVIDERS || !ot_providers[i].used)
        return kEINVALErr;
    if (!ot_providers[i].st) /* an endpoint's stream: its transport */
        return endpoint_nd(&ot_providers[i], cmd, buf, room, len);
    return driver_ioctl(&ot_providers[i], cmd, buf, room, len);
}

static void flush(struct ot_stream *s, int32_t how, int band, bool by_band);

void ots_head_flush(int i, int how, int band)
{
    if (i >= 0 && i < MAX_PROVIDERS && ot_providers[i].used && ot_providers[i].st)
        flush(ot_providers[i].st, how, band < 0 ? 0 : band, band >= 0);
}

/* The head told of a hangup (1), an error (2, with its errno), a signal
 * (3, with its number) or read options (4, from M_SETOPTS). */
void ots_head_event(int i, int what, int32_t arg)
{
    if (i < 0 || i >= MAX_PROVIDERS || !ot_providers[i].used || !ot_providers[i].st)
        return;
    provider *p = &ot_providers[i];
    struct ot_stream *s = p->st;
    switch (what) {
    case 1:
        s->hangup = true;
        ot_post(p, kSIGNALEVENT + kSIGHUP, 0, 0);
        break;
    case 2:
        s->hangup = true; /* the stream is unusable after an M_ERROR */
        ot_post(p, kSIGNALEVENT + kSIGHUP, arg, 0);
        break;
    case 3: ot_post(p, kSIGNALEVENT + (uint32_t)(arg & 0xFF), 0, 0); break;
    case 4: s->rdopt = (s->rdopt & ~0x77) | (arg & 0x77); break;
    }
}

/* ip's or arp's module pushed on a link stream (or popped): an interface
 * of IP's there, as ifconfig's plumbing made one (IPNetRouter's). */
static void ip_module(int pi, const char *name, bool pushed)
{
    struct ot_stream *s = ot_providers[pi].st;
    bool arp = !strcmp(name, "arpm");
    if (s && s->drv == D_OTHER && ot_link_device(s->driver) && (arp || !strcmp(name, "ipm")))
        ot_link_ip_module(pi, arp, pushed);
}

/* One STREAMS head ioctl: its result, or a negative error. */
static int32_t stream_ioctl(provider *p, uint32_t cmd, gaddr data)
{
    struct ot_stream *s = p->st;
    int pi = (int)(p - ot_providers);
    char name[NAMESZ];
    switch (cmd) {
    case I_NREAD:
        if (data)
            wr32(data, s->nq ? (uint32_t)bytes_of(&s->q[0]) : 0);
        return s->nq;
    case I_PUSH:
        cstr_at(data, name, sizeof name);
        if (s->nmods >= MAX_MODS || !name[0])
            return kEINVALErr;
        if (!in_list(known_modules, name)) {
            /* a module of the program's: opened in the kernel */
            bool driver = false;
            if (!ot_kernel_module(name, &driver) || driver)
                return kEINVALErr;
            int32_t r = ot_kernel_push(pi, name);
            if (r)
                return r;
        }
        memmove(s->mods[1], s->mods[0], sizeof s->mods[0] * (size_t)s->nmods);
        snprintf(s->mods[0], NAMESZ, "%s", name);
        s->nmods++;
        ip_module(pi, name, true);
        return 0;
    case I_POP:
        if (!s->nmods)
            return kEINVALErr;
        ip_module(pi, s->mods[0], false);
        if (!in_list(known_modules, s->mods[0]))
            ot_kernel_pop(pi);
        memmove(s->mods[0], s->mods[1], sizeof s->mods[0] * (size_t)--s->nmods);
        return 0;
    case I_LOOK:
        if (!s->nmods)
            return kEINVALErr;
        if (data)
            gput(data, s->mods[0], (uint32_t)strlen(s->mods[0]) + 1);
        return 0;
    case I_FIND:
        cstr_at(data, name, sizeof name);
        if (!name[0])
            return kEINVALErr;
        return find_module(s, name) >= 0;
    case I_LIST: {
        /* str_list: sl_nmods, sl_modlist -> str_mlist[] of 32-byte names,
         * the modules then the driver */
        int32_t total = s->nmods + 1;
        if (!data)
            return total;
        int32_t room = (int32_t)rd32(data);
        gaddr list = rd32(data + 4);
        if (room <= 0 || !list)
            return kEINVALErr;
        int32_t n = total < room ? total : room;
        for (int32_t i = 0; i < n; i++) {
            const char *nm = i < s->nmods ? s->mods[i] : s->driver;
            gmemset(list + 32 * (uint32_t)i, 0, 32);
            gput(list + 32 * (uint32_t)i, nm, (uint32_t)strlen(nm));
        }
        wr32(data, (uint32_t)n);
        return n < total ? 1 : 0;
    }
    case I_FLUSH:
        if (data & ~(uint32_t)(FLUSHR | FLUSHW))
            return kEINVALErr;
        flush(s, (int32_t)data, 0, false);
        ot_kernel_flush(pi, (int)data, -1); /* and down the modules */
        return 0;
    case I_FLUSHBAND: /* bandinfo: bi_pri (byte), bi_flag (long at +4) */
        if (!data)
            return kEINVALErr;
        flush(s, (int32_t)rd32(data + 4), rd8(data), true);
        ot_kernel_flush(pi, (int)rd32(data + 4), rd8(data));
        return 0;
    case I_SRDOPT:
        if ((data & 0x07) && (data & 0x07) != RNORM && (data & 0x07) != RMSGD && (data & 0x07) != RMSGN)
            return kEINVALErr;
        s->rdopt = (int32_t)((data & 0x07 ? data & 0x07 : (uint32_t)(s->rdopt & 0x07)) |
                             (data & 0x70 ? data & 0x70 : (uint32_t)(s->rdopt & 0x70)));
        return 0;
    case I_GRDOPT:
        if (data)
            wr32(data, (uint32_t)s->rdopt);
        return 0;
    case I_SWROPT:
        s->wropt = (int32_t)data;
        return 0;
    case I_GWROPT:
        if (data)
            wr32(data, (uint32_t)s->wropt);
        return 0;
    case I_SETSIG:
        s->sigs = (int32_t)data;
        return 0;
    case I_GETSIG:
        if (!s->sigs)
            return kEINVALErr;
        if (data)
            wr32(data, (uint32_t)s->sigs);
        return 0;
    case I_PEEK: { /* strpeek: ctlbuf, databuf, flags */
        if (!data)
            return kEINVALErr;
        if (!s->nq || ((rd32(data + 24) & RS_HIPRI) && !s->q[0].hipri))
            return 0;
        smsg *m = &s->q[0];
        bool more;
        put_part(data, m->ctl, m->clen, &more);
        put_part(data + 12, m->data, m->dlen, &more);
        wr32(data + 24, m->hipri ? RS_HIPRI : 0);
        return 1;
    }
    case I_ATMARK:
        if (data != ANYMARK && data != LASTMARK)
            return kEINVALErr;
        return 0; /* nothing here marks messages */
    case I_CKBAND:
        for (int i = 0; i < s->nq; i++)
            if (!s->q[i].hipri && s->q[i].band == (uint8_t)data)
                return 1;
        return 0;
    case I_GETBAND:
        if (!s->nq)
            return kENODATAErr;
        if (data)
            wr32(data, s->q[0].band);
        return 0;
    case I_CANPUT:
        if (data > 255)
            return kEINVALErr;
        return !s->hangup && ot_kernel_canput(pi, (int)data);
    case I_SETCLTIME:
        if (!data)
            return kEINVALErr;
        s->cltime = (int32_t)rd32(data);
        return 0;
    case I_GETCLTIME:
        if (data)
            wr32(data, (uint32_t)s->cltime);
        return 0;
    case I_SETDELAY: /* blocking status */
        p->blocking = data != 0;
        return 0;
    case I_GETDELAY:
        return p->blocking;
    case I_RUN_QUEUES:
        ot_kernel_poll(); /* the STREAMS service routines */
        opentransport_poll();
        return 0;
    case I_OTGetMiscellaneousEvents:
        s->misc_events = data != 0;
        return 0;
    case I_STR: { /* strioctl: ic_cmd, ic_timout, ic_len, ic_dp */
        if (!data)
            return kEINVALErr;
        uint32_t sub = rd32(data);
        /* a head ioctl sent as I_STR is still the head's */
        if ((sub >> 8) == 'A' && sub != I_STR)
            return stream_ioctl(p, sub, rd32(data + 12));
        if (ot_kernel_is_linked(pi))
            return kEINVALErr;
        if (ot_kernel_has_chain(pi)) /* down through the modules */
            return ot_kernel_strioctl(pi, data);
        int32_t len = (int32_t)rd32(data + 8);
        int32_t r = driver_ioctl(p, sub, rd32(data + 12), len, &len);
        if (r >= 0 && len >= 0 && (sub == ND_GET || sub == ND_SET || ot_ipif_sioc(sub)))
            wr32(data + 8, (uint32_t)len);
        return r;
    }
    case I_SAD_SAP:
    case I_SAD_GAP:
    case I_SAD_VML: return s->drv == D_SAD ? sad_ioctl(cmd, data) : kEINVALErr;
    case I_LINK:
    case I_PLINK: {
        /* the lower stream under this one's driver: a multiplexor, IP (which
         * takes link streams) or a driver of the program's */
        provider *lower = stream_of(data);
        if (!lower || lower == p)
            return kEBADFErr;
        if (s->drv != D_GUEST && strcmp(s->driver, "ip"))
            return kEINVALErr;
        return ot_kernel_link(pi, (int)(lower - ot_providers), cmd == I_PLINK);
    }
    case I_UNLINK:
    case I_PUNLINK: return ot_kernel_unlink(pi, (int32_t)data, cmd == I_PUNLINK);
    case I_SENDFD:
    case I_RECVFD:
    case I_FDINSERT: return s->drv == D_PIPE ? kEINVALErr : kENXIOErr;
    default:
        /* not the head's: a transparent ioctl for the modules and driver */
        if (ot_kernel_has_chain(pi) && !ot_kernel_is_linked(pi) && (cmd >> 8) != 'A')
            return ot_kernel_ioctl(pi, cmd, data);
        if ((cmd >> 8) != 'A' && s->drv == D_OTHER && ot_link_device(s->driver)) {
            int32_t len = -1; /* the link driver's own (framing, raw mode) */
            return driver_ioctl(p, cmd, data, -1, &len);
        }
        if (ot_ipif_sioc(cmd)) { /* a socket ioctl for IP, its argument the ifreq */
            int32_t len = -1;
            return driver_ioctl(p, cmd, data, -1, &len);
        }
        return kEINVALErr;
    }
}

/* OTStreamIoctl(strm, cmd, data) */
static void s_StreamIoctl(ppc_cpu *c)
{
    STREAM(p);
    int32_t r = stream_ioctl(p, R(1), R(2));
    if (R(1) == I_PUSH || R(1) == I_FIND) {
        char m[NAMESZ];
        cstr_at(R(2), m, sizeof m);
        LOGF(LOG_TRAPS, "OT: ioctl %04X \"%s\" on \"%s\" -> %d\n", R(1), m, p->st->driver, r);
    } else if (R(1) == I_STR && R(2)) {
        char arg[40];
        cstr_at(rd32(R(2) + 12), arg, sizeof arg);
        LOGF(LOG_TRAPS, "OT: ioctl I_STR %04X (%d bytes, \"%s\") on \"%s\" -> %d\n", rd32(R(2)), rd32(R(2) + 8), arg,
             p->st->driver, r);
    } else {
        LOGF(LOG_TRAPS, "OT: ioctl %04X on \"%s\" -> %d\n", R(1), p->st->driver, r);
    }
    if (p->async)
        ot_post(p, kStreamIoctlEvent, r, R(2));
    RETURN(p->async ? kOTNoError : (uint32_t)r);
}

/* OTIoctl on a stream (opentransport.c hands streams on to here). */
int32_t ot_stream_ioctl(provider *p, uint32_t cmd, gaddr data) { return stream_ioctl(p, cmd, data); }

/* ---- Modules on endpoints ---- */

/* The modules OTAPRegisterAutoPushOnTCP and ...OnUDP named (the "OT
 * AutoPush Support" extension's library, which is ours): pushed on every
 * TCP or UDP stream opened after. */
enum { MAX_OTAP = 8 };
static char otap[2][MAX_OTAP][NAMESZ];

static int otap_find(int which, const char *name)
{
    for (int i = 0; i < MAX_OTAP; i++)
        if (otap[which][i][0] && !strcmp(otap[which][i], name))
            return i;
    return -1;
}

/* OTAPRegisterAutoPushOnTCP(moduleName) and the rest. */
static void otap_register(ppc_cpu *c, int which)
{
    char name[NAMESZ];
    cstr_at(R(0), name, sizeof name);
    if (!module_known(name)) {
        RETURN((uint32_t)kENOENTErr);
        return;
    }
    if (otap_find(which, name) >= 0) {
        RETURN((uint32_t)kEEXISTErr);
        return;
    }
    for (int i = 0; i < MAX_OTAP; i++)
        if (!otap[which][i][0]) {
            snprintf(otap[which][i], NAMESZ, "%s", name);
            LOGF(LOG_TRAPS, "OT: \"%s\" autopushed on %s\n", name, which ? "UDP" : "TCP");
            RETURN(kOTNoError);
            return;
        }
    RETURN((uint32_t)kENOSRErr);
}

static void otap_unregister(ppc_cpu *c, int which)
{
    char name[NAMESZ];
    cstr_at(R(0), name, sizeof name);
    int i = otap_find(which, name);
    if (i < 0) {
        RETURN((uint32_t)kENOENTErr);
        return;
    }
    otap[which][i][0] = 0;
    RETURN(kOTNoError);
}

static void s_APRegisterTCP(ppc_cpu *c) { otap_register(c, 0); }
static void s_APRegisterUDP(ppc_cpu *c) { otap_register(c, 1); }
static void s_APUnregisterTCP(ppc_cpu *c) { otap_unregister(c, 0); }
static void s_APUnregisterUDP(ppc_cpu *c) { otap_unregister(c, 1); }

/* The modules on a new endpoint: the ones autopushed on its transport
 * ("sad"'s, then OT AutoPush Support's), then the configuration's above
 * the transport ("OTSessionWatcher,tcp"), the nearest the transport first.
 * Open Transport's own modules (tilisten ...) are there as they are. */
void ot_endpoint_modules(provider *p, const char *config)
{
    if (p->kind != P_TCP && p->kind != P_UDP)
        return;
    int i = (int)(p - ot_providers);
    int which = p->kind == P_UDP;
    const char *dev = which ? "udp" : "tcp";
    char want[MAX_MODS * 2][NAMESZ];
    int n = 0;
    int ap = autopush_of(dev);
    for (int k = 0; ap >= 0 && k < autopush[ap].npush && n < MAX_MODS; k++)
        snprintf(want[n++], NAMESZ, "%s", autopush[ap].list[k]);
    for (int k = 0; k < MAX_OTAP && n < MAX_MODS; k++)
        if (otap[which][k][0])
            snprintf(want[n++], NAMESZ, "%s", otap[which][k]);
    /* the configuration's elements, the transport last */
    char elems[MAX_MODS + 1][NAMESZ];
    int ne = 0;
    for (const char *c = config; c && *c && ne <= MAX_MODS;) {
        size_t len = 0;
        int depth = 0;
        while (c[len] && (depth || c[len] != ',')) {
            depth += c[len] == '(' ? 1 : c[len] == ')' ? -1 : 0;
            len++;
        }
        char e[NAMESZ];
        snprintf(e, sizeof e, "%.*s", (int)(len < NAMESZ - 1 ? len : NAMESZ - 1), c);
        e[strcspn(e, "(:")] = 0;
        snprintf(elems[ne++], NAMESZ, "%s", e);
        c += len;
        if (*c == ',')
            c++;
    }
    for (int k = ne - 2; k >= 0 && n < MAX_MODS * 2; k--)
        snprintf(want[n++], NAMESZ, "%s", elems[k]);
    for (int k = 0; k < n; k++) {
        if (in_list(known_modules, want[k]) || !module_known(want[k]))
            continue;
        if (!ot_kernel_chain(i))
            return;
        int32_t r = ot_kernel_push(i, want[k]);
        LOGF(LOG_TRAPS, "OT: module \"%s\" on endpoint %d (%s) -> %d\n", want[k], i, dev, r);
    }
}

/* OTIoctl on an endpoint: the STREAMS head ioctls for its modules (push,
 * pop, look, find, I_STR and the modules' own).  False if not one of them. */
bool ot_endpoint_ioctl(provider *p, uint32_t cmd, gaddr data, int32_t *result)
{
    int i = (int)(p - ot_providers);
    char name[NAMESZ];
    char names[MAX_MODS][32];
    int n = ot_kernel_names(i, names, MAX_MODS);
    switch (cmd) {
    case I_PUSH: {
        cstr_at(data, name, sizeof name);
        bool driver = false;
        if (in_list(known_modules, name))
            *result = 0;
        else if (!ot_kernel_module(name, &driver) || driver || n >= MAX_MODS || !ot_kernel_chain(i))
            *result = kEINVALErr;
        else
            *result = ot_kernel_push(i, name);
        return true;
    }
    case I_POP:
        if (!n) {
            *result = kEINVALErr;
            return true;
        }
        ot_kernel_pop(i);
        *result = 0;
        return true;
    case I_LOOK:
        if (!n) {
            *result = kEINVALErr;
            return true;
        }
        if (data)
            gput(data, names[0], (uint32_t)strlen(names[0]) + 1);
        *result = 0;
        return true;
    case I_FIND:
        cstr_at(data, name, sizeof name);
        *result = 0;
        for (int k = 0; k < n; k++)
            if (!strcmp(names[k], name))
                *result = 1;
        return true;
    case I_STR:
        if (!data)
            return false;
        if (ot_kernel_has_chain(i)) {
            *result = ot_kernel_strioctl(i, data);
            return true;
        } else {
            uint32_t sub = rd32(data);
            int32_t len = (int32_t)rd32(data + 8);
            if (sub != ND_GET && sub != ND_SET && !ot_ipif_sioc(sub))
                return false;
            *result = endpoint_nd(p, sub, rd32(data + 12), len, &len);
            if (*result >= 0)
                wr32(data + 8, (uint32_t)len);
            return true;
        }
    default:
        if (!ot_kernel_has_chain(i) && ot_ipif_sioc(cmd) && (p->kind == P_TCP || p->kind == P_UDP)) {
            int32_t len = -1; /* transparent: data points to the ifreq (or rtentry, arpreq) */
            *result = ot_ipif_ioctl(cmd, data, -1, &len);
            return true;
        }
        if (!ot_kernel_has_chain(i) || (cmd >> 8) == 'A')
            return false;
        *result = ot_kernel_ioctl(i, cmd, data);
        return true;
    }
}

/* A TPI message for the modules on an endpoint, made from the call or
 * event: the primitive's words, then the address (an InetAddress) where
 * it has one, and the data. */
void ot_endpoint_tap(provider *p, bool down, uint32_t prim, const struct sockaddr_in *sa, uint32_t word,
                     const uint8_t *data, int32_t dlen)
{
    int i = (int)(p - ot_providers);
    if (!ot_kernel_has_chain(i))
        return;
    uint8_t ctl[64];
    memset(ctl, 0, sizeof ctl);
    be32put(ctl, prim);
    uint32_t fixed = 4, alen_at = 0, extra_at = 0;
    bool hipri = false;
    switch (prim) {
    case TPI_BIND_REQ:
    case TPI_BIND_ACK: fixed = 16; alen_at = 4; extra_at = 12; hipri = prim == TPI_BIND_ACK; break;
    case TPI_CONN_REQ:
    case TPI_CONN_CON:
    case TPI_UNITDATA_REQ:
    case TPI_UNITDATA_IND: fixed = 20; alen_at = 4; break;
    case TPI_CONN_IND: fixed = 24; alen_at = 4; extra_at = 20; break;
    case TPI_CONN_RES: fixed = 20; extra_at = 16; break;
    case TPI_DATA_REQ:
    case TPI_DATA_IND:
    case TPI_EXDATA_REQ:
    case TPI_EXDATA_IND: fixed = 8; extra_at = 4; break;
    case TPI_DISCON_REQ: fixed = 8; extra_at = 4; break;
    case TPI_DISCON_IND: fixed = 12; extra_at = 4; break;
    case TPI_OK_ACK: fixed = 8; extra_at = 4; hipri = true; break;
    default: break;
    }
    uint32_t clen = fixed;
    if (alen_at && sa) {
        be32put(ctl + alen_at, 16);
        be32put(ctl + alen_at + 4, fixed);
        uint8_t *a = ctl + fixed;
        a[0] = 0;
        a[1] = 2; /* AF_INET */
        memcpy(a + 2, &sa->sin_port, 2);
        memcpy(a + 4, &sa->sin_addr.s_addr, 4);
        clen += 16;
    }
    if (extra_at)
        be32put(ctl + extra_at, word);
    if (prim == TPI_DISCON_IND)
        be32put(ctl + 8, 0); /* SEQ_number */
    if (down)
        ot_kernel_send(i, ctl, (int32_t)clen, data, dlen, 0, hipri);
    else
        ot_kernel_up(i, ctl, (int32_t)clen, data, dlen, 0, hipri);
}

/* ---- Endpoints on a program's own TPI driver ----
 * OTOpenEndpoint on a configuration naming a driver of the program's
 * (IPNetMonitor's "Proxy"): a stream on the driver, its head the
 * endpoint's, the client calls made TPI requests to the driver and its
 * acknowledgements and indications taken from the head. */

enum {
    TPI_INFO_REQ = 107, TPI_OPTMGMT_REQ = 108, TPI_ERROR_ACK = 127, TPI_INFO_ACK = 129, TPI_OPTMGMT_ACK = 131,
    TPI_UDERROR_IND = 134, TSYSERR = 8,
};

static uint32_t prim_of(const smsg *m) { return m->clen >= 4 ? be32get(m->ctl) : 0xFFFFFFFFu; }

static void tpi_event(provider *p, const smsg *m)
{
    uint32_t ev = 0;
    switch (prim_of(m)) {
    case TPI_DATA_IND:
    case TPI_UNITDATA_IND: ev = T_DATA; break;
    case TPI_EXDATA_IND: ev = T_EXDATA; break;
    case TPI_CONN_CON: ev = T_CONNECT; break;
    case TPI_CONN_IND: ev = T_LISTEN; break;
    case TPI_DISCON_IND: ev = T_DISCONNECT; break;
    case TPI_ORDREL_IND: ev = T_ORDREL; break;
    case TPI_UDERROR_IND: ev = T_UDERR; break;
    default:
        if (m->clen < 0)
            ev = T_DATA; /* data with no primitive */
        break;
    }
    if (ev)
        ot_post(p, ev, 0, 0);
}

/* The queued message that answers a request: an acknowledgement of one of
 * the primitives wanted, or T_ERROR_ACK.  Waits for it (the driver may
 * answer from its service routine); its index, or -1. */
static int tpi_wait_ack(provider *p, uint32_t want1, uint32_t want2)
{
    for (int guard = 0; guard < 100000; guard++) {
        struct ot_stream *s = p->st;
        if (!p->used || !s)
            return -1;
        for (int k = 0; k < s->nq; k++) {
            uint32_t pr = prim_of(&s->q[k]);
            if (pr == want1 || pr == want2 || pr == TPI_ERROR_ACK)
                return k;
        }
        if (g_cpu->halted || drain_give_up() || s->hangup)
            return -1;
        machine_pass_tick();
        opentransport_poll();
        ot_kernel_poll();
        if (guard > 15 * 60)
            return -1; /* no answer in 15 seconds */
    }
    return -1;
}

static void drop_at(struct ot_stream *s, int k)
{
    free_msg(&s->q[k]);
    memmove(&s->q[k], &s->q[k + 1], sizeof s->q[0] * (size_t)(s->nq - k - 1));
    s->nq--;
}

/* The error an acknowledgement carries (0 for one that isn't T_ERROR_ACK). */
static int32_t tpi_error(const smsg *m)
{
    if (prim_of(m) != TPI_ERROR_ACK || m->clen < 16)
        return 0;
    uint32_t tli = be32get(m->ctl + 8), unix_err = be32get(m->ctl + 12);
    return tli == TSYSERR ? -3199 - (int32_t)unix_err : -3149 - (int32_t)tli;
}

/* A request sent and its answer awaited: 0, or an error; *k the answer. */
static int32_t tpi_request_ack(provider *p, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen,
                               uint32_t want1, uint32_t want2, int *k)
{
    *k = -1;
    int32_t r = send_down(p, ctl, clen, data, dlen, 0, false);
    if (r)
        return r;
    *k = tpi_wait_ack(p, want1, want2);
    if (*k < 0)
        return -3270; /* kETIMEErr */
    return tpi_error(&p->st->q[*k]);
}

/* A part of a TPI message (length, offset) into a TNetbuf. */
static void tpi_part_to_netbuf(gaddr nb, const smsg *m, uint32_t at)
{
    if (!nb)
        return;
    uint32_t len = m->clen >= (int32_t)(at + 8) ? be32get(m->ctl + at) : 0;
    uint32_t off = m->clen >= (int32_t)(at + 8) ? be32get(m->ctl + at + 4) : 0;
    if (off + len > (uint32_t)m->clen)
        len = 0;
    uint32_t room = rd32(nb), n = len < room ? len : room;
    if (n && rd32(nb + 8))
        gput(rd32(nb + 8), m->ctl + off, n);
    wr32(nb + 4, n);
}

/* A primitive with up to two netbuf parts after its fixed words. */
static int32_t tpi_build(uint8_t *ctl, size_t room, uint32_t prim, uint32_t fixed, gaddr nb1, uint32_t at1, gaddr nb2,
                         uint32_t at2)
{
    memset(ctl, 0, fixed);
    be32put(ctl, prim);
    uint32_t used = fixed;
    gaddr nbs[2] = { nb1, nb2 };
    uint32_t ats[2] = { at1, at2 };
    for (int i = 0; i < 2; i++) {
        if (!ats[i])
            continue;
        uint32_t len = nbs[i] ? rd32(nbs[i] + 4) : 0;
        if (len > room - used)
            len = (uint32_t)(room - used);
        be32put(ctl + ats[i], len);
        be32put(ctl + ats[i] + 4, len ? used : 0);
        if (len && rd32(nbs[i] + 8))
            gget(ctl + used, rd32(nbs[i] + 8), len);
        used += len;
    }
    return (int32_t)used;
}

/* OTOpenEndpoint on a program's TPI driver: the provider, or -1 (err). */
int ot_tpi_endpoint_open(const char *config, gaddr info, int32_t *err)
{
    *err = kOTNoError;
    char drv[NAMESZ];
    top_name(config, drv);
    bool driver = false;
    if (driver_known(drv, &(drv_kind){ D_OTHER }) || !ot_kernel_module(drv, &driver) || !driver)
        return -1;
    int i = open_stream(drv, err);
    if (i < 0)
        return -1;
    provider *p = &ot_providers[i];
    p->st->tpi_ep = true;
    p->st->tpi_state = T_UNBND;
    p->blocking = true;
    if (info) {
        uint8_t req[4];
        be32put(req, TPI_INFO_REQ);
        int k;
        int32_t r = tpi_request_ack(p, req, 4, NULL, -1, TPI_INFO_ACK, TPI_INFO_ACK, &k);
        gmemset(info, 0, 32);
        if (!r && k >= 0 && p->st->q[k].clen >= 44) {
            const uint8_t *a = p->st->q[k].ctl;
            /* TEndpointInfo: addr, options, tsdu, etsdu, connect, discon, servtype, flags */
            wr32(info + 0, be32get(a + 20));
            wr32(info + 4, be32get(a + 24));
            wr32(info + 8, be32get(a + 4));
            wr32(info + 12, be32get(a + 8));
            wr32(info + 16, be32get(a + 12));
            wr32(info + 20, be32get(a + 16));
            wr32(info + 24, be32get(a + 32));
            wr32(info + 28, be32get(a + 40));
        }
        if (k >= 0)
            drop_at(p->st, k);
    }
    LOGF(LOG_TRAPS, "OT: endpoint %d on the program's driver \"%s\"\n", i, drv);
    *err = kOTNoError;
    return i;
}

bool ot_tpi_endpoint(const provider *p) { return p->kind == P_STREAM && p->st && p->st->tpi_ep; }

/* The first queued message of a kind the receiving calls take. */
static int tpi_first(struct ot_stream *s, uint32_t prim)
{
    for (int k = 0; k < s->nq; k++)
        if (prim_of(&s->q[k]) == prim || (prim == TPI_DATA_IND && s->q[k].clen < 0))
            return k;
    return -1;
}

static int tpi_wait_ind(provider *p, uint32_t prim)
{
    int k = tpi_first(p->st, prim);
    while (k < 0 && p->blocking && !p->async && wait_for_msg(p)) {
        k = tpi_first(p->st, prim);
        if (k < 0) {
            if (!ot_wait_slice(p))
                break;
            opentransport_poll();
        }
    }
    return k;
}

/* The client's endpoint calls on such an endpoint (fn: opentransport.c's
 * routine for the call). */
void ot_tpi_call(ppc_cpu *c, provider *p, const char *fn)
{
    struct ot_stream *s = p->st;
    uint8_t ctl[512];
    int k = -1;
    int32_t r;
    if (!strcmp(fn, "ot_Bind")) { /* TBind: addr netbuf, qlen */
        gaddr req = R(1), ret = R(2);
        int32_t n = tpi_build(ctl, sizeof ctl, TPI_BIND_REQ, 16, req, 4, 0, 0);
        be32put(ctl + 12, req ? rd32(req + 12) : 0);
        r = tpi_request_ack(p, ctl, n, NULL, -1, TPI_BIND_ACK, TPI_BIND_ACK, &k);
        if (!r && k >= 0) {
            tpi_part_to_netbuf(ret, &s->q[k], 4);
            if (ret && s->q[k].clen >= 16)
                wr32(ret + 12, be32get(s->q[k].ctl + 12));
            s->tpi_state = T_IDLE;
        }
        if (k >= 0)
            drop_at(s, k);
        ot_complete(c, p, T_BINDCOMPLETE, r, ret);
    } else if (!strcmp(fn, "ot_Unbind")) {
        be32put(ctl, TPI_UNBIND_REQ);
        r = tpi_request_ack(p, ctl, 4, NULL, -1, TPI_OK_ACK, TPI_OK_ACK, &k);
        if (k >= 0)
            drop_at(s, k);
        if (!r)
            s->tpi_state = T_UNBND;
        ot_complete(c, p, T_UNBINDCOMPLETE, r, 0);
    } else if (!strcmp(fn, "o_OptionManagement")) { /* TOptMgmt: opt netbuf, flags */
        gaddr req = R(1), ret = R(2);
        int32_t n = tpi_build(ctl, sizeof ctl, TPI_OPTMGMT_REQ, 16, req, 4, 0, 0);
        be32put(ctl + 12, req ? rd32(req + 12) : 0);
        r = tpi_request_ack(p, ctl, n, NULL, -1, TPI_OPTMGMT_ACK, TPI_OPTMGMT_ACK, &k);
        if (!r && k >= 0) {
            tpi_part_to_netbuf(ret, &s->q[k], 4);
            if (ret && s->q[k].clen >= 16)
                wr32(ret + 12, be32get(s->q[k].ctl + 12));
        }
        if (k >= 0)
            drop_at(s, k);
        ot_complete(c, p, T_OPTMGMTCOMPLETE, r, ret);
    } else if (!strcmp(fn, "ot_Connect")) { /* TCall: addr, opt, udata, sequence */
        gaddr snd = R(1);
        int32_t n = tpi_build(ctl, sizeof ctl, TPI_CONN_REQ, 20, snd, 4, snd ? snd + 12 : 0, 12);
        r = tpi_request_ack(p, ctl, n, NULL, -1, TPI_OK_ACK, TPI_CONN_CON, &k);
        if (k >= 0 && prim_of(&s->q[k]) == TPI_OK_ACK)
            drop_at(s, k);
        if (!r)
            s->tpi_state = T_OUTCON;
        RETURN((uint32_t)(r ? r : kOTNoDataErr)); /* T_CONNECT comes */
    } else if (!strcmp(fn, "ot_RcvConnect")) {
        k = tpi_wait_ind(p, TPI_CONN_CON);
        if (k < 0) {
            RETURN((uint32_t)kOTNoDataErr);
            return;
        }
        tpi_part_to_netbuf(R(1), &s->q[k], 4);
        drop_at(s, k);
        s->tpi_state = T_DATAXFER;
        RETURN(kOTNoError);
    } else if (!strcmp(fn, "ot_Snd")) {
        uint32_t n = ot_data_len(R(1), R(2));
        uint8_t *d = bb_malloc(n ? n : 1, BB_BYTES);
        if (!d) {
            RETURN((uint32_t)kOTOutOfMemoryErr);
            return;
        }
        ot_data_get(d, R(1), R(2), n);
        be32put(ctl, (R(3) & T_EXPEDITED) ? TPI_EXDATA_REQ : TPI_DATA_REQ);
        be32put(ctl + 4, (R(3) & T_MORE) ? 1 : 0);
        r = send_down(p, ctl, 8, d, (int32_t)n, 0, false);
        bb_free(d);
        RETURN(r ? (uint32_t)r : n);
    } else if (!strcmp(fn, "ot_Rcv")) {
        k = tpi_wait_ind(p, TPI_DATA_IND);
        if (k < 0) {
            RETURN((uint32_t)kOTNoDataErr);
            return;
        }
        smsg *m = &s->q[k];
        uint32_t want = R(2), have = (uint32_t)bytes_of(m), n = have < want ? have : want;
        if (n && R(1))
            gput(R(1), m->data, n);
        bool more = (m->clen >= 8 && be32get(m->ctl + 4)) || n < have;
        if (R(3))
            wr32(R(3), more ? T_MORE : 0);
        if (n < have) {
            memmove(m->data, m->data + n, have - n);
            m->dlen -= (int32_t)n;
        } else {
            drop_at(s, k);
        }
        RETURN(n);
    } else if (!strcmp(fn, "ot_SndUData")) { /* TUnitData: addr, opt, udata */
        gaddr ud = R(1);
        int32_t n = tpi_build(ctl, sizeof ctl, TPI_UNITDATA_REQ, 20, ud, 4, ud ? ud + 12 : 0, 12);
        uint32_t dn = ud ? ot_data_len(rd32(ud + 32), rd32(ud + 28)) : 0;
        uint8_t *d = bb_malloc(dn ? dn : 1, BB_BYTES);
        if (d && ud)
            ot_data_get(d, rd32(ud + 32), rd32(ud + 28), dn);
        r = d ? send_down(p, ctl, n, d, (int32_t)dn, 0, false) : kOTOutOfMemoryErr;
        bb_free(d);
        RETURN((uint32_t)r);
    } else if (!strcmp(fn, "ot_RcvUData")) {
        gaddr ud = R(1);
        if (R(2))
            wr32(R(2), 0);
        k = tpi_wait_ind(p, TPI_UNITDATA_IND);
        if (k < 0) {
            RETURN((uint32_t)kOTNoDataErr);
            return;
        }
        smsg *m = &s->q[k];
        tpi_part_to_netbuf(ud, m, 4);
        tpi_part_to_netbuf(ud ? ud + 12 : 0, m, 12);
        if (ud) {
            uint32_t room = rd32(ud + 24), n = (uint32_t)bytes_of(m) < room ? (uint32_t)bytes_of(m) : room;
            if (n && rd32(ud + 32))
                gput(rd32(ud + 32), m->data, n);
            wr32(ud + 28, n);
        }
        drop_at(s, k);
        RETURN(kOTNoError);
    } else if (!strcmp(fn, "ot_Look")) {
        uint32_t ev = 0;
        for (int q = 0; q < s->nq && !ev; q++) {
            switch (prim_of(&s->q[q])) {
            case TPI_DISCON_IND: ev = T_DISCONNECT; break;
            case TPI_CONN_CON: ev = T_CONNECT; break;
            case TPI_CONN_IND: ev = T_LISTEN; break;
            case TPI_ORDREL_IND: ev = T_ORDREL; break;
            case TPI_EXDATA_IND: ev = T_EXDATA; break;
            case TPI_UDERROR_IND: ev = T_UDERR; break;
            case TPI_DATA_IND:
            case TPI_UNITDATA_IND: ev = T_DATA; break;
            default: ev = s->q[q].clen < 0 ? T_DATA : 0; break;
            }
        }
        RETURN(ev);
    } else if (!strcmp(fn, "ot_SndDisconnect") || !strcmp(fn, "ot_SndOrderlyDisconnect")) {
        bool abort = !strcmp(fn, "ot_SndDisconnect");
        be32put(ctl, abort ? TPI_DISCON_REQ : TPI_ORDREL_REQ);
        be32put(ctl + 4, 0);
        if (abort) {
            r = tpi_request_ack(p, ctl, 8, NULL, -1, TPI_OK_ACK, TPI_OK_ACK, &k);
            if (k >= 0)
                drop_at(s, k);
            s->tpi_state = T_IDLE;
            ot_complete(c, p, T_DISCONNECTCOMPLETE, r, R(1));
        } else {
            r = send_down(p, ctl, 4, NULL, -1, 0, false);
            s->tpi_state = s->tpi_state == T_INREL ? T_IDLE : T_OUTREL;
            RETURN((uint32_t)r);
        }
    } else if (!strcmp(fn, "ot_RcvDisconnect") || !strcmp(fn, "ot_RcvOrderlyDisconnect")) {
        bool abort = !strcmp(fn, "ot_RcvDisconnect");
        k = tpi_first(s, abort ? TPI_DISCON_IND : TPI_ORDREL_IND);
        if (k < 0) {
            RETURN((uint32_t)(abort ? kOTNoDisconnectErr : kOTNoReleaseErr));
            return;
        }
        if (abort && R(1) && s->q[k].clen >= 8)
            wr32(R(1) + 12, be32get(s->q[k].ctl + 4)); /* TDiscon: udata, reason */
        drop_at(s, k);
        s->tpi_state = abort ? T_IDLE : (s->tpi_state == T_OUTREL ? T_IDLE : T_INREL);
        RETURN(kOTNoError);
    } else if (!strcmp(fn, "ot_GetEndpointState")) {
        RETURN((uint32_t)s->tpi_state);
    } else if (!strcmp(fn, "ot_CountDataBytes")) {
        k = tpi_first(s, TPI_DATA_IND);
        if (R(1))
            wr32(R(1), k >= 0 ? (uint32_t)bytes_of(&s->q[k]) : 0);
        RETURN(k >= 0 ? kOTNoError : kOTNoDataErr);
    } else {
        RETURN((uint32_t)kOTNotSupportedErr);
    }
}

/* ---- Streams and providers ---- */

static int32_t to_endpoint(provider *p, gaddr *ref)
{
    *ref = 0;
    struct ot_stream *s = p->st;
    if (s->drv != D_TPI)
        return kOTBadConfigurationErr;
    gaddr cfg = tb_NewPtr(NAMESZ, false, true);
    if (!cfg)
        return kOTOutOfMemoryErr;
    gput(cfg, s->driver, (uint32_t)strlen(s->driver));
    void (*open)(ppc_cpu *) = cfm_export_fn("OTOpenEndpoint");
    gaddr errp = tb_NewPtr(4, false, true);
    ppc_cpu t = { 0 };
    t.gpr[3] = cfg;
    t.gpr[6] = errp;
    if (open && errp)
        open(&t);
    int32_t err = errp ? (int32_t)rd32(errp) : kOTOutOfMemoryErr;
    if (errp)
        tb_DisposePtr(errp);
    tb_DisposePtr(cfg);
    if (err == kOTNoError && t.gpr[3]) {
        *ref = t.gpr[3];
        provider *e = ot_provider_of(*ref);
        if (e) {
            e->async = p->async;
            e->blocking = p->blocking;
            e->notifier = p->notifier;
            e->context = p->context;
            e->m68k = p->m68k;
        }
        stream_free(p);
        ot_close_provider(p);
    }
    return err;
}

/* OTOpenEndpointOnStream(strm, &err[, client]) and OTOpenProviderOnStream:
 * the stream becomes an endpoint of its transport. */
static void s_OpenEndpointOnStream(ppc_cpu *c)
{
    provider *p = stream_of(R(0));
    gaddr ref = 0;
    int32_t err = p ? to_endpoint(p, &ref) : kOTBadReferenceErr;
    if (R(1))
        wr32(R(1), (uint32_t)err);
    RETURN(ref);
}

/* OTRemoveStreamFromProvider(ref): the provider's stream, as a raw stream. */
static void s_RemoveStreamFromProvider(ppc_cpu *c)
{
    provider *e = ot_provider_of(R(0));
    if (!e || e->kind == P_STREAM) {
        RETURN(e ? R(0) : 0);
        return;
    }
    static const char *const names[] = { [P_TCP] = "tcp", [P_UDP] = "udp", [P_INET_SERVICES] = "dnr",
                                         [P_STREAM] = "", [P_DDP] = "ddp", [P_ATP] = "atp", [P_ADSP] = "adsp",
                                         [P_AT_SERVICES] = "atlk", [P_NBP_MAPPER] = "nbp", [P_PAP] = "pap",
                                         [P_ASP] = "asp" };
    int32_t err;
    int i = open_stream(names[e->kind], &err);
    if (i < 0) {
        RETURN(0);
        return;
    }
    provider *p = &ot_providers[i];
    p->async = e->async;
    p->blocking = e->blocking;
    p->notifier = e->notifier;
    p->context = e->context;
    p->m68k = e->m68k;
    ot_close_provider(e);
    RETURN(p->ref);
}

/* OTCloseProviderByStream(strm, reason, doneDeal): the stream told it will
 * close, and closed. */
static void s_CloseProviderByStream(ppc_cpu *c)
{
    provider *p = ot_provider_of(R(0));
    if (p) {
        ot_post(p, 0x24000002 /* kOTProviderIsClosed */, (int32_t)R(1), 0);
        opentransport_poll();
        if (p->used) {
            stream_free(p);
            ot_close_provider(p);
        }
    }
    c->pc = c->lr;
}

/* OTCloseProvidersByUseCount(&useCount, reason, doneDeal) and
 * OTCloseProvidersByPortRef(port, reason, doneDeal): the program's
 * providers are its own to close; the use count is left as it is. */
static void s_CloseProvidersByUseCount(ppc_cpu *c) { c->pc = c->lr; }

/* OTCloseMatchingProviders(mask, port, reason, doneDeal) */
static void s_CloseMatchingProviders(ppc_cpu *c) { c->pc = c->lr; }

/* OTYieldPortRequest(ref, portRef, OTClientList *, size): no other client
 * holds the port, so none refuses. */
static void s_YieldPortRequest(ppc_cpu *c)
{
    if (R(2) && R(3) >= 4)
        wr32(R(2), 0);
    RETURN(kOTNoError);
}

/* ---- State machines ----
 * An OTStateMachine is the program's (fData, fCookie, fCode, fResult);
 * ours is kept beside it: the routine and state to call back, a stack of
 * them, the completion routine and the program's buffer.  A call the
 * machine makes (OTSMCreateStream, OTSMIoctl ...) completes at once and
 * calls the state routine back with its event, as the asynchronous
 * provider would have at deferred task time. */

enum { MAX_SM = 16, SM_DEPTH = 8 };
typedef struct {
    gaddr sm, buf;
    gaddr proc[SM_DEPTH];
    uint16_t state[SM_DEPTH];
    int depth;
    gaddr complete, complete_ctx, notify, notify_ctx;
    bool done, m68k;
} sm_rec;
static sm_rec sms[MAX_SM];

static int sm_index(gaddr sm)
{
    for (int i = 0; i < MAX_SM; i++)
        if (sms[i].sm && sms[i].sm == sm)
            return i;
    return -1;
}

/* The fields after fData: 8 bytes of it on 68k, 12 on PowerPC. */
static gaddr sm_fields(int i) { return sms[i].sm + (sms[i].m68k ? 8 : 12); }

static void sm_call(int i)
{
    if (i < 0 || !sms[i].depth)
        return;
    gaddr proc = sms[i].proc[sms[i].depth - 1];
    uint32_t arg = sms[i].sm;
    /* pascal void (*OTStateProcPtr)(OTStateMachine *) on 68k */
    ot_callproc_as(sms[i].m68k, proc, 0x000000C0, &arg, 1);
}

/* A call the machine made has finished: its event goes to the state routine. */
static void sm_event(int i, uint32_t code, int32_t result, gaddr cookie)
{
    gaddr f = sm_fields(i);
    wr32(f, cookie);
    wr32(f + 4, code);
    wr32(f + 8, (uint32_t)result);
    sm_call(i);
}

/* OTCreateStateMachine(buf, bufSize, structSize, proc, context) */
static void s_CreateStateMachine(ppc_cpu *c)
{
    gaddr buf = R(0);
    uint32_t size = R(1), need = R(2);
    if (!buf || size < (need ? need : 20)) {
        RETURN(0);
        return;
    }
    int i = 0;
    while (i < MAX_SM && sms[i].sm)
        i++;
    if (i == MAX_SM) {
        RETURN(0);
        return;
    }
    gmemset(buf, 0, need ? need : 20);
    sms[i] = (sm_rec){ .sm = buf, .buf = buf, .notify = R(3), .notify_ctx = R(4), .m68k = ot_from_68k };
    RETURN(buf);
}

static void s_DestroyStateMachine(ppc_cpu *c)
{
    int i = sm_index(R(0));
    if (i >= 0)
        sms[i].sm = 0;
    c->pc = c->lr;
}

/* OTSMCallStateProc(sm, proc, state): the routine pushed and called. */
static void s_SMCallStateProc(ppc_cpu *c)
{
    int i = sm_index(R(0));
    if (i < 0 || sms[i].depth >= SM_DEPTH) {
        RETURN(false);
        return;
    }
    sms[i].proc[sms[i].depth] = R(1);
    sms[i].state[sms[i].depth] = (uint16_t)R(2);
    sms[i].depth++;
    sms[i].done = false;
    sm_call(i);
    RETURN(true);
}

static void s_SMGetState(ppc_cpu *c)
{
    int i = sm_index(R(0));
    RETURN(i >= 0 && sms[i].depth ? sms[i].state[sms[i].depth - 1] : 0);
}

static void s_SMSetState(ppc_cpu *c)
{
    int i = sm_index(R(0));
    if (i >= 0 && sms[i].depth)
        sms[i].state[sms[i].depth - 1] = (uint16_t)R(1);
    c->pc = c->lr;
}

/* OTSMPopCallback(sm): back to the routine that called this one. */
static void s_SMPopCallback(ppc_cpu *c)
{
    int i = sm_index(R(0));
    if (i >= 0 && sms[i].depth)
        sms[i].depth--;
    c->pc = c->lr;
}

/* OTSMComplete(sm): this routine is done; the one under it hears of it, or
 * at the top the completion routine. */
static void s_SMComplete(ppc_cpu *c)
{
    int i = sm_index(R(0));
    c->pc = c->lr;
    if (i < 0 || !sms[i].depth)
        return;
    sms[i].depth--;
    if (sms[i].depth) {
        sm_call(i);
        return;
    }
    sms[i].done = true;
    if (sms[i].complete) {
        uint32_t arg = sms[i].complete_ctx;
        ot_callproc_as(sms[i].m68k, sms[i].complete, 0x000000C1, &arg, 1);
    }
}

static void s_SMWaitForComplete(ppc_cpu *c)
{
    int i = sm_index(R(0));
    RETURN(i < 0 || sms[i].done || !sms[i].depth);
}

static void s_SMReturnToCaller(ppc_cpu *c)
{
    int i = sm_index(R(0));
    RETURN(i >= 0 ? rd32(sm_fields(i) + 8) : (uint32_t)kOTBadReferenceErr);
}

static void s_SMGetClientData(ppc_cpu *c)
{
    int i = sm_index(R(0));
    RETURN(i >= 0 ? sms[i].notify_ctx : 0);
}

/* OTSMInstallCompletionProc(sm, proc, context) */
static void s_SMInstallCompletionProc(ppc_cpu *c)
{
    int i = sm_index(R(0));
    if (i >= 0) {
        sms[i].complete = R(1);
        sms[i].complete_ctx = R(2);
    }
    c->pc = c->lr;
}

/* The machine's calls: each made as its own export is, then the event. */
static void sm_do(ppc_cpu *c, const char *call, uint32_t event, int nargs, bool cookie_is_result)
{
    int i = sm_index(R(0));
    if (i < 0) {
        RETURN(false);
        return;
    }
    void (*fn)(ppc_cpu *) = cfm_export_fn(call);
    ppc_cpu t = { 0 };
    for (int k = 0; k < nargs; k++)
        t.gpr[3 + k] = c->gpr[4 + k];
    gaddr errp = tb_NewPtr(4, false, true);
    if (cookie_is_result)
        t.gpr[3 + nargs] = errp; /* the &err an open takes */
    bool saved = ot_from_68k;
    ot_from_68k = sms[i].m68k;
    if (fn)
        fn(&t);
    ot_from_68k = saved;
    int32_t result = cookie_is_result ? (errp ? (int32_t)rd32(errp) : kOTOutOfMemoryErr) : (int32_t)t.gpr[3];
    gaddr cookie = cookie_is_result ? t.gpr[3] : (nargs > 2 ? c->gpr[6] : 0);
    if (errp)
        tb_DisposePtr(errp);
    c->gpr[3] = true; /* in progress: the state routine hears */
    c->pc = c->lr;
    sm_event(i, event, result, cookie);
}

/* OTSMOpenStream(sm, name, flags) */
static void s_SMOpenStream(ppc_cpu *c) { sm_do(c, "OTStreamOpen", kStreamOpenEvent, 2, true); }
/* OTSMCreateStream(sm, cfig, flags) */
static void s_SMCreateStream(ppc_cpu *c) { sm_do(c, "OTCreateStream", kStreamOpenEvent, 2, true); }
/* OTSMCreateControlStream(sm, cfig, cfigor) */
static void s_SMCreateControlStream(ppc_cpu *c)
{
    c->gpr[5] = 0; /* no open flags in place of the configurator */
    sm_do(c, "OTCreateStream", kStreamOpenEvent, 2, true);
}
/* OTSMIoctl(sm, strm, cmd, data) */
static void s_SMIoctl(ppc_cpu *c) { sm_do(c, "OTStreamIoctl", kStreamIoctlEvent, 3, false); }
/* OTSMPutMessage(sm, strm, ctl, data, flags) */
static void s_SMPutMessage(ppc_cpu *c) { sm_do(c, "OTStreamPutMessage", kStreamWriteEvent, 4, false); }
/* OTSMGetMessage(sm, strm, ctl, data, &flags) */
static void s_SMGetMessage(ppc_cpu *c) { sm_do(c, "OTStreamGetMessage", kGetmsgEvent, 4, false); }

/* Before the providers close with the machine (opentransport_reset). */
void ot_streams_resetting(bool on) { resetting = on; }

void ot_streams_reset(void)
{
    ot_kernel_reset();
    resetting = false;
    memset(sms, 0, sizeof sms);
    memset(autopush, 0, sizeof autopush);
    memset(otap, 0, sizeof otap);
    for (size_t i = 0; i < sizeof nd_params / sizeof nd_params[0]; i++) {
        nd_params[i].value = nd_defaults[i];
        nd_params[i].set = false;
    }
}

/* ---- The rest of OTNativeClientLib ---- */

/* OTNotifyUser(FSSpec *, rsrcID, index, parm1, parm2): a notice for the
 * user from the file's STR# resource.  There is no one to read it here but
 * the log. */
static void s_NotifyUser(ppc_cpu *c)
{
    char a[64], b[64];
    cstr_at(R(3), a, sizeof a);
    cstr_at(R(4), b, sizeof b);
    LOGF(LOG_TRAPS, "OT: notify user (STR# %d item %u: %s %s)\n", (int)R(1), R(2), a, b);
    RETURN(kOTNoError);
}

/* StoreIntoNetbuf(TNetbuf *, source, len): the bytes into the netbuf as
 * far as maxlen allows; true if all of them fit. */
static void s_StoreIntoNetbuf(ppc_cpu *c)
{
    gaddr nb = R(0);
    uint32_t len = R(2);
    if (!nb) {
        RETURN(false);
        return;
    }
    uint32_t room = rd32(nb), n = len < room ? len : room;
    if (n && R(1) && rd32(nb + 8))
        gmemcpy(rd32(nb + 8), R(1), n);
    wr32(nb + 4, n);
    RETURN(n == len);
}

static void s_void(ppc_cpu *c) { c->pc = c->lr; }
static void s_noErr(ppc_cpu *c) { RETURN(kOTNoError); }

/* OTNativeIdle / OTNativeDelay(seconds): as OTIdle and OTDelay. */
static void s_NativeIdle(ppc_cpu *c)
{
    opentransport_poll();
    c->pc = c->lr;
}

static void s_NativeDelay(ppc_cpu *c)
{
    void (*fn)(ppc_cpu *) = cfm_export_fn("OTDelay");
    if (fn)
        fn(c);
    else
        c->pc = c->lr;
}

const ppc_export otst_exports[] = {
    { "OTStreamOpen", s_StreamOpen }, { "OTStreamOpenPriv", s_StreamOpen },
    { "OTAsyncStreamOpen", s_AsyncStreamOpen }, { "OTAsyncStreamOpenPriv", s_AsyncStreamOpen },
    { "OTCreateStream", s_CreateStream }, { "OTAsyncCreateStream", s_AsyncCreateStream },
    { "OTStreamPipe", s_StreamPipe }, { "OTStreamPipePriv", s_StreamPipe },
    { "OTStreamClose", s_StreamClose }, { "OTStreamPoll", s_StreamPoll }, { "OTAsyncStreamPoll", s_AsyncStreamPoll },
    { "OTStreamRead", s_StreamRead }, { "OTStreamWrite", s_StreamWrite }, { "OTStreamIoctl", s_StreamIoctl },
    { "OTStreamSetBlocking", s_SetBlocking }, { "OTStreamSetNonBlocking", s_SetNonBlocking },
    { "OTStreamIsBlocking", s_IsBlocking }, { "OTStreamSetSynchronous", s_SetSynchronous },
    { "OTStreamSetAsynchronous", s_SetAsynchronous }, { "OTStreamIsSynchronous", s_IsSynchronous },
    { "OTStreamGetMessage", s_GetMessage }, { "OTStreamGetPriorityMessage", s_GetPriorityMessage },
    { "OTStreamPutMessage", s_PutMessage }, { "OTStreamPutPriorityMessage", s_PutPriorityMessage },
    { "OTStreamInstallNotifier", s_InstallNotifier }, { "OTStreamRemoveNotifier", s_RemoveNotifier },
    { "OTStreamUseSyncIdleEvents", s_UseSyncIdleEvents }, { "OTStreamSetControlMask", s_SetControlMask },
    { "OTPeekMessage", s_PeekMessage }, { "OTReadMessage", s_ReadMessage }, { "OTPutBackBuffer", s_PutBackBuffer },
    { "OTPutBackPartialBuffer", s_PutBackPartialBuffer },
    { "OTOpenEndpointOnStream", s_OpenEndpointOnStream }, { "OTOpenEndpointOnStreamPriv", s_OpenEndpointOnStream },
    { "OTOpenProviderOnStream", s_OpenEndpointOnStream }, { "OTOpenProviderOnStreamPriv", s_OpenEndpointOnStream },
    { "OTRemoveStreamFromProvider", s_RemoveStreamFromProvider },
    { "OTCloseProviderByStream", s_CloseProviderByStream },
    { "OTCloseProvidersByUseCount", s_CloseProvidersByUseCount },
    { "OTCloseProvidersByPortRef", s_CloseProvidersByUseCount },
    { "OTCloseMatchingProviders", s_CloseMatchingProviders },
    { "OTYieldPortRequest", s_YieldPortRequest },
    { "OTCreateStateMachine", s_CreateStateMachine }, { "OTDestroyStateMachine", s_DestroyStateMachine },
    { "OTSMCallStateProc", s_SMCallStateProc }, { "OTSMGetState", s_SMGetState }, { "OTSMSetState", s_SMSetState },
    { "OTSMComplete", s_SMComplete }, { "OTSMPopCallback", s_SMPopCallback },
    { "OTSMWaitForComplete", s_SMWaitForComplete }, { "OTSMReturnToCaller", s_SMReturnToCaller },
    { "OTSMGetClientData", s_SMGetClientData }, { "OTSMInstallCompletionProc", s_SMInstallCompletionProc },
    { "OTSMOpenStream", s_SMOpenStream }, { "OTSMCreateStream", s_SMCreateStream },
    { "OTSMCreateControlStream", s_SMCreateControlStream }, { "OTSMIoctl", s_SMIoctl },
    { "OTSMPutMessage", s_SMPutMessage }, { "OTSMGetMessage", s_SMGetMessage },
    { "OTNotifyUser", s_NotifyUser }, { "OTNativeIdle", s_NativeIdle }, { "OTNativeDelay", s_NativeDelay },
    { "OTSetServerMode", s_void }, { "OTPowerUpdate", s_void }, { "OTSetMemoryLimits", s_noErr },
    { "OTTryClientShutdown", s_noErr }, { "StoreIntoNetbuf", s_StoreIntoNetbuf },
    /* OTAutoPushSupportLib */
    { "OTAPRegisterAutoPushOnTCP", s_APRegisterTCP }, { "OTAPRegisterAutoPushOnUDP", s_APRegisterUDP },
    { "OTAPUnregisterAutoPushOnTCP", s_APUnregisterTCP }, { "OTAPUnregisterAutoPushOnUDP", s_APUnregisterUDP },
    { "OTAPStartup", s_noErr }, { "OTAPShutdown", s_void },
};
const unsigned otst_export_count = sizeof otst_exports / sizeof otst_exports[0];
