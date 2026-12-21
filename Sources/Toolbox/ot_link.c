/*
 * Open Transport's link layer: the Ethernet ports' DLPI drivers ("enet",
 * "enet1" ...) for raw streams, Ethernet endpoints (OTOpenEndpoint on
 * "enet", T8022Address, the LNK_ENET options), and the link stream TCP/IP
 * builds below IP when its configuration names modules to push there
 * ('crpt', 'blip': IPNetMonitor's and IPNetRouter's Proxym).
 *
 * Frames never touch the host's own network: that would need BPF or a raw
 * socket, root and a permission prompt.  Each port is instead a simulated
 * Ethernet segment shared by the Blue Box runs on this host: a frame goes
 * to the UDP multicast group 239.192.76.86, port 1956, on the loopback
 * interface (time-to-live 1), after a 4-byte sender ID (a run ignores its
 * own) and the port's number, as AppleTalk's LocalTalk goes between
 * copies.  So programs that look at ports, addresses and statistics see a
 * working Ethernet, and frames one run sends another hears.  Each run's
 * station address on the segment is its own (locally administered,
 * 02:BB:...), so that runs can address each other; the adapter's factory
 * address (DL_PHYS_ADDR_REQ's DL_FACT_PHYS_ADDR) is the host's.
 *
 * On the segment each run is also a host with the address TCP/IP has (the
 * host's): it answers ARP for it and ICMP echo requests to it, so a
 * program that sends frames can ping another run ("loopback IP").  The
 * TCP/IP the programs use stays on the host's sockets; it is not routed
 * over the segment.  The same goes for the addresses of the interfaces
 * programs make or change (ot_ipif.c): a link stream with ip's module
 * ("ipm") pushed is one, and IP's answers go back down it.  Every one of
 * IP's streams on a port hears a datagram; the interface it belongs to
 * takes it (ot_ipif_taker).  With ip_forwarding set, a datagram for
 * another station is routed between the run's interfaces on the segment
 * (ARP for the next hop, ICMP time exceeded and unreachable back), so
 * IPNetRouter's masquerading module on one of them translates what goes
 * through it; one for the host's side (its network, its own addresses,
 * 127/8) goes down TCP/IP's link stream to host_mac and out through the
 * host's sockets (ot_egress.c), its answers back up as frames from there.
 *
 * "loop" is a loopback Ethernet: never on the segment, every frame sent on
 * it comes back to each stream on it, the sender's too.
 *
 * DLPI as Mentat's (OpenTransportProtocol.h): style 1, connectionless,
 * addresses the station's 6 bytes and a 2-byte SAP (dl_sap_length -2), a
 * SAP above 1500 an Ethernet II type, else an 802.2 LSAP (0xAA with a
 * SNAP subsequently bound, 0xFF raw IPX); DL_INFO, DL_BIND/UNBIND,
 * DL_SUBS_BIND/UNBIND, DL_ENABMULTI/DISABMULTI, DL_PROMISCON/OFF,
 * DL_UNITDATA_REQ/IND, DL_UDERROR_IND, DL_PHYS_ADDR, DL_SET_PHYS_ADDR,
 * DL_GET_STATISTICS, DL_TEST and DL_XID (802.2 TEST and XID frames), the
 * fast path (DL_IOC_HDR_INFO), raw frames (DLIOCRAW, I_OTSetRawMode) and
 * the framing ioctl (I_OTSetFramingType).  Guessed: DL_GET_STATISTICS's
 * block (the interface MIB's counters, as longs), DLIOCRAW's number.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "machine.h"
#include "ot_internal.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

#define R(n) (c->gpr[3 + (n)])
#define RETURN(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; } while (0)

enum { SEG_PORT = 1956 };
#define SEG_GROUP "239.192.76.86"

enum {
    DL_INFO_REQ = 0x00, DL_BIND_REQ = 0x01, DL_UNBIND_REQ = 0x02, DL_INFO_ACK = 0x03, DL_BIND_ACK = 0x04,
    DL_ERROR_ACK = 0x05, DL_OK_ACK = 0x06, DL_UNITDATA_REQ = 0x07, DL_UNITDATA_IND = 0x08, DL_UDERROR_IND = 0x09,
    DL_UDQOS_REQ = 0x0A, DL_ATTACH_REQ = 0x0B, DL_DETACH_REQ = 0x0C, DL_SUBS_UNBIND_REQ = 0x15,
    DL_SUBS_BIND_REQ = 0x1B, DL_SUBS_BIND_ACK = 0x1C, DL_ENABMULTI_REQ = 0x1D, DL_DISABMULTI_REQ = 0x1E,
    DL_PROMISCON_REQ = 0x1F, DL_PROMISCOFF_REQ = 0x20, DL_XID_REQ = 0x29, DL_XID_IND = 0x2A, DL_XID_RES = 0x2B,
    DL_XID_CON = 0x2C, DL_TEST_REQ = 0x2D, DL_TEST_IND = 0x2E, DL_TEST_RES = 0x2F, DL_TEST_CON = 0x30,
    DL_PHYS_ADDR_REQ = 0x31, DL_PHYS_ADDR_ACK = 0x32, DL_SET_PHYS_ADDR_REQ = 0x33, DL_GET_STATISTICS_REQ = 0x34,
    DL_GET_STATISTICS_ACK = 0x35,
};
enum {
    DL_BADSAP = 0x00, DL_BADADDR = 0x01, DL_OUTSTATE = 0x03, DL_SYSERR = 0x04, DL_UNSUPPORTED = 0x07,
    DL_BADPPA = 0x08, DL_BADPRIM = 0x09, DL_BOUND = 0x0D, DL_NOTSUPPORTED = 0x12, DL_TOOMANY = 0x13,
    DL_NOTENAB = 0x14, DL_BADDATA = 0x06, DL_UNDELIVERABLE = 0x11,
};
enum { DL_UNBOUND = 0x00, DL_IDLE = 0x03, DL_UNATTACHED = 0x04 };
enum { DL_ETHER = 0x04, DL_CLDLS = 0x02, DL_STYLE1 = 0x0500, DL_STYLE2 = 0x0501, DL_VERSION_2 = 0x02, DL_AUTO_XID = 1, DL_AUTO_TEST = 2 };
/* The loopback is a style-2 provider: its one point of attachment is PPA 0. */
enum { LOOP_PPA = 0 };
enum { DL_FACT_PHYS_ADDR = 1, DL_CURR_PHYS_ADDR = 2 };
enum { DL_PEER_BIND = 1, DL_HIERARCHICAL_BIND = 2 };
enum { DL_PROMISC_PHYS = 1, DL_PROMISC_SAP = 2, DL_PROMISC_MULTI = 3 };
enum { PR_PHYS = 1, PR_SAP = 2, PR_MULTI = 4 };
enum { DL_POLL_FINAL = 1 };
enum { UNIX_EINVAL = 22, UNIX_ENOSPC = 28 };
/* ioctls: OT's (MIOC_OT 'O'), DLPI's fast path ('l' 10), and raw mode */
enum { I_OTSetFramingType = 0x4F02, I_OTSetRawMode = 0x4F03, DL_IOC_HDR_INFO = 0x6C0A, DLIOCRAW = 0x6C01 };
enum { kOTFramingEthernet = 1, kOTFramingEthernetIPX = 2, kOTFraming8023 = 4, kOTFraming8022 = 8 };
enum { kOTRawRcvOn = 0, kOTRawRcvOff = 1, kOTRawRcvOnWithTimeStamp = 2 };
enum { kEINVALErr = -3221 };
enum { ETH_HDR = 14, ETH_MIN = 60, ETH_MAX = 1514, ETH_MTU = 1500 };
enum { LLC_UI = 0x03, LLC_XID = 0xAF, LLC_TEST = 0xE3, LLC_PF = 0x10 };
enum { AF_8022 = 8200 };
enum { T_CLTS = 3 };

enum { MAX_LPORTS = 4, MAX_MULTI = 16, MAX_SUBS = 8, MAX_RXQ = 32, MAX_IPMODS = 4 };
/* The loopback device's port: after the host's adapters' */
enum { LOOP_PORT = MAX_LPORTS };

typedef struct {
    uint8_t len; /* 2: an Ethernet type (a peer SAP), 5: a SNAP (802.2's 0xAA) */
    uint8_t b[5];
} subsap;

typedef struct {
    uint8_t *frame; /* bb_malloc'd: the whole frame */
    uint16_t len, off; /* what's left of it to read, for an endpoint (T_MORE) */
} rxframe;

typedef struct {
    bool used;
    bool ep;          /* an Ethernet endpoint, not a raw stream */
    bool ip;          /* TCP/IP's own link stream (below IP) */
    uint8_t port;
    uint8_t state;    /* DL_UNBOUND, DL_IDLE */
    uint16_t sap;
    uint8_t nsubs;
    subsap subs[MAX_SUBS];
    uint8_t nmulti;
    uint8_t multi[MAX_MULTI][6];
    uint8_t promisc;  /* PR_* */
    bool raw;         /* frames up whole (M_DATA) */
    bool fastpath;    /* M_DATA down is a whole frame */
    uint32_t framing;
    uint8_t nrx;      /* an endpoint's frames waiting */
    rxframe rx[MAX_RXQ];
    bool ipm, arpm;   /* ip's or arp's module pushed: an interface of IP's (ot_ipif.c) */
} lnk;

typedef struct {
    bool made;
    uint8_t station[6];
    uint32_t in_octets, in_ucast, in_nucast, in_discards, in_errors, in_unknown;
    uint32_t out_octets, out_ucast, out_nucast, out_discards, out_errors;
} lport;

static lnk links[MAX_PROVIDERS];
/* The slots that may hold a stream (tb_internal.h): looked through at
 * every poll of Open Transport's, with none in most runs. */
BB_HOST static scan_top links_top;
static int links_in_use(void) { return scan_top_of(&links_top, MAX_PROVIDERS); }
static lport lports[MAX_LPORTS + 1];
static int ip_stream = -1;              /* TCP/IP's link stream, a provider index */
static char ip_mods[MAX_IPMODS][32];    /* the modules it was built with, or last tried */
static int nip_mods;
static bool ip_tried;

BB_HOST static int seg_fd = -1;
BB_HOST static uint32_t seg_sender;
BB_HOST static bool seg_failed;

