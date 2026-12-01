/*
 * Open Transport's client calls for native programs (docs/SDK.md), on Blue
 * Box's Open Transport (TCP and UDP over the host's sockets, DNS through
 * the host's resolver).  Included by BlueBoxSDK.h.
 *
 * As in the classic interfaces, except:
 *  - Providers, endpoints and configurations are opaque references.
 *  - The records (TBind, TCall, InetAddress, InetHostInfo ...) are in host
 *    byte order with host pointers; a TNetbuf's buffer is copied for the
 *    call.  An address in a TNetbuf is converted field by field when it is
 *    an InetAddress or a DNSAddress (the address types Blue Box's TCP/IP
 *    takes); options and user data are bytes, copied as they are.
 *  - A notifier is an ordinary host function, called on the machine's
 *    thread while the program is in a Toolbox or Open Transport call (as a
 *    deferred task would be): from WaitNextEvent, from a blocking call's
 *    wait (kOTSyncIdleEvent), or as an asynchronous call completes.  Its
 *    contextPtr is the program's own pointer; the cookie of a completion
 *    is the program's record (the TBind, the InetHostInfo ...) filled in.
 *  - Options (OTOptionManagement's, a TCall's or a TUnitData's opt) are in
 *    host order too: each option's header (len, level, name, status) and,
 *    for an option whose value is longs (a boolean, a count, an address,
 *    a t_linger, a t_kpalive, a TIPAddMulticast), each long of its value;
 *    a value of bytes (IP_TTL, IP_OPTIONS) is as it comes.
 *  - The no-copy receive (OTRcv with nbytes kOTNetbufDataIsOTBufferStar and
 *    buf the address of an OTBuffer *; OTRcvUData with that as udata.maxlen
 *    and udata.buf likewise) gives a chain of OTBuffer host records, one
 *    block each with the bytes after the record, as one the program built
 *    is not: read it with OTReadBuffer and OTBufferDataSize, or walk
 *    fNext, fData and fLen, and give it back with OTReleaseBuffer.
 */
#ifndef BLUEBOXSDK_OT_H
#define BLUEBOXSDK_OT_H

typedef SInt32 OTResult;
typedef UInt32 OTEventCode;
typedef UInt32 OTFlags;
typedef UInt32 OTByteCount;
typedef UInt32 OTItemCount;
typedef UInt32 OTOpenFlags;
typedef UInt32 OTQLen;
typedef SInt32 OTSequence;
typedef SInt32 OTReason;
typedef SInt32 OTDataSize;
typedef UInt32 OTServiceType;
typedef UInt16 OTAddressType;
typedef UInt16 InetPort;
typedef UInt32 InetHost;
typedef char InetDomainName[256];
typedef UInt64 OTTimeStamp; /* microseconds */

typedef struct OpaqueProviderRef *ProviderRef;
typedef ProviderRef EndpointRef;
typedef ProviderRef MapperRef;
typedef ProviderRef InetSvcRef;
typedef struct OpaqueOTConfigurationRef *OTConfigurationRef;
typedef struct OpaqueOTClientContextPtr *OTClientContextPtr;

#define kOTInvalidRef ((ProviderRef)0)
#define kOTInvalidProviderRef ((ProviderRef)0)
#define kOTInvalidEndpointRef ((EndpointRef)0)
#define kOTInvalidConfigurationPtr ((OTConfigurationRef)0)
/* The TCP/IP stack's services (the classic headers' -3L). */
#define kDefaultInternetServicesPath ((OTConfigurationRef)(intptr_t)-3)
#define kTCPName "tcp"
#define kUDPName "udp"
#define kRawIPName "rawip"
#define kDNRName "dnr"

typedef void (*OTNotifyProcPtr)(void *contextPtr, OTEventCode code, OTResult result, void *cookie);
typedef OTNotifyProcPtr OTNotifyUPP;
/* Host functions themselves: nothing to make or dispose of. */
#define NewOTNotifyUPP(proc) ((OTNotifyUPP)(proc))
#define DisposeOTNotifyUPP(upp) ((void)(upp))

typedef struct TNetbuf {
    OTByteCount maxlen;
    OTByteCount len;
    UInt8 *buf;
} TNetbuf;

typedef struct TBind {
    TNetbuf addr;
    OTQLen qlen;
} TBind;

