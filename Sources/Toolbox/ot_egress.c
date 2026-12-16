/*
 * The run's IP's way out through the host's sockets.  When the run routes
 * (ip_forwarding, IPNetRouter), a station of its (on the simulated
 * Ethernet, the loopback device "loop", another run) may send datagrams
 * to places only the host reaches: the host itself (127.0.0.1, its own
 * address) and its networks.  Frames can't go there (ot_link.c), so the
 * datagrams IP forwards that way are carried by host sockets instead, as
 * a NAT router of the host's would: a UDP socket for each conversation, a
 * TCP connection for each of the station's (this end speaks TCP to the
 * station and the host's TCP to the far end), an ICMP socket for its
 * echo requests.  What comes back is made into datagrams again, from the
 * far end to the station, and handed to ot_link.c to go back the way the
 * station's came: up TCP/IP's link stream, so the modules below IP see
 * both ways (IPNetRouter's masquerading undoes its translation), or
 * straight to IP's forwarding.
 *
 * The same carries datagrams a station sends to an address of the run's
 * own that its IP doesn't answer itself (TCP and UDP): they go to the
 * host's own services, at that address when it is the host's, else at
 * 127.0.0.1, so a station reaches a server program running beside the
 * router (its endpoint is a host socket).
 *
 * The sessions are the host's (sockets); a snapshot drops them, as a
 * router's restart drops its connections.  TCP here is a small one, for
 * stations on a simulated segment: in order, retransmitting after a
 * second, the station's window respected, no urgent data.  Guessed: the
 * idle times (UDP a minute, TCP ten), the window advertised (16 KB).
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "bbclock.h"
#include "machine.h"
#include "ot_internal.h"
#include "tb_internal.h"

enum { MAX_SESS = 32, TXMAX = 16384, SEG_MAX = 1400, WINDOW = 16384, UDP_IDLE = 60000, TCP_IDLE = 600000 };
enum { TH_FIN = 0x01, TH_SYN = 0x02, TH_RST = 0x04, TH_PSH = 0x08, TH_ACK = 0x10 };
enum { RTO = 1000, MAX_RETRIES = 8 };
/* A TCP session's state: connecting to the far end, SYN-ACK sent to the
 * station, both ends open. */
enum { T_CONNECTING, T_SYN_SENT, T_OPEN };

typedef struct {
    bool used;
    uint8_t proto; /* 6, 17, 1 */
    uint8_t how;   /* OT_EGRESS_*: the way answers go back in */
    int fd;
    uint32_t ia, oa; /* the station's address (the datagram's source), the far end's (its destination) */
    uint16_t ip, op; /* their ports; ip the echo identifier for ICMP */
    int64_t last;    /* the last traffic, ms */
    /* TCP */
    uint8_t state, retries;
    bool in_fin, host_eof, fin_sent;
    uint32_t rcv_nxt, snd_una, snd_nxt, wnd, mss;
    int64_t sent_at;
    uint32_t txn; /* bytes from the far end sent and not yet acknowledged, from snd_una */
    uint8_t tx[TXMAX];
} sess;

BB_HOST static sess sessions[MAX_SESS];
BB_HOST static uint16_t ident;
BB_HOST static bool delivering; /* an answer on its way in: not out again */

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

static int64_t now_ms(void) { return (int64_t)(bb_clock_ns() / 1000000u); }

static uint32_t sum16(const uint8_t *p, int n, uint32_t s)
{
    for (int i = 0; i + 1 < n; i += 2)
        s += be16get(p + i);
    if (n & 1)
        s += (uint32_t)p[n - 1] << 8;
    while (s >> 16)
        s = (s & 0xFFFF) + (s >> 16);
    return s;
}

static void drop(sess *s)
{
    if (s->fd >= 0)
        close(s->fd);
    s->used = false;
    s->fd = -1;
}

void ot_egress_reset(void)
{
    for (int i = 0; i < MAX_SESS; i++)
        if (sessions[i].used)
            drop(&sessions[i]);
    memset(sessions, 0, sizeof sessions);
    delivering = false;
}

/* ---- Answers in ---- */

/* A datagram from the far end to the station: proto's header and data
 * after an IP header, the transport's checksum over its pseudo-header. */
