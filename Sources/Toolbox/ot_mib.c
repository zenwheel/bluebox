/*
 * TCP/IP's counters: the SNMP MIB-II groups (RFC 1213) Open Transport's
 * TCP/IP kept, as Mentat's mib2.h laid them out (Open Transport's TCP/IP
 * was Mentat's; Solaris's mib2.h is the same header).  A program reads them
 * with a T_OPTMGMT_REQ (MGMT_flags T_CURRENT, an option of level MIB2_IP and
 * name 0) on a stream opened on "ip", with "tcpm" and "udpm" pushed for
 * TCP's and UDP's: each answers with T_OPTMGMT_ACKs, one a group or table
 * (the option header says its level, name and length, the data the
 * group), and the last with a length of 0.  IPNetMonitor's TCP Info and
 * Connection List windows read them once a second.
 *
 * The counts are this run's TCP/IP's traffic: its TCP and UDP endpoints
 * (host sockets: TCP's segments counted from the bytes, one a maximum
 * segment, its acknowledgements one for two), raw IP endpoints (ICMP),
 * MacTCP's streams, and the datagrams this run's IP answers on the
 * simulated Ethernet.  TCP's connection table is the run's TCP endpoints as
 * they are, with the host's figures for each connection (windows, the
 * retransmission timeout, the segment size) where the host gives them.
 *
 * The same traffic goes, as Ethernet frames, through the modules TCP/IP's
 * configuration pushes below IP (ot_link_mirror): IPNetMonitor's and
 * IPNetRouter's Proxym count what passes there.  Traffic to this host's
 * own addresses doesn't: on a Mac it never reached the Ethernet either.
 *
 * Guessed: the groups' layouts past what IPNetMonitor reads (Solaris 2.5's
 * mib2.h), the interface name in the tables ("enet0"), the 1460-byte
 * segment and the sequence numbers of connections the host doesn't number.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "machine.h"
#include "ot_internal.h"
#include "tb_internal.h"

enum { MSS = 1460 };

/* Levels and names (mib2.h) */
enum {
    MIB2_IP = 0x104, MIB2_ICMP = 0x105, MIB2_TCP = 0x106, MIB2_UDP = 0x107,
    MIB2_IP_ADDR = 20, MIB2_IP_ROUTE = 21, MIB2_IP_MEDIA = 22, MIB2_TCP_CONN = 13, MIB2_UDP_ENTRY = 5,
};

