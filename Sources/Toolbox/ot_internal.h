/*
 * Open Transport's providers, shared by opentransport.c (the providers
 * themselves, TCP/IP over the host's sockets) and ot_appletalk.c
 * (AppleTalk's endpoints, services and NBP mapper, on appletalk.c).
 */
#ifndef OT_INTERNAL_H
#define OT_INTERNAL_H

#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>

#include "ppc_bridge.h"

enum {
    kOTNoError = 0,
    kOTBadAddressErr = -3150, kOTBadOptionErr = -3151, kOTAccessErr = -3152, kOTBadReferenceErr = -3153, kOTNoAddressErr = -3154,
    kOTOutStateErr = -3155, kOTBadSequenceErr = -3156, kOTLookErr = -3158, kOTBadDataErr = -3159,
    kOTBufferOverflowErr = -3160, kOTFlowErr = -3161, kOTNoDataErr = -3162, kOTNoDisconnectErr = -3163,
    kOTNoUDErrErr = -3164, kOTNoReleaseErr = -3166, kOTNotSupportedErr = -3167, kOTBadNameErr = -3170,
    kOTBadQLenErr = -3171, kOTAddressBusyErr = -3172, kOTCanceledErr = -3180, kOTNotFoundErr = -3201,
    kOTOutOfMemoryErr = -3211, kOTDuplicateFoundErr = -3216, kOTBadConfigurationErr = -3282,
    kETIMEDOUTErr = -3259, kECONNREFUSEDErr = -3260, kEHOSTDOWNErr = -3263, kEHOSTUNREACHErr = -3264,
    kENETUNREACHErr = -3249, kECONNRESETErr = -3253,
};

enum {
    T_LISTEN = 0x0001, T_CONNECT = 0x0002, T_DATA = 0x0004, T_EXDATA = 0x0008, T_DISCONNECT = 0x0010,
    T_ERROR = 0x0020, T_UDERR = 0x0040, T_ORDREL = 0x0080, T_GODATA = 0x0100, T_GOEXDATA = 0x0200,
    T_REQUEST = 0x0400, T_REPLY = 0x0800, T_PASSCON = 0x1000,
};

enum {
    T_BINDCOMPLETE = 0x20000001, T_UNBINDCOMPLETE = 0x20000002, T_ACCEPTCOMPLETE = 0x20000003,
    T_REPLYCOMPLETE = 0x20000004, T_DISCONNECTCOMPLETE = 0x20000005, T_OPTMGMTCOMPLETE = 0x20000006,
    T_OPENCOMPLETE = 0x20000007, T_GETPROTADDRCOMPLETE = 0x20000008, T_RESOLVEADDRCOMPLETE = 0x20000009,
    T_REGNAMECOMPLETE = 0x2000000D, T_DELNAMECOMPLETE = 0x2000000E, T_LKUPNAMECOMPLETE = 0x2000000F,
    T_LKUPNAMERESULT = 0x20000010, kOTSyncIdleEvent = 0x20000011,
    T_DNRSTRINGTOADDRCOMPLETE = 0x10000001, T_DNRMAILEXCHANGECOMPLETE = 0x10000004,
    /* AppleTalk services' completions (kAppleTalkEvent + n) */
    T_GETMYZONECOMPLETE = 0x23010001, T_GETLOCALZONESCOMPLETE = 0x23010002, T_GETZONELISTCOMPLETE = 0x23010003,
    T_GETATALKINFOCOMPLETE = 0x23010004,
};

enum { T_UNINIT = 0, T_UNBND = 1, T_IDLE = 2, T_OUTCON = 3, T_INCON = 4, T_DATAXFER = 5, T_OUTREL = 6, T_INREL = 7 };

/* OTFlags */
enum { T_MORE = 0x0001, T_EXPEDITED = 0x0002, T_ACKNOWLEDGED = 0x0004, T_TIMEDOUT = 0x0020 };

#define MAX_PROVIDERS 64