typedef struct TCall {
    TNetbuf addr;
    TNetbuf opt;
    TNetbuf udata;
    OTSequence sequence;
} TCall;

typedef struct TDiscon {
    TNetbuf udata;
    OTReason reason;
    OTSequence sequence;
} TDiscon;

typedef struct TUnitData {
    TNetbuf addr;
    TNetbuf opt;
    TNetbuf udata;
} TUnitData;

/* OTRcvUDErr's: a datagram that could not be sent, its address and
 * options, and why. */
typedef struct TUDErr {
    TNetbuf addr;
    TNetbuf opt;
    SInt32 error;
} TUDErr;

/* The transaction records (AppleTalk's ATP and ADSP), for OTAlloc. */
typedef struct TRequest {
    TNetbuf data;
    TNetbuf opt;
    OTSequence sequence;
} TRequest;
typedef struct TReply {
    TNetbuf data;
    TNetbuf opt;
    OTSequence sequence;
} TReply;
typedef struct TUnitRequest {
    TNetbuf addr;
    TNetbuf opt;
    TNetbuf udata;
    OTSequence sequence;
} TUnitRequest;
typedef struct TUnitReply {
    TNetbuf opt;
    TNetbuf udata;
    OTSequence sequence;
} TUnitReply;

typedef struct TEndpointInfo {
    OTDataSize addr;
    OTDataSize options;
    OTDataSize tsdu;
    OTDataSize etsdu;
    OTDataSize connect;
    OTDataSize discon;
    OTServiceType servtype;
    UInt32 flags;
} TEndpointInfo;

/* OTSnd's data as a chain (nbytes kNetbufDataIsOTData). */
typedef struct OTData {
    void *fNext;
    void *fData;
    OTByteCount fLen;
} OTData;

enum { AF_INET_OT = 2, AF_DNS = 42 };
#ifndef AF_INET
enum { AF_INET = 2 };
#endif
enum { kOTAnyInetAddress = 0 };

typedef struct InetAddress {
    OTAddressType fAddressType; /* AF_INET */
    InetPort fPort;
    InetHost fHost;
    UInt8 fUnused[8];
} InetAddress;

typedef struct DNSAddress {
    OTAddressType fAddressType; /* AF_DNS */
    InetDomainName fName;       /* "host" or "host:port" */
} DNSAddress;

enum { kMaxHostAddrs = 10, kMaxSysStringLen = 32 };
typedef struct InetHostInfo {
    InetDomainName name;
    InetHost addrs[kMaxHostAddrs];
} InetHostInfo;

typedef struct InetSysInfo {
    char cpuType[kMaxSysStringLen];
    char osType[kMaxSysStringLen];
} InetSysInfo;

typedef struct InetMailExchange {
    UInt16 preference;
    InetDomainName exchange;
} InetMailExchange;

/* Errors */
enum {
    kOTNoError = 0, kOTOutOfMemoryErr = -3211, kOTNotFoundErr = -3201, kOTDuplicateFoundErr = -3216,
    kOTBadAddressErr = -3150, kOTBadOptionErr = -3151, kOTAccessErr = -3152, kOTBadReferenceErr = -3153,
    kOTNoAddressErr = -3154, kOTOutStateErr = -3155, kOTBadSequenceErr = -3156, kOTSysErrorErr = -3157,
    kOTLookErr = -3158, kOTBadDataErr = -3159, kOTBufferOverflowErr = -3160, kOTFlowErr = -3161,
    kOTNoDataErr = -3162, kOTNoDisconnectErr = -3163, kOTNoUDErrErr = -3164, kOTBadFlagErr = -3165,
    kOTNoReleaseErr = -3166, kOTNotSupportedErr = -3167, kOTStateChangeErr = -3168,
    kOTNoStructureTypeErr = -3169, kOTBadNameErr = -3170, kOTBadQLenErr = -3171, kOTAddressBusyErr = -3172,
    kOTIndOutErr = -3173, kOTProviderMismatchErr = -3174, kOTResQLenErr = -3175, kOTResAddressErr = -3176,
    kOTQFullErr = -3177, kOTProtocolErr = -3178, kOTBadSyncErr = -3179, kOTCanceledErr = -3180,
    kENETUNREACHErr = -3249, kECONNRESETErr = -3253, kETIMEDOUTErr = -3259, kECONNREFUSEDErr = -3260,
    kEHOSTDOWNErr = -3263, kEHOSTUNREACHErr = -3264,
};