/* mib2_ip: RFC 1213's group, then Mentat's own counters */
enum {
    IP_FORWARDING, IP_DEFAULT_TTL, IP_IN_RECEIVES, IP_IN_HDR_ERRORS, IP_IN_ADDR_ERRORS, IP_FORW_DATAGRAMS,
    IP_IN_UNKNOWN_PROTOS, IP_IN_DISCARDS, IP_IN_DELIVERS, IP_OUT_REQUESTS, IP_OUT_DISCARDS, IP_OUT_NO_ROUTES,
    IP_REASM_TIMEOUT, IP_REASM_REQDS, IP_REASM_OKS, IP_REASM_FAILS, IP_FRAG_OKS, IP_FRAG_FAILS, IP_FRAG_CREATES,
    IP_ADDR_ENTRY_SIZE, IP_ROUTE_ENTRY_SIZE, IP_NET_TO_MEDIA_ENTRY_SIZE, IP_ROUTING_DISCARDS, TCP_IN_ERRS,
    UDP_NO_PORTS, IP_IN_CKSUM_ERRS, IP_REASM_DUPLICATES, IP_REASM_PART_DUPS, IP_FORW_PROHIBITS, UDP_IN_CKSUM_ERRS,
    UDP_IN_OVERFLOWS, RAWIP_IN_OVERFLOWS, IP_LONGS,
};
/* mib2_icmp */
enum {
    ICMP_IN_MSGS, ICMP_IN_ERRORS, ICMP_IN_DEST_UNREACHS, ICMP_IN_TIME_EXCDS, ICMP_IN_PARM_PROBS, ICMP_IN_SRC_QUENCHS,
    ICMP_IN_REDIRECTS, ICMP_IN_ECHOS, ICMP_IN_ECHO_REPS, ICMP_IN_TIMESTAMPS, ICMP_IN_TIMESTAMP_REPS, ICMP_IN_ADDR_MASKS,
    ICMP_IN_ADDR_MASK_REPS, ICMP_OUT_MSGS, ICMP_OUT_ERRORS, ICMP_OUT_DEST_UNREACHS, ICMP_OUT_TIME_EXCDS,
    ICMP_OUT_PARM_PROBS, ICMP_OUT_SRC_QUENCHS, ICMP_OUT_REDIRECTS, ICMP_OUT_ECHOS, ICMP_OUT_ECHO_REPS,
    ICMP_OUT_TIMESTAMPS, ICMP_OUT_TIMESTAMP_REPS, ICMP_OUT_ADDR_MASKS, ICMP_OUT_ADDR_MASK_REPS, ICMP_IN_CKSUM_ERRS,
    ICMP_IN_UNKNOWNS, ICMP_IN_FRAG_NEEDED, ICMP_OUT_FRAG_NEEDED, ICMP_OUT_DROPS, ICMP_IN_OVERFLOWS,
    ICMP_IN_BAD_REDIRECTS, ICMP_LONGS,
};
/* mib2_tcp */
enum {
    TCP_RTO_ALGORITHM, TCP_RTO_MIN, TCP_RTO_MAX, TCP_MAX_CONN, TCP_ACTIVE_OPENS, TCP_PASSIVE_OPENS,
    TCP_ATTEMPT_FAILS, TCP_ESTAB_RESETS, TCP_CURR_ESTAB, TCP_IN_SEGS, TCP_OUT_SEGS, TCP_RETRANS_SEGS,
    TCP_CONN_TABLE_SIZE, TCP_OUT_RSTS, TCP_OUT_DATA_SEGS, TCP_OUT_DATA_BYTES, TCP_RETRANS_BYTES, TCP_OUT_ACK,
    TCP_OUT_ACK_DELAYED, TCP_OUT_URG, TCP_OUT_WIN_UPDATE, TCP_OUT_WIN_PROBE, TCP_OUT_CONTROL, TCP_OUT_FAST_RETRANS,
    TCP_IN_ACK_SEGS, TCP_IN_ACK_BYTES, TCP_IN_DUP_ACK, TCP_IN_ACK_UNSENT, TCP_IN_INORDER_SEGS, TCP_IN_INORDER_BYTES,
    TCP_IN_UNORDER_SEGS, TCP_IN_UNORDER_BYTES, TCP_IN_DUP_SEGS, TCP_IN_DUP_BYTES, TCP_IN_PART_DUP_SEGS,
    TCP_IN_PART_DUP_BYTES, TCP_IN_PAST_WIN_SEGS, TCP_IN_PAST_WIN_BYTES, TCP_IN_WIN_PROBE, TCP_IN_WIN_UPDATE,
    TCP_IN_CLOSED, TCP_RTT_NO_UPDATE, TCP_RTT_UPDATE, TCP_TIM_RETRANS, TCP_TIM_RETRANS_DROP, TCP_TIM_KEEPALIVE,
    TCP_TIM_KEEPALIVE_PROBE, TCP_TIM_KEEPALIVE_DROP, TCP_LISTEN_DROP, TCP_LISTEN_DROP_Q0, TCP_HALF_OPEN_DROP,
    TCP_LONGS,
};
/* mib2_udp */
enum { UDP_IN_DATAGRAMS, UDP_IN_ERRORS, UDP_OUT_DATAGRAMS, UDP_ENTRY_SIZE, UDP_LONGS };

/* Table entries' sizes */
enum {
    OCTET_LENGTH = 32, OCTET_SIZE = 4 + OCTET_LENGTH, IP_ADDR_ENTRY = 96, IP_ROUTE_ENTRY = 112, IP_MEDIA_ENTRY = 120,
    TCP_CONN_ENTRY = 56, UDP_ENTRY = 12,
};

/* MIB-II's TCP connection states */
enum {
    TCPS_CLOSED = 1, TCPS_LISTEN, TCPS_SYN_SENT, TCPS_SYN_RCVD, TCPS_ESTABLISHED, TCPS_FIN_WAIT_1, TCPS_FIN_WAIT_2,
    TCPS_CLOSE_WAIT, TCPS_LAST_ACK, TCPS_CLOSING, TCPS_TIME_WAIT,
};

typedef struct {
    uint32_t ip[IP_LONGS], icmp[ICMP_LONGS], tcp[TCP_LONGS], udp[UDP_LONGS];
} mib_counts;
static mib_counts mib;
static ot_mib_conn ep_conn[MAX_PROVIDERS]; /* the endpoints' connections */

void ot_mib_reset(void)
{
    memset(&mib, 0, sizeof mib);
    memset(ep_conn, 0, sizeof ep_conn);
}

/* ---- Counting ---- */

static bool loopback(uint32_t a) { return (a >> 24) == 127 || a == 0; }

/* A datagram this host's IP keeps to itself: to or from its own address. */
static bool local_only(uint32_t peer) { return loopback(peer) || peer == ot_link_my_ip(); }

static void ip_in(void)
{
    mib.ip[IP_IN_RECEIVES]++;
    mib.ip[IP_IN_DELIVERS]++;
}

static void ip_out(void) { mib.ip[IP_OUT_REQUESTS]++; }

static void be16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t sum16(const uint8_t *p, int n, uint32_t s)
{
    for (int i = 0; i + 1 < n; i += 2)
        s += (uint32_t)p[i] << 8 | p[i + 1];
    if (n & 1)
        s += (uint32_t)p[n - 1] << 8;
    while (s >> 16)
        s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)s;
}

/* A datagram as it would have gone on the Ethernet, through the modules
 * below IP: an IP header before the protocol's header and data. */