typedef enum {
    P_TCP, P_UDP, P_INET_SERVICES, P_STREAM, P_DDP, P_ATP, P_ADSP, P_AT_SERVICES, P_NBP_MAPPER, P_PAP, P_ASP,
    P_ENET, /* an Ethernet endpoint (ot_link.c) */
} provider_kind;
#define OT_ATALK(p) ((p)->kind >= P_DDP && (p)->kind <= P_ASP)

struct ot_atalk;   /* ot_appletalk.c's own state */
struct ot_session; /* and ot_session.c's, for PAP and ASP */
struct ot_stream;  /* and ot_streams.c's, for a raw stream's head */

typedef struct {
    bool used;
    provider_kind kind;
    gaddr ref;           /* the program's ProviderRef: REF_MAGIC, index */
    int fd;              /* -1: none yet */
    bool async, blocking;
    gaddr notifier, context;
    int state;
    int qlen;            /* listening, with this queue */
    int pending_fd;      /* a connection waiting for OTAccept */
    struct sockaddr_in pending_peer;
    struct sockaddr_in peer;
    bool connecting;     /* a connect in progress */
    bool connected;      /* it finished: T_CONNECT until OTRcvConnect */
    bool told_connect, told_data, told_ordrel, told_disc, told_listen, flow, told_exdata;
    bool heard_ordrel; /* the notifier has had T_ORDREL */
    bool eof;            /* the other end released */
    bool disconnected;   /* reset or refused: T_DISCONNECT until OTRcvDisconnect */
    int disc_reason;
    struct ot_atalk *at;
    struct ot_session *ss;
    struct ot_stream *st;
    struct ot_optstore *opts; /* options negotiated (ot_options.c) */
    bool m68k;           /* opened by 68k code: its notifier is 68k code */
    int32_t cancel_err;  /* OTCancelSynchronousCalls: blocked calls return this */
    int32_t last_err;    /* XTI's t_errno for this endpoint's last call */
    bool owned_by_xti;   /* opened by t_open */
    struct sockaddr_in local; /* its socket's own address when the process hibernated */
    /* A blocking call that gave up waiting for a drain (wait_fd): made
     * again, it goes on from where it was (OTConnect's wait, the bytes
     * OTSnd had sent of buf). */
    bool gave_up;        /* the last wait gave up */
    uint8_t gave_call;   /* GAVE_* */
    gaddr gave_buf;
    uint32_t gave_n, gave_done;
} provider;
enum { GAVE_CONNECT = 1, GAVE_SND };

extern provider ot_providers[MAX_PROVIDERS];

int ot_new_provider(provider_kind kind);
void ot_close_provider(provider *p);
provider *ot_provider_of(gaddr ref);
/* An event for the notifier, delivered at the next poll. */
void ot_post(provider *p, uint32_t code, int32_t result, gaddr cookie);
/* A call that completed now: in asynchronous mode it says so later. */
void ot_complete(ppc_cpu *c, provider *p, uint32_t event, int32_t result, gaddr cookie);
/* One slice of a blocking call's wait: the notifier's idle event, time
 * passing; false when the machine stopped or the provider closed. */
bool ot_wait_slice(provider *p);

/* Data given as a chain of OTData (fNext, fData, fLen) rather than one
 * buffer: a TNetbuf's len, or OTSnd's byte count, kNetbufDataIsOTData. */
enum { kNetbufDataIsOTData = 0xFFFFFFFEu, kNetbufDataIsOTBufferStar = 0xFFFFFFFDu };
/* The bytes of data at buf (len of them, or an OTData chain). */
uint32_t ot_data_len(gaddr buf, uint32_t len);
/* Up to max of them copied out: the number copied. */
uint32_t ot_data_get(uint8_t *out, gaddr buf, uint32_t len, uint32_t max);

