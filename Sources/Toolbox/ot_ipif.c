/*
 * IP's interfaces, routes and ARP entries as this run's TCP/IP has them,
 * and Mentat's socket ioctls on them (MIOC_SIOC, 'j': OpenTransport's
 * stack took SVR4's numbers in that group), sent to ip, tcp, udp or arp
 * by I_STR or OTIoctl, or to a link stream with ip's module ("ipm")
 * pushed: IPNetRouter's Interfaces and Routes windows set an interface's
 * address, mask and flags and add routes with them.
 *
 * Nothing here touches the host's interfaces or routing table.  The
 * interfaces start as the host's (the loopback and the adapters TCP/IP is
 * on, named as Open Transport named them: enet0, enet1); what a program
 * sets on one of those is kept for the run, over what the host reports
 * (the log says so).  A link stream with "ipm" pushed (a port's DLPI
 * device: enet, enet1 ..., or the loopback device "loop") is an interface
 * of the program's own, there until the stream closes or ipm is popped:
 * named for its device ("enet0", "loop0", and "enet0:1" ... when the name
 * is taken, or the "<device>:<n>" a program first asks for while it has no
 * name of a program's yet).  The simulated Ethernet (ot_link.c) answers ARP and ICMP echo
 * for the addresses of the interfaces that are up on its port, and ARP
 * for published ARP entries, and routes datagrams between interfaces
 * when ip_forwarding is set (the routes and ARP entries here: the ones a
 * program set, and those learned on the segment).  ip's reports (ip_ipif_status, ip_ire_status,
 * arp_cache_report) and the MIB's address and route tables come from here.
 *
 * Layouts (Mentat's, as IPNetRouter fills them): ifreq is 52 bytes, the
 * name (36, a provider name's size) then the union: a sockaddr (family,
 * port, address), the flags as a short, or a long (metric, MTU, mux IDs).
 * rtentry is 56: hash, destination (4), gateway (20), flags as a short
 * (36), refcnt, use, ifp, and the mask at 52 (Mentat's; SVR4's had none).
 * arpreq is 36: the protocol address, the hardware address (a sockaddr,
 * the station's 6 bytes in sa_data), flags.  Guessed: the error for an
 * interface IP doesn't have (EINVAL, which IPNetRouter takes as "not
 * plumbed"), rt_mask's place (IPNetRouter writes it there), the naming of
 * a second interface on a port.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "machine.h"
#include "ot_internal.h"
#include "tb_internal.h"

enum { kEINVALErr = -3221, kENXIOErr = -3205, kESRCHErr = -3202, kEEXISTErr = -3216, kENOSPCErr = -3227 };

/* MIOC_SIOC ('j') with SVR4's numbers. */
#define SIOC(n) (0x6A00u | (n))
enum {
    SIOCADDRT = SIOC(10), SIOCDELRT = SIOC(11), SIOCSIFADDR = SIOC(12), SIOCGIFADDR = SIOC(13),
    SIOCSIFDSTADDR = SIOC(14), SIOCGIFDSTADDR = SIOC(15), SIOCSIFFLAGS = SIOC(16), SIOCGIFFLAGS = SIOC(17),
    SIOCSIFMEM = SIOC(18), SIOCGIFMEM = SIOC(19), SIOCGIFCONF = SIOC(20), SIOCSIFMTU = SIOC(21),
    SIOCGIFMTU = SIOC(22), SIOCGIFBRDADDR = SIOC(23), SIOCSIFBRDADDR = SIOC(24), SIOCGIFNETMASK = SIOC(25),
    SIOCSIFNETMASK = SIOC(26), SIOCGIFMETRIC = SIOC(27), SIOCSIFMETRIC = SIOC(28), SIOCSARP = SIOC(30),
    SIOCGARP = SIOC(31), SIOCDARP = SIOC(32), SIOCUPPER = SIOC(40), SIOCLOWER = SIOC(41),
    SIOCSETSYNC = SIOC(44), SIOCGETSYNC = SIOC(45), SIOCSSDSTATS = SIOC(46), SIOCSSESTATS = SIOC(47),
    SIOCSPROMISC = SIOC(48), SIOCADDMULTI = SIOC(49), SIOCDELMULTI = SIOC(50), SIOCGIFNUM = SIOC(87),
    SIOCGIFMUXID = SIOC(88), SIOCSIFMUXID = SIOC(89),
};
enum { IFREQ = 52, IFNAME = 36, RTENTRY = 56, ARPREQ = 36, AF_INET_OT = 2 };
enum { RTF_UP = 0x1, RTF_GATEWAY = 0x2, RTF_HOST = 0x4 };
enum { ATF_COM = 0x2, ATF_PERM = 0x4, ATF_PUBL = 0x8 };
/* the flags a program can't change */
enum { IFF_KEEP = OT_IFF_LOOPBACK | OT_IFF_RUNNING };

enum { MAX_OWN = 8, MAX_SET = 8, MAX_ROUTES = 32, MAX_ARPS = 32 };

/* An interface a program plumbed (ipm on a link stream). */
typedef struct {
    bool used;
    int stream, port;
    ot_ipif f;
} own_if;