static void mirror(bool out, uint8_t proto, uint32_t local, uint32_t peer, const uint8_t *hdr, int hlen,
                   const uint8_t *data, uint32_t n)
{
    if (local_only(peer))
        return;
    if (!local)
        local = ot_link_my_ip();
    static uint16_t ident;
    static BB_HOST uint8_t pkt[1500]; /* scratch */
    if (hlen > 60)
        return;
    if (n > (uint32_t)(1480 - hlen)) /* one frame's worth (a larger datagram went as fragments) */
        n = (uint32_t)(1480 - hlen);
    int tot = 20 + hlen + (int)n;
    memset(pkt, 0, 20);
    pkt[0] = 0x45;
    be16(pkt + 2, (uint32_t)tot);
    be16(pkt + 4, ++ident);
    pkt[8] = 64;
    pkt[9] = proto;
    be32(pkt + 12, out ? local : peer);
    be32(pkt + 16, out ? peer : local);
    be16(pkt + 10, (uint16_t)~sum16(pkt, 20, 0));
    memcpy(pkt + 20, hdr, (size_t)hlen);
    if (n && data)
        memcpy(pkt + 20 + hlen, data, n);
    else if (n)
        memset(pkt + 20 + hlen, 0, n);
    if (proto == 6 || proto == 17) { /* the pseudo-header's checksum */
        uint8_t ph[12];
        memcpy(ph, pkt + 12, 8);
        ph[8] = 0;
        ph[9] = proto;
        be16(ph + 10, (uint32_t)(hlen + (int)n));
        int at = proto == 6 ? 16 : 6;
        uint16_t s = (uint16_t)~sum16(pkt + 20, hlen + (int)n, sum16(ph, 12, 0));
        be16(pkt + 20 + at, proto == 17 && !s ? 0xFFFF : s);
    }
    ot_link_mirror(out, pkt, tot);
}

enum { SEG_FIN = 0x01, SEG_SYN = 0x02, SEG_RST = 0x04, SEG_PSH = 0x08, SEG_ACK = 0x10 };

/* One TCP segment of the connection, counted and mirrored. */
static void tcp_segment(ot_mib_conn *q, bool out, uint8_t flags, const uint8_t *data, uint32_t n)
{
    if (out) {
        mib.tcp[TCP_OUT_SEGS]++;
        ip_out();
    } else {
        mib.tcp[TCP_IN_SEGS]++;
        ip_in();
    }
    uint8_t h[20];
    memset(h, 0, sizeof h);
    be16(h, out ? q->lport : q->rport);
    be16(h + 2, out ? q->rport : q->lport);
    be32(h + 4, out ? q->snd : q->rcv);
    be32(h + 8, (flags & SEG_ACK) ? (out ? q->rcv : q->snd) : 0);
    h[12] = 5 << 4;
    h[13] = flags;
    be16(h + 14, 32768);
    mirror(out, 6, q->laddr, q->raddr, h, 20, data, n);
    uint32_t len = n + ((flags & (SEG_SYN | SEG_FIN)) ? 1 : 0);
    if (out)
        q->snd += len;
    else
        q->rcv += len;
}

/* The bytes of a data transfer as segments of at most MSS, and the other
 * end's acknowledgements (one for two). */
static void tcp_data(ot_mib_conn *q, bool out, const uint8_t *data, uint32_t n)
{
    uint32_t segs = 0;
    for (uint32_t at = 0; at < n; at += MSS) {
        uint32_t k = n - at < MSS ? n - at : MSS;
        tcp_segment(q, out, SEG_ACK | (at + k == n ? SEG_PSH : 0), data ? data + at : NULL, k);
        segs++;
    }
    if (out) {
        mib.tcp[TCP_OUT_DATA_SEGS] += segs;
        mib.tcp[TCP_OUT_DATA_BYTES] += n;
        mib.tcp[TCP_IN_ACK_BYTES] += n;
    } else {
        mib.tcp[TCP_IN_INORDER_SEGS] += segs;
        mib.tcp[TCP_IN_INORDER_BYTES] += n;
    }
    for (uint32_t a = 0; a < (segs + 1) / 2; a++) {
        tcp_segment(q, !out, SEG_ACK, NULL, 0);
        if (out)
            mib.tcp[TCP_IN_ACK_SEGS]++;
        else
            mib.tcp[TCP_OUT_ACK]++;
    }
    if (!out && segs > 1)
        mib.tcp[TCP_OUT_ACK_DELAYED] += segs / 2;
}

static uint32_t iss_of(const void *key)
{
    uint32_t x = (uint32_t)(uintptr_t)key * 2654435761u ^ (uint32_t)time(NULL) * 40503u;
    return x ? x : 1;
}