/* OTLook's events */
enum {
    T_LISTEN = 0x0001, T_CONNECT = 0x0002, T_DATA = 0x0004, T_EXDATA = 0x0008, T_DISCONNECT = 0x0010,
    T_ERROR = 0x0020, T_UDERR = 0x0040, T_ORDREL = 0x0080, T_GODATA = 0x0100, T_GOEXDATA = 0x0200,
    T_REQUEST = 0x0400, T_REPLY = 0x0800, T_PASSCON = 0x1000, T_RESET = 0x2000,
};
/* Completions and other events a notifier hears */
enum {
    T_BINDCOMPLETE = 0x20000001, T_UNBINDCOMPLETE = 0x20000002, T_ACCEPTCOMPLETE = 0x20000003,
    T_REPLYCOMPLETE = 0x20000004, T_DISCONNECTCOMPLETE = 0x20000005, T_OPTMGMTCOMPLETE = 0x20000006,
    T_OPENCOMPLETE = 0x20000007, T_GETPROTADDRCOMPLETE = 0x20000008, T_RESOLVEADDRCOMPLETE = 0x20000009,
    kOTSyncIdleEvent = 0x20000011,
    T_DNRSTRINGTOADDRCOMPLETE = 0x10000001, T_DNRADDRTONAMECOMPLETE = 0x10000002,
    T_DNRSYSINFOCOMPLETE = 0x10000003, T_DNRMAILEXCHANGECOMPLETE = 0x10000004,
    T_DNRQUERYCOMPLETE = 0x10000005,
};
/* Endpoint states */
enum { T_UNINIT = 0, T_UNBND = 1, T_IDLE = 2, T_OUTCON = 3, T_INCON = 4, T_DATAXFER = 5, T_OUTREL = 6, T_INREL = 7 };
/* OTFlags */
enum { T_MORE = 0x0001, T_EXPEDITED = 0x0002, T_ACKNOWLEDGED = 0x0004, T_PARTIALDATA = 0x0008, T_TIMEDOUT = 0x0020 };
/* Service types */
enum { T_COTS = 1, T_COTS_ORD = 2, T_CLTS = 3, T_TRANS = 5, T_TRANS_ORD = 6, T_TRANS_CLTS = 7 };
enum { T_INFINITE = -1, T_INVALID = -2 };
enum { kNetbufDataIsOTData = 0xFFFFFFFEu };

/* ---- Options ---- */

typedef UInt32 OTXTILevel;
typedef UInt32 OTXTIName;

typedef struct TOptionHeader {
    UInt32 len; /* the header's 16 bytes and the value's */
    OTXTILevel level;
    OTXTIName name;
    UInt32 status;
} TOptionHeader;

typedef struct TOption {
    UInt32 len;
    OTXTILevel level;
    OTXTIName name;
    UInt32 status;
    UInt32 value[1];
} TOption;

typedef struct TOptMgmt {
    TNetbuf opt;
    OTFlags flags;
} TOptMgmt;

typedef struct t_kpalive {
    SInt32 kp_onoff;
    SInt32 kp_timeout; /* minutes */
} t_kpalive;

typedef struct t_linger {
    SInt32 l_onoff;
    SInt32 l_linger;
} t_linger;

typedef struct TIPAddMulticast {
    InetHost multicastGroupAddress;
    InetHost interfaceAddress;
} TIPAddMulticast;

enum {
    kOTOptionHeaderSize = 16, kOTBooleanOptionDataSize = 4, kOTBooleanOptionSize = 20, kOTOneByteOptionSize = 17,
    kOTTwoByteOptionSize = 18, kOTFourByteOptionSize = 20,
};
#define T_ALIGN(len) (((UInt32)(len) + 3u) & ~3u)
#define OPT_NEXTHDR(theBuffer, theBufLen, prevOption)                                                          \
    (((char *)(prevOption) + T_ALIGN((prevOption)->len) < (char *)(theBuffer) + (theBufLen))                 \
         ? (TOption *)((char *)(prevOption) + T_ALIGN((prevOption)->len))                                      \
         : (TOption *)NULL)