/* What a program set on one of the host's interfaces, by name. */
enum { S_ADDR = 1, S_MASK = 2, S_BCAST = 4, S_DST = 8, S_FLAGS = 16, S_MTU = 32, S_METRIC = 64 };
typedef struct {
    char name[IFNAME];
    uint32_t set; /* S_* */
    uint32_t addr, mask, bcast, dst, flags, mtu, metric, muxid[2];
} host_set;

typedef struct {
    bool used, deleted; /* deleted: hides the same route of the host's */
    uint32_t dst, mask, gw, flags;
} run_route;

typedef struct {
    bool used, deleted;
    uint32_t addr, flags;
    uint8_t mac[6];
} run_arp;

static own_if owns[MAX_OWN];
/* A plumbed interface whose name the run chose and no program has used
 * yet: it takes the name the program first asks for on its device
 * (IPNetRouter's arrows pick "enet0:2" with no "enet0:1"). */
static bool unnamed[MAX_OWN];
static host_set sets[MAX_SET];
static run_route routes[MAX_ROUTES];
static run_arp arps[MAX_ARPS];
static uint32_t own_serial;

/* The host's side, looked up at most every few seconds. */
BB_HOST static ot_ifinfo host_ifs[16];
BB_HOST static char host_names[16][IFNAME];
BB_HOST static int host_ports[16];
BB_HOST static int host_n;
BB_HOST static time_t host_when;

void ot_ipif_reset(void)
{
    memset(owns, 0, sizeof owns);
    memset(unnamed, 0, sizeof unnamed);
    memset(sets, 0, sizeof sets);
    memset(routes, 0, sizeof routes);
    memset(arps, 0, sizeof arps);
    own_serial = 0;
    host_when = 0;
}

/* The adapters TCP/IP is on: those with an address, the port's name with
 * a unit 0 when it doesn't end in a digit ("enet0", "enet1"); each one's
 * link port is its place among the ports. */
static void host_scan(void)
{
    time_t now = time(NULL);
    if (host_when && now - host_when < 3)
        return;
    host_when = now;
    char names[16][36];
    ot_ifinfo ifs[16];
    int n = ot_port_interfaces(names, ifs, 16);
    host_n = 0;
    for (int i = 0; i < n; i++) {
        if (!ifs[i].addr)
            continue;
        char port[36];
        snprintf(port, sizeof port, "%.34s", names[i]);
        size_t l = strlen(port);
        bool unit = l && port[l - 1] >= '0' && port[l - 1] <= '9';
        snprintf(host_names[host_n], IFNAME, "%s%s", port, unit ? "" : "0");
        host_ifs[host_n] = ifs[i];
        host_ports[host_n++] = i;
    }
}

static uint32_t class_mask(uint32_t a)
{
    return (a >> 31) == 0 ? 0xFF000000u : (a >> 30) == 2 ? 0xFFFF0000u : 0xFFFFFF00u;
}

static host_set *set_of(const char *name, bool make)
{
    for (int i = 0; i < MAX_SET; i++)
        if (sets[i].name[0] && !strcmp(sets[i].name, name))
            return &sets[i];
    if (!make)
        return NULL;
    for (int i = 0; i < MAX_SET; i++)
        if (!sets[i].name[0]) {
            memset(&sets[i], 0, sizeof sets[i]);
            snprintf(sets[i].name, IFNAME, "%s", name);
            return &sets[i];
        }
    return NULL;
}

static void apply_set(ot_ipif *f)
{
    host_set *s = set_of(f->name, false);
    if (!s)
        return;
    if (s->set & S_ADDR)
        f->addr = s->addr;
    if (s->set & S_MASK)
        f->mask = s->mask;
    if (s->set & S_BCAST)
        f->bcast = s->bcast;
    if (s->set & S_DST)
        f->dst = s->dst;
    if (s->set & S_FLAGS)
        f->flags = s->flags;
    if (s->set & S_MTU)
        f->mtu = s->mtu;
    if (s->set & S_METRIC)
        f->metric = s->metric;
    f->muxid[0] = s->muxid[0];
    f->muxid[1] = s->muxid[1];
    f->changed = s->set != 0;
}

int ot_ipif_list(ot_ipif *out, int max)
{
    host_scan();
    int n = 0;
    if (n < max) {
        ot_ipif *f = &out[n++];
        memset(f, 0, sizeof *f);
        snprintf(f->name, sizeof f->name, "lo0");
        f->addr = 0x7F000001u;
        f->mask = 0xFF000000u;
        f->flags = OT_IFF_UP | OT_IFF_LOOPBACK | OT_IFF_RUNNING;
        f->mtu = 8232;
        f->port = -1;
        f->stream = -1;
        apply_set(f);
    }
    for (int i = 0; i < host_n && n < max; i++) {
        const ot_ifinfo *h = &host_ifs[i];
        ot_ipif *f = &out[n++];
        memset(f, 0, sizeof *f);
        snprintf(f->name, sizeof f->name, "%s", host_names[i]);
        f->addr = h->addr;
        f->mask = h->mask;
        f->bcast = h->bcast;
        f->flags = (h->up ? OT_IFF_UP : 0) | (h->bcast ? OT_IFF_BROADCAST : 0) | (h->running ? OT_IFF_RUNNING : 0) |
                   OT_IFF_MULTICAST;
        f->mtu = h->mtu ? h->mtu : 1500;
        f->gateway = h->gateway;
        memcpy(f->mac, h->mac, 6);
        f->port = host_ports[i];
        f->stream = -1;
        f->host = true;
        apply_set(f);
    }
    for (int i = 0; i < MAX_OWN && n < max; i++)
        if (owns[i].used)
            out[n++] = owns[i].f;
    return n;
}