/* ot_appletalk.c */
bool ota_kind(const char *config, provider_kind *kind);
/* config: the configuration's string ("adsp(EnableEOM=1)"), or NULL */
int32_t ota_open(provider *p, const char *config);
void ota_close(provider *p);
void ota_poll(provider *p);
void ota_info(gaddr info, provider_kind kind);
void ota_Bind(ppc_cpu *c, provider *p);
void ota_Unbind(ppc_cpu *c, provider *p);
void ota_Connect(ppc_cpu *c, provider *p);
void ota_RcvConnect(ppc_cpu *c, provider *p);
void ota_Listen(ppc_cpu *c, provider *p);
void ota_Accept(ppc_cpu *c, provider *p, provider *w);
void ota_Snd(ppc_cpu *c, provider *p);
void ota_Rcv(ppc_cpu *c, provider *p);
void ota_Look(ppc_cpu *c, provider *p);
void ota_CountDataBytes(ppc_cpu *c, provider *p);
void ota_SndOrderlyDisconnect(ppc_cpu *c, provider *p);
void ota_RcvOrderlyDisconnect(ppc_cpu *c, provider *p);
void ota_SndDisconnect(ppc_cpu *c, provider *p);
void ota_RcvDisconnect(ppc_cpu *c, provider *p);
void ota_GetProtAddress(ppc_cpu *c, provider *p);
void ota_SndUData(ppc_cpu *c, provider *p);
void ota_RcvUData(ppc_cpu *c, provider *p);
void ota_ResolveAddress(ppc_cpu *c, provider *p);
/* For ot_session.c: an address (DDP, or an NBP name looked up), a DDP
 * address into a TNetbuf, the endpoint's socket, and an endpoint bound
 * to any socket (OTAccept's worker). */
bool ota_address(provider *p, gaddr buf, uint32_t len, uint32_t *node /* at_peer */, uint8_t *skt);
void ota_netbuf_ddp(gaddr nb, uint32_t node /* at_peer */, uint8_t skt);
uint8_t ota_socket(provider *p);
int32_t ota_bind_any(provider *p);

/* ot_session.c: pap and asp endpoints */
int32_t ots_open(provider *p);
void ots_close(provider *p);
uint8_t ots_bind(provider *p, int qlen);
void ots_unbind(provider *p, uint8_t skt);
void ots_info(gaddr info, provider_kind kind);
void ots_poll(provider *p);
void ots_Connect(ppc_cpu *c, provider *p);
void ots_RcvConnect(ppc_cpu *c, provider *p);
void ots_Listen(ppc_cpu *c, provider *p);
void ots_Accept(ppc_cpu *c, provider *p, provider *w);
void ots_Snd(ppc_cpu *c, provider *p);
void ots_Rcv(ppc_cpu *c, provider *p);
void ots_Look(ppc_cpu *c, provider *p);
void ots_CountDataBytes(ppc_cpu *c, provider *p);
void ots_SndOrderlyDisconnect(ppc_cpu *c, provider *p);
void ots_RcvOrderlyDisconnect(ppc_cpu *c, provider *p);
void ots_SndDisconnect(ppc_cpu *c, provider *p);
void ots_RcvDisconnect(ppc_cpu *c, provider *p);
void ots_SndURequest(ppc_cpu *c, provider *p);
void ots_RcvUReply(ppc_cpu *c, provider *p);


/* ---- Shared with the other Open Transport files ---- */

/* Whether a notifier is running now (deferred task time: no synchronous
 * calls, as OTCanMakeSyncCall says). */
bool ot_in_notifier(void);
/* Whether the call being served came from 68k code (ot_68k.c sets it): the
 * program's callbacks and notifiers are then 68k routines. */
extern bool ot_from_68k;
/* Run the program's callback proc (PowerPC or 68k) with long arguments;
 * procinfo describes them as a Mixed Mode procInfo does. */
uint32_t ot_callproc(gaddr proc, uint32_t procinfo, const uint32_t *args, int n);
uint32_t ot_callproc_as(bool m68k, gaddr proc, uint32_t procinfo, const uint32_t *args, int n);

/* ot_util.c */
void ot_util_reset(void);
void ot_note_68k_proc(gaddr p);
bool ot_is_68k_proc(gaddr p);
uint32_t ot_make_port_ref(uint32_t bus, uint32_t dev, uint32_t slot, uint32_t other);
gaddr ot_buffer_new(const uint8_t *data, uint32_t len);