static void answer(const sess *s, uint8_t proto, const uint8_t *hdr, int hlen, const uint8_t *data, int n)
{
    uint8_t pkt[20 + 60 + 1480];
    if (n < 0 || hlen + n > (int)sizeof pkt - 20)
        return;
    int tot = 20 + hlen + n;
    memset(pkt, 0, 20);
    pkt[0] = 0x45;
    be16put(pkt + 2, (uint32_t)tot);
    be16put(pkt + 4, ++ident);
    pkt[8] = 64;
    pkt[9] = proto;
    be32put(pkt + 12, s->oa);
    be32put(pkt + 16, s->ia);
    be16put(pkt + 10, ~sum16(pkt, 20, 0) & 0xFFFF);
    memcpy(pkt + 20, hdr, (size_t)hlen);
    if (n)
        memcpy(pkt + 20 + hlen, data, (size_t)n);
    if (proto == 6 || proto == 17) {
        uint8_t ph[12];
        memcpy(ph, pkt + 12, 8);
        ph[8] = 0;
        ph[9] = proto;
        be16put(ph + 10, (uint32_t)(hlen + n));
        uint32_t c = ~sum16(pkt + 20, hlen + n, sum16(ph, 12, 0)) & 0xFFFF;
        be16put(pkt + 20 + (proto == 6 ? 16 : 6), proto == 17 && !c ? 0xFFFF : c);
    } else {
        uint32_t c = ~sum16(pkt + 20, hlen + n, 0) & 0xFFFF;
        be16put(pkt + 22, c);
    }
    delivering = true;
    ot_link_from_host(pkt, tot, s->how);
    delivering = false;
}

static void tcp_send(sess *s, uint8_t flags, uint32_t seq, const uint8_t *data, int n)
{
    uint8_t h[24];
    int hl = (flags & TH_SYN) ? 24 : 20;
    memset(h, 0, sizeof h);
    be16put(h, s->op);
    be16put(h + 2, s->ip);
    be32put(h + 4, seq);
    be32put(h + 8, (flags & TH_ACK) ? s->rcv_nxt : 0);
    h[12] = (uint8_t)((hl / 4) << 4);
    h[13] = flags;
    be16put(h + 14, WINDOW);
    if (hl == 24) { /* the segment size this end takes */
        h[20] = 2;
        h[21] = 4;
        be16put(h + 22, SEG_MAX);
    }
    answer(s, 6, h, hl, data, n);
}

/* A reset for a segment with no session, as a host's TCP answers one. */
static void tcp_refuse(const uint8_t *ip, const uint8_t *t, int len, int how)
{
    sess r;
    memset(&r, 0, sizeof r);
    r.how = (uint8_t)how;
    r.ia = be32get(ip + 12);
    r.oa = be32get(ip + 16);
    r.ip = (uint16_t)be16get(t);
    r.op = (uint16_t)be16get(t + 2);
    uint8_t flags = t[13];
    if (flags & TH_ACK) {
        tcp_send(&r, TH_RST, be32get(t + 8), NULL, 0);
        return;
    }
    r.rcv_nxt = be32get(t + 4) + (uint32_t)len + ((flags & TH_SYN) ? 1 : 0) + ((flags & TH_FIN) ? 1 : 0);
    tcp_send(&r, TH_RST | TH_ACK, 0, NULL, 0);
}

/* ICMP destination unreachable (code: 1 host, 3 port) for a datagram of
 * the station's that the far end refused. */
static void unreachable(const sess *s, uint8_t code, const uint8_t *quote, int qlen)
{
    uint8_t h[8 + 28];
    memset(h, 0, sizeof h);
    h[0] = 3;
    h[1] = code;
    int n = qlen < 28 ? qlen : 28;
    memcpy(h + 8, quote, (size_t)n);
    answer(s, 1, h, 8 + n, NULL, 0);
}

/* ---- Sessions ---- */

static sess *find(uint8_t proto, uint32_t ia, uint16_t ip, uint32_t oa, uint16_t op)
{
    for (int i = 0; i < MAX_SESS; i++) {
        sess *s = &sessions[i];
        if (s->used && s->proto == proto && s->ia == ia && s->ip == ip && s->oa == oa && s->op == op)
            return s;
    }
    return NULL;
}

/* A new session with a socket to the host's address to:port; the least
 * lately used makes room when all are taken. */