/* One interface by name: its copy, and where a change to it goes. */
static bool find(const char *name, ot_ipif *f, own_if **own)
{
    ot_ipif all[OT_MAX_IPIFS];
    int n = ot_ipif_list(all, OT_MAX_IPIFS);
    *own = NULL;
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].name, name)) {
            *f = all[i];
            for (int k = 0; k < MAX_OWN; k++)
                if (owns[k].used && !strcmp(owns[k].f.name, name))
                    *own = &owns[k];
            return true;
        }
    return false;
}

static bool name_taken(const char *name)
{
    ot_ipif f;
    own_if *o;
    return find(name, &f, &o);
}

/* ---- Plumbing: ipm pushed on a link stream ---- */

void ot_ipif_plumb(int stream, int port, const char *device, uint32_t mtu, const uint8_t mac[6])
{
    int slot = -1;
    for (int i = 0; i < MAX_OWN; i++) {
        if (owns[i].used && owns[i].stream == stream)
            return;
        if (!owns[i].used && slot < 0)
            slot = i;
    }
    if (slot < 0) {
        LOGF(LOG_UNIMPL, "OT: no room for another interface of IP's (ipm on \"%s\")\n", device);
        return;
    }
    char base[IFNAME];
    size_t l = strlen(device);
    bool unit = l && device[l - 1] >= '0' && device[l - 1] <= '9';
    snprintf(base, sizeof base, "%.33s%s", device, unit ? "" : "0");
    /* A provider plumbed with no device name (a style-2 stream with no PPA
     * selected) would leave the base an empty unit ("0", then "0:1"); give it
     * a proper name instead. */
    if (!device[0])
        snprintf(base, sizeof base, "if0");
    own_if *o = &owns[slot];
    memset(o, 0, sizeof *o);
    snprintf(o->f.name, sizeof o->f.name, "%s", base);
    for (int k = 1; name_taken(o->f.name) && k < 100; k++)
        snprintf(o->f.name, sizeof o->f.name, "%.30s:%d", base, k);
    o->used = true;
    o->stream = stream;
    o->port = port;
    o->f.flags = OT_IFF_BROADCAST | OT_IFF_RUNNING | OT_IFF_MULTICAST;
    o->f.mtu = mtu ? mtu : 1500;
    o->f.port = port;
    o->f.stream = stream;
    o->f.index = ++own_serial;
    memcpy(o->f.mac, mac, 6);
    unnamed[slot] = true;
    LOGF(LOG_TRAPS, "OT: IP's interface %s on \"%s\" (ipm pushed)\n", o->f.name, device);
}

void ot_ipif_unplumb(int stream)
{
    for (int i = 0; i < MAX_OWN; i++)
        if (owns[i].used && owns[i].stream == stream) {
            LOGF(LOG_TRAPS, "OT: IP's interface %s gone with its stream\n", owns[i].f.name);
            memset(&owns[i], 0, sizeof owns[i]);
            unnamed[i] = false;
        }
}

/* Whether this run's IP answers for addr on a link port (ARP, ICMP echo):
 * an interface that is up there has it, or (arp) a published ARP entry;
 * mac gets the station address to answer with (left alone for an
 * interface's own). */
bool ot_ipif_answers(int port, uint32_t addr, bool arp, uint8_t mac[6])
{
    if (!addr)
        return false;
    ot_ipif all[OT_MAX_IPIFS];
    int n = ot_ipif_list(all, OT_MAX_IPIFS);
    for (int i = 0; i < n; i++)
        if (all[i].port == port && (all[i].flags & OT_IFF_UP) && all[i].addr == addr)
            return true;
    for (int i = 0; arp && i < MAX_ARPS; i++)
        if (arps[i].used && !arps[i].deleted && arps[i].addr == addr && (arps[i].flags & ATF_PUBL)) {
            if (mac)
                memcpy(mac, arps[i].mac, 6);
            return true;
        }
    return false;
}

/* Whether the program changed the address of the interface on a port that
 * the host's address is on (so the host's no longer answers there). */
bool ot_ipif_port_changed(int port)
{
    ot_ipif all[OT_MAX_IPIFS];
    int n = ot_ipif_list(all, OT_MAX_IPIFS);
    for (int i = 0; i < n; i++)
        if (all[i].host && all[i].port == port && all[i].changed)
            return true;
    return false;
}

/* ---- Routes ---- */

static void route_add(ot_iproute *out, int max, int *k, uint32_t dst, uint32_t mask, uint32_t src, uint32_t gw,
                      uint32_t mtu, const char *type, const char *ifname)
{
    if (*k >= max)
        return;
    ot_iproute *r = &out[(*k)++];
    memset(r, 0, sizeof *r);
    r->dst = dst;
    r->mask = mask;
    r->src = src;
    r->gw = gw;
    r->mtu = mtu;
    r->type = type;
    snprintf(r->ifname, sizeof r->ifname, "%s", ifname);
}