/* ot_hostnet.c: the host's network, as Open Transport reports it. */
typedef struct {
    char name[16];       /* the host's name for it (en0) */
    uint32_t addr, mask, bcast, gateway, dns, mtu;
    char domain[256];
    uint8_t mac[6];
    bool up, running, primary;
    int nsecondary;
    uint32_t secondary[16];
} ot_ifinfo;
int ot_host_interfaces(ot_ifinfo *out, int max);
typedef struct {
    uint32_t addr;
    uint8_t mac[6];
    char ifname[16];
    bool perm;
} ot_arpent;
int ot_host_arp(ot_arpent *out, int max);
bool ot_primary_interface(ot_ifinfo *out);
void ot_host_name(char *name, size_t size);

/* ot_ports.c: the port registry and registered clients. */
void ot_ports_reset(void);
void ot_ports_poll(void);
/* An event for every registered client, delivered at the next poll. */
void ot_clients_post(uint32_t code, int32_t result, gaddr cookie);
/* The host's adapters with their ports' names (enet, enet1 ...). */
int ot_port_interfaces(char (*names)[36], ot_ifinfo *infos, int max);
/* The port reference of the first (primary) Ethernet port. */
uint32_t ot_default_port_ref(void);
/* Open Transport's TCP/IP stack being used for the first time. */
void ot_stack_loading(void);

/* ot_options.c: what was negotiated stays with the endpoint. */
void ot_options_free(provider *p);
int32_t ot_option_mgmt(provider *p, gaddr req, gaddr ret);
/* Negotiate the options in a call's or datagram's option netbuf. */
void ot_options_apply(provider *p, gaddr nb);
/* Put the endpoint's options on a new host socket. */
void ot_options_reapply(provider *p);
/* AppleTalk's endpoints read the long or bytes negotiated for an option. */
bool ot_option_long(provider *p, uint32_t level, uint32_t name, uint32_t *out);
/* Whether an option's value is longs rather than bytes (the native SDK's
 * conversion, sdk_ot.c). */
bool ot_option_value_is_longs(uint32_t level, uint32_t name);
uint32_t ot_option_bytes(provider *p, uint32_t level, uint32_t name, uint8_t *out, uint32_t max);

/* ot_inet.c */
void ot_inet_reset(void);

/* Resuming (reattach.c): AppleTalk's endpoints after the stack is back. */
void ota_after_resume(provider *p);
void ots_after_resume(provider *p);

/* Bring one provider's state up to date with its socket. */
void ot_poll_provider(provider *p);
void ot_put_info(gaddr info, provider_kind kind);

/* The tables of the files after opentransport.c's (ot_exports.c looks in
 * them all), and Open Transport's data exports. */
extern const ppc_export otu_exports[], otp_exports[], oto_exports[], oti_exports[], otc_exports[], otx_exports[];
extern const unsigned otu_export_count, otp_export_count, oto_export_count, oti_export_count, otc_export_count,
    otx_export_count;
gaddr ot_xti_errno_address(void);
void ot_xti_reset(void);

/* ot_streams.c: raw streams (P_STREAM providers) and state machines. */
extern const ppc_export otst_exports[];
extern const unsigned otst_export_count;
void ot_stream_close(provider *p);
int32_t ot_stream_ioctl(provider *p, uint32_t cmd, gaddr data);
int32_t ot_nd_param(const char *name);
void ot_streams_reset(void);
void ot_streams_resetting(bool on);

/* ot_kernel.c: the STREAMS kernel (OTKernelLib) and the program's own
 * modules and drivers.  A stream is known by its provider index. */