static sess *open_sess(uint8_t proto, const uint8_t *ip, uint16_t sport, uint16_t dport, uint32_t to, int how)
{
    sess *s = NULL;
    for (int i = 0; i < MAX_SESS && !s; i++)
        if (!sessions[i].used)
            s = &sessions[i];
    if (!s) {
        s = &sessions[0];
        for (int i = 1; i < MAX_SESS; i++)
            if (sessions[i].last < s->last)
                s = &sessions[i];
    }
    if (s->used) {
        if (s->proto == 6 && s->state != T_CONNECTING)
            tcp_send(s, TH_RST, s->snd_nxt, NULL, 0);
        drop(s);
    }
    int fd = socket(AF_INET, proto == 6 ? SOCK_STREAM : SOCK_DGRAM, proto == 1 ? IPPROTO_ICMP : 0);
    if (fd < 0) {
        LOGF(LOG_UNIMPL, "OT: no host socket for a forwarded datagram (%s)\n", strerror(errno));
        return NULL;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
#ifdef __APPLE__
    sa.sin_len = sizeof sa;
#endif
    sa.sin_family = AF_INET;
    sa.sin_port = htons(dport);
    sa.sin_addr.s_addr = htonl(to);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
        close(fd);
        return NULL;
    }
    memset(s, 0, offsetof(sess, tx));
    s->used = true;
    s->proto = proto;
    s->how = (uint8_t)how;
    s->fd = fd;
    s->ia = be32get(ip + 12);
    s->oa = be32get(ip + 16);
    s->ip = sport;
    s->op = dport;
    s->last = now_ms();
    char a[16], b[16];
    snprintf(a, sizeof a, "%u.%u.%u.%u", s->ia >> 24, (s->ia >> 16) & 255, (s->ia >> 8) & 255, s->ia & 255);
    snprintf(b, sizeof b, "%u.%u.%u.%u", to >> 24, (to >> 16) & 255, (to >> 8) & 255, to & 255);
    LOGF(LOG_TRAPS, "OT: %s from %s:%u out through a host socket to %s:%u\n",
         proto == 6 ? "TCP" : proto == 17 ? "UDP" : "ICMP echo", a, sport, b, dport);
    return s;
}

/* ---- Datagrams out ---- */

static void tcp_out(const uint8_t *ip, int hl, int tot, uint32_t to, int how)
{
    const uint8_t *t = ip + hl;
    int thl = (t[12] >> 4) * 4;
    if (tot - hl < 20 || thl < 20 || thl > tot - hl)
        return;
    const uint8_t *data = t + thl;
    int len = tot - hl - thl;
    uint8_t flags = t[13];
    uint32_t seq = be32get(t + 4), ack = be32get(t + 8);
    sess *s = find(6, be32get(ip + 12), (uint16_t)be16get(t), be32get(ip + 16), (uint16_t)be16get(t + 2));
    if (!s) {
        if (flags & TH_RST)
            return;
        if ((flags & (TH_SYN | TH_ACK)) != TH_SYN) {
            tcp_refuse(ip, t, len, how);
            return;
        }
        s = open_sess(6, ip, (uint16_t)be16get(t), (uint16_t)be16get(t + 2), to, how);
        if (!s) {
            tcp_refuse(ip, t, len, how);
            return;
        }
        s->state = T_CONNECTING;
        s->rcv_nxt = seq + 1;
        s->snd_una = s->snd_nxt = (uint32_t)now_ms() * 2654435761u;
        s->wnd = be16get(t + 14);
        s->mss = 536;
        for (int o = 20; o + 1 < thl;) { /* the station's segment size */
            uint8_t kind = t[o];
            if (kind == 0)
                break;
            if (kind == 1) {
                o++;
                continue;
            }
            uint8_t ol = t[o + 1];
            if (ol < 2 || o + ol > thl)
                break;
            if (kind == 2 && ol == 4)
                s->mss = be16get(t + o + 2);
            o += ol;
        }
        if (s->mss > SEG_MAX)
            s->mss = SEG_MAX;
        if (s->mss < 64)
            s->mss = 64;
        return;
    }
    s->last = now_ms();
    if (flags & TH_RST) {
        drop(s);
        return;
    }
    if (flags & TH_SYN) { /* again: the SYN-ACK was lost */
        if (s->state == T_SYN_SENT)
            tcp_send(s, TH_SYN | TH_ACK, s->snd_una, NULL, 0);
        return;
    }
    if (s->state == T_CONNECTING)
        return; /* the far end hasn't answered yet: the station tries again */
    if (flags & TH_ACK) {
        uint32_t acked = ack - s->snd_una, out = s->snd_nxt - s->snd_una;
        if (acked && acked <= out) {
            if (s->state == T_SYN_SENT) {
                s->state = T_OPEN;
                acked--;
            }
            uint32_t bytes = acked < s->txn ? acked : s->txn;
            memmove(s->tx, s->tx + bytes, s->txn - bytes);
            s->txn -= bytes;
            s->snd_una = ack;
            s->sent_at = now_ms();
            s->retries = 0;
        }
        s->wnd = be16get(t + 14);
    }
    bool ack_now = false;
    if (len) {
        if (seq == s->rcv_nxt && !s->in_fin) {
            ssize_t k = send(s->fd, data, (size_t)len, 0);
            if (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                tcp_send(s, TH_RST, s->snd_nxt, NULL, 0);
                drop(s);
                return;
            }
            if (k > 0)
                s->rcv_nxt += (uint32_t)k;
        }
        ack_now = true;
    }
    if ((flags & TH_FIN) && !s->in_fin && seq + (uint32_t)len == s->rcv_nxt) {
        s->in_fin = true;
        s->rcv_nxt++;
        shutdown(s->fd, SHUT_WR);
        ack_now = true;
    }
    if (ack_now)
        tcp_send(s, TH_ACK, s->snd_nxt, NULL, 0);
    if (s->in_fin && s->fin_sent && s->snd_una == s->snd_nxt)
        drop(s);
}