/* IP's routes: each interface's own address, its network (or far end)
 * and broadcast address, multicast, the host's default route, and the
 * routes the run's programs added. */
int ot_ipif_routes(ot_iproute *out, int max)
{
    ot_ipif all[OT_MAX_IPIFS];
    int n = ot_ipif_list(all, OT_MAX_IPIFS), k = 0;
    for (int i = 0; i < n; i++) {
        const ot_ipif *f = &all[i];
        if (!(f->flags & OT_IFF_UP) || !f->addr)
            continue;
        uint32_t mtu = f->mtu;
        if (f->flags & OT_IFF_LOOPBACK) {
            route_add(out, max, &k, f->addr, 0xFFFFFFFFu, f->addr, 0, mtu, "IRE_LOOPBACK", f->name);
            continue;
        }
        route_add(out, max, &k, f->addr, 0xFFFFFFFFu, f->addr, 0, mtu, "IRE_LOCAL", f->name);
        if (f->flags & OT_IFF_POINTOPOINT)
            route_add(out, max, &k, f->dst, 0xFFFFFFFFu, f->addr, 0, mtu, "IRE_RESOLVER", f->name);
        else
            route_add(out, max, &k, f->addr & f->mask, f->mask, f->addr, 0, mtu, "IRE_RESOLVER", f->name);
        if ((f->flags & OT_IFF_BROADCAST) && f->bcast)
            route_add(out, max, &k, f->bcast, 0xFFFFFFFFu, f->addr, 0, mtu, "IRE_BROADCAST", f->name);
        route_add(out, max, &k, 0xE0000000u, 0xF0000000u, f->addr, 0, mtu, "IRE_MULTICAST", f->name);
        bool hidden = false;
        for (int r = 0; r < MAX_ROUTES; r++)
            if (routes[r].used && routes[r].deleted && !routes[r].dst && !routes[r].mask &&
                routes[r].gw == f->gateway)
                hidden = true;
        if (f->gateway && !hidden)
            route_add(out, max, &k, 0, 0, f->addr, f->gateway, mtu, "IRE_GATEWAY", f->name);
    }
    for (int r = 0; r < MAX_ROUTES; r++) {
        const run_route *rt = &routes[r];
        if (!rt->used || rt->deleted)
            continue;
        /* the interface it goes out of: the one on the gateway's network */
        const ot_ipif *via = NULL;
        uint32_t to = rt->gw ? rt->gw : rt->dst;
        for (int i = 0; i < n && !via; i++)
            if ((all[i].flags & OT_IFF_UP) && all[i].addr && !(all[i].flags & OT_IFF_LOOPBACK) &&
                (to & all[i].mask) == (all[i].addr & all[i].mask))
                via = &all[i];
        const char *type = (rt->flags & RTF_HOST) ? "IRE_HOST" : (rt->flags & RTF_GATEWAY) ? "IRE_GATEWAY" : "IRE_NET";
        route_add(out, max, &k, rt->dst, rt->mask, via ? via->addr : 0, rt->gw, via ? via->mtu : 1500, type,
                  via ? via->name : "");
    }
    return k;
}

static run_route *route_find(uint32_t dst, uint32_t mask, uint32_t gw)
{
    for (int i = 0; i < MAX_ROUTES; i++)
        if (routes[i].used && routes[i].dst == dst && routes[i].mask == mask && (!gw || routes[i].gw == gw))
            return &routes[i];
    return NULL;
}

static run_route *route_new(void)
{
    for (int i = 0; i < MAX_ROUTES; i++)
        if (!routes[i].used) {
            memset(&routes[i], 0, sizeof routes[i]);
            routes[i].used = true;
            return &routes[i];
        }
    return NULL;
}

/* ---- ARP ---- */