void ot_mib_tcp(ot_mib_conn *q, int what, const struct sockaddr_in *local, const struct sockaddr_in *peer,
                const uint8_t *data, uint32_t n)
{
    if (local) {
        q->laddr = ntohl(local->sin_addr.s_addr);
        q->lport = ntohs(local->sin_port);
    }
    if (peer) {
        q->raddr = ntohl(peer->sin_addr.s_addr);
        q->rport = ntohs(peer->sin_port);
    }
    switch (what) {
    case MIB_TCP_CONNECT: /* SYN out */
        q->snd = q->iss = iss_of(q);
        q->rcv = q->irs = 0;
        q->estab = false;
        mib.tcp[TCP_ACTIVE_OPENS]++;
        mib.tcp[TCP_OUT_CONTROL]++;
        tcp_segment(q, true, SEG_SYN, NULL, 0);
        break;
    case MIB_TCP_CONNECTED: /* SYN-ACK in, ACK out */
        q->rcv = q->irs = iss_of(q + 1);
        tcp_segment(q, false, SEG_SYN | SEG_ACK, NULL, 0);
        tcp_segment(q, true, SEG_ACK, NULL, 0);
        q->estab = true;
        break;
    case MIB_TCP_FAILED: /* refused (a reset) or timed out */
        mib.tcp[TCP_ATTEMPT_FAILS]++;
        tcp_segment(q, false, SEG_RST | SEG_ACK, NULL, 0);
        q->estab = false;
        break;
    case MIB_TCP_INCOMING: /* SYN in, SYN-ACK out */
        q->rcv = q->irs = iss_of(q + 1);
        q->snd = q->iss = iss_of(q);
        q->estab = false;
        mib.tcp[TCP_PASSIVE_OPENS]++;
        tcp_segment(q, false, SEG_SYN, NULL, 0);
        mib.tcp[TCP_OUT_CONTROL]++;
        tcp_segment(q, true, SEG_SYN | SEG_ACK, NULL, 0);
        break;
    case MIB_TCP_ACCEPTED: /* the ACK in */
        tcp_segment(q, false, SEG_ACK, NULL, 0);
        q->estab = true;
        break;
    case MIB_TCP_SEND: tcp_data(q, true, data, n); break;
    case MIB_TCP_RECV: tcp_data(q, false, data, n); break;
    case MIB_TCP_CLOSE_OUT: /* FIN out, its ACK in */
        mib.tcp[TCP_OUT_CONTROL]++;
        tcp_segment(q, true, SEG_FIN | SEG_ACK, NULL, 0);
        tcp_segment(q, false, SEG_ACK, NULL, 0);
        break;
    case MIB_TCP_CLOSE_IN: /* FIN in, its ACK out */
        tcp_segment(q, false, SEG_FIN | SEG_ACK, NULL, 0);
        tcp_segment(q, true, SEG_ACK, NULL, 0);
        break;
    case MIB_TCP_RESET_OUT:
        if (q->estab)
            mib.tcp[TCP_ESTAB_RESETS]++;
        mib.tcp[TCP_OUT_RSTS]++;
        mib.tcp[TCP_OUT_CONTROL]++;
        tcp_segment(q, true, SEG_RST | SEG_ACK, NULL, 0);
        q->estab = false;
        break;
    case MIB_TCP_RESET_IN:
        if (q->estab)
            mib.tcp[TCP_ESTAB_RESETS]++;
        tcp_segment(q, false, SEG_RST | SEG_ACK, NULL, 0);
        q->estab = false;
        break;
    }
}

void ot_mib_udp(bool out, const struct sockaddr_in *local, const struct sockaddr_in *peer, const uint8_t *data,
                uint32_t n)
{
    if (out) {
        mib.udp[UDP_OUT_DATAGRAMS]++;
        ip_out();
    } else {
        mib.udp[UDP_IN_DATAGRAMS]++;
        ip_in();
    }
    uint32_t la = local ? ntohl(local->sin_addr.s_addr) : 0, pa = peer ? ntohl(peer->sin_addr.s_addr) : 0;
    uint16_t lp = local ? ntohs(local->sin_port) : 0, pp = peer ? ntohs(peer->sin_port) : 0;
    uint8_t h[8];
    be16(h, out ? lp : pp);
    be16(h + 2, out ? pp : lp);
    uint32_t shown = n > 1472 ? 1472 : n; /* its first fragment's worth */
    be16(h + 4, 8 + shown);
    be16(h + 6, 0);
    mirror(out, 17, la, pa, h, 8, data, shown);
}

void ot_mib_test_udp(bool out, uint32_t peer, uint16_t port, const uint8_t *data, uint32_t n)
{
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(peer);
    to.sin_port = htons(port);
    ot_mib_udp(out, NULL, &to, data, n);
}