/* OTOptionManagement's flags, and an option's status */
enum { T_NEGOTIATE = 0x0004, T_CHECK = 0x0008, T_DEFAULT = 0x0010, T_CURRENT = 0x0080 };
enum { T_SUCCESS = 0x0020, T_FAILURE = 0x0040, T_PARTSUCCESS = 0x0100, T_READONLY = 0x0200, T_NOTSUPPORT = 0x0400 };
enum { T_YES = 1, T_NO = 0, T_UNUSED = -1, T_NULL = 0, T_ABSREQ = 0x8000 };
enum { T_UNSPEC = 0xFFFFFFFDu, T_ALLOPT = 0 };

/* Levels and names */
enum { XTI_GENERIC = 0xFFFF, INET_IP = 0x00, INET_TCP = 0x06, INET_UDP = 0x11 };
enum {
    XTI_DEBUG = 0x0001, XTI_LINGER = 0x0080, XTI_RCVBUF = 0x1002, XTI_RCVLOWAT = 0x1004, XTI_SNDBUF = 0x1001,
    XTI_SNDLOWAT = 0x1003, XTI_PROTOTYPE = 0x1005, OPT_CHECKSUM = 0x0600, OPT_RETRYCNT = 0x0601,
    OPT_INTERVAL = 0x0602, OPT_ENABLEEOM = 0x0603, OPT_SELFSEND = 0x0604, OPT_SERVERSTATUS = 0x0605,
    OPT_ALERTENABLE = 0x0606, OPT_KEEPALIVE = 0x0008,
};
enum {
    kIP_OPTIONS = 0x01, kIP_TOS = 0x02, kIP_TTL = 0x03, kIP_REUSEADDR = 0x04, kIP_DONTROUTE = 0x10,
    kIP_BROADCAST = 0x20, kIP_REUSEPORT = 0x0200, kIP_HDRINCL = 0x1002, kIP_RCVOPTS = 0x1005,
    kIP_RCVDSTADDR = 0x1007, kIP_MULTICAST_IF = 0x1010, kIP_MULTICAST_TTL = 0x1011, kIP_MULTICAST_LOOP = 0x1012,
    kIP_ADD_MEMBERSHIP = 0x1013, kIP_DROP_MEMBERSHIP = 0x1014, kIP_BROADCAST_IFNAME = 0x1015,
    kIP_RCVIFADDR = 0x1016,
};
enum {
    kTCP_NODELAY = 0x01, kTCP_MAXSEG = 0x02, kTCP_NOTIFY_THRESHOLD = 0x10, kTCP_ABORT_THRESHOLD = 0x11,
    kTCP_CONN_NOTIFY_THRESHOLD = 0x12, kTCP_CONN_ABORT_THRESHOLD = 0x13, kTCP_OOBINLINE = 0x14,
    kTCP_URGENT_PTR_TYPE = 0x15, kTCP_KEEPALIVE = 0x0008,
};
enum { kUDP_CHECKSUM = 0x0600, kUDP_RX_ICMP = 0x02 };
/* The plain names, as Apple's headers have them, unless the host's socket
 * headers (whose values differ) came first: the k names always work. */
#ifndef IP_OPTIONS
enum {
    IP_OPTIONS = kIP_OPTIONS, IP_TOS = kIP_TOS, IP_TTL = kIP_TTL, IP_REUSEADDR = kIP_REUSEADDR,
    IP_DONTROUTE = kIP_DONTROUTE, IP_BROADCAST = kIP_BROADCAST, IP_REUSEPORT = kIP_REUSEPORT,
    IP_HDRINCL = kIP_HDRINCL, IP_RCVOPTS = kIP_RCVOPTS, IP_RCVDSTADDR = kIP_RCVDSTADDR,
    IP_MULTICAST_IF = kIP_MULTICAST_IF, IP_MULTICAST_TTL = kIP_MULTICAST_TTL,
    IP_MULTICAST_LOOP = kIP_MULTICAST_LOOP, IP_ADD_MEMBERSHIP = kIP_ADD_MEMBERSHIP,
    IP_DROP_MEMBERSHIP = kIP_DROP_MEMBERSHIP, IP_BROADCAST_IFNAME = kIP_BROADCAST_IFNAME,
    IP_RCVIFADDR = kIP_RCVIFADDR,
};
#endif
#ifndef TCP_NODELAY
enum {
    TCP_NODELAY = kTCP_NODELAY, TCP_MAXSEG = kTCP_MAXSEG, TCP_NOTIFY_THRESHOLD = kTCP_NOTIFY_THRESHOLD,
    TCP_ABORT_THRESHOLD = kTCP_ABORT_THRESHOLD, TCP_CONN_NOTIFY_THRESHOLD = kTCP_CONN_NOTIFY_THRESHOLD,
    TCP_CONN_ABORT_THRESHOLD = kTCP_CONN_ABORT_THRESHOLD, TCP_OOBINLINE = kTCP_OOBINLINE,
    TCP_URGENT_PTR_TYPE = kTCP_URGENT_PTR_TYPE, TCP_KEEPALIVE = kTCP_KEEPALIVE,
};
#endif
enum { UDP_CHECKSUM = kUDP_CHECKSUM, UDP_RX_ICMP = kUDP_RX_ICMP };