int ot_ipif_arp(ot_iparp *out, int max)
{
    ot_ipif all[OT_MAX_IPIFS];
    int n = ot_ipif_list(all, OT_MAX_IPIFS), k = 0;
    for (int i = 0; i < n && k < max; i++) {
        if (!all[i].addr || (all[i].flags & OT_IFF_LOOPBACK) || all[i].port < 0)
            continue;
        ot_iparp *a = &out[k++];
        memset(a, 0, sizeof *a);
        snprintf(a->ifname, sizeof a->ifname, "%s", all[i].name);
        a->addr = all[i].addr;
        /* the station address the run answers ARP with on the port (the
         * host's own is not the run's, and macOS hides it anyway) */
        const uint8_t *st = ot_link_station(all[i].port);
        memcpy(a->mac, st ? st : all[i].mac, 6);
        a->flags = ATF_COM | ATF_PERM | ATF_PUBL;
    }
    for (int i = 0; i < MAX_ARPS && k < max; i++) {
        if (!arps[i].used || arps[i].deleted)
            continue;
        ot_iparp *a = &out[k++];
        memset(a, 0, sizeof *a);
        for (int j = 0; j < n; j++)
            if (all[j].addr && !(all[j].flags & OT_IFF_LOOPBACK) &&
                (arps[i].addr & all[j].mask) == (all[j].addr & all[j].mask)) {
                snprintf(a->ifname, sizeof a->ifname, "%s", all[j].name);
                break;
            }
        a->addr = arps[i].addr;
        memcpy(a->mac, arps[i].mac, 6);
        a->flags = arps[i].flags | ATF_COM;
    }
    ot_arpent host[64];
    int nh = ot_host_arp(host, 64);
    for (int h = 0; h < nh && k < max; h++) {
        const char *ifn = NULL;
        for (int i = 0; i < host_n && !ifn; i++)
            if (!strcmp(host_ifs[i].name, host[h].ifname))
                ifn = host_names[i];
        bool shadowed = false;
        for (int i = 0; i < MAX_ARPS; i++)
            if (arps[i].used && arps[i].addr == host[h].addr)
                shadowed = true; /* the run's own entry, or one it deleted */
        if (!ifn || shadowed)
            continue;
        ot_iparp *a = &out[k++];
        memset(a, 0, sizeof *a);
        snprintf(a->ifname, sizeof a->ifname, "%s", ifn);
        a->addr = host[h].addr;
        memcpy(a->mac, host[h].mac, 6);
        a->flags = ATF_COM | (host[h].perm ? ATF_PERM : 0);
    }
    return k;
}

static run_arp *arp_find(uint32_t addr)
{
    for (int i = 0; i < MAX_ARPS; i++)
        if (arps[i].used && arps[i].addr == addr)
            return &arps[i];
    return NULL;
}

/* An address another station on a port said is its (an ARP reply to this
 * run, or a request for one of its addresses): kept as a dynamic entry
 * (ATF_COM alone), never over one a program set. */
void ot_ipif_arp_learn(uint32_t addr, const uint8_t mac[6])
{
    if (!addr || addr == 0xFFFFFFFFu)
        return;
    run_arp *e = arp_find(addr);
    if (e && !e->deleted && (e->flags & (ATF_PERM | ATF_PUBL)))
        return;
    if (!e)
        for (int i = 0; i < MAX_ARPS && !e; i++)
            if (!arps[i].used)
                e = &arps[i];
    if (!e) /* full: the first dynamic one makes room */
        for (int i = 0; i < MAX_ARPS && !e; i++)
            if (!arps[i].deleted && !(arps[i].flags & (ATF_PERM | ATF_PUBL)))
                e = &arps[i];
    if (!e)
        return;
    e->used = true;
    e->deleted = false;
    e->addr = addr;
    e->flags = 0;
    memcpy(e->mac, mac, 6);
}

/* The station an address has, from the run's ARP entries. */
bool ot_ipif_arp_lookup(uint32_t addr, uint8_t mac[6])
{
    run_arp *e = arp_find(addr);
    if (!e || e->deleted)
        return false;
    memcpy(mac, e->mac, 6);
    return true;
}

/* ---- Forwarding ---- */

/* Which of a port's interfaces a datagram on it belongs to, from src to
 * dst: every stream of IP's on the port hears it (each interface a
 * program plumbed has its own, besides the host's side), and only one
 * may take it.  The interface with dst's address, else the one on src's
 * network, else the host's on the port, else the port's first that is
 * up: its stream, or -1 for the host's side (TCP/IP's link stream or
 * none). */
int ot_ipif_taker(int port, uint32_t src, uint32_t dst)
{
    ot_ipif all[OT_MAX_IPIFS];
    int n = ot_ipif_list(all, OT_MAX_IPIFS);
    for (int i = 0; i < n; i++)
        if (all[i].port == port && (all[i].flags & OT_IFF_UP) && all[i].addr && all[i].addr == dst)
            return all[i].stream;
    for (int i = 0; i < n; i++)
        if (all[i].port == port && (all[i].flags & OT_IFF_UP) && all[i].addr &&
            (src & all[i].mask) == (all[i].addr & all[i].mask))
            return all[i].stream;
    for (int i = 0; i < n; i++)
        if (all[i].port == port && all[i].host)
            return -1;
    for (int i = 0; i < n; i++)
        if (all[i].port == port && (all[i].flags & OT_IFF_UP))
            return all[i].stream;
    return -1;
}

/* Where IP sends a datagram for dst: the route with the longest mask
 * (an interface's network, a point-to-point far end, a route a program
 * added, the host's default), its interface's port, stream and address,
 * and the next hop (the gateway, or dst itself).  False when there is
 * none, or it is the loopback's or an address of the run's own. */
bool ot_ipif_route(uint32_t dst, int *port, int *stream, uint32_t *src, uint32_t *hop)
{
    ot_iproute rt[48];
    int nr = ot_ipif_routes(rt, 48);
    const ot_iproute *best = NULL;
    for (int i = 0; i < nr; i++) {
        const ot_iproute *r = &rt[i];
        if ((dst & r->mask) != r->dst || !r->ifname[0])
            continue;
        if (!strcmp(r->type, "IRE_LOCAL") || !strcmp(r->type, "IRE_LOOPBACK") ||
            !strcmp(r->type, "IRE_BROADCAST") || !strcmp(r->type, "IRE_MULTICAST"))
            return false; /* the run's own, or not one station's */
        if (!best || r->mask > best->mask)
            best = r;
    }
    if (!best)
        return false;
    ot_ipif all[OT_MAX_IPIFS];
    int n = ot_ipif_list(all, OT_MAX_IPIFS);
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].name, best->ifname)) {
            if (all[i].port < 0 || !(all[i].flags & OT_IFF_UP))
                return false;
            *port = all[i].port;
            *stream = all[i].stream;
            *src = all[i].addr;
            *hop = best->gw ? best->gw : dst;
            return true;
        }
    return false;
}