static void udp_out(const uint8_t *ip, int hl, int tot, uint32_t to, int how)
{
    const uint8_t *u = ip + hl;
    if (tot - hl < 8)
        return;
    int len = (int)be16get(u + 4);
    if (len < 8 || len > tot - hl)
        len = tot - hl;
    uint16_t sport = (uint16_t)be16get(u), dport = (uint16_t)be16get(u + 2);
    sess *s = find(17, be32get(ip + 12), sport, be32get(ip + 16), dport);
    if (!s)
        s = open_sess(17, ip, sport, dport, to, how);
    if (!s)
        return;
    s->last = now_ms();
    if (send(s->fd, u + 8, (size_t)(len - 8), 0) < 0 && errno == ECONNREFUSED)
        unreachable(s, 3, ip, tot);
}

static void icmp_out(const uint8_t *ip, int hl, int tot, uint32_t to, int how)
{
    const uint8_t *m = ip + hl;
    if (tot - hl < 8 || m[0] != 8)
        return; /* only echo requests go further */
    uint16_t id = (uint16_t)be16get(m + 4);
    sess *s = find(1, be32get(ip + 12), id, be32get(ip + 16), 0);
    if (!s)
        s = open_sess(1, ip, id, 0, to, how);
    if (!s)
        return;
    s->last = now_ms();
    (void)send(s->fd, m, (size_t)(tot - hl), 0);
}

/* A datagram leaving the run for the host's side (how: the way its
 * answers come back), to the host's address to, or its own destination
 * when to is 0. */
void ot_egress_out(const uint8_t *ip, int n, int how, uint32_t to)
{
    if (delivering || n < 20 || (ip[0] >> 4) != 4)
        return;
    int hl = (ip[0] & 15) * 4, tot = (int)be16get(ip + 2);
    if (hl < 20 || tot < hl || tot > n)
        return;
    if (be16get(ip + 6) & 0x3FFF)
        return; /* a fragment: the stations on the segment never need to */
    if (!to)
        to = be32get(ip + 16);
    switch (ip[9]) {
    case 6: tcp_out(ip, hl, tot, to, how); break;
    case 17: udp_out(ip, hl, tot, to, how); break;
    case 1: icmp_out(ip, hl, tot, to, how); break;
    default: break;
    }
}

/* ---- The far ends' answers ---- */