/* Reads, checks or negotiates options (req->flags says which); ret's
 * buffer gets them with their status.  On an asynchronous endpoint the
 * notifier hears T_OPTMGMTCOMPLETE, its cookie ret, filled in then. */
OSStatus OTOptionManagement(EndpointRef ref, TOptMgmt *req, TOptMgmt *ret);
/* The option after *prevOptPtr (the first when it is NULL) in a host
 * buffer of options: kOTNoDataErr at the end, kOTBadOptionErr when the
 * buffer is malformed. */
OSStatus OTNextOption(UInt8 *buffer, UInt32 buflen, TOption **prevOptPtr);
TOption *OTFindOption(UInt8 *buffer, UInt32 buflen, OTXTILevel level, OTXTIName name);
/* Options from text ("NoDelay=1 RcvBuf=65536", for an endpoint of the
 * name given: "tcp", "udp" ...) into buf (its len set); *strPtr is moved
 * on to where the text stopped.  And an option as such text: *opt is
 * moved on to the next (NULL at bufEnd). */
OSStatus OTCreateOptions(const char *endPtName, char **strPtr, TNetbuf *buf);
OSStatus OTCreateOptionString(const char *endPtName, TOption **opt, void *bufEnd, char *str, OTByteCount stringSize);

/* ---- OTAlloc ---- */

/* The records OTAlloc makes, and the buffers it gives them. */
typedef UInt32 OTStructType;
typedef UInt32 OTFieldsType;
enum {
    T_BIND = 1, T_OPTMGMT = 2, T_CALL = 3, T_DIS = 4, T_UNITDATA = 5, T_UDERROR = 6, T_INFO = 7,
    T_REPLYDATA = 8, T_REQUESTDATA = 9, T_UNITREQUEST = 10, T_UNITREPLY = 11,
};
enum { T_ADDR = 0x01, T_OPT = 0x02, T_UDATA = 0x04, T_ALL = 0xFFFF };
/* A host record of structType (TBind, TOptMgmt, TCall, TDiscon, TUnitData,
 * TUDErr, TEndpointInfo, TReply, TRequest, TUnitRequest, TUnitReply),
 * zeroed, its TNetbufs that fields names given host buffers of the sizes
 * the endpoint's TEndpointInfo says (an address's, the options', a
 * datagram's or, for a stream or no limit, 4 KB; 64 KB at most), maxlen
 * set.  NULL and *err set (kOTNoStructureTypeErr, kOTOutOfMemoryErr) when
 * it cannot.  OTFree gives it and its buffers back. */
void *OTAlloc(EndpointRef ref, OTStructType structType, OTFieldsType fields, OSStatus *err);
void *OTAllocInContext(EndpointRef ref, OTStructType structType, UInt32 fields, OSStatus *err,
                       OTClientContextPtr clientContext);
OTResult OTFree(void *ptr, OTStructType structType);

/* ---- Starting ---- */

OSStatus InitOpenTransport(void);
OSStatus InitOpenTransportInContext(UInt32 flags, OTClientContextPtr *outClientContext);
void CloseOpenTransport(void);
void CloseOpenTransportInContext(OTClientContextPtr clientContext);

/* ---- Configurations ---- */

OTConfigurationRef OTCreateConfiguration(const char *path);
OTConfigurationRef OTCloneConfiguration(OTConfigurationRef cfig);
void OTDestroyConfiguration(OTConfigurationRef cfig);

/* ---- Providers ---- */