/* ---- The ioctls ---- */

bool ot_ipif_sioc(uint32_t cmd) { return (cmd >> 8) == 'j'; }

static const char *dotted(uint32_t a, char out[16])
{
    snprintf(out, 16, "%u.%u.%u.%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
    return out;
}

static void put_sa(gaddr p, uint32_t addr)
{
    gmemset(p, 0, 16);
    wr16(p, AF_INET_OT);
    wr32(p + 4, addr);
}

/* The changes a program makes to an interface: its own plumbed one
 * directly, a host one's kept by name. */
static void change(ot_ipif *f, own_if *own, uint32_t what)
{
    if (own) {
        own->f = *f;
        return;
    }
    host_set *s = set_of(f->name, true);
    if (!s) {
        LOGF(LOG_UNIMPL, "OT: no room to keep another change to IP's interfaces\n");
        return;
    }
    s->set |= what;
    s->addr = f->addr;
    s->mask = f->mask;
    s->bcast = f->bcast;
    s->dst = f->dst;
    s->flags = f->flags;
    s->mtu = f->mtu;
    s->metric = f->metric;
    s->muxid[0] = f->muxid[0];
    s->muxid[1] = f->muxid[1];
}

/* A name of the form <device>:<n> that no interface has: given to an
 * unnamed interface on that device, as the program means that one. */
static bool adopt(const char *name)
{
    const char *colon = strchr(name, ':');
    if (!colon || !colon[1] || strspn(colon + 1, "0123456789") != strlen(colon + 1))
        return false;
    size_t base = (size_t)(colon - name);
    int pick = -1; /* the latest plumbed: the one the program just made */
    for (int i = 0; i < MAX_OWN; i++) {
        const char *own = owns[i].f.name;
        size_t ob = strcspn(own, ":");
        if (owns[i].used && unnamed[i] && ob == base && !strncmp(own, name, base) &&
            (pick < 0 || owns[i].f.index > owns[pick].f.index))
            pick = i;
    }
    if (pick < 0)
        return false;
    LOGF(LOG_TRAPS, "OT: IP's interface %s is %s, as the program calls it\n", owns[pick].f.name, name);
    snprintf(owns[pick].f.name, sizeof owns[pick].f.name, "%s", name);
    unnamed[pick] = false;
    return true;
}

static int32_t if_ioctl(uint32_t cmd, gaddr buf, int32_t room, int32_t *len)
{
    if (!buf || room < IFNAME + 4)
        return kEINVALErr;
    char name[IFNAME + 1];
    for (int i = 0; i < IFNAME; i++)
        name[i] = (char)rd8(buf + (uint32_t)i);
    name[IFNAME] = 0;
    ot_ipif f;
    own_if *own;
    if (!find(name, &f, &own) && !(adopt(name) && find(name, &f, &own))) {
        LOGF(LOG_TRAPS, "OT: ioctl %04X on IP's interface \"%s\": there is none\n", cmd, name);
        return kEINVALErr;
    }
    if (own)
        unnamed[own - owns] = false;
    bool hostif = f.host || !strcmp(f.name, "lo0");
    const char *note = hostif && !own ? " (this run's; the host's own isn't changed)" : "";
    char a[16];
    gaddr u = buf + IFNAME;
    int32_t have = room - IFNAME; /* bytes of the union there */
    *len = 0;
    switch (cmd) {
    case SIOCGIFADDR:
    case SIOCGIFDSTADDR:
    case SIOCGIFBRDADDR:
    case SIOCGIFNETMASK: {
        if (have < 8)
            return kEINVALErr;
        uint32_t v = cmd == SIOCGIFADDR ? f.addr : cmd == SIOCGIFDSTADDR ? f.dst : cmd == SIOCGIFBRDADDR ? f.bcast
                                                                                                          : f.mask;
        if (cmd == SIOCGIFDSTADDR && !(f.flags & OT_IFF_POINTOPOINT))
            return kEINVALErr;
        if (cmd == SIOCGIFBRDADDR && !(f.flags & OT_IFF_BROADCAST))
            return kEINVALErr;
        put_sa(u, v);
        *len = room < IFREQ ? room : IFREQ;
        return 0;
    }
    case SIOCSIFADDR:
    case SIOCSIFDSTADDR:
    case SIOCSIFBRDADDR:
    case SIOCSIFNETMASK: {
        if (have < 8)
            return kEINVALErr;
        uint32_t v = rd32(u + 4), what = 0;
        if (cmd == SIOCSIFADDR) {
            if ((v >> 24) == 127 && !(f.flags & OT_IFF_LOOPBACK))
                return kEINVALErr;
            f.addr = v;
            if (!f.mask)
                f.mask = v ? class_mask(v) : 0;
            if (f.flags & OT_IFF_BROADCAST)
                f.bcast = (v & f.mask) | ~f.mask;
            what = S_ADDR | S_MASK | S_BCAST;
        } else if (cmd == SIOCSIFNETMASK) {
            f.mask = v;
            if (f.flags & OT_IFF_BROADCAST)
                f.bcast = (f.addr & v) | ~v;
            what = S_MASK | S_BCAST;
        } else if (cmd == SIOCSIFBRDADDR) {
            if (!(f.flags & OT_IFF_BROADCAST))
                return kEINVALErr;
            f.bcast = v;
            what = S_BCAST;
        } else {
            f.dst = v;
            what = S_DST;
        }
        change(&f, own, what);
        LOGF(LOG_TRAPS, "OT: %s's %s set to %s%s\n", f.name,
             cmd == SIOCSIFADDR ? "address" : cmd == SIOCSIFNETMASK ? "mask" : cmd == SIOCSIFBRDADDR ? "broadcast"
                                                                                                  : "far end",
             dotted(v, a), note);
        return 0;
    }
    case SIOCGIFFLAGS:
        wr16(u, (uint16_t)f.flags);
        *len = room < IFREQ ? room : IFREQ;
        return 0;
    case SIOCSIFFLAGS: {
        uint32_t want = rd16(u);
        f.flags = (f.flags & IFF_KEEP) | (want & ~(uint32_t)IFF_KEEP);
        change(&f, own, S_FLAGS);
        LOGF(LOG_TRAPS, "OT: %s's flags set to %04X%s\n", f.name, f.flags, note);
        return 0;
    }
    case SIOCGIFMTU:
    case SIOCGIFMETRIC:
        wr32(u, cmd == SIOCGIFMTU ? f.mtu : f.metric);
        *len = room < IFREQ ? room : IFREQ;
        return 0;
    case SIOCSIFMTU: {
        uint32_t v = rd32(u);
        uint32_t most = (f.flags & OT_IFF_LOOPBACK) ? 8232 : 1500;
        if (v < 68 || v > most)
            return kEINVALErr;
        f.mtu = v;
        change(&f, own, S_MTU);
        LOGF(LOG_TRAPS, "OT: %s's MTU set to %u%s\n", f.name, v, note);
        return 0;
    }
    case SIOCSIFMETRIC:
        f.metric = rd32(u);
        change(&f, own, S_METRIC);
        return 0;
    case SIOCGIFMUXID:
        if (have < 8)
            return kEINVALErr;
        wr32(u, f.muxid[0]);
        wr32(u + 4, f.muxid[1]);
        *len = room < IFREQ ? room : IFREQ;
        return 0;
    case SIOCSIFMUXID:
        if (have < 8)
            return kEINVALErr;
        f.muxid[0] = rd32(u);
        f.muxid[1] = rd32(u + 4);
        change(&f, own, 0);
        return 0;
    case SIOCSPROMISC:
    case SIOCADDMULTI:
    case SIOCDELMULTI:
        return 0; /* the link device takes every frame of its segment it is asked for already */
    default: return kEINVALErr;
    }
}

static int32_t route_ioctl(uint32_t cmd, gaddr buf, int32_t room)
{
    if (!buf || room < 40)
        return kEINVALErr;
    uint32_t dst = rd32(buf + 8), gw = rd32(buf + 24), flags = rd16(buf + 36);
    uint32_t mask = room >= RTENTRY ? rd32(buf + 52) : 0;
    if (flags & RTF_HOST)
        mask = 0xFFFFFFFFu;
    else if (!mask && dst)
        mask = class_mask(dst);
    dst &= mask;
    char a[16], g[16], m[16];
    if (cmd == SIOCADDRT) {
        run_route *r = route_find(dst, mask, gw);
        if (r && !r->deleted)
            return kEEXISTErr;
        if (!r && !(r = route_new()))
            return kENOSPCErr;
        r->dst = dst;
        r->mask = mask;
        r->gw = gw;
        r->flags = flags | RTF_UP;
        r->deleted = false;
        LOGF(LOG_TRAPS, "OT: route to %s mask %s through %s added (this run's)\n", dotted(dst, a), dotted(mask, m),
             dotted(gw, g));
        return 0;
    }
    run_route *r = route_find(dst, mask, gw);
    if (r && !r->deleted) {
        r->used = false;
        LOGF(LOG_TRAPS, "OT: route to %s mask %s deleted\n", dotted(dst, a), dotted(mask, m));
        return 0;
    }
    /* one of the host's (its default route): hidden from the run */
    ot_iproute all[48];
    int n = ot_ipif_routes(all, 48);
    for (int i = 0; i < n; i++)
        if (all[i].dst == dst && all[i].mask == mask && all[i].gw && (!gw || all[i].gw == gw)) {
            if (!r && !(r = route_new()))
                return kENOSPCErr;
            r->dst = dst;
            r->mask = mask;
            r->gw = all[i].gw;
            r->deleted = true;
            LOGF(LOG_TRAPS, "OT: the host's route to %s mask %s deleted for this run\n", dotted(dst, a),
                 dotted(mask, m));
            return 0;
        }
    return kESRCHErr;
}

static int32_t arp_ioctl(uint32_t cmd, gaddr buf, int32_t room, int32_t *len)
{
    if (!buf || room < ARPREQ)
        return kEINVALErr;
    uint32_t addr = rd32(buf + 4);
    char a[16];
    *len = 0;
    if (cmd == SIOCSARP) {
        run_arp *e = arp_find(addr);
        if (!e)
            for (int i = 0; i < MAX_ARPS && !e; i++)
                if (!arps[i].used)
                    e = &arps[i];
        if (!e)
            return kENOSPCErr;
        e->used = true;
        e->deleted = false;
        e->addr = addr;
        for (int i = 0; i < 6; i++)
            e->mac[i] = rd8(buf + 18 + (uint32_t)i);
        e->flags = rd32(buf + 32) & (ATF_PERM | ATF_PUBL);
        LOGF(LOG_TRAPS, "OT: ARP entry for %s set%s (this run's)\n", dotted(addr, a),
             (e->flags & ATF_PUBL) ? ", published" : "");
        return 0;
    }
    ot_iparp all[96];
    int n = ot_ipif_arp(all, 96);
    for (int i = 0; i < n; i++) {
        if (all[i].addr != addr)
            continue;
        if (cmd == SIOCGARP) {
            gmemset(buf + 16, 0, 16);
            wr16(buf + 16, 0); /* AF_UNSPEC: the station's bytes in sa_data */
            for (int k = 0; k < 6; k++)
                wr8(buf + 18 + (uint32_t)k, all[i].mac[k]);
            wr32(buf + 32, all[i].flags);
            *len = ARPREQ;
            return 0;
        }
        run_arp *e = arp_find(addr);
        if (!e)
            for (int k = 0; k < MAX_ARPS && !e; k++)
                if (!arps[k].used)
                    e = &arps[k];
        if (!e)
            return kENOSPCErr;
        memset(e, 0, sizeof *e);
        e->used = true;
        e->deleted = true;
        e->addr = addr;
        LOGF(LOG_TRAPS, "OT: ARP entry for %s deleted for this run\n", dotted(addr, a));
        return 0;
    }
    return kENXIOErr;
}

/* SIOCGIFCONF: an ifreq (name and address) for each interface, in buf
 * (I_STR's data) or, transparent, the ifconf the argument points to
 * (ifc_len, ifc_buf). */
static int32_t ifconf(gaddr buf, int32_t room, int32_t *len)
{
    gaddr out = buf;
    int32_t space = room;
    if (room < 0) {
        if (!buf)
            return kEINVALErr;
        space = (int32_t)rd32(buf);
        out = rd32(buf + 4);
    }
    if (!out || space < 0)
        return kEINVALErr;
    ot_ipif all[OT_MAX_IPIFS];
    int n = ot_ipif_list(all, OT_MAX_IPIFS);
    int32_t used = 0;
    for (int i = 0; i < n && used + IFREQ <= space; i++) {
        gaddr r = out + (uint32_t)used;
        gmemset(r, 0, IFREQ);
        gput(r, all[i].name, (uint32_t)strnlen(all[i].name, IFNAME - 1));
        put_sa(r + IFNAME, all[i].addr);
        used += IFREQ;
    }
    if (room < 0)
        wr32(buf, (uint32_t)used);
    *len = used;
    return 0;
}

/* A socket ioctl ('j') for IP: kEINVALErr for one it doesn't know; room
 * -1 for a transparent one (buf the program's argument), else I_STR's
 * data; *len what the answer holds. */
int32_t ot_ipif_ioctl(uint32_t cmd, gaddr buf, int32_t room, int32_t *len)
{
    int32_t dummy;
    if (!len)
        len = &dummy;
    *len = 0;
    if (room < 0 && cmd != SIOCGIFCONF) {
        /* transparent: the argument points to the structure */
        room = cmd == SIOCADDRT || cmd == SIOCDELRT ? RTENTRY : cmd == SIOCSARP || cmd == SIOCGARP || cmd == SIOCDARP
                                                                     ? ARPREQ
                                                                     : cmd == SIOCGIFNUM ? 4 : IFREQ;
    }
    switch (cmd) {
    case SIOCADDRT:
    case SIOCDELRT: return route_ioctl(cmd, buf, room);
    case SIOCSARP:
    case SIOCGARP:
    case SIOCDARP: return arp_ioctl(cmd, buf, room, len);
    case SIOCGIFCONF: return ifconf(buf, room, len);
    case SIOCGIFNUM: {
        if (!buf || room < 4)
            return kEINVALErr;
        ot_ipif all[OT_MAX_IPIFS];
        wr32(buf, (uint32_t)ot_ipif_list(all, OT_MAX_IPIFS));
        *len = 4;
        return 0;
    }
    case SIOCSIFMEM:
    case SIOCGIFMEM:
    case SIOCUPPER:
    case SIOCLOWER:
    case SIOCSETSYNC:
    case SIOCGETSYNC:
    case SIOCSSDSTATS:
    case SIOCSSESTATS: return kEINVALErr; /* the old SVR4 synchronous-line ones: no such lines */
    default: return if_ioctl(cmd, buf, room, len);
    }
}