extern const ppc_export otk_exports[];
extern const unsigned otk_export_count;
void ot_kernel_reset(void);
void ot_kernel_poll(void);
int ot_kernel_register(const char *name, gaddr install_info);
bool ot_kernel_module(const char *name, bool *driver);
bool ot_kernel_has_chain(int s);
int32_t ot_kernel_push(int s, const char *name);
void ot_kernel_pop(int s);
int32_t ot_kernel_open_driver(int s, const char *name);
void ot_kernel_close(int s, bool guest);
int32_t ot_kernel_send(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                       bool hipri);
void ot_kernel_up(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                  bool hipri);
bool ot_kernel_canput(int s, int band);
void ot_kernel_flush(int s, int how, int band);
int32_t ot_kernel_strioctl(int s, gaddr strioctl);
int32_t ot_kernel_ioctl(int s, uint32_t cmd, gaddr arg);
int32_t ot_kernel_link(int s, int lower, bool persistent);
int32_t ot_kernel_unlink(int s, int32_t muxid, bool persistent);
bool ot_kernel_is_linked(int s);
int ot_kernel_names(int s, char (*names)[32], int max);
bool ot_kernel_chain(int s);
/* ot_streams.c: modules on endpoints (a configuration's, autopushed, or
 * pushed with OTIoctl) and the TPI messages an endpoint's calls make for
 * them: down for a request, up for an indication or acknowledgement. */
void ot_endpoint_modules(provider *p, const char *config);
/* Endpoints on a program's own TPI driver ("Proxy"): opened on a raw
 * stream, the client's calls made TPI requests (fn: the caller's name). */
int ot_tpi_endpoint_open(const char *config, gaddr info, int32_t *err);
bool ot_tpi_endpoint(const provider *p);
void ot_tpi_call(ppc_cpu *c, provider *p, const char *fn);
bool ot_endpoint_ioctl(provider *p, uint32_t cmd, gaddr data, int32_t *result);
void ot_endpoint_tap(provider *p, bool down, uint32_t prim, const struct sockaddr_in *sa, uint32_t word,
                     const uint8_t *data, int32_t dlen);
enum {
    TPI_BIND_REQ = 101, TPI_CONN_REQ = 102, TPI_CONN_RES = 103, TPI_DATA_REQ = 104, TPI_DISCON_REQ = 105,
    TPI_EXDATA_REQ = 106, TPI_ORDREL_REQ = 109, TPI_UNBIND_REQ = 110, TPI_UNITDATA_REQ = 111, TPI_BIND_ACK = 122,
    TPI_CONN_CON = 123, TPI_CONN_IND = 124, TPI_DATA_IND = 125, TPI_DISCON_IND = 126, TPI_EXDATA_IND = 128,
    TPI_OK_ACK = 130, TPI_ORDREL_IND = 132, TPI_UNITDATA_IND = 133,
};
/* ot_streams.c's side of a chain: the head taking a message, Open
 * Transport's driver taking one from above and answering an ioctl
 * (room -1: transparent, buf the program's argument), and the head's
 * flushes and events (1 hangup, 2 error, 3 signal, 4 read options). */
void ots_deliver(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band, bool hipri);
void ots_driver_take(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                     bool hipri);
int32_t ots_driver_ioctl(int s, uint32_t cmd, gaddr buf, int32_t room, int32_t *len);
void ots_head_flush(int s, int how, int band);
void ots_head_event(int s, int what, int32_t arg);

/* ot_mib.c: TCP/IP's MIB-II counters, kept for the run's traffic, and
 * the report a T_OPTMGMT_REQ for them gets.  A connection's numbering and
 * addresses (host order), for its counts and the frames mirrored. */
typedef struct {
    uint32_t iss, irs, snd, rcv, laddr, raddr;
    uint16_t lport, rport;
    bool estab;
} ot_mib_conn;
enum {
    MIB_TCP_CONNECT, MIB_TCP_CONNECTED, MIB_TCP_FAILED, MIB_TCP_INCOMING, MIB_TCP_ACCEPTED, MIB_TCP_SEND,
    MIB_TCP_RECV, MIB_TCP_CLOSE_OUT, MIB_TCP_CLOSE_IN, MIB_TCP_RESET_OUT, MIB_TCP_RESET_IN,
};
void ot_mib_reset(void);
void ot_mib_tcp(ot_mib_conn *q, int what, const struct sockaddr_in *local, const struct sockaddr_in *peer,
                const uint8_t *data, uint32_t n);