void ot_mib_icmp(bool out, uint32_t peer, const uint8_t *msg, uint32_t n)
{
    uint32_t *c = mib.icmp;
    if (out) {
        c[ICMP_OUT_MSGS]++;
        ip_out();
    } else {
        c[ICMP_IN_MSGS]++;
        ip_in();
    }
    if (n >= 1) {
        static const int8_t in_of[] = { [0] = ICMP_IN_ECHO_REPS, [3] = ICMP_IN_DEST_UNREACHS,
                                        [4] = ICMP_IN_SRC_QUENCHS, [5] = ICMP_IN_REDIRECTS, [8] = ICMP_IN_ECHOS,
                                        [11] = ICMP_IN_TIME_EXCDS, [12] = ICMP_IN_PARM_PROBS,
                                        [13] = ICMP_IN_TIMESTAMPS, [14] = ICMP_IN_TIMESTAMP_REPS,
                                        [17] = ICMP_IN_ADDR_MASKS, [18] = ICMP_IN_ADDR_MASK_REPS };
        uint8_t t = msg[0];
        int k = t < sizeof in_of ? in_of[t] : 0;
        if (k)
            c[out ? k - ICMP_IN_DEST_UNREACHS + ICMP_OUT_DEST_UNREACHS : k]++;
        else if (!out)
            c[ICMP_IN_UNKNOWNS]++;
    }
    if (n >= 4)
        mirror(out, 1, 0, peer, msg, 0, msg, n);
}

void ot_mib_raw(bool out, uint8_t proto, uint32_t peer, const uint8_t *data, uint32_t n)
{
    if (proto == 1) {
        ot_mib_icmp(out, peer, data, n);
        return;
    }
    if (out)
        ip_out();
    else
        ip_in();
    mirror(out, proto, 0, peer, data, 0, data, n);
}

/* A datagram this run's IP took or sent on the simulated Ethernet (it is
 * on the wire already: counted, not mirrored). */
void ot_mib_link_ip(bool out, const uint8_t *ip, int n)
{
    if (n < 20)
        return;
    int hl = (ip[0] & 15) * 4;
    if (out)
        ip_out();
    else
        ip_in();
    if (ip[9] == 1 && n >= hl + 4) {
        uint8_t t = ip[hl];
        uint32_t *c = mib.icmp;
        c[out ? ICMP_OUT_MSGS : ICMP_IN_MSGS]++;
        if (t == 8)
            c[out ? ICMP_OUT_ECHOS : ICMP_IN_ECHOS]++;
        else if (t == 0)
            c[out ? ICMP_OUT_ECHO_REPS : ICMP_IN_ECHO_REPS]++;
        else if (t == 3 && out)
            c[ICMP_OUT_DEST_UNREACHS]++;
        else if (t == 11 && out)
            c[ICMP_OUT_TIME_EXCDS]++;
    }
}

/* A datagram this run's IP forwarded between its interfaces. */
void ot_mib_forwarded(void) { mib.ip[IP_FORW_DATAGRAMS]++; }

/* ---- The endpoints' side (opentransport.c's tap) ---- */

void ot_mib_tap(provider *p, bool down, uint32_t prim, const struct sockaddr_in *sa, uint32_t word,
                const uint8_t *data, int32_t dlen)
{
    (void)word;
    int i = (int)(p - ot_providers);
    if (i < 0 || i >= MAX_PROVIDERS || (p->kind != P_TCP && p->kind != P_UDP) || ot_raw_proto(p) >= 0)
        return;
    ot_mib_conn *q = &ep_conn[i];
    struct sockaddr_in local, *lp = NULL;
    socklen_t len = sizeof local;
    if (p->fd >= 0 && (prim == TPI_CONN_REQ || prim == TPI_CONN_CON || prim == TPI_CONN_RES || prim == TPI_CONN_IND ||
                       p->kind == P_UDP) &&
        getsockname(p->fd, (struct sockaddr *)&local, &len) == 0)
        lp = &local;
    uint32_t n = dlen > 0 ? (uint32_t)dlen : 0;
    if (p->kind == P_UDP) {
        if (prim == TPI_UNITDATA_REQ || prim == TPI_UNITDATA_IND)
            ot_mib_udp(down, lp, sa, data, n);
        return;
    }
    switch (prim) {
    case TPI_CONN_REQ: ot_mib_tcp(q, MIB_TCP_CONNECT, lp, sa, NULL, 0); break;
    case TPI_CONN_CON:
        if (!q->estab)
            ot_mib_tcp(q, MIB_TCP_CONNECTED, lp, sa ? sa : &p->peer, NULL, 0);
        break;
    case TPI_CONN_IND: break; /* counted for the endpoint that takes it (CONN_RES) */
    case TPI_DATA_REQ: case TPI_EXDATA_REQ: ot_mib_tcp(q, MIB_TCP_SEND, NULL, NULL, data, n); break;
    case TPI_DATA_IND: case TPI_EXDATA_IND: ot_mib_tcp(q, MIB_TCP_RECV, NULL, NULL, data, n); break;
    case TPI_ORDREL_REQ: ot_mib_tcp(q, MIB_TCP_CLOSE_OUT, NULL, NULL, NULL, 0); break;
    case TPI_ORDREL_IND: ot_mib_tcp(q, MIB_TCP_CLOSE_IN, NULL, NULL, NULL, 0); break;
    case TPI_DISCON_REQ: if (q->estab || q->iss) ot_mib_tcp(q, MIB_TCP_RESET_OUT, NULL, NULL, NULL, 0); break;
    case TPI_DISCON_IND:
        ot_mib_tcp(q, q->estab ? MIB_TCP_RESET_IN : MIB_TCP_FAILED, NULL, NULL, NULL, 0);
        break;
    default: break;
    }
}