static void be16put(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static void be32put(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
static uint32_t be16get(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32get(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static const uint8_t broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

/* ---- Ports ---- */

/* Which link a device's name is: its port's position among the host's
 * adapters (enet 0, enet1 ...), -1 for none. */
static int port_of(const char *name)
{
    if (!strcmp(name, "loop"))
        return LOOP_PORT;
    char names[16][36];
    ot_ifinfo infos[16];
    int n = ot_port_interfaces(names, infos, 16);
    for (int i = 0; i < n && i < MAX_LPORTS; i++)
        if (!strcmp(names[i], name))
            return i;
    return -1;
}

static bool port_info(int port, ot_ifinfo *out)
{
    if (port == LOOP_PORT) { /* the loopback device: an Ethernet that hears only itself */
        memset(out, 0, sizeof *out);
        snprintf(out->name, sizeof out->name, "loop");
        out->mtu = ETH_MTU;
        out->up = out->running = true;
        return true;
    }
    char names[16][36];
    ot_ifinfo infos[16];
    int n = ot_port_interfaces(names, infos, 16);
    if (port < 0 || port >= n)
        return false;
    *out = infos[port];
    return true;
}

bool ot_link_device(const char *name)
{
    return !strncmp(name, "enet", 4) || !strncmp(name, "fenet", 5) || !strcmp(name, "loop");
}

static uint32_t make_sender(void)
{
    uint32_t s = (uint32_t)getpid() * 2654435761u ^ (uint32_t)time(NULL) ^ (uint32_t)clock() * 40503u;
    return s ? s : 1;
}

/* The port's station address on the segment: 02:BB and four bytes of its
 * own, made once. */
static const uint8_t *station(int port)
{
    lport *lp = &lports[port];
    if (!lp->made) {
        uint32_t r = make_sender() ^ (uint32_t)port * 0x9E3779B9u;
        lp->station[0] = 0x02;
        lp->station[1] = 0xBB;
        be32put(lp->station + 2, r);
        lp->made = true;
    }
    return lp->station;
}

const uint8_t *ot_link_station(int port) { return port >= 0 && port <= LOOP_PORT ? station(port) : NULL; }

/* ---- The segment ---- */

/* The segment's port: BLUEBOX_ENET_PORT keeps a group of runs (or the
 * tests) on a segment of their own. */
static uint16_t seg_port(void)
{
    const char *e = getenv("BLUEBOX_ENET_PORT");
    long v = e ? strtol(e, NULL, 10) : 0;
    return v > 0 && v < 65536 ? (uint16_t)v : SEG_PORT;
}

static bool seg_open(void)
{
    if (seg_fd >= 0)
        return true;
    if (seg_failed)
        return false;
    if (!seg_sender)
        seg_sender = make_sender();
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        seg_failed = true;
        return false;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(seg_port());
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    struct ip_mreq mr;
    memset(&mr, 0, sizeof mr);
    inet_pton(AF_INET, SEG_GROUP, &mr.imr_multiaddr);
    struct in_addr lo = { htonl(INADDR_LOOPBACK) };
    mr.imr_interface = lo;
    unsigned char ttl = 1, loop = 1;
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 ||
        setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mr, sizeof mr) < 0) {
        LOGF(LOG_UNIMPL, "OT: the simulated Ethernet segment can't be joined (%s)\n", strerror(errno));
        close(fd);
        seg_failed = true;
        return false;
    }
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &lo, sizeof lo);
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    seg_fd = fd;
    return true;
}

/* The segment joined for a stream on port that now listens (the loopback
 * device's never need it). */
static void seg_want(int port)
{
    if (port != LOOP_PORT)
        seg_open();
}

static void seg_send(int port, const uint8_t *frame, int n)
{
    if (!seg_open())
        return;
    uint8_t buf[5 + ETH_MAX];
    be32put(buf, seg_sender);
    buf[4] = (uint8_t)port;
    memcpy(buf + 5, frame, (size_t)n);
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(seg_port());
    inet_pton(AF_INET, SEG_GROUP, &to.sin_addr);
    if (sendto(seg_fd, buf, (size_t)n + 5, 0, (struct sockaddr *)&to, sizeof to) < 0)
        lports[port].out_errors++;
}

/* Whether anything on this run listens: a bound stream or endpoint. */
static bool listening(void)
{
    int top = links_in_use();
    for (int i = 0; i < top; i++)
        if (links[i].used && links[i].port != LOOP_PORT && (links[i].state == DL_IDLE || links[i].promisc))
            return true;
    while (top > 0 && !links[top - 1].used)
        top--;
    scan_top_trim(&links_top, top);
    return false;
}

/* ---- Frames ---- */

typedef struct {
    const uint8_t *dst, *src;
    bool dix;          /* Ethernet II */
    uint16_t type;     /* its type, or the 802.2 DSAP */
    uint8_t dsap, ssap, ctrl;
    bool snap;
    const uint8_t *snap_id;
    bool ipx;          /* raw 802.3 IPX */
    int payload, plen; /* where the data starts and its length */
    bool group, bcast;
} frame_info;

static bool parse(const uint8_t *f, int n, frame_info *fi)
{
    if (n < ETH_HDR)
        return false;
    memset(fi, 0, sizeof *fi);
    fi->dst = f;
    fi->src = f + 6;
    fi->group = (f[0] & 1) != 0;
    fi->bcast = !memcmp(f, broadcast, 6);
    uint32_t tl = be16get(f + 12);
    if (tl >= 0x0600) {
        fi->dix = true;
        fi->type = (uint16_t)tl;
        fi->payload = ETH_HDR;
        fi->plen = n - ETH_HDR;
        return true;
    }
    int len = (int)tl < n - ETH_HDR ? (int)tl : n - ETH_HDR;
    if (len >= 2 && f[14] == 0xFF && f[15] == 0xFF) { /* Novell's raw 802.3 */
        fi->ipx = true;
        fi->type = 0xFF;
        fi->payload = ETH_HDR;
        fi->plen = len;
        return true;
    }
    if (len < 3)
        return false;
    fi->dsap = f[14];
    fi->ssap = f[15];
    fi->ctrl = f[16];
    fi->type = fi->dsap;
    fi->payload = ETH_HDR + 3;
    if (fi->dsap == 0xAA && fi->ssap == 0xAA && len >= 8) {
        fi->snap = true;
        fi->snap_id = f + 17;
        fi->payload += 5;
    }
    fi->plen = ETH_HDR + len - fi->payload;
    if (fi->plen < 0)
        fi->plen = 0;
    return true;
}

/* A frame from source SAP sap to dst (an Ethernet type, or an 802.2 SAP
 * with dsap the destination's and snap its SNAP when 0xAA). */
static int build(uint8_t *out, int port, const uint8_t *dst, uint16_t ssap, uint16_t dsap, const uint8_t *snap,
                 uint8_t ctrl, const uint8_t *data, int dlen)
{
    memcpy(out, dst, 6);
    memcpy(out + 6, station(port), 6);
    int at = ETH_HDR;
    if (dsap >= 0x0600) {
        be16put(out + 12, dsap);
    } else if (dsap == 0xFF && ssap == 0xFF && ctrl == LLC_UI) { /* raw IPX: the data begins FFFF */
        be16put(out + 12, (uint32_t)dlen);
    } else {
        out[at++] = (uint8_t)dsap;
        out[at++] = (uint8_t)ssap;
        out[at++] = ctrl;
        if (dsap == 0xAA && snap) {
            memcpy(out + at, snap, 5);
            at += 5;
        }
        be16put(out + 12, (uint32_t)(at - ETH_HDR + dlen));
    }
    if (dlen > ETH_MAX - at)
        dlen = ETH_MAX - at;
    if (dlen > 0)
        memcpy(out + at, data, (size_t)dlen);
    at += dlen;
    while (at < ETH_MIN)
        out[at++] = 0;
    return at;
}

/* ---- Streams up ---- */

static void put_addr(uint8_t *p, const uint8_t *mac, uint16_t sap)
{
    memcpy(p, mac, 6);
    be16put(p + 6, sap);
}

static void send_up(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, bool hipri)
{
    ots_up(s, ctl, clen, data, dlen, hipri);
}

static void error_ack(int s, uint32_t prim, uint32_t err, uint32_t unix_err)
{
    uint8_t a[16];
    be32put(a, DL_ERROR_ACK);
    be32put(a + 4, prim);
    be32put(a + 8, err);
    be32put(a + 12, unix_err);
    send_up(s, a, sizeof a, NULL, -1, true);
}

static void ok_ack(int s, uint32_t prim)
{
    uint8_t a[8];
    be32put(a, DL_OK_ACK);
    be32put(a + 4, prim);
    send_up(s, a, sizeof a, NULL, -1, true);
}

static void ip_input(int port, const uint8_t *f, int n);
static void ep_queue(int s, const uint8_t *f, int n);

/* Whether stream l takes a frame for its SAPs. */
static bool sap_matches(const lnk *l, const frame_info *fi)
{
    if (l->promisc & PR_SAP)
        return true;
    if (l->state != DL_IDLE)
        return false;
    if (fi->dix) {
        if (l->sap == fi->type)
            return true;
        for (int k = 0; k < l->nsubs; k++)
            if (l->subs[k].len == 2 && be16get(l->subs[k].b) == fi->type)
                return true;
        return false;
    }
    if (fi->ipx)
        return l->sap == 0xFF;
    if (l->sap != fi->dsap && !(fi->dsap == 0xFF /* the global SAP */ && l->sap <= 0xFF))
        return false;
    if (fi->snap && l->sap == 0xAA) {
        bool any = false;
        for (int k = 0; k < l->nsubs; k++)
            if (l->subs[k].len == 5) {
                any = true;
                if (!memcmp(l->subs[k].b, fi->snap_id, 5))
                    return true;
            }
        return !any;
    }
    return true;
}

static bool dest_matches(const lnk *l, int port, const frame_info *fi)
{
    if (l->promisc & PR_PHYS)
        return true;
    if (fi->bcast || !memcmp(fi->dst, station(port), 6))
        return true;
    if (fi->group) {
        if (l->promisc & PR_MULTI)
            return true;
        for (int k = 0; k < l->nmulti; k++)
            if (!memcmp(l->multi[k], fi->dst, 6))
                return true;
    }
    return false;
}

/* The source SAP a frame says it's from, for its indication. */
static uint16_t src_sap(const frame_info *fi) { return fi->dix ? fi->type : fi->ipx ? 0xFF : fi->ssap; }

/* A frame to stream s: whole (raw mode), as an 802.2 TEST or XID
 * indication, or DL_UNITDATA_IND. */
static void to_stream(int s, const lnk *l, const uint8_t *f, int n, const frame_info *fi)
{
    if (l->raw) {
        send_up(s, NULL, -1, f, n, false);
        return;
    }
    uint8_t ind[24 + 26];
    uint32_t alen = 8;
    uint8_t ctlbits = (uint8_t)(fi->ctrl & ~LLC_PF);
    if (!fi->dix && !fi->ipx && (ctlbits == LLC_XID || ctlbits == LLC_TEST)) {
        bool response = fi->ssap & 1;
        uint32_t prim = ctlbits == LLC_XID ? (response ? DL_XID_CON : DL_XID_IND) : (response ? DL_TEST_CON : DL_TEST_IND);
        be32put(ind, prim);
        be32put(ind + 4, (fi->ctrl & LLC_PF) ? DL_POLL_FINAL : 0);
        be32put(ind + 8, alen);
        be32put(ind + 12, 24);
        be32put(ind + 16, alen);
        be32put(ind + 20, 24 + alen);
        put_addr(ind + 24, fi->dst, fi->dsap);
        put_addr(ind + 32, fi->src, (uint16_t)(fi->ssap & ~1));
        send_up(s, ind, 24 + 2 * (int32_t)alen, fi->plen ? f + fi->payload : NULL, fi->plen ? fi->plen : -1, false);
        return;
    }
    if (fi->snap && l->sap == 0xAA)
        alen = 13;
    be32put(ind, DL_UNITDATA_IND);
    be32put(ind + 4, alen);
    be32put(ind + 8, 24);
    be32put(ind + 12, alen);
    be32put(ind + 16, 24 + alen);
    be32put(ind + 20, fi->group ? 1 : 0);
    put_addr(ind + 24, fi->dst, fi->dix ? fi->type : fi->dsap);
    put_addr(ind + 24 + alen, fi->src, src_sap(fi));
    if (alen == 13) {
        memcpy(ind + 32, fi->snap_id, 5);
        memcpy(ind + 24 + alen + 8, fi->snap_id, 5);
    }
    send_up(s, ind, 24 + 2 * (int32_t)alen, f + fi->payload, fi->plen, false);
}

/* A frame on port: to each stream and endpoint that takes it (not the one
 * that sent it), and to this run's own IP. */
static void dispatch(int port, const uint8_t *f, int n, int from)
{
    frame_info fi;
    if (!parse(f, n, &fi))
        return;
    bool taken = false;
    for (int i = 0; i < MAX_PROVIDERS; i++) {
        lnk *l = &links[i];
        if (!l->used || i == from || l->port != port || !ot_providers[i].used)
            continue;
        if (!dest_matches(l, port, &fi) || !sap_matches(l, &fi))
            continue;
        taken = true;
        if (l->ep)
            ep_queue(i, f, n);
        else
            to_stream(i, l, f, n, &fi);
    }
    bool for_us = fi.bcast || !memcmp(fi.dst, station(port), 6);
    bool ip_straight = !(port == 0 && ip_stream >= 0 && ot_providers[ip_stream].used);
    if (from != -2 && for_us && fi.dix && (fi.type == 0x0806 || (fi.type == 0x0800 && ip_straight))) {
        ip_input(port, f, n);
        taken = true;
    }
    if (from < 0 && !taken && for_us)
        lports[port].in_unknown++;
}

/* A frame sent on port by stream from (-2: this run's IP): to the others
 * here, and onto the segment unless it was for this station alone. */
static const uint8_t mirror_mac[6] = { 0x06, 0xBB, 'g', 'a', 't', 'e' };
/* The host's side of TCP/IP's link stream: a frame sent to host_mac goes
 * out through the host's sockets (ot_egress.c); what comes back comes up
 * as frames from it. */
static const uint8_t host_mac[6] = { 0x06, 0xBB, 'h', 'o', 's', 't' };

static void transmit(int port, const uint8_t *f, int n, int from)
{
    lport *lp = &lports[port];
    lp->out_octets += (uint32_t)n;
    if (f[0] & 1)
        lp->out_nucast++;
    else
        lp->out_ucast++;
    if (!memcmp(f, mirror_mac, 6))
        return; /* a mirrored datagram of the host's sockets' (ot_link_mirror): it has gone */
    if (!memcmp(f, host_mac, 6)) {
        frame_info fi;
        if (parse(f, n, &fi) && fi.dix && fi.type == 0x0800)
            ot_egress_out(f + fi.payload, fi.plen, OT_EGRESS_UP, 0);
        return;
    }
    if (port == LOOP_PORT) { /* back in, to every stream on the device, the sender's too */
        lp->in_octets += (uint32_t)n;
        if (f[0] & 1)
            lp->in_nucast++;
        else
            lp->in_ucast++;
        dispatch(port, f, n, from == -2 ? -2 : -1);
        return;
    }
    dispatch(port, f, n, from);
    if (memcmp(f, station(port), 6))
        seg_send(port, f, n);
}

/* ---- This run's IP on the segment: ARP and ICMP echo ---- */

/* The host's address, looked up again every few seconds. */
static uint32_t my_ip(void)
{
    static BB_HOST uint32_t addr;
    static BB_HOST time_t when;
    time_t now = time(NULL);
    if (!when || now - when >= 5) {
        ot_ifinfo e;
        addr = ot_primary_interface(&e) ? e.addr : 0;
        when = now;
    }
    return addr;
}

/* Whether this run's IP answers for addr on port (ARP, ICMP echo): an
 * interface of its that is up there has it (ot_ipif.c), or on the first
 * port the host's address, unless a program changed that interface;
 * mac, for ARP, the station address to give. */
static bool answers(int port, uint32_t addr, bool arp, uint8_t mac[6])
{
    memcpy(mac, station(port), 6);
    if (ot_ipif_answers(port, addr, arp, mac))
        return true;
    return port == 0 && addr && addr == my_ip() && !ot_ipif_port_changed(0);
}

static uint16_t inet_sum(const uint8_t *p, int n)
{
    uint32_t s = 0;
    for (int i = 0; i + 1 < n; i += 2)
        s += be16get(p + i);
    if (n & 1)
        s += (uint32_t)p[n - 1] << 8;
    while (s >> 16)
        s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

/* An IP datagram from this run to mac: down the stream of IP's it came up
 * (via), or TCP/IP's link stream when the port has one (its modules see
 * it), else straight out. */
static void ip_output(int port, const uint8_t *mac, const uint8_t *pkt, int n, int via)
{
    int down = via >= 0 ? via : port == 0 ? ip_stream : -1;
    if (down >= 0 && ot_providers[down].used) {
        uint8_t req[20 + 8];
        be32put(req, DL_UNITDATA_REQ);
        be32put(req + 4, 8);
        be32put(req + 8, 20);
        be32put(req + 12, 0);
        be32put(req + 16, 0);
        put_addr(req + 20, mac, 0x0800);
        ots_send_down(down, req, sizeof req, pkt, n);
        return;
    }
    uint8_t f[ETH_MAX];
    int len = build(f, port, mac, 0x0800, 0x0800, NULL, 0, pkt, n);
    transmit(port, f, len, -2);
}

/* ---- Forwarding between the run's interfaces ---- */

/* Datagrams waiting for their next hop's station (an ARP request out for
 * it): the host's memory, as a Mac's ARP queue was its own; a snapshot
 * drops them, as a lost frame. */
enum { MAX_PENDING = 8 };
BB_HOST static struct {
    bool used;
    int8_t port;
    int16_t stream;
    uint32_t hop;
    time_t at;
    uint16_t n;
    uint8_t pkt[ETH_MTU];
} pending[MAX_PENDING];

static void arp_request(int port, uint32_t src, uint32_t target)
{
    uint8_t r[28];
    be16put(r, 1);
    be16put(r + 2, 0x0800);
    r[4] = 6;
    r[5] = 4;
    be16put(r + 6, 1); /* request */
    memcpy(r + 8, station(port), 6);
    be32put(r + 14, src);
    memset(r + 18, 0, 6);
    be32put(r + 24, target);
    uint8_t out[ETH_MIN];
    int len = build(out, port, broadcast, 0x0806, 0x0806, NULL, 0, r, sizeof r);
    transmit(port, out, len, -2);
}

/* A datagram for the host's side: down TCP/IP's link stream when the
 * port has it (its modules see it, IPNetRouter's masquerading translates
 * it), to host_mac, else straight to the host's sockets. */
static void host_out(int port, const uint8_t *pkt, int n)
{
    if (port == 0 && ip_stream >= 0 && ot_providers[ip_stream].used) {
        ip_output(0, host_mac, pkt, n, ip_stream);
        return;
    }
    ot_egress_out(pkt, n, OT_EGRESS_FWD, 0);
}

/* Where a datagram for dst goes: its route (ot_ipif_route), and whether
 * that is the host's side: the loopback network (the host's own: a
 * station of the run reaches the Mac's 127.0.0.1 through it), or one of
 * the host's interfaces with a next hop that isn't a station the run
 * knows on the segment (the host's network, out through its sockets). */
static bool route_of(uint32_t dst, int *port, int *stream, uint32_t *src, uint32_t *hop, bool *host)
{
    uint8_t mac[6];
    if ((dst >> 24) == 127) {
        *port = 0;
        *stream = -1;
        *src = my_ip();
        *hop = dst;
        *host = true;
        return true;
    }
    if (!ot_ipif_route(dst, port, stream, src, hop) || *port < 0 || *port > LOOP_PORT)
        return false;
    *host = *stream < 0 && *port != LOOP_PORT && !ot_ipif_arp_lookup(*hop, mac);
    return true;
}

/* A datagram of IP's to its destination: the route's interface, to the
 * next hop's station when the run knows it, else once an ARP request on
 * the interface's port has found it; the host's side through its sockets.
 * False if there is no route. */
static bool ip_route_out(const uint8_t *pkt, int n)
{
    int port, stream;
    uint32_t src, hop;
    bool host;
    if (!route_of(be32get(pkt + 16), &port, &stream, &src, &hop, &host))
        return false;
    if (host) {
        host_out(port, pkt, n);
        return true;
    }
    uint8_t mac[6];
    if (ot_ipif_arp_lookup(hop, mac)) {
        ip_output(port, mac, pkt, n, stream);
        return true;
    }
    time_t now = time(NULL);
    int slot = -1;
    for (int i = 0; i < MAX_PENDING && slot < 0; i++)
        if (!pending[i].used || now - pending[i].at > 3)
            slot = i;
    if (slot < 0) {
        lports[port].out_discards++;
        return true; /* the queue's full: dropped, as a busy router would */
    }
    pending[slot].used = true;
    pending[slot].port = (int8_t)port;
    pending[slot].stream = (int16_t)stream;
    pending[slot].hop = hop;
    pending[slot].at = now;
    pending[slot].n = (uint16_t)n;
    memcpy(pending[slot].pkt, pkt, (size_t)n);
    arp_request(port, src, hop);
    return true;
}

/* A station found: the datagrams waiting for it go. */
static void ip_hop_found(uint32_t addr, const uint8_t mac[6])
{
    for (int i = 0; i < MAX_PENDING; i++)
        if (pending[i].used && pending[i].hop == addr) {
            pending[i].used = false;
            ip_output(pending[i].port, mac, pending[i].pkt, pending[i].n, pending[i].stream);
        }
}

/* An ICMP error about a datagram (time exceeded, unreachable) back to its
 * sender, from the address of the interface towards it: its header and
 * the first 8 bytes of its data. */
static void icmp_error(const uint8_t *ip, int tot, uint8_t type, uint8_t code)
{
    int hl = (ip[0] & 15) * 4, quoted = hl + 8 < tot ? hl + 8 : tot;
    int port, stream;
    uint32_t me, hop;
    if (ip[9] == 1 && tot > hl && ip[hl] != 0 && ip[hl] != 8)
        return; /* never about an ICMP error */
    if (!ot_ipif_route(be32get(ip + 12), &port, &stream, &me, &hop))
        return;
    uint8_t r[20 + 8 + 60 + 8];
    int len = 20 + 8 + quoted;
    memset(r, 0, (size_t)len);
    r[0] = 0x45;
    be16put(r + 2, (uint32_t)len);
    r[8] = 64;
    r[9] = 1;
    be32put(r + 12, me);
    memcpy(r + 16, ip + 12, 4);
    be16put(r + 10, inet_sum(r, 20));
    r[20] = type;
    r[21] = code;
    memcpy(r + 28, ip, (size_t)quoted);
    be16put(r + 22, inet_sum(r + 20, len - 20));
    ot_mib_link_ip(true, r, len);
    ip_route_out(r, len);
}

/* A datagram not for this run that came in on one of its interfaces (or
 * back from the host's side, from_host): forwarded, when ip_forwarding is
 * set (1, or Mentat's 2, "when there is more than one interface", which
 * IPNetRouter sets: forwarding needs two anyway), out of the interface its
 * route says, with its time to live one less, through that interface's
 * stream, so a module there (IPNetRouter's masquerading) sees it on the
 * way.  Between the run's interfaces it stays on the simulated segment;
 * for the host's side (route_of) it goes through the host's sockets
 * (ot_egress.c), never as frames onto the host's network. */
static void ip_forward(int port, int via, const uint8_t *ip, int tot, bool from_host)
{
    uint32_t dst = be32get(ip + 16);
    if (!ot_nd_param("ip_forwarding") || (dst >> 28) == 14 || dst == 0xFFFFFFFFu || !be32get(ip + 12))
        return;
    int out_port, out_stream;
    uint32_t src, hop;
    bool host;
    if (!route_of(dst, &out_port, &out_stream, &src, &hop, &host)) {
        icmp_error(ip, tot, 3, 0); /* net unreachable */
        return;
    }
    if (from_host && host)
        return; /* from the host's side and back to it */
    if (out_port == port && out_stream == via && !host && !from_host)
        return; /* back where it came from: not a router's to send */
    if (ip[8] <= 1) {
        icmp_error(ip, tot, 11, 0); /* time to live exceeded in transit */
        return;
    }
    uint8_t f[ETH_MTU];
    memcpy(f, ip, (size_t)tot);
    int hl = (ip[0] & 15) * 4;
    f[8]--;
    f[10] = f[11] = 0;
    be16put(f + 10, inet_sum(f, hl));
    ot_mib_forwarded();
    ip_route_out(f, tot);
}

static void ip_packet(int port, const uint8_t *src_mac, const uint8_t *ip, int n, int via)
{
    uint8_t mine[6];
    if (n < 20 || (ip[0] >> 4) != 4)
        return;
    int hl = (ip[0] & 15) * 4, tot = (int)be16get(ip + 2);
    if (hl < 20 || tot < hl || tot > n || tot > ETH_MTU)
        return;
    bool from_host = !memcmp(src_mac, host_mac, 6);
    /* each of the port's interfaces hears it: one takes it */
    if (!from_host && ot_ipif_taker(port, be32get(ip + 12), be32get(ip + 16)) != via)
        return;
    if (!answers(port, be32get(ip + 16), false, mine)) {
        ip_forward(port, via, ip, tot, from_host);
        return;
    }
    if (from_host)
        return; /* the host's side answers its own */
    if (ip[9] == 6 || ip[9] == 17) {
        /* TCP or UDP to an address of the run's: the host's own services
         * answer (at its address, or 127.0.0.1 for one only the run has) */
        uint32_t dst = be32get(ip + 16);
        ot_mib_link_ip(false, ip, tot);
        ot_egress_out(ip, tot, OT_EGRESS_LOCAL, dst == my_ip() ? dst : 0x7F000001u);
        return;
    }
    if (ip[9] != 1 || tot - hl < 8 || ip[hl] != 8 /* echo request */)
        return;
    uint8_t r[ETH_MTU];
    memcpy(r, ip, (size_t)tot);
    memcpy(r + 12, ip + 16, 4);
    memcpy(r + 16, ip + 12, 4);
    r[8] = 64;          /* TTL */
    r[10] = r[11] = 0;
    be16put(r + 10, inet_sum(r, hl));
    r[hl] = 0;          /* echo reply */
    r[hl + 2] = r[hl + 3] = 0;
    be16put(r + hl + 2, inet_sum(r + hl, tot - hl));
    ot_mib_link_ip(false, ip, tot);
    ot_mib_link_ip(true, r, tot);
    ip_output(port, src_mac, r, tot, via);
}

static void ip_input(int port, const uint8_t *f, int n)
{
    frame_info fi;
    if (!parse(f, n, &fi))
        return;
    const uint8_t *p = f + fi.payload;
    if (fi.type == 0x0806) {
        uint8_t mac[6];
        if (fi.plen < 28 || be16get(p) != 1 || be16get(p + 2) != 0x0800)
            return;
        bool to_me = answers(port, be32get(p + 24), true, mac);
        if (be16get(p + 6) == 2 || to_me) { /* a reply to this run, or a request to it: who the sender is */
            if (be16get(p + 6) == 1 || !memcmp(fi.dst, station(port), 6)) {
                ot_ipif_arp_learn(be32get(p + 14), p + 8);
                ip_hop_found(be32get(p + 14), p + 8);
            }
        }
        if (be16get(p + 6) != 1 || !to_me)
            return;
        uint8_t r[28];
        be16put(r, 1);
        be16put(r + 2, 0x0800);
        r[4] = 6;
        r[5] = 4;
        be16put(r + 6, 2); /* reply */
        memcpy(r + 8, mac, 6);
        memcpy(r + 14, p + 24, 4);
        memcpy(r + 18, p + 8, 10);
        uint8_t out[ETH_MIN];
        int len = build(out, port, fi.src, 0x0806, 0x0806, NULL, 0, r, sizeof r);
        transmit(port, out, len, -2);
        return;
    }
    ip_packet(port, fi.src, p, fi.plen, -1);
}

/* ---- DLPI requests ---- */

static void info_ack(int s, const lnk *l)
{
    ot_ifinfo inf;
    memset(&inf, 0, sizeof inf);
    port_info(l->port, &inf);
    uint8_t a[76 + 8 + 6];
    memset(a, 0, sizeof a);
    be32put(a, DL_INFO_ACK);
    be32put(a + 4, inf.mtu ? inf.mtu : ETH_MTU); /* dl_max_sdu */
    be32put(a + 8, 1);                             /* dl_min_sdu */
    be32put(a + 12, 8);                            /* dl_addr_length */
    be32put(a + 16, DL_ETHER);                     /* dl_mac_type */
    be32put(a + 24, l->state);                     /* dl_current_state */
    be32put(a + 28, (uint32_t)-2);                 /* dl_sap_length: after the address */
    be32put(a + 32, DL_CLDLS);                     /* dl_service_mode */
    /* The loopback is a style-2 provider (DL_ATTACH_REQ selects its PPA);
     * the host's adapters are style-1 (attached when the device is opened). */
    be32put(a + 52, l->port == LOOP_PORT ? DL_STYLE2 : DL_STYLE1); /* dl_provider_style */
    be32put(a + 56, 76);                           /* dl_addr_offset */
    be32put(a + 60, DL_VERSION_2);                 /* dl_version */
    be32put(a + 64, 6);                            /* dl_brdcst_addr_length */
    be32put(a + 68, 84);                           /* dl_brdcst_addr_offset */
    put_addr(a + 76, station(l->port), l->state == DL_IDLE ? l->sap : 0);
    memset(a + 84, 0xFF, 6);
    send_up(s, a, sizeof a, NULL, -1, true);
}

static bool part(const uint8_t *ctl, int32_t clen, uint32_t len_at, uint32_t off_at, const uint8_t **p, uint32_t *n)
{
    if ((int32_t)off_at + 4 > clen)
        return false;
    *n = be32get(ctl + len_at);
    uint32_t off = be32get(ctl + off_at);
    if (!*n) {
        *p = NULL;
        return true;
    }
    if (off > (uint32_t)clen || *n > (uint32_t)clen - off)
        return false;
    *p = ctl + off;
    return true;
}

/* A destination (6 bytes, then perhaps the SAP and a SNAP) and the SAPs
 * a frame to it goes with. */
static bool dest_of(const lnk *l, const uint8_t *a, uint32_t n, uint8_t mac[6], uint16_t *dsap, const uint8_t **snap)
{
    if (n < 6)
        return false;
    memcpy(mac, a, 6);
    *dsap = n >= 8 ? (uint16_t)be16get(a + 6) : l->sap;
    if (!*dsap)
        *dsap = l->sap;
    *snap = NULL;
    if (*dsap == 0xAA) {
        if (n >= 13)
            *snap = a + 8;
        else
            for (int k = 0; k < l->nsubs && !*snap; k++)
                if (l->subs[k].len == 5)
                    *snap = l->subs[k].b;
    }
    return true;
}

static void uderror(int s, const uint8_t *addr, uint32_t alen, uint32_t err, uint32_t unix_err)
{
    uint8_t e[20 + 16];
    if (alen > 16)
        alen = 16;
    be32put(e, DL_UDERROR_IND);
    be32put(e + 4, alen);
    be32put(e + 8, 20);
    be32put(e + 12, unix_err);
    be32put(e + 16, err);
    if (alen)
        memcpy(e + 20, addr, alen);
    send_up(s, e, 20 + (int32_t)alen, NULL, -1, false);
}

static void unitdata(int s, lnk *l, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen)
{
    const uint8_t *a;
    uint32_t alen;
    if (l->state != DL_IDLE) {
        error_ack(s, DL_UNITDATA_REQ, DL_OUTSTATE, 0);
        return;
    }
    uint8_t mac[6];
    uint16_t dsap;
    const uint8_t *snap;
    if (!part(ctl, clen, 4, 8, &a, &alen) || !dest_of(l, a, alen, mac, &dsap, &snap)) {
        uderror(s, a, alen, DL_BADADDR, 0);
        return;
    }
    int hdr = dsap >= 0x0600 ? ETH_HDR : ETH_HDR + 3 + (dsap == 0xAA ? 5 : 0);
    if (dlen < 0)
        dlen = 0;
    if (dlen > ETH_MAX - hdr) {
        uderror(s, a, alen, DL_BADDATA, 0);
        lports[l->port].out_discards++;
        return;
    }
    uint8_t f[ETH_MAX];
    uint16_t ssap = dsap >= 0x0600 ? dsap : l->sap;
    int n = build(f, l->port, mac, ssap, dsap, snap, LLC_UI, data, dlen);
    transmit(l->port, f, n, s);
}

/* DL_TEST_REQ, DL_XID_REQ and their responses: 802.2 control frames. */
static void llc_control(int s, lnk *l, uint32_t prim, const uint8_t *ctl, int32_t clen, const uint8_t *data,
                        int32_t dlen)
{
    const uint8_t *a;
    uint32_t alen;
    uint8_t mac[6];
    uint16_t dsap;
    const uint8_t *snap;
    if (l->state != DL_IDLE || l->sap > 0xFF) {
        error_ack(s, prim, l->state != DL_IDLE ? DL_OUTSTATE : DL_NOTSUPPORTED, 0);
        return;
    }
    if (!part(ctl, clen, 8, 12, &a, &alen) || !dest_of(l, a, alen, mac, &dsap, &snap) || dsap > 0xFF) {
        error_ack(s, prim, DL_BADADDR, 0);
        return;
    }
    bool response = prim == DL_TEST_RES || prim == DL_XID_RES;
    uint8_t ctrlb = (uint8_t)((prim == DL_XID_REQ || prim == DL_XID_RES ? LLC_XID : LLC_TEST) |
                              ((be32get(ctl + 4) & DL_POLL_FINAL) ? LLC_PF : 0));
    uint8_t f[ETH_MAX];
    int n = build(f, l->port, mac, (uint16_t)(l->sap | (response ? 1 : 0)), dsap, snap, ctrlb, data,
                  dlen > 0 ? dlen : 0);
    transmit(l->port, f, n, s);
}

static void bind_req(int s, lnk *l, const uint8_t *ctl, int32_t clen)
{
    if (clen < 24) {
        error_ack(s, DL_BIND_REQ, DL_BADPRIM, 0);
        return;
    }
    if (l->state != DL_UNBOUND) {
        error_ack(s, DL_BIND_REQ, DL_OUTSTATE, 0);
        return;
    }
    uint32_t sap = be32get(ctl + 4), mode = be32get(ctl + 12);
    if (sap > 0xFFFF || (sap > 0xFF && sap < 0x0600) || sap == 0) {
        error_ack(s, DL_BIND_REQ, DL_BADSAP, 0);
        return;
    }
    if (mode && !(mode & DL_CLDLS)) {
        error_ack(s, DL_BIND_REQ, DL_UNSUPPORTED, 0);
        return;
    }
    l->sap = (uint16_t)sap;
    l->state = DL_IDLE;
    l->nsubs = 0;
    uint8_t a[24 + 8];
    be32put(a, DL_BIND_ACK);
    be32put(a + 4, sap);
    be32put(a + 8, 8);
    be32put(a + 12, 24);
    be32put(a + 16, 0);
    be32put(a + 20, 0); /* dl_xidtest_flg: TEST and XID go to the user */
    put_addr(a + 24, station(l->port), (uint16_t)sap);
    send_up(s, a, sizeof a, NULL, -1, true);
    seg_want(l->port);
}

static void subs_bind(int s, lnk *l, const uint8_t *ctl, int32_t clen, bool bind)
{
    uint32_t prim = bind ? DL_SUBS_BIND_REQ : DL_SUBS_UNBIND_REQ;
    const uint8_t *a;
    uint32_t n;
    if (l->state != DL_IDLE) {
        error_ack(s, prim, DL_OUTSTATE, 0);
        return;
    }
    if (!part(ctl, clen, 8, 4, &a, &n) || (n != 2 && n != 5) || !a) {
        error_ack(s, prim, DL_BADADDR, 0);
        return;
    }
    if (bind) {
        uint32_t cls = clen >= 16 ? be32get(ctl + 12) : (n == 5 ? DL_HIERARCHICAL_BIND : DL_PEER_BIND);
        if ((n == 5) != (cls == DL_HIERARCHICAL_BIND) || (n == 5 && l->sap != 0xAA) ||
            (n == 2 && be16get(a) < 0x0600)) {
            error_ack(s, prim, DL_BADADDR, 0);
            return;
        }
        if (l->nsubs >= MAX_SUBS) {
            error_ack(s, prim, DL_TOOMANY, 0);
            return;
        }
        l->subs[l->nsubs].len = (uint8_t)n;
        memcpy(l->subs[l->nsubs].b, a, n);
        l->nsubs++;
        uint8_t ack[12 + 5];
        be32put(ack, DL_SUBS_BIND_ACK);
        be32put(ack + 4, 12);
        be32put(ack + 8, n);
        memcpy(ack + 12, a, n);
        send_up(s, ack, 12 + (int32_t)n, NULL, -1, true);
        return;
    }
    for (int k = 0; k < l->nsubs; k++)
        if (l->subs[k].len == n && !memcmp(l->subs[k].b, a, n)) {
            memmove(&l->subs[k], &l->subs[k + 1], sizeof l->subs[0] * (size_t)(l->nsubs - k - 1));
            l->nsubs--;
            ok_ack(s, prim);
            return;
        }
    error_ack(s, prim, DL_BADADDR, 0);
}

static bool multi_add(lnk *l, const uint8_t *a)
{
    for (int k = 0; k < l->nmulti; k++)
        if (!memcmp(l->multi[k], a, 6))
            return true;
    if (l->nmulti >= MAX_MULTI)
        return false;
    memcpy(l->multi[l->nmulti++], a, 6);
    return true;
}

static bool multi_remove(lnk *l, const uint8_t *a)
{
    for (int k = 0; k < l->nmulti; k++)
        if (!memcmp(l->multi[k], a, 6)) {
            memmove(l->multi[k], l->multi[k + 1], 6 * (size_t)(l->nmulti - k - 1));
            l->nmulti--;
            return true;
        }
    return false;
}

static void statistics(int s, const lnk *l)
{
    const lport *lp = &lports[l->port];
    const uint32_t v[] = { lp->in_octets, lp->in_ucast, lp->in_nucast, lp->in_discards, lp->in_errors,
                           lp->in_unknown, lp->out_octets, lp->out_ucast, lp->out_nucast, lp->out_discards,
                           lp->out_errors };
    uint8_t a[12 + sizeof v];
    be32put(a, DL_GET_STATISTICS_ACK);
    be32put(a + 4, (uint32_t)sizeof v);
    be32put(a + 8, 12);
    for (unsigned k = 0; k < sizeof v / sizeof v[0]; k++)
        be32put(a + 12 + 4 * k, v[k]);
    send_up(s, a, sizeof a, NULL, -1, true);
}

/* A message reaching the driver of a raw stream on a link device. */
void ot_link_put(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen)
{
    if (s < 0 || s >= MAX_PROVIDERS || !links[s].used)
        return;
    lnk *l = &links[s];
    if (clen < 0) { /* M_DATA: a whole frame (fast path, raw) */
        if (dlen < ETH_HDR || dlen > ETH_MAX || (!l->fastpath && !l->raw)) {
            lports[l->port].out_discards++;
            return;
        }
        uint8_t f[ETH_MAX];
        memcpy(f, data, (size_t)dlen);
        memcpy(f + 6, station(l->port), 6);
        int n = dlen;
        while (n < ETH_MIN)
            f[n++] = 0;
        transmit(l->port, f, n, s);
        return;
    }
    if (clen < 4)
        return;
    uint32_t prim = be32get(ctl);
    switch (prim) {
    case DL_INFO_REQ: info_ack(s, l); break;
    case DL_BIND_REQ: bind_req(s, l, ctl, clen); break;
    case DL_UNBIND_REQ:
        if (l->state != DL_IDLE) {
            error_ack(s, prim, DL_OUTSTATE, 0);
            break;
        }
        l->state = DL_UNBOUND;
        l->sap = 0;
        l->nsubs = 0;
        ok_ack(s, prim);
        break;
    case DL_SUBS_BIND_REQ: subs_bind(s, l, ctl, clen, true); break;
    case DL_SUBS_UNBIND_REQ: subs_bind(s, l, ctl, clen, false); break;
    case DL_ENABMULTI_REQ:
    case DL_DISABMULTI_REQ: {
        const uint8_t *a;
        uint32_t n;
        if (!part(ctl, clen, 4, 8, &a, &n) || n != 6 || !(a[0] & 1)) {
            error_ack(s, prim, DL_BADADDR, 0);
            break;
        }
        bool ok = prim == DL_ENABMULTI_REQ ? multi_add(l, a) : multi_remove(l, a);
        if (ok)
            ok_ack(s, prim);
        else
            error_ack(s, prim, prim == DL_ENABMULTI_REQ ? DL_TOOMANY : DL_NOTENAB, 0);
        if (ok && prim == DL_ENABMULTI_REQ)
            seg_want(l->port);
        break;
    }
    case DL_PROMISCON_REQ:
    case DL_PROMISCOFF_REQ: {
        uint32_t level = clen >= 8 ? be32get(ctl + 4) : 0;
        uint8_t bit = level == DL_PROMISC_PHYS ? PR_PHYS : level == DL_PROMISC_SAP ? PR_SAP
                    : level == DL_PROMISC_MULTI ? PR_MULTI : 0;
        if (!bit) {
            error_ack(s, prim, DL_NOTSUPPORTED, 0);
            break;
        }
        if (prim == DL_PROMISCOFF_REQ && !(l->promisc & bit)) {
            error_ack(s, prim, DL_NOTENAB, 0);
            break;
        }
        if (prim == DL_PROMISCON_REQ)
            l->promisc |= bit;
        else
            l->promisc &= (uint8_t)~bit;
        ok_ack(s, prim);
        seg_want(l->port);
        break;
    }
    case DL_UNITDATA_REQ: unitdata(s, l, ctl, clen, data, dlen); break;
    case DL_TEST_REQ:
    case DL_TEST_RES:
    case DL_XID_REQ:
    case DL_XID_RES: llc_control(s, l, prim, ctl, clen, data, dlen); break;
    case DL_PHYS_ADDR_REQ: {
        uint32_t type = clen >= 8 ? be32get(ctl + 4) : DL_CURR_PHYS_ADDR;
        ot_ifinfo inf;
        memset(&inf, 0, sizeof inf);
        port_info(l->port, &inf);
        uint8_t a[12 + 6];
        be32put(a, DL_PHYS_ADDR_ACK);
        be32put(a + 4, 6);
        be32put(a + 8, 12);
        memcpy(a + 12, type == DL_FACT_PHYS_ADDR ? inf.mac : station(l->port), 6);
        send_up(s, a, sizeof a, NULL, -1, true);
        break;
    }
    case DL_SET_PHYS_ADDR_REQ: {
        const uint8_t *a;
        uint32_t n;
        if (!part(ctl, clen, 4, 8, &a, &n) || n != 6 || (a[0] & 1)) {
            error_ack(s, prim, DL_BADADDR, 0);
            break;
        }
        station(l->port);
        memcpy(lports[l->port].station, a, 6);
        ok_ack(s, prim);
        break;
    }
    case DL_GET_STATISTICS_REQ: statistics(s, l); break;
    case DL_ATTACH_REQ:
        /* Style 2 (the loopback): attach an unattached stream to a PPA.  The
         * host's adapters are style 1 (attached when opened), so they have no
         * unattached state to attach from. */
        if (l->port != LOOP_PORT || l->state != DL_UNATTACHED) {
            error_ack(s, prim, DL_OUTSTATE, 0);
            break;
        }
        if ((clen >= 8 ? be32get(ctl + 4) : 0) != LOOP_PPA) { /* the loopback has one PPA */
            error_ack(s, prim, DL_BADPPA, 0);
            break;
        }
        l->state = DL_UNBOUND;
        ok_ack(s, prim);
        break;
    case DL_DETACH_REQ:
        /* Style 2: detach an attached, unbound stream back to unattached, so
         * it can attach to a PPA again.  A bound stream must unbind first, and
         * style-1 providers have no unattached state. */
        if (l->port != LOOP_PORT || l->state != DL_UNBOUND) {
            error_ack(s, prim, DL_OUTSTATE, 0);
            break;
        }
        l->sap = 0;
        l->nsubs = 0;
        l->nmulti = 0;
        l->promisc = 0;
        l->raw = l->fastpath = false;
        l->state = DL_UNATTACHED;
        ok_ack(s, prim);
        break;
    case DL_UDQOS_REQ: error_ack(s, prim, DL_NOTSUPPORTED, 0); break;
    default: error_ack(s, prim, prim <= DL_GET_STATISTICS_ACK ? DL_NOTSUPPORTED : DL_BADPRIM, 0); break;
    }
}

/* An ioctl for the link driver: kEINVALErr when it isn't one of its. */
int32_t ot_link_ioctl(int s, uint32_t cmd, gaddr buf, int32_t room, int32_t *len)
{
    if (s < 0 || s >= MAX_PROVIDERS || !links[s].used)
        return kEINVALErr;
    lnk *l = &links[s];
    switch (cmd) {
    case I_OTSetFramingType: {
        /* transparent: the argument is the framing (kOTGetFramingValue reads it) */
        uint32_t want = room < 0 ? buf : (buf && room >= 4 ? rd32(buf) : 0xFFFFFFFFu);
        const uint32_t can = kOTFramingEthernet | kOTFramingEthernetIPX | kOTFraming8023 | kOTFraming8022;
        if (want == 0xFFFFFFFFu)
            return (int32_t)(l->framing ? l->framing : can);
        if (!want || (want & ~can))
            return kEINVALErr;
        l->framing = want;
        return 0;
    }
    case I_OTSetRawMode: {
        uint32_t mode = room < 0 ? buf : (buf && room >= 4 ? rd32(buf) : kOTRawRcvOn);
        l->raw = mode == kOTRawRcvOn || mode == kOTRawRcvOnWithTimeStamp;
        return 0;
    }
    case DLIOCRAW:
        l->raw = true;
        l->fastpath = true;
        if (len)
            *len = 0;
        return 0;
    case DL_IOC_HDR_INFO: {
        /* the data: a DL_UNITDATA_REQ; back with the frame header for it */
        if (room < 20 || !buf || l->state != DL_IDLE)
            return kEINVALErr;
        uint8_t req[64];
        uint32_t n = (uint32_t)(room < (int32_t)sizeof req ? room : (int32_t)sizeof req);
        gget(req, buf, n);
        const uint8_t *a;
        uint32_t alen;
        uint8_t mac[6];
        uint16_t dsap;
        const uint8_t *snap;
        if (be32get(req) != DL_UNITDATA_REQ || !part(req, (int32_t)n, 4, 8, &a, &alen) ||
            !dest_of(l, a, alen, mac, &dsap, &snap))
            return kEINVALErr;
        uint8_t f[ETH_MIN + 8];
        int hdr = dsap >= 0x0600 ? ETH_HDR : ETH_HDR + 3 + (dsap == 0xAA && snap ? 5 : 0);
        build(f, l->port, mac, dsap >= 0x0600 ? dsap : l->sap, dsap, snap, LLC_UI, NULL, 0);
        uint32_t used = alen + be32get(req + 8);
        if (used < 20)
            used = 20;
        if ((int32_t)(used + (uint32_t)hdr) > room)
            return kEINVALErr;
        gput(buf + used, f, (uint32_t)hdr);
        if (len)
            *len = (int32_t)(used + (uint32_t)hdr);
        l->fastpath = true;
        return 0;
    }
    default: return kEINVALErr;
    }
}

/* ---- Streams on the devices ---- */

void ot_link_open(int s, const char *driver)
{
    if (s < 0 || s >= MAX_PROVIDERS)
        return;
    lnk *l = &links[s];
    memset(l, 0, sizeof *l);
    int port = port_of(driver);
    scan_top_use(&links_top, s, MAX_PROVIDERS);
    l->used = true;
    l->port = (uint8_t)(port < 0 ? 0 : port);
    l->state = DL_UNBOUND;
    l->framing = kOTFramingEthernet | kOTFraming8022;
}

void ot_link_close(int s)
{
    if (s < 0 || s >= MAX_PROVIDERS || !links[s].used)
        return;
    lnk *l = &links[s];
    if (l->ipm)
        ot_ipif_unplumb(s);
    for (int k = 0; k < l->nrx; k++)
        bb_free(l->rx[k].frame);
    memset(l, 0, sizeof *l);
    if (s == ip_stream)
        ip_stream = -1;
}

/* ip's module (ipm) or arp's (arpm) pushed on a raw stream of a link
 * device, as an interface is plumbed: bound to IP's (or ARP's) type if it
 * isn't yet, and for ipm an interface of IP's (ot_ipif.c) until it is
 * popped or the stream closes. */
void ot_link_ip_module(int s, bool arp, bool pushed)
{
    if (s < 0 || s >= MAX_PROVIDERS || !links[s].used || links[s].ep)
        return;
    lnk *l = &links[s];
    if (!pushed) {
        if (!arp && l->ipm)
            ot_ipif_unplumb(s);
        if (arp)
            l->arpm = false;
        else
            l->ipm = false;
        return;
    }
    if (arp)
        l->arpm = true;
    else
        l->ipm = true;
    /* A style-2 loopback stream plumbed with no PPA selected (unattached):
     * attach it to the loopback's PPA, so it binds and is named for its
     * device ("loop0") rather than left unattached. */
    if (l->port == LOOP_PORT && l->state == DL_UNATTACHED)
        l->state = DL_UNBOUND;
    if (l->state == DL_UNBOUND) {
        uint8_t bind[24];
        memset(bind, 0, sizeof bind);
        be32put(bind, DL_BIND_REQ);
        be32put(bind + 4, arp ? 0x0806 : 0x0800);
        be32put(bind + 12, DL_CLDLS);
        ots_send_down(s, bind, sizeof bind, NULL, -1);
    }
    if (arp)
        return;
    ot_ifinfo inf;
    memset(&inf, 0, sizeof inf);
    port_info(l->port, &inf);
    char device[36] = "loop";
    if (l->port != LOOP_PORT) {
        char names[16][36];
        ot_ifinfo infos[16];
        int n = ot_port_interfaces(names, infos, 16);
        snprintf(device, sizeof device, "%s", l->port < n ? names[l->port] : "enet");
    }
    ot_ipif_plumb(s, l->port, device, inf.mtu, station(l->port));
}

/* ---- TCP/IP's link stream ---- */

/* The head of TCP/IP's link stream: what comes up through its modules
 * is IP's (true: taken). */
bool ot_link_head_take(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen)
{
    if (s >= 0 && s < MAX_PROVIDERS && s != ip_stream && links[s].used && (links[s].ipm || links[s].arpm)) {
        /* a stream of the program's with ip's module on top: IP's datagrams
         * to this run's IP, the rest (ARP, acknowledgements) its own */
        if (!links[s].ipm)
            return true;
        if (clen >= 24 && be32get(ctl) == DL_UNITDATA_IND && dlen > 0) {
            uint32_t soff = be32get(ctl + 16), slen = be32get(ctl + 12);
            if (soff + 6 <= (uint32_t)clen && slen >= 6)
                ip_packet(links[s].port, ctl + soff, data, dlen, s);
        } else if (clen < 0 && dlen > ETH_HDR) {
            frame_info fi;
            if (parse(data, dlen, &fi) && fi.dix && fi.type == 0x0800)
                ip_packet(links[s].port, fi.src, data + fi.payload, fi.plen, s);
        }
        return true;
    }
    if (s != ip_stream || s < 0)
        return false;
    if (clen >= 4 && be32get(ctl) == DL_UNITDATA_IND && dlen > 0 && clen >= 24) {
        uint32_t soff = be32get(ctl + 16), slen = be32get(ctl + 12);
        if (soff + 6 <= (uint32_t)clen && slen >= 6 && memcmp(ctl + soff, mirror_mac, 6))
            ip_packet(links[s].port, ctl + soff, data, dlen, -1);
    } else if (clen < 0 && dlen > ETH_HDR) {
        frame_info fi;
        if (parse(data, dlen, &fi) && fi.dix && fi.type == 0x0800 && memcmp(fi.src, mirror_mac, 6))
            ip_packet(links[s].port, fi.src, data + fi.payload, fi.plen, -1);
    }
    return true; /* acknowledgements and the rest: IP's own */
}

uint32_t ot_link_my_ip(void) { return my_ip(); }

/* A datagram back from the host's side (ot_egress.c): up TCP/IP's link
 * stream as a frame from host_mac, so its modules see it before IP
 * forwards it; into IP's forwarding when there is no such stream; or, an
 * answer of the run's own IP, routed out. */
void ot_link_from_host(const uint8_t *ip, int n, int how)
{
    if (n < 20 || n > ETH_MTU)
        return;
    if (how == OT_EGRESS_LOCAL) {
        ot_mib_link_ip(true, ip, n);
        ip_route_out(ip, n);
        return;
    }
    if (how == OT_EGRESS_UP && ip_stream >= 0 && ot_providers[ip_stream].used) {
        int port = links[ip_stream].port;
        uint8_t f[ETH_MAX];
        memcpy(f, station(port), 6);
        memcpy(f + 6, host_mac, 6);
        be16put(f + 12, 0x0800);
        memcpy(f + ETH_HDR, ip, (size_t)n);
        frame_info fi;
        if (!parse(f, n + ETH_HDR, &fi))
            return;
        lports[port].in_octets += (uint32_t)(n + ETH_HDR);
        lports[port].in_ucast++;
        to_stream(ip_stream, &links[ip_stream], f, n + ETH_HDR, &fi);
        return;
    }
    ip_packet(0, host_mac, ip, n, -1);
}

/* The datagrams TCP/IP carries on the host's sockets go through the
 * modules below IP as their frames would have: down from IP to the
 * driver, which drops a frame for mirror_mac (the router a Mac would have
 * sent it to), or up from the driver as one from mirror_mac, which IP at
 * the top drops.  The port counts them as its traffic either way. */
void ot_link_mirror(bool out, const uint8_t *ip, int n)
{
    if (n <= 0 || n > ETH_MTU)
        return;
    int port = ip_stream >= 0 && ot_providers[ip_stream].used ? links[ip_stream].port : 0;
    lport *lp = &lports[port];
    if (ip_stream < 0 || !ot_providers[ip_stream].used) {
        if (out) {
            lp->out_octets += (uint32_t)(n + ETH_HDR);
            lp->out_ucast++;
        } else {
            lp->in_octets += (uint32_t)(n + ETH_HDR);
            lp->in_ucast++;
        }
        return;
    }
    if (out) {
        uint8_t req[20 + 8];
        be32put(req, DL_UNITDATA_REQ);
        be32put(req + 4, 8);
        be32put(req + 8, 20);
        be32put(req + 12, 0);
        be32put(req + 16, 0);
        put_addr(req + 20, mirror_mac, 0x0800);
        ots_send_down(ip_stream, req, sizeof req, ip, n);
        return;
    }
    uint8_t f[ETH_MAX];
    memcpy(f, station(port), 6);
    memcpy(f + 6, mirror_mac, 6);
    be16put(f + 12, 0x0800);
    memcpy(f + ETH_HDR, ip, (size_t)n);
    frame_info fi;
    if (!parse(f, n + ETH_HDR, &fi))
        return;
    lp->in_octets += (uint32_t)(n + ETH_HDR);
    lp->in_ucast++;
    to_stream(ip_stream, &links[ip_stream], f, n + ETH_HDR, &fi);
}

static void ip_stream_close(void)
{
    if (ip_stream >= 0 && ot_providers[ip_stream].used) {
        LOGF(LOG_TRAPS, "OT: TCP/IP's link stream closed\n");
        ot_close_provider(&ot_providers[ip_stream]);
    }
    ip_stream = -1;
}

/* TCP/IP's link stream made again when the modules its configuration
 * pushes below IP change: "enet" with them pushed, bound to IP's type. */
static void ip_stream_sync(void)
{
    char want[MAX_IPMODS][32];
    int n = ot_netsetup_below_ip(want, MAX_IPMODS);
    bool same = ip_tried && n == nip_mods;
    for (int i = 0; same && i < n; i++)
        same = !strcmp(want[i], ip_mods[i]);
    if (same)
        return;
    ip_tried = true;
    nip_mods = n;
    memcpy(ip_mods, want, sizeof want);
    ip_stream_close();
    if (!n)
        return;
    for (int i = 0; i < n; i++) {
        bool driver = false;
        if (!ot_kernel_module(want[i], &driver) || driver) {
            LOGF(LOG_UNIMPL, "OT: TCP/IP's configuration pushes \"%s\" below IP, and there is no such STREAMS "
                             "module (its OTModl$ library isn't in the Extensions folder)\n", want[i]);
            return;
        }
    }
    int s = ots_open_link("enet");
    if (s < 0)
        return;
    /* the last named is pushed first, so the first ends up just below IP */
    for (int i = n - 1; i >= 0; i--) {
        int32_t r = ots_push(s, want[i]);
        if (r) {
            LOGF(LOG_UNIMPL, "OT: the module \"%s\" below IP wouldn't open (%d)\n", want[i], r);
            ot_close_provider(&ot_providers[s]);
            return;
        }
    }
    ip_stream = s;
    links[s].ip = true;
    uint8_t bind[24];
    memset(bind, 0, sizeof bind);
    be32put(bind, DL_BIND_REQ);
    be32put(bind + 4, 0x0800);
    be32put(bind + 12, DL_CLDLS);
    ots_send_down(s, bind, sizeof bind, NULL, -1);
    LOGF(LOG_TRAPS, "OT: TCP/IP's link stream: IP over %s%s on enet\n", want[0], n > 1 ? " ..." : "");
}

void ot_netsetup_changed(void)
{
    ip_tried = false; /* tried again, even with the same modules */
    nip_mods = -1;
    ip_stream_sync();
}

/* ---- Ethernet endpoints ---- */

/* An endpoint's configuration names a link device: "enet", "enet1" ... */
bool ot_link_endpoint_config(const char *config)
{
    char name[32];
    size_t n = 0;
    while (config[n] && config[n] != '(' && config[n] != ',' && config[n] != ':' && n < sizeof name - 1)
        n++;
    memcpy(name, config, n);
    name[n] = 0;
    return ot_link_device(name) || !strcmp(name, "enet8022x");
}

int32_t ot_link_ep_open(provider *p, const char *config)
{
    int i = (int)(p - ot_providers);
    char name[32];
    size_t n = 0;
    while (config[n] && config[n] != '(' && config[n] != ',' && config[n] != ':' && n < sizeof name - 1)
        n++;
    memcpy(name, config, n);
    name[n] = 0;
    if (!strcmp(name, "enet8022x"))
        snprintf(name, sizeof name, "enet");
    if (port_of(name) < 0)
        return kOTBadConfigurationErr;
    ot_link_open(i, name);
    links[i].ep = true;
    p->state = T_UNBND;
    return kOTNoError;
}

void ot_link_info(gaddr info)
{
    if (!info)
        return;
    wr32(info + 0, 4 + 6 + 2 + 5);    /* addr: a T8022Address with its SNAP */
    wr32(info + 4, 64);               /* options */
    wr32(info + 8, ETH_MTU);          /* tsdu */
    wr32(info + 12, (uint32_t)-2);    /* etsdu: none */
    wr32(info + 16, (uint32_t)-2);    /* connect */
    wr32(info + 20, (uint32_t)-2);    /* discon */
    wr32(info + 24, T_CLTS);
    wr32(info + 28, 0x2);             /* T_XPG4_1 */
}

static void ep_queue(int s, const uint8_t *f, int n)
{
    lnk *l = &links[s];
    provider *p = &ot_providers[s];
    if (l->nrx >= MAX_RXQ) {
        lports[l->port].in_discards++;
        return;
    }
    uint8_t *copy = bb_malloc((size_t)n, BB_BYTES);
    if (!copy)
        return;
    memcpy(copy, f, (size_t)n);
    l->rx[l->nrx++] = (rxframe){ copy, (uint16_t)n, 0 };
    if (!p->told_data) {
        p->told_data = true;
        ot_post(p, T_DATA, 0, 0);
    }
}

static void ep_drop_first(lnk *l)
{
    bb_free(l->rx[0].frame);
    memmove(&l->rx[0], &l->rx[1], sizeof l->rx[0] * (size_t)(l->nrx - 1));
    l->nrx--;
}

/* A T8022Address into a netbuf (maxlen, len, buf). */
static void put_8022(gaddr nb, const uint8_t *mac, uint16_t sap, const uint8_t *snap)
{
    if (!nb)
        return;
    uint32_t want = snap ? 17 : 12, room = rd32(nb);
    gaddr buf = rd32(nb + 8);
    if (!buf || room < want) {
        wr32(nb + 4, 0);
        return;
    }
    uint8_t a[17];
    be32put(a, AF_8022);
    memcpy(a + 4, mac, 6);
    be16put(a + 10, sap);
    if (snap)
        memcpy(a + 12, snap, 5);
    gput(buf, a, want);
    wr32(nb + 4, want);
}

static uint32_t ep_option(provider *p, uint32_t name)
{
    uint32_t v = 0;
    return ot_option_long(p, 0x454E4554 /* LNK_ENET */, name, &v) ? v : 0;
}

/* An option set on an Ethernet endpoint (ot_options.c): the multicast
 * addresses, promiscuous and raw modes take effect here. */
bool ot_link_option(provider *p, uint32_t name, const uint8_t *v, uint32_t len)
{
    int s = (int)(p - ot_providers);
    if (s < 0 || s >= MAX_PROVIDERS || !links[s].used)
        return false;
    lnk *l = &links[s];
    switch (name) {
    case 0x1000: return len >= 6 && (v[0] & 1) && multi_add(l, v);   /* OPT_ADDMCAST */
    case 0x1001: return len >= 6 && multi_remove(l, v);              /* OPT_DELMCAST */
    case 0x1004: /* OPT_SETRAWMODE */
        l->raw = len >= 4 && (be32get(v) == kOTRawRcvOn || be32get(v) == kOTRawRcvOnWithTimeStamp);
        return true;
    case 0x1005: { /* OPT_SETPROMISCUOUS: DL_PROMISC_PHYS ..., or DL_PROMISC_OFF */
        uint32_t x = len >= 4 ? be32get(v) : 0;
        l->promisc = x == DL_PROMISC_PHYS ? (PR_PHYS | PR_SAP | PR_MULTI) : x == DL_PROMISC_SAP ? PR_SAP
                   : x == DL_PROMISC_MULTI ? PR_MULTI : 0;
        if (l->promisc)
            seg_want(l->port);
        return true;
    }
    default: return true; /* OPT_RCVPACKETTYPE, OPT_RCVDESTADDR: kept, read when receiving */
    }
}

static void ep_bind(ppc_cpu *c, provider *p, lnk *l)
{
    gaddr req = R(1), ret = R(2);
    if (p->state != T_UNBND) {
        ot_complete(c, p, T_BINDCOMPLETE, kOTOutStateErr, ret);
        return;
    }
    uint8_t a[17];
    memset(a, 0, sizeof a);
    uint32_t alen = req ? rd32(req + 4) : 0;
    if (alen > sizeof a)
        alen = sizeof a;
    if (alen && rd32(req + 8))
        gget(a, rd32(req + 8), alen);
    uint16_t sap = alen >= 12 ? (uint16_t)be16get(a + 10) : 0;
    if (!sap || (sap > 0xFF && sap < 0x0600)) {
        ot_complete(c, p, T_BINDCOMPLETE, kOTBadAddressErr, ret);
        return;
    }
    l->sap = sap;
    l->state = DL_IDLE;
    l->nsubs = 0;
    if (sap == 0xAA && alen >= 17) {
        l->subs[0].len = 5;
        memcpy(l->subs[0].b, a + 12, 5);
        l->nsubs = 1;
    }
    p->state = T_IDLE;
    if (ret) {
        put_8022(ret, station(l->port), sap, l->nsubs ? l->subs[0].b : NULL);
        wr32(ret + 12, 0);
    }
    seg_want(l->port);
    ot_complete(c, p, T_BINDCOMPLETE, kOTNoError, ret);
}

static void ep_snd(ppc_cpu *c, provider *p, lnk *l)
{
    gaddr ud = R(1);
    if (p->state != T_IDLE) {
        RETURN((uint32_t)kOTOutStateErr);
        return;
    }
    if (!ud) {
        RETURN((uint32_t)kOTBadDataErr);
        return;
    }
    uint8_t a[17];
    memset(a, 0, sizeof a);
    uint32_t alen = rd32(ud + 4);
    if (alen > sizeof a)
        alen = sizeof a;
    if (alen && rd32(ud + 8))
        gget(a, rd32(ud + 8), alen);
    if (alen < 10) {
        RETURN((uint32_t)kOTBadAddressErr);
        return;
    }
    uint16_t dsap = alen >= 12 ? (uint16_t)be16get(a + 10) : l->sap;
    if (!dsap)
        dsap = l->sap;
    const uint8_t *snap = dsap == 0xAA ? (alen >= 17 ? a + 12 : (l->nsubs ? l->subs[0].b : NULL)) : NULL;
    gaddr data = rd32(ud + 32);
    uint32_t dlen = ot_data_len(data, rd32(ud + 28));
    int hdr = dsap >= 0x0600 ? ETH_HDR : ETH_HDR + 3 + (snap ? 5 : 0);
    if (dlen > (uint32_t)(ETH_MAX - hdr)) {
        RETURN((uint32_t)kOTBadDataErr);
        return;
    }
    uint8_t payload[ETH_MAX];
    ot_data_get(payload, data, rd32(ud + 28), dlen);
    uint8_t f[ETH_MAX];
    int n = build(f, l->port, a + 4, dsap >= 0x0600 ? dsap : l->sap, dsap, snap, LLC_UI, payload, (int)dlen);
    transmit(l->port, f, n, (int)(p - ot_providers));
    RETURN(kOTNoError);
}

/* An option for OTRcvUData's opt netbuf: TOption is len, level, name,
 * status, value. */
static uint32_t put_opt(uint8_t *out, uint32_t room, uint32_t name, const uint8_t *v, uint32_t vlen)
{
    uint32_t len = 16 + vlen, padded = (len + 3) & ~3u;
    if (padded > room)
        return 0;
    memset(out, 0, padded);
    be32put(out, len);
    be32put(out + 4, 0x454E4554);
    be32put(out + 8, name);
    be32put(out + 12, 0x0020); /* T_SUCCESS */
    memcpy(out + 16, v, vlen);
    return padded;
}

static void ep_rcv(ppc_cpu *c, provider *p, lnk *l)
{
    gaddr ud = R(1), flagsp = R(2);
    if (p->state != T_IDLE) {
        RETURN((uint32_t)kOTOutStateErr);
        return;
    }
    while (!l->nrx && p->blocking && !p->async) {
        if (!ot_wait_slice(p))
            break;
        opentransport_poll();
    }
    if (!l->nrx) {
        p->told_data = false;
        RETURN((uint32_t)kOTNoDataErr);
        return;
    }
    rxframe *r = &l->rx[0];
    frame_info fi;
    if (!parse(r->frame, r->len, &fi)) {
        ep_drop_first(l);
        RETURN((uint32_t)kOTNoDataErr);
        return;
    }
    const uint8_t *data = l->raw ? r->frame : r->frame + fi.payload;
    uint32_t total = l->raw ? r->len : (uint32_t)fi.plen;
    if (ud) {
        put_8022(ud, fi.src, src_sap(&fi), fi.snap ? fi.snap_id : NULL);
        /* opt: the packet's type and destination when asked for */
        uint32_t room = rd32(ud + 12), used = 0;
        uint32_t cap = room < 64 ? room : 64;
        gaddr ob = rd32(ud + 20);
        uint8_t opts[64];
        if (ob && cap) {
            if (ep_option(p, 0x1002)) { /* OPT_RCVPACKETTYPE */
                uint8_t v[4];
                be32put(v, fi.bcast ? 2 : fi.group ? 1 : 0); /* kETypeBroadcast, kETypeMulticast, kETypeStandard */
                used += put_opt(opts + used, cap - used, 0x1002, v, 4);
            }
            if (ep_option(p, 0x1003)) { /* OPT_RCVDESTADDR */
                uint8_t v[8];
                put_addr(v, fi.dst, fi.dix ? fi.type : fi.dsap);
                used += put_opt(opts + used, cap - used, 0x1003, v, 8);
            }
            if (used)
                gput(ob, opts, used);
        }
        wr32(ud + 16, used);
        uint32_t room_d = rd32(ud + 24), left = total - r->off;
        uint32_t n = left < room_d ? left : room_d;
        gaddr db = rd32(ud + 32);
        if (db && n)
            gput(db, data + r->off, n);
        wr32(ud + 28, n);
        r->off = (uint16_t)(r->off + n);
        if (flagsp)
            wr32(flagsp, r->off < total ? T_MORE : 0);
    }
    if (!ud || r->off >= total)
        ep_drop_first(l);
    if (!l->nrx)
        p->told_data = false;
    RETURN(kOTNoError);
}

/* An Ethernet endpoint's call, by the name of the call it came through. */
void ot_link_call(ppc_cpu *c, provider *p, const char *fn)
{
    int s = (int)(p - ot_providers);
    lnk *l = &links[s];
    if (!strcmp(fn, "ot_Bind")) {
        ep_bind(c, p, l);
    } else if (!strcmp(fn, "ot_Unbind")) {
        if (p->state != T_IDLE) {
            ot_complete(c, p, T_UNBINDCOMPLETE, kOTOutStateErr, 0);
            return;
        }
        l->state = DL_UNBOUND;
        l->sap = 0;
        while (l->nrx)
            ep_drop_first(l);
        p->state = T_UNBND;
        p->told_data = false;
        ot_complete(c, p, T_UNBINDCOMPLETE, kOTNoError, 0);
    } else if (!strcmp(fn, "ot_SndUData")) {
        ep_snd(c, p, l);
    } else if (!strcmp(fn, "ot_RcvUData")) {
        ep_rcv(c, p, l);
    } else if (!strcmp(fn, "ot_Look")) {
        RETURN(l->nrx ? T_DATA : 0);
    } else if (!strcmp(fn, "ot_CountDataBytes")) {
        if (!l->nrx) {
            RETURN((uint32_t)kOTNoDataErr);
            return;
        }
        frame_info fi;
        uint32_t n = 0;
        if (parse(l->rx[0].frame, l->rx[0].len, &fi))
            n = (l->raw ? l->rx[0].len : (uint32_t)fi.plen) - l->rx[0].off;
        if (R(1))
            wr32(R(1), n);
        RETURN(kOTNoError);
    } else if (!strcmp(fn, "ot_GetProtAddress")) {
        gaddr bound = R(1), peer = R(2);
        if (bound) {
            if (p->state == T_IDLE)
                put_8022(bound, station(l->port), l->sap, l->nsubs ? l->subs[0].b : NULL);
            else
                wr32(bound + 4, 0);
        }
        if (peer)
            wr32(peer + 4, 0);
        ot_complete(c, p, T_GETPROTADDRCOMPLETE, kOTNoError, 0);
    } else {
        /* connections, orderly release, address resolution: not Ethernet's */
        RETURN((uint32_t)kOTNotSupportedErr);
    }
}

/* ---- Polling, resetting ---- */

void ot_link_poll(void)
{
    ip_stream_sync();
    ot_egress_poll();
    if (seg_fd < 0 && !listening())
        return;
    if (!seg_open())
        return;
    uint8_t buf[5 + ETH_MAX + 64];
    for (int k = 0; k < 256; k++) {
        ssize_t r = recv(seg_fd, buf, sizeof buf, 0);
        if (r < 0)
            break;
        if (r < 5 + ETH_HDR || r > 5 + ETH_MAX)
            continue;
        if (be32get(buf) == seg_sender)
            continue; /* our own */
        int port = buf[4];
        if (port >= MAX_LPORTS)
            continue;
        lport *lp = &lports[port];
        lp->in_octets += (uint32_t)(r - 5);
        if (buf[5] & 1)
            lp->in_nucast++;
        else
            lp->in_ucast++;
        dispatch(port, buf + 5, (int)r - 5, -1);
    }
}

/* The segment's socket closed (the machine reset, or the process's
 * sockets closed as at its end): opened again when next needed. */
void ot_link_close_socket(void)
{
    ot_egress_reset();
    if (seg_fd >= 0)
        close(seg_fd);
    seg_fd = -1;
    seg_failed = false;
}

void ot_link_reset(void)
{
    ot_link_close_socket();
    for (int i = 0; i < MAX_PROVIDERS; i++)
        if (links[i].used)
            ot_link_close(i);
    memset(links, 0, sizeof links);
    ip_stream = -1;
    nip_mods = 0;
    ip_tried = false;
    memset(lports, 0, sizeof lports);
    ot_ipif_reset();
}

/* The port record for a module's device number (OTFindPortByDev): the
 * port of the link stream it was opened on, or none. */
gaddr ot_link_port_by_dev(uint32_t dev)
{
    int s = (int)(dev & 0x3FFFF);
    if (s < 0 || s >= MAX_PROVIDERS || !links[s].used)
        return 0;
    char names[16][36];
    ot_ifinfo infos[16];
    int n = ot_port_interfaces(names, infos, 16);
    return links[s].port < n ? ot_port_record_named(names[links[s].port]) : 0;
}