void ot_mib_udp(bool out, const struct sockaddr_in *local, const struct sockaddr_in *peer, const uint8_t *data,
                uint32_t n);
void ot_mib_icmp(bool out, uint32_t peer, const uint8_t *msg, uint32_t n);
void ot_mib_raw(bool out, uint8_t proto, uint32_t peer, const uint8_t *data, uint32_t n);
void ot_mib_link_ip(bool out, const uint8_t *ip, int n);
void ot_mib_forwarded(void);
void ot_mib_tap(provider *p, bool down, uint32_t prim, const struct sockaddr_in *sa, uint32_t word,
                const uint8_t *data, int32_t dlen);
void ot_mib_accepted(provider *w, const struct sockaddr_in *peer);
void ot_mib_forget(provider *p);
typedef void (*ot_mib_emit)(void *ctx, uint32_t level, uint32_t name, const uint8_t *data, uint32_t len);
void ot_mib_report(bool ip, bool tcp, bool udp, uint32_t room, ot_mib_emit emit, void *ctx);
bool ot_mib_level(uint32_t level);
/* opentransport.c: a raw IP endpoint's protocol ("rawip"), -1 for others. */
int ot_raw_proto(const provider *p);
/* ot_link.c: the host's address as this run's IP has it, and a datagram
 * of the run's TCP/IP (on host sockets) through the modules below IP as a
 * frame would go, then dropped (out: sent, else received). */
uint32_t ot_link_my_ip(void);
void ot_link_mirror(bool out, const uint8_t *ip, int n);
/* ot_egress.c: datagrams the run's IP sends to the host's side, carried
 * by host sockets (out), and what comes back, as datagrams handed to
 * ot_link_from_host the way given: up TCP/IP's link stream (its modules
 * see it), into IP's forwarding, or as an answer of the run's own IP. */
enum { OT_EGRESS_UP, OT_EGRESS_FWD, OT_EGRESS_LOCAL };
void ot_egress_out(const uint8_t *ip, int n, int how, uint32_t to);
void ot_egress_poll(void);
void ot_egress_reset(void);
void ot_link_from_host(const uint8_t *ip, int n, int how);
/* ot_link.c: the station address of a link port on the segment. */
const uint8_t *ot_link_station(int port);

/* ot_config.c: configurations, configurators, control streams. */
extern const ppc_export otf_exports[];
extern const unsigned otf_export_count;
gaddr ot_config_new(const char *path);
void ot_config_reset(void);

/* ot_netsetup.c: the Network Setup library (CfgOpenTpt), the
 * configuration database.  The modules TCP/IP's active configuration
 * pushes below IP ('blip', 'crpt'); a commit that changed it tells the
 * link layer (ot_link.c).  ot_netsetup_started: Open Transport initialized
 * by a program (OT 1's TCP/IP Preferences file made if missing). */
extern const ppc_export otn_exports[];
extern const unsigned otn_export_count;
int ot_netsetup_below_ip(char (*names)[32], int max);
void ot_netsetup_reset(void);
void ot_netsetup_changed(void);
void ot_netsetup_started(void);

/* ot_link.c: the Ethernet ports' DLPI drivers on a simulated segment
 * shared by this host's Blue Box runs, Ethernet endpoints, and TCP/IP's
 * link stream below IP.  A raw stream on a link device is known by its
 * provider index. */
bool ot_link_device(const char *name);
void ot_link_open(int s, const char *driver);
void ot_link_close(int s);
void ot_link_put(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen);
int32_t ot_link_ioctl(int s, uint32_t cmd, gaddr buf, int32_t room, int32_t *len);
bool ot_link_head_take(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen);
void ot_link_poll(void);
void ot_link_reset(void);
void ot_link_close_socket(void);
gaddr ot_link_port_by_dev(uint32_t dev);
bool ot_link_endpoint_config(const char *config);
int32_t ot_link_ep_open(provider *p, const char *config);
void ot_link_info(gaddr info);
void ot_link_call(ppc_cpu *c, provider *p, const char *fn);
bool ot_link_option(provider *p, uint32_t name, const uint8_t *v, uint32_t len);
/* ot_streams.c's side: a message up a raw stream (through its modules)
 * or down it from the head, a stream opened on a device for Open
 * Transport itself, and a module pushed on it. */