/* OTAccept: the connection a listener had, now the worker's. */
void ot_mib_accepted(provider *w, const struct sockaddr_in *peer)
{
    int i = (int)(w - ot_providers);
    if (i < 0 || i >= MAX_PROVIDERS || w->kind != P_TCP)
        return;
    ot_mib_conn *q = &ep_conn[i];
    struct sockaddr_in local, *lp = NULL;
    socklen_t len = sizeof local;
    if (w->fd >= 0 && getsockname(w->fd, (struct sockaddr *)&local, &len) == 0)
        lp = &local;
    ot_mib_tcp(q, MIB_TCP_INCOMING, lp, peer, NULL, 0);
    ot_mib_tcp(q, MIB_TCP_ACCEPTED, NULL, NULL, NULL, 0);
}

void ot_mib_forget(provider *p)
{
    int i = (int)(p - ot_providers);
    if (i >= 0 && i < MAX_PROVIDERS)
        memset(&ep_conn[i], 0, sizeof ep_conn[i]);
}

/* ---- The report ---- */

static void put_longs(uint8_t *out, const uint32_t *v, int n)
{
    for (int i = 0; i < n; i++)
        be32(out + 4 * i, v[i]);
}

static void octet(uint8_t *p, const char *s)
{
    size_t n = strlen(s);
    if (n > OCTET_LENGTH)
        n = OCTET_LENGTH;
    memset(p, 0, OCTET_SIZE);
    be32(p, (uint32_t)n);
    memcpy(p + 4, s, n);
}

static int tcp_state(const provider *p)
{
    if (p->qlen > 0)
        return TCPS_LISTEN;
    if (p->connecting || p->state == T_OUTCON)
        return TCPS_SYN_SENT;
    if (p->disconnected)
        return TCPS_CLOSED;
    switch (p->state) {
    case T_DATAXFER: return p->eof ? TCPS_CLOSE_WAIT : TCPS_ESTABLISHED;
    case T_OUTREL: return p->eof ? TCPS_LAST_ACK : TCPS_FIN_WAIT_2;
    case T_INREL: return TCPS_CLOSE_WAIT;
    case T_INCON: return TCPS_SYN_RCVD;
    default: return p->connected ? TCPS_ESTABLISHED : TCPS_CLOSED;
    }
}

/* The host's figures for a connection: send and receive windows, the
 * retransmission timeout, the segment size. */
static void tcp_host_info(int fd, uint32_t *swnd, uint32_t *rwnd, uint32_t *rto, uint32_t *mss)
{
    *swnd = 32768;
    *rwnd = 32768;
    *rto = 1500;
    *mss = MSS;
#if defined(TCP_CONNECTION_INFO)
    struct tcp_connection_info ti;
    socklen_t len = sizeof ti;
    if (fd >= 0 && getsockopt(fd, IPPROTO_TCP, TCP_CONNECTION_INFO, &ti, &len) == 0) {
        *swnd = ti.tcpi_snd_wnd;
        *rwnd = ti.tcpi_rcv_wnd;
        *rto = ti.tcpi_rto;
        *mss = ti.tcpi_maxseg;
    }
#elif defined(TCP_INFO)
    struct tcp_info ti;
    socklen_t len = sizeof ti;
    if (fd >= 0 && getsockopt(fd, IPPROTO_TCP, TCP_INFO, &ti, &len) == 0) {
        *rwnd = ti.tcpi_rcv_space;
        *rto = ti.tcpi_rto / 1000;
        *mss = ti.tcpi_snd_mss;
    }
#else
    (void)fd;
#endif
}

static bool is_endpoint(const provider *p, provider_kind kind)
{
    return p->used && p->kind == kind && p->fd >= 0 && ot_raw_proto(p) < 0;
}