static void tcp_poll(sess *s, int64_t now)
{
    if (s->state == T_CONNECTING) {
        struct pollfd pf = { s->fd, POLLOUT, 0 };
        if (poll(&pf, 1, 0) <= 0)
            return;
        int err = 0;
        socklen_t el = sizeof err;
        getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &err, &el);
        if (err) {
            tcp_send(s, TH_RST | TH_ACK, 0, NULL, 0);
            drop(s);
            return;
        }
        s->state = T_SYN_SENT;
        tcp_send(s, TH_SYN | TH_ACK, s->snd_una, NULL, 0);
        s->snd_nxt = s->snd_una + 1;
        s->sent_at = now;
        return;
    }
    if (s->state == T_OPEN) {
        while (!s->host_eof) {
            uint32_t out = s->snd_nxt - s->snd_una;
            uint32_t room = s->wnd > out ? s->wnd - out : 0;
            if (room > TXMAX - s->txn)
                room = TXMAX - s->txn;
            if (room > s->mss)
                room = s->mss;
            if (!room)
                break;
            ssize_t k = recv(s->fd, s->tx + s->txn, room, 0);
            if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            if (k < 0) {
                tcp_send(s, TH_RST | TH_ACK, s->snd_nxt, NULL, 0);
                drop(s);
                return;
            }
            if (k == 0) {
                s->host_eof = true;
                break;
            }
            if (s->snd_una == s->snd_nxt)
                s->sent_at = now;
            tcp_send(s, TH_ACK | TH_PSH, s->snd_nxt, s->tx + s->txn, (int)k);
            s->txn += (uint32_t)k;
            s->snd_nxt += (uint32_t)k;
            s->last = now;
        }
        if (s->host_eof && !s->fin_sent) {
            if (s->snd_una == s->snd_nxt)
                s->sent_at = now;
            tcp_send(s, TH_FIN | TH_ACK, s->snd_nxt, NULL, 0);
            s->snd_nxt++;
            s->fin_sent = true;
        }
    }
    if (s->snd_una != s->snd_nxt && now - s->sent_at >= RTO) { /* the oldest again */
        if (++s->retries > MAX_RETRIES) {
            tcp_send(s, TH_RST, s->snd_nxt, NULL, 0);
            drop(s);
            return;
        }
        s->sent_at = now;
        if (s->state == T_SYN_SENT) {
            tcp_send(s, TH_SYN | TH_ACK, s->snd_una, NULL, 0);
            return;
        }
        uint32_t k = s->txn < s->mss ? s->txn : s->mss;
        bool fin = s->fin_sent && k == s->txn;
        tcp_send(s, (uint8_t)(TH_ACK | (k ? TH_PSH : 0) | (fin ? TH_FIN : 0)), s->snd_una, s->tx, (int)k);
    }
    if (s->in_fin && s->fin_sent && s->snd_una == s->snd_nxt)
        drop(s);
    else if (now - s->last > TCP_IDLE)
        drop(s);
}

static void dgram_poll(sess *s, int64_t now)
{
    uint8_t buf[1480 + 60];
    for (int k = 0; k < 64 && s->used; k++) {
        ssize_t r = recv(s->fd, buf, sizeof buf, 0);
        if (r < 0) {
            if (errno == ECONNREFUSED && s->proto == 17) {
                uint8_t q[28]; /* what was refused: the header the station's datagrams had */
                memset(q, 0, sizeof q);
                q[0] = 0x45;
                q[9] = 17;
                be32put(q + 12, s->ia);
                be32put(q + 16, s->oa);
                be16put(q + 20, s->ip);
                be16put(q + 22, s->op);
                unreachable(s, 3, q, 28);
            }
            break;
        }
        s->last = now;
        if (r > 1472)
            continue; /* more than a frame holds: a router without fragmentation drops it */
        if (s->proto == 17) {
            uint8_t h[8];
            be16put(h, s->op);
            be16put(h + 2, s->ip);
            be16put(h + 4, (uint32_t)(8 + r));
            be16put(h + 6, 0);
            answer(s, 17, h, 8, buf, (int)r);
            continue;
        }
        /* ICMP: the host's datagram sockets give the IP header first */
        int at = r >= 20 && (buf[0] >> 4) == 4 ? (buf[0] & 15) * 4 : 0;
        if (r - at < 8 || buf[at] != 0)
            continue;
        buf[at + 2] = buf[at + 3] = 0;
        be16put(buf + at + 4, s->ip); /* the identifier the station gave */
        answer(s, 1, buf + at, (int)(r - at), NULL, 0);
    }
    if (s->used && now - s->last > UDP_IDLE)
        drop(s);
}

void ot_egress_poll(void)
{
    int64_t now = -1; /* the clock read only with a session open: polled at every SystemTask */
    for (int i = 0; i < MAX_SESS; i++) {
        sess *s = &sessions[i];
        if (!s->used)
            continue;
        if (now < 0)
            now = now_ms();
        if (s->proto == 6)
            tcp_poll(s, now);
        else
            dgram_poll(s, now);
    }
}