EndpointRef OTOpenEndpoint(OTConfigurationRef config, OTOpenFlags oflag, TEndpointInfo *info, OSStatus *err);
EndpointRef OTOpenEndpointInContext(OTConfigurationRef config, OTOpenFlags oflag, TEndpointInfo *info, OSStatus *err,
                                    OTClientContextPtr clientContext);
/* The endpoint comes to the notifier with T_OPENCOMPLETE (its cookie the
 * EndpointRef); info is filled then. */
OSStatus OTAsyncOpenEndpoint(OTConfigurationRef config, OTOpenFlags oflag, TEndpointInfo *info, OTNotifyUPP proc,
                             void *contextPtr);
OSStatus OTAsyncOpenEndpointInContext(OTConfigurationRef config, OTOpenFlags oflag, TEndpointInfo *info,
                                      OTNotifyUPP proc, void *contextPtr, OTClientContextPtr clientContext);
InetSvcRef OTOpenInternetServices(OTConfigurationRef config, OTOpenFlags oflag, OSStatus *err);
InetSvcRef OTOpenInternetServicesInContext(OTConfigurationRef config, OTOpenFlags oflag, OSStatus *err,
                                           OTClientContextPtr clientContext);
OSStatus OTAsyncOpenInternetServices(OTConfigurationRef config, OTOpenFlags oflag, OTNotifyUPP proc, void *contextPtr);
OSStatus OTAsyncOpenInternetServicesInContext(OTConfigurationRef config, OTOpenFlags oflag, OTNotifyUPP proc,
                                              void *contextPtr, OTClientContextPtr clientContext);
OSStatus OTCloseProvider(ProviderRef ref);

OSStatus OTSetSynchronous(ProviderRef ref);
OSStatus OTSetAsynchronous(ProviderRef ref);
OSStatus OTSetBlocking(ProviderRef ref);
OSStatus OTSetNonBlocking(ProviderRef ref);
Boolean OTIsSynchronous(ProviderRef ref);
Boolean OTIsBlocking(ProviderRef ref);
OSStatus OTInstallNotifier(ProviderRef ref, OTNotifyUPP proc, void *contextPtr);
void OTRemoveNotifier(ProviderRef ref);
OSStatus OTCancelSynchronousCalls(ProviderRef ref, OSStatus err);
/* A notifier's calls: whether it may make a synchronous call (not from a
 * notifier), and the critical section a notifier keeps (nothing here: one
 * thread runs). */
Boolean OTCanMakeSyncCall(void);
Boolean OTEnterNotifier(ProviderRef ref);
void OTLeaveNotifier(ProviderRef ref);
/* Time for Open Transport to deliver events: what an event loop's
 * WaitNextEvent also does. */
void OTIdle(void);

/* ---- Endpoints ---- */

OSStatus OTGetEndpointInfo(EndpointRef ref, TEndpointInfo *info);
OTResult OTGetEndpointState(EndpointRef ref);
OTResult OTLook(EndpointRef ref);
OSStatus OTCountDataBytes(EndpointRef ref, OTByteCount *countPtr);
OSStatus OTGetProtAddress(EndpointRef ref, TBind *boundAddr, TBind *peerAddr);
OSStatus OTBind(EndpointRef ref, TBind *reqAddr, TBind *retAddr);
OSStatus OTUnbind(EndpointRef ref);
OSStatus OTConnect(EndpointRef ref, TCall *sndCall, TCall *rcvCall);
OSStatus OTRcvConnect(EndpointRef ref, TCall *call);
OSStatus OTListen(EndpointRef ref, TCall *call);
OSStatus OTAccept(EndpointRef listener, EndpointRef worker, TCall *call);
OSStatus OTSndDisconnect(EndpointRef ref, TCall *call);
OSStatus OTSndOrderlyDisconnect(EndpointRef ref);
OSStatus OTRcvDisconnect(EndpointRef ref, TDiscon *discon);
OSStatus OTRcvOrderlyDisconnect(EndpointRef ref);
/* Bytes sent or received, or an error (negative). */
OTResult OTSnd(EndpointRef ref, void *buf, OTByteCount nbytes, OTFlags flags);
OTResult OTRcv(EndpointRef ref, void *buf, OTByteCount nbytes, OTFlags *flags);
OSStatus OTSndUData(EndpointRef ref, TUnitData *udata);
OSStatus OTRcvUData(EndpointRef ref, TUnitData *udata, OTFlags *flags);
/* ---- The no-copy receive's buffers ---- */