/* The connection table: the run's TCP endpoints as they are. */
static uint8_t *tcp_conns(uint32_t *n_out)
{
    uint8_t *t = bb_malloc(MAX_PROVIDERS * TCP_CONN_ENTRY, BB_BYTES);
    uint32_t n = 0;
    for (int i = 0; t && i < MAX_PROVIDERS; i++) {
        provider *p = &ot_providers[i];
        if (!is_endpoint(p, P_TCP))
            continue;
        struct sockaddr_in local;
        socklen_t len = sizeof local;
        if (getsockname(p->fd, (struct sockaddr *)&local, &len) != 0 || !local.sin_port)
            continue;
        int st = tcp_state(p);
        uint8_t *e = t + n * TCP_CONN_ENTRY;
        memset(e, 0, TCP_CONN_ENTRY);
        ot_mib_conn *q = &ep_conn[i];
        bool peer = st != TCPS_LISTEN && p->peer.sin_port;
        be32(e, (uint32_t)st);
        be32(e + 4, ntohl(local.sin_addr.s_addr));
        be32(e + 8, ntohs(local.sin_port));
        be32(e + 12, peer ? ntohl(p->peer.sin_addr.s_addr) : 0);
        be32(e + 16, peer ? ntohs(p->peer.sin_port) : 0);
        uint32_t swnd, rwnd, rto, mss;
        tcp_host_info(p->fd, &swnd, &rwnd, &rto, &mss);
        be32(e + 20, q->snd);  /* ce_snxt */
        be32(e + 24, q->snd);  /* ce_suna: all of it acknowledged */
        be32(e + 28, swnd);
        be32(e + 32, q->rcv);  /* ce_rnxt */
        be32(e + 36, q->rcv);  /* ce_rack */
        be32(e + 40, rwnd);
        be32(e + 44, rto);
        be32(e + 48, mss);
        be32(e + 52, (uint32_t)st);
        n++;
    }
    *n_out = n;
    return t;
}

static uint32_t tcp_established(void)
{
    uint32_t n = 0;
    for (int i = 0; i < MAX_PROVIDERS; i++) {
        provider *p = &ot_providers[i];
        int st = is_endpoint(p, P_TCP) ? tcp_state(p) : 0;
        n += st == TCPS_ESTABLISHED || st == TCPS_CLOSE_WAIT;
    }
    return n;
}

static uint8_t *udp_entries(uint32_t *n_out)
{
    uint8_t *t = bb_malloc(MAX_PROVIDERS * UDP_ENTRY, BB_BYTES);
    uint32_t n = 0;
    for (int i = 0; t && i < MAX_PROVIDERS; i++) {
        provider *p = &ot_providers[i];
        if (!is_endpoint(p, P_UDP))
            continue;
        struct sockaddr_in local;
        socklen_t len = sizeof local;
        if (getsockname(p->fd, (struct sockaddr *)&local, &len) != 0 || !local.sin_port)
            continue;
        uint8_t *e = t + n * UDP_ENTRY;
        be32(e, ntohl(local.sin_addr.s_addr));
        be32(e + 4, ntohs(local.sin_port));
        be32(e + 8, 2); /* ue_state: idle */
        n++;
    }
    *n_out = n;
    return t;
}

/* The interfaces' addresses, as IP has them (ot_ipif.c). */
static uint8_t *ip_addrs(uint32_t *n_out)
{
    ot_ipif ifs[OT_MAX_IPIFS];
    int nif = ot_ipif_list(ifs, OT_MAX_IPIFS);
    uint8_t *t = bb_malloc((size_t)(nif > 0 ? nif : 1) * IP_ADDR_ENTRY, BB_BYTES);
    uint32_t n = 0;
    for (int i = 0; t && i < nif; i++) {
        const ot_ipif *f = &ifs[i];
        if (!f->addr)
            continue;
        uint8_t *e = t + n * IP_ADDR_ENTRY;
        memset(e, 0, IP_ADDR_ENTRY);
        octet(e, f->name);
        be32(e + 36, f->addr);
        be32(e + 40, f->mask);
        be32(e + 44, 1);
        be32(e + 48, 65535);
        be32(e + 52, f->mtu); /* ae_mtu */
        be32(e + 60, (f->flags & OT_IFF_BROADCAST) ? f->bcast : 0);
        be32(e + 64, f->dst);
        be32(e + 68, f->flags);
        be32(e + 84, f->addr & f->mask);
        be32(e + 88, (uint32_t)__builtin_popcount(f->mask));
        be32(e + 92, f->addr);
        n++;
    }
    *n_out = n;
    return t;
}

/* IP's routes (ot_ipif.c): the networks it is on directly, and the routes
 * through a gateway (the host's default, the ones programs added). */
static uint8_t *ip_routes(uint32_t *n_out)
{
    ot_iproute r[64];
    int nr = ot_ipif_routes(r, 64);
    uint8_t *t = bb_malloc((size_t)(nr > 0 ? nr : 1) * IP_ROUTE_ENTRY, BB_BYTES);
    uint32_t n = 0;
    for (int k = 0; t && k < nr; k++) {
        bool net = !strcmp(r[k].type, "IRE_RESOLVER"), via = r[k].gw != 0;
        if (!net && !via)
            continue; /* local, broadcast, multicast and loopback entries aren't the MIB's routes */
        uint8_t *e = t + n * IP_ROUTE_ENTRY;
        memset(e, 0, IP_ROUTE_ENTRY);
        be32(e, r[k].dst);
        octet(e + 4, r[k].ifname);
        be32(e + 40, 1);
        be32(e + 56, via ? r[k].gw : r[k].src);
        be32(e + 60, via ? 4 /* indirect */ : 3 /* direct */);
        be32(e + 64, 2 /* local */);
        be32(e + 72, r[k].mask);
        be32(e + 80, r[k].mtu);
        be32(e + 96, r[k].src);
        n++;
    }
    *n_out = n;
    return t;
}