void ots_up(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, bool hipri);
int32_t ots_send_down(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen);
int ots_open_link(const char *driver);
int32_t ots_push(int s, const char *name);
/* ot_ports.c: a port's kernel record (TPortRecord) in guest memory,
 * OTFindPortByDev's. */
gaddr ot_port_record_named(const char *name);

/* ot_ipif.c: IP's interfaces, routes and ARP entries as this run has
 * them (the host's, with what programs set over them, and the program's
 * own: "ipm" pushed on a link stream), and Mentat's socket ioctls ('j')
 * on them. */
enum {
    OT_IFF_UP = 0x1, OT_IFF_BROADCAST = 0x2, OT_IFF_DEBUG = 0x4, OT_IFF_LOOPBACK = 0x8, OT_IFF_POINTOPOINT = 0x10,
    OT_IFF_NOTRAILERS = 0x20, OT_IFF_RUNNING = 0x40, OT_IFF_NOARP = 0x80, OT_IFF_PROMISC = 0x100,
    OT_IFF_ALLMULTI = 0x200, OT_IFF_INTELLIGENT = 0x400, OT_IFF_MULTICAST = 0x800, OT_IFF_MULTI_BCAST = 0x1000,
    OT_IFF_UNNUMBERED = 0x2000, OT_IFF_PRIVATE = 0x8000,
};
enum { OT_MAX_IPIFS = 32 }; /* lo0, the host's 16 at most, the programs' own */
typedef struct {
    char name[36];
    uint32_t addr, mask, bcast, dst, flags, mtu, metric, gateway;
    uint32_t muxid[2];
    uint8_t mac[6];
    int port;       /* its link port (ot_link.c), -1 for lo0 */
    int stream;     /* the link stream ipm is on, -1 for the host's */
    uint32_t index;
    bool host;      /* one of the host's adapters */
    bool changed;   /* a program set something on it */
} ot_ipif;
typedef struct {
    uint32_t dst, mask, src, gw, mtu;
    const char *type; /* Mentat's IRE type */
    char ifname[36];
} ot_iproute;
typedef struct {
    char ifname[36];
    uint32_t addr, flags; /* ATF_* */
    uint8_t mac[6];
} ot_iparp;
void ot_ipif_reset(void);
int ot_ipif_list(ot_ipif *out, int max);
int ot_ipif_routes(ot_iproute *out, int max);
int ot_ipif_arp(ot_iparp *out, int max);
bool ot_ipif_sioc(uint32_t cmd);
int32_t ot_ipif_ioctl(uint32_t cmd, gaddr buf, int32_t room, int32_t *len);
void ot_ipif_plumb(int stream, int port, const char *device, uint32_t mtu, const uint8_t mac[6]);
void ot_ipif_unplumb(int stream);
bool ot_ipif_answers(int port, uint32_t addr, bool arp, uint8_t mac[6]);
bool ot_ipif_port_changed(int port);
/* Forwarding (ot_link.c's): the interface on a port a datagram belongs
 * to (its stream, -1 the host's side), the route to an address, and the
 * ARP entries the run learns and looks up. */
int ot_ipif_taker(int port, uint32_t src, uint32_t dst);
bool ot_ipif_route(uint32_t dst, int *port, int *stream, uint32_t *src, uint32_t *hop);
void ot_ipif_arp_learn(uint32_t addr, const uint8_t mac[6]);
bool ot_ipif_arp_lookup(uint32_t addr, uint8_t mac[6]);
/* ot_link.c: ip's module (ipm) or arp's (arpm) pushed on a link stream or
 * popped from it. */
void ot_link_ip_module(int s, bool arp, bool pushed);

/* ot_inet.c: one of the DHCP lease's options on a host interface (tag,
 * its value and length), false if it has none. */
bool ot_dhcp_option(const char *ifname, uint8_t tag, uint8_t *val, int *len);

#endif