#define kOTNetbufDataIsOTBufferStar ((OTByteCount)0xFFFFFFFD)
typedef struct OTBuffer OTBuffer;
struct OTBuffer {
    void *fLink;            /* the Toolbox's: not for the program */
    void *fLink2;
    OTBuffer *fNext;
    UInt8 *fData;
    OTByteCount fLen;
    void *fSave;
    UInt8 fBand;
    UInt8 fType;            /* M_DATA, or M_PROTO and M_PCPROTO for a control part */
    UInt8 fPad1;
    UInt8 fPad2;
};
/* Where a read has got to in a chain: fBuffer is the buffer being read
 * (NULL when all is read), fOffset the bytes of it already used. */
typedef struct OTBufferInfo {
    OTBuffer *fBuffer;
    OTByteCount fOffset;
    UInt8 fPad;
} OTBufferInfo;
enum { M_DATA = 0, M_PROTO = 1, M_PCPROTO = 2 };

/* Gives a chain back (the chain's blocks are freed; a record the program
 * made itself is left alone). */
void OTReleaseBuffer(OTBuffer *buffer);
/* The bytes in a chain. */
OTByteCount OTBufferDataSize(OTBuffer *buffer);
void OTInitBufferInfo(OTBufferInfo *info, OTBuffer *buffer);
/* Copies up to *len bytes on from where info has got to into dest, sets
 * *len to the bytes copied and moves info on; true when all of the chain
 * has been read. */
Boolean OTReadBuffer(OTBufferInfo *info, void *dest, OTByteCount *len);

/* A datagram error (T_UDERR): Blue Box's UDP sends what the host's sends,
 * so there is none to take (kOTNoUDErrErr). */
OSStatus OTRcvUDErr(EndpointRef ref, TUDErr *uderr);

OSStatus OTAckSends(EndpointRef ref);
OSStatus OTDontAckSends(EndpointRef ref);
Boolean OTIsAckingSends(EndpointRef ref);

/* ---- TCP/IP ---- */

void OTInitInetAddress(InetAddress *addr, InetPort port, InetHost host);
/* The address's length (for a TNetbuf's len). */
OTByteCount OTInitDNSAddress(DNSAddress *addr, char *str);
OSStatus OTInetStringToHost(const char *str, InetHost *host);
void OTInetHostToString(InetHost host, char *str);
OSStatus OTInetStringToAddress(InetSvcRef ref, char *name, InetHostInfo *hinfo);
OSStatus OTInetAddressToName(InetSvcRef ref, InetHost addr, InetDomainName name);
OSStatus OTInetSysInfo(InetSvcRef ref, char *name, InetSysInfo *sysinfo);
OSStatus OTInetMailExchange(InetSvcRef ref, char *name, UInt16 *num, InetMailExchange *mx);

/* ---- Utilities (host memory and the host's clock) ---- */

void *OTAllocMem(OTByteCount size);
void OTFreeMem(void *mem);
void OTMemcpy(void *dest, const void *src, OTByteCount nBytes);
void OTMemmove(void *dest, const void *src, OTByteCount nBytes);
void OTMemzero(void *dest, OTByteCount nBytes);
void OTMemset(void *dest, UInt8 toSet, OTByteCount nBytes);
Boolean OTMemcmp(const void *mem1, const void *mem2, OTByteCount nBytes);
OTByteCount OTStrLength(const char *str);
void OTStrCopy(char *dest, const char *src);
void OTStrCat(char *dest, const char *src);
Boolean OTStrEqual(const char *s1, const char *s2);
void OTGetTimeStamp(OTTimeStamp *currentTime);
UInt32 OTElapsedMilliseconds(OTTimeStamp *startTime);
UInt32 OTElapsedMicroseconds(OTTimeStamp *startTime);
UInt32 OTTimeStampInMilliseconds(OTTimeStamp *delta);
UInt32 OTTimeStampInMicroseconds(OTTimeStamp *delta);
/* *result = *startTime - *endEnd (the later stamp first); result back. */
OTTimeStamp *OTSubtractTimeStamps(OTTimeStamp *result, OTTimeStamp *startTime, OTTimeStamp *endEnd);
UInt32 OTGetClockTimeInSecs(void);

#endif