static uint8_t *ip_media(uint32_t *n_out)
{
    ot_arpent arp[32];
    int na = ot_host_arp(arp, 32);
    uint8_t *t = bb_malloc((size_t)(na > 0 ? na : 1) * IP_MEDIA_ENTRY, BB_BYTES);
    uint32_t n = 0;
    for (int i = 0; t && i < na; i++) {
        uint8_t *e = t + n * IP_MEDIA_ENTRY;
        memset(e, 0, IP_MEDIA_ENTRY);
        octet(e, "enet0");
        be32(e + 36, 6);
        memcpy(e + 40, arp[i].mac, 6);
        be32(e + 72, arp[i].addr);
        be32(e + 76, arp[i].perm ? 4 /* static */ : 3 /* dynamic */);
        n++;
    }
    *n_out = n;
    return t;
}

/* Each group of the modules asked (ip's, tcpm's, udpm's), as a program
 * reads them: emit(level, name, data, length), tables as one or more
 * pieces of whole entries no longer than room. */
static void emit_table(ot_mib_emit emit, void *ctx, uint32_t level, uint32_t name, const uint8_t *t, uint32_t n,
                       uint32_t size, uint32_t room)
{
    uint32_t per = room / size ? room / size : 1;
    for (uint32_t at = 0; at < n; at += per)
        emit(ctx, level, name, t + at * size, (n - at < per ? n - at : per) * size);
}

void ot_mib_report(bool ip, bool tcp, bool udp, uint32_t room, ot_mib_emit emit, void *ctx)
{
    uint8_t buf[4 * TCP_LONGS];
    uint32_t n;
    if (udp) {
        uint32_t v[UDP_LONGS];
        memcpy(v, mib.udp, sizeof v);
        v[UDP_ENTRY_SIZE] = UDP_ENTRY;
        put_longs(buf, v, UDP_LONGS);
        emit(ctx, MIB2_UDP, 0, buf, 4 * UDP_LONGS);
        uint8_t *t = udp_entries(&n);
        if (t && n)
            emit_table(emit, ctx, MIB2_UDP, MIB2_UDP_ENTRY, t, n, UDP_ENTRY, room);
        bb_free(t);
    }
    if (tcp) {
        uint32_t v[TCP_LONGS];
        memcpy(v, mib.tcp, sizeof v);
        v[TCP_RTO_ALGORITHM] = 4; /* Van Jacobson's */
        v[TCP_RTO_MIN] = 200;
        v[TCP_RTO_MAX] = 60000;
        v[TCP_MAX_CONN] = 0xFFFFFFFFu;
        v[TCP_CURR_ESTAB] = tcp_established();
        v[TCP_CONN_TABLE_SIZE] = TCP_CONN_ENTRY;
        put_longs(buf, v, TCP_LONGS);
        emit(ctx, MIB2_TCP, 0, buf, 4 * TCP_LONGS);
        uint8_t *t = tcp_conns(&n);
        if (t && n)
            emit_table(emit, ctx, MIB2_TCP, MIB2_TCP_CONN, t, n, TCP_CONN_ENTRY, room);
        bb_free(t);
    }
    if (ip) {
        uint32_t v[IP_LONGS];
        memcpy(v, mib.ip, sizeof v);
        v[IP_FORWARDING] = ot_nd_param("ip_forwarding") ? 1 : 2; /* a router once a program says so */
        v[IP_DEFAULT_TTL] = 64;
        v[IP_REASM_TIMEOUT] = 60;
        v[IP_ADDR_ENTRY_SIZE] = IP_ADDR_ENTRY;
        v[IP_ROUTE_ENTRY_SIZE] = IP_ROUTE_ENTRY;
        v[IP_NET_TO_MEDIA_ENTRY_SIZE] = IP_MEDIA_ENTRY;
        put_longs(buf, v, IP_LONGS);
        emit(ctx, MIB2_IP, 0, buf, 4 * IP_LONGS);
        uint8_t *t = ip_addrs(&n);
        if (t && n)
            emit_table(emit, ctx, MIB2_IP, MIB2_IP_ADDR, t, n, IP_ADDR_ENTRY, room);
        bb_free(t);
        t = ip_routes(&n);
        if (t && n)
            emit_table(emit, ctx, MIB2_IP, MIB2_IP_ROUTE, t, n, IP_ROUTE_ENTRY, room);
        bb_free(t);
        t = ip_media(&n);
        if (t && n)
            emit_table(emit, ctx, MIB2_IP, MIB2_IP_MEDIA, t, n, IP_MEDIA_ENTRY, room);
        bb_free(t);
        put_longs(buf, mib.icmp, ICMP_LONGS);
        emit(ctx, MIB2_ICMP, 0, buf, 4 * ICMP_LONGS);
    }
}

bool ot_mib_level(uint32_t level) { return level >= MIB2_IP && level <= MIB2_UDP; }
