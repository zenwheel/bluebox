/*
 * The native SDK's tests of its second slice (sdk_tests.h): the File
 * Manager (FSSpec calls, the high-level glue, parameter blocks), Standard
 * File answered without a panel, and Open Transport against a small web
 * server of the test's own on 127.0.0.1 (a thread here).
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "BlueBoxSDK.h"
#include "machine.h"
#include "sdk_tests.h"

static char why[512];

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            snprintf(why, sizeof why, "%s:%d: %s", __FILE__, __LINE__, #cond);                               \
            BBDetachFromMachine();                                                                           \
            return why;                                                                                      \
        }                                                                                                    \
    } while (0)

static void pstr(Str255 out, const char *s) { CopyCStringToPascal(s, out); }

/* ---- Standard File, answered with a host path ---- */

static char answer[1024];

static bool answer_file(const machine_file_request *rq, char *path, size_t pathsize, void *ctx)
{
    (void)rq;
    (void)ctx;
    snprintf(path, pathsize, "%s", answer);
    return true;
}

static void put_file(const char *dir, const char *name, StandardFileReply *reply)
{
    snprintf(answer, sizeof answer, "%s/%s", dir, name);
    machine_set_file_handler(answer_file, NULL);
    Str255 prompt, def;
    pstr(prompt, "Save as:");
    pstr(def, "Untitled");
    memset(reply, 0, sizeof *reply);
    StandardPutFile(prompt, def, reply);
    machine_set_file_handler(NULL, NULL);
}

/* A file filter that hides nothing (only its presence is tested). */
static Boolean filter(CInfoPBPtr pb) { return pb == NULL; }

static int completions;
static void completion(void *pb)
{
    if (pb)
        completions++;
}

const char *sdk_test_files(const char *dir)
{
    BBAttachToMachine();
    StandardFileReply reply;
    put_file(dir, "native.dat", &reply);
    CHECK(reply.sfGood);
    CHECK(reply.sfFile.name[0] == 10 && !memcmp(reply.sfFile.name + 1, "native.dat", 10));

    /* Create, write more than the glue's 64 KB pieces, read it back. */
    CHECK(FSpCreate(&reply.sfFile, 'BBox', 'DATA', smSystemScript) == noErr);
    CHECK(FSpCreate(&reply.sfFile, 'BBox', 'DATA', smSystemScript) == dupFNErr);
    SInt16 ref = 0;
    CHECK(FSpOpenDF(&reply.sfFile, fsRdWrPerm, &ref) == noErr && ref != 0);
    enum { N = 200000 };
    static unsigned char out[N], in[N];
    for (int i = 0; i < N; i++)
        out[i] = (unsigned char)(i * 7 + i / 251);
    long count = N;
    CHECK(FSWrite(ref, &count, out) == noErr && count == N);
    long eof = 0, pos = 0;
    CHECK(GetEOF(ref, &eof) == noErr && eof == N);
    CHECK(GetFPos(ref, &pos) == noErr && pos == N);
    CHECK(SetFPos(ref, fsFromStart, 0) == noErr);
    count = N;
    CHECK(FSRead(ref, &count, in) == noErr && count == N);
    CHECK(!memcmp(in, out, N));
    count = 10;
    CHECK(FSRead(ref, &count, in) == eofErr && count == 0);
    CHECK(SetFPos(ref, fsFromStart, 1000) == noErr);
    count = 4;
    CHECK(FSRead(ref, &count, in) == noErr && count == 4 && !memcmp(in, out + 1000, 4));
    CHECK(SetEOF(ref, 5000) == noErr);
    CHECK(GetEOF(ref, &eof) == noErr && eof == 5000);
    SInt16 vol = 0;
    CHECK(GetVRefNum(ref, &vol) == noErr && vol == reply.sfFile.vRefNum);
    CHECK(FSClose(ref) == noErr);

    /* Its Finder information, and the catalog's record of it. */
    FInfo info;
    CHECK(FSpGetFInfo(&reply.sfFile, &info) == noErr);
    CHECK(info.fdType == 'DATA' && info.fdCreator == 'BBox');
    info.fdType = 'TEXT';
    CHECK(FSpSetFInfo(&reply.sfFile, &info) == noErr);
    CInfoPBRec pb;
    memset(&pb, 0, sizeof pb);
    Str255 name;
    memcpy(name, reply.sfFile.name, reply.sfFile.name[0] + 1u);
    pb.hFileInfo.ioNamePtr = name;
    pb.hFileInfo.ioVRefNum = reply.sfFile.vRefNum;
    pb.hFileInfo.ioDirID = reply.sfFile.parID;
    CHECK(PBGetCatInfoSync(&pb) == noErr);
    CHECK(!(pb.hFileInfo.ioFlAttrib & 0x10));
    CHECK(pb.hFileInfo.ioFlLgLen == 5000);
    CHECK(pb.hFileInfo.ioFlFndrInfo.fdType == 'TEXT');
    CHECK(pb.hFileInfo.ioFlParID == reply.sfFile.parID);
    /* The folder it is in, by index -1: a directory's record. */
    memset(&pb, 0, sizeof pb);
    Str255 folder = { 0 };
    pb.dirInfo.ioNamePtr = folder;
    pb.dirInfo.ioVRefNum = reply.sfFile.vRefNum;
    pb.dirInfo.ioFDirIndex = -1;
    pb.dirInfo.ioDrDirID = reply.sfFile.parID;
    CHECK(PBGetCatInfoSync(&pb) == noErr);
    CHECK(pb.dirInfo.ioFlAttrib & 0x10);
    CHECK(pb.dirInfo.ioDrDirID == reply.sfFile.parID);
    CHECK(folder[0] > 0);
    /* The same asynchronously: it completes, and its completion is called. */
    completions = 0;
    memset(&pb, 0, sizeof pb);
    pb.hFileInfo.ioNamePtr = name;
    pb.hFileInfo.ioVRefNum = reply.sfFile.vRefNum;
    pb.hFileInfo.ioDirID = reply.sfFile.parID;
    pb.hFileInfo.ioCompletion = completion;
    CHECK(PBGetCatInfoAsync(&pb) == noErr);
    CHECK(pb.hFileInfo.ioResult == noErr && pb.hFileInfo.ioFlLgLen == 5000);
    CHECK(completions == 1);

    /* The high-level calls by directory: HCreate, HOpen, HRename, HDelete. */
    Str255 other, renamed;
    pstr(other, "other.txt");
    pstr(renamed, "renamed.txt");
    CHECK(HCreate(reply.sfFile.vRefNum, reply.sfFile.parID, other, 'ttxt', 'TEXT') == noErr);
    CHECK(HGetFInfo(reply.sfFile.vRefNum, reply.sfFile.parID, other, &info) == noErr);
    CHECK(info.fdCreator == 'ttxt' && info.fdType == 'TEXT');
    CHECK(HOpen(reply.sfFile.vRefNum, reply.sfFile.parID, other, fsRdWrPerm, &ref) == noErr);
    count = 5;
    CHECK(FSWrite(ref, &count, "hello") == noErr && count == 5);
    CHECK(FSClose(ref) == noErr);
    CHECK(HRename(reply.sfFile.vRefNum, reply.sfFile.parID, other, renamed) == noErr);
    FSSpec spec;
    CHECK(FSMakeFSSpec(reply.sfFile.vRefNum, reply.sfFile.parID, renamed, &spec) == noErr);
    CHECK(spec.parID == reply.sfFile.parID && spec.name[0] == 11);
    CHECK(FSMakeFSSpec(reply.sfFile.vRefNum, reply.sfFile.parID, other, &spec) == fnfErr);
    long dirID = 0;
    Str255 sub;
    pstr(sub, "Sub");
    CHECK(DirCreate(reply.sfFile.vRefNum, reply.sfFile.parID, sub, &dirID) == noErr && dirID > 2);
    /* (Only the answered file's folder is the program's to change: the
     * subfolder is not, so nothing is moved into it.) */
    CHECK(HOpenDF(reply.sfFile.vRefNum, reply.sfFile.parID, renamed, fsRdPerm, &ref) == noErr);
    char five[6] = { 0 };
    count = 5;
    CHECK(FSRead(ref, &count, five) == noErr && !strcmp(five, "hello"));
    CHECK(FSClose(ref) == noErr);
    CHECK(HDelete(reply.sfFile.vRefNum, reply.sfFile.parID, renamed) == noErr);
    CHECK(HDelete(reply.sfFile.vRefNum, reply.sfFile.parID, sub) == noErr);
    CHECK(FSpDelete(&reply.sfFile) == noErr);
    CHECK(FSpDelete(&reply.sfFile) == fnfErr);

    /* FindFolder, and Standard File's open side with a filter and types. */
    SInt16 fvol = 0;
    SInt32 fdir = 0;
    CHECK(FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &fvol, &fdir) == noErr);
    CHECK(fdir > 2);
    snprintf(answer, sizeof answer, "%s/opened.txt", dir);
    FILE *f = fopen(answer, "w");
    CHECK(f != NULL);
    fputs("opened", f);
    fclose(f);
    machine_set_file_handler(answer_file, NULL);
    FileFilterUPP ff = NewFileFilterUPP(filter);
    const OSType types[1] = { 'TEXT' };
    memset(&reply, 0, sizeof reply);
    StandardGetFile(ff, 1, types, &reply);
    DisposeFileFilterUPP(ff);
    machine_set_file_handler(NULL, NULL);
    CHECK(reply.sfGood);
    CHECK(reply.sfFile.name[0] == 10 && !memcmp(reply.sfFile.name + 1, "opened.txt", 10));
    CHECK(FSpOpenDF(&reply.sfFile, fsRdPerm, &ref) == noErr);
    char six[7] = { 0 };
    count = 6;
    CHECK(FSRead(ref, &count, six) == noErr && !strcmp(six, "opened"));
    CHECK(FSClose(ref) == noErr);
    BBDetachFromMachine();
    return NULL;
}

/* ---- A web server on a thread: GET /data and /chunked ---- */

enum { BODY = 100000 };
static unsigned char body[BODY];
static int server_fd = -1;

static void send_all(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        ssize_t k = send(fd, c, n, 0);
        if (k <= 0)
            return;
        c += k;
        n -= (size_t)k;
    }
}

static void *serve(void *arg)
{
    (void)arg;
    for (;;) {
        int c = accept(server_fd, NULL, NULL);
        if (c < 0)
            return NULL;
        char req[2048];
        size_t n = 0;
        req[0] = 0;
        while (n < sizeof req - 1 && !strstr(req, "\r\n\r\n")) {
            ssize_t k = recv(c, req + n, sizeof req - 1 - n, 0);
            if (k <= 0)
                break;
            n += (size_t)k;
            req[n] = 0;
        }
        char head[256];
        if (!strncmp(req, "GET /chunked", 12)) {
            snprintf(head, sizeof head, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n");
            send_all(c, head, strlen(head));
            for (size_t at = 0, size = 3; at < BODY; at += size, size = size * 2 + 1) {
                size_t k = BODY - at < size ? BODY - at : size;
                char line[32];
                snprintf(line, sizeof line, "%zx\r\n", k);
                send_all(c, line, strlen(line));
                send_all(c, body + at, k);
                send_all(c, "\r\n", 2);
                size = k;
            }
            send_all(c, "0\r\n\r\n", 5);
        } else {
            snprintf(head, sizeof head, "HTTP/1.0 200 OK\r\nContent-Length: %d\r\n\r\n", BODY);
            send_all(c, head, strlen(head));
            send_all(c, body, BODY);
        }
        shutdown(c, SHUT_WR);
        close(c);
    }
}

static int start_server(void)
{
    if (server_fd >= 0) {
        struct sockaddr_in a;
        socklen_t len = sizeof a;
        getsockname(server_fd, (struct sockaddr *)&a, &len);
        return ntohs(a.sin_port);
    }
    for (int i = 0; i < BODY; i++)
        body[i] = (unsigned char)(i * 13 + (i >> 9));
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(server_fd, (struct sockaddr *)&a, sizeof a) || listen(server_fd, 8))
        return -1;
    socklen_t len = sizeof a;
    getsockname(server_fd, (struct sockaddr *)&a, &len);
    pthread_t t;
    pthread_create(&t, NULL, serve, NULL);
    pthread_detach(t);
    return ntohs(a.sin_port);
}

/* ---- Open Transport ---- */

static struct {
    int idle, data, ordrel, opened, looked_up;
    void *context, *cookie;
    OTResult result;
    ProviderRef ref;
} heard;

static void notifier(void *context, OTEventCode code, OTResult result, void *cookie)
{
    heard.context = context;
    switch (code) {
    case kOTSyncIdleEvent: heard.idle++; break;
    case T_DATA: heard.data++; break;
    case T_ORDREL: heard.ordrel++; break;
    case T_OPENCOMPLETE:
        heard.opened++;
        heard.ref = cookie;
        heard.result = result;
        break;
    case T_DNRSTRINGTOADDRCOMPLETE:
        heard.looked_up++;
        heard.cookie = cookie;
        heard.result = result;
        break;
    }
}

/* GET path from the server and the whole reply: its length, or < 0.
 * Non-blocking, the reading waits in OTIdle for the notifier's T_DATA. */
static long get(EndpointRef ep, int port, const char *path, unsigned char *buf, long max, Boolean nonblocking)
{
    InetAddress addr;
    OTInitInetAddress(&addr, (InetPort)port, 0x7F000001);
    TCall call;
    memset(&call, 0, sizeof call);
    call.addr.buf = (UInt8 *)&addr;
    call.addr.len = sizeof addr;
    if (OTConnect(ep, &call, NULL) != kOTNoError)
        return -1;
    char req[128];
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", path);
    if (OTSnd(ep, req, (OTByteCount)n, 0) != n)
        return -2;
    if (nonblocking)
        OTSetNonBlocking(ep);
    long got = 0;
    for (int idles = 0; idles < 100000;) {
        OTFlags flags;
        OTResult r = OTRcv(ep, buf + got, (OTByteCount)(max - got), &flags);
        if (r > 0) {
            got += r;
            continue;
        }
        if (r == kOTNoDataErr && nonblocking) {
            heard.data = 0;
            while (!heard.data && !heard.ordrel && idles++ < 100000)
                OTIdle();
            continue;
        }
        if (r == kOTLookErr && OTLook(ep) == T_ORDREL) {
            OTRcvOrderlyDisconnect(ep);
            break;
        }
        return -3;
    }
    return got;
}

const char *sdk_test_open_transport(void)
{
    int port = start_server();
    if (port < 0)
        return "the test's server did not start";
    BBAttachToMachine();
    memset(&heard, 0, sizeof heard);
    CHECK(InitOpenTransport() == noErr);

    /* Names: a dotted address through the resolver, and back. */
    OSStatus err = -1;
    InetSvcRef inet = OTOpenInternetServices(kDefaultInternetServicesPath, 0, &err);
    CHECK(inet != NULL && err == kOTNoError);
    InetHostInfo hinfo;
    memset(&hinfo, 0, sizeof hinfo);
    CHECK(OTInetStringToAddress(inet, "127.0.0.1", &hinfo) == kOTNoError);
    CHECK(hinfo.addrs[0] == 0x7F000001);
    char dotted[32];
    OTInetHostToString(hinfo.addrs[0], dotted);
    CHECK(!strcmp(dotted, "127.0.0.1"));
    InetHost host = 0;
    CHECK(OTInetStringToHost("10.1.2.3", &host) == kOTNoError && host == 0x0A010203);
    CHECK(OTCloseProvider(inet) == kOTNoError);

    /* A TCP endpoint, synchronous and blocking, with a notifier. */
    TEndpointInfo info;
    EndpointRef ep = OTOpenEndpoint(OTCreateConfiguration(kTCPName), 0, &info, &err);
    CHECK(ep != NULL && err == kOTNoError);
    CHECK(info.servtype == T_COTS_ORD && info.addr == 16);
    int marker;
    CHECK(OTInstallNotifier(ep, notifier, &marker) == kOTNoError);
    CHECK(OTSetBlocking(ep) == kOTNoError);
    CHECK(OTIsSynchronous(ep) && OTIsBlocking(ep));
    InetAddress any, bound;
    OTInitInetAddress(&any, 0, kOTAnyInetAddress);
    TBind req = { { sizeof any, sizeof any, (UInt8 *)&any }, 0 }, ret = { { sizeof bound, 0, (UInt8 *)&bound }, 0 };
    CHECK(OTBind(ep, &req, &ret) == kOTNoError);
    CHECK(ret.addr.len == sizeof bound && bound.fAddressType == AF_INET_OT);
    CHECK(OTGetEndpointState(ep) == T_IDLE);
    static unsigned char got[BODY + 4096];
    long n = get(ep, port, "/data", got, sizeof got, false);
    CHECK(n > BODY);
    CHECK(!memcmp(got, "HTTP/1.0 200", 12));
    CHECK(!memcmp(got + n - BODY, body, BODY));
    CHECK(OTCloseProvider(ep) == kOTNoError);

    /* A chunked reply read without blocking: the notifier hears T_DATA
     * (with the program's own context) as the program idles. */
    ep = OTOpenEndpoint(OTCreateConfiguration("tcp"), 0, NULL, &err);
    CHECK(ep != NULL);
    CHECK(OTInstallNotifier(ep, notifier, &marker) == kOTNoError);
    CHECK(OTSetBlocking(ep) == kOTNoError);
    CHECK(OTBind(ep, NULL, NULL) == kOTNoError);
    n = get(ep, port, "/chunked", got, sizeof got, true);
    CHECK(n > BODY && strstr((char *)got, "chunked"));
    CHECK(heard.context == &marker);
    CHECK(OTCloseProvider(ep) == kOTNoError);

    /* UDP: a datagram to itself, the addresses converted both ways. */
    EndpointRef udp = OTOpenEndpoint(OTCreateConfiguration(kUDPName), 0, NULL, &err);
    CHECK(udp != NULL && err == kOTNoError);
    CHECK(OTSetBlocking(udp) == kOTNoError);
    InetAddress here, mine, from;
    OTInitInetAddress(&here, 0, 0x7F000001);
    TBind ureq = { { sizeof here, sizeof here, (UInt8 *)&here }, 0 }, uret = { { sizeof mine, 0, (UInt8 *)&mine }, 0 };
    CHECK(OTBind(udp, &ureq, &uret) == kOTNoError);
    CHECK(mine.fHost == 0x7F000001 && mine.fPort != 0);
    TUnitData ud;
    memset(&ud, 0, sizeof ud);
    ud.addr.buf = (UInt8 *)&mine;
    ud.addr.len = sizeof mine;
    ud.udata.buf = (UInt8 *)"datagram";
    ud.udata.len = 8;
    CHECK(OTSndUData(udp, &ud) == kOTNoError);
    char dgram[32] = { 0 };
    memset(&ud, 0, sizeof ud);
    ud.addr.buf = (UInt8 *)&from;
    ud.addr.maxlen = sizeof from;
    ud.udata.buf = (UInt8 *)dgram;
    ud.udata.maxlen = sizeof dgram;
    OTFlags uflags = 0;
    CHECK(OTRcvUData(udp, &ud, &uflags) == kOTNoError);
    CHECK(ud.udata.len == 8 && !memcmp(dgram, "datagram", 8));
    CHECK(from.fAddressType == AF_INET_OT && from.fHost == 0x7F000001 && from.fPort == mine.fPort);
    CHECK(OTCloseProvider(udp) == kOTNoError);

    /* Asynchronous: the services open and a look-up completes through the
     * notifier, its cookie the program's own InetHostInfo, filled in. */
    int context2;
    memset(&heard, 0, sizeof heard);
    CHECK(OTAsyncOpenInternetServices(kDefaultInternetServicesPath, 0, notifier, &context2) == kOTNoError);
    for (int i = 0; i < 100 && !heard.opened; i++)
        OTIdle();
    CHECK(heard.opened == 1 && heard.ref != NULL && heard.context == &context2);
    inet = (InetSvcRef)heard.ref;
    InetHostInfo async_info;
    memset(&async_info, 0, sizeof async_info);
    CHECK(OTInetStringToAddress(inet, "127.0.0.1", &async_info) == kOTNoError);
    for (int i = 0; i < 100 && !heard.looked_up; i++)
        OTIdle();
    CHECK(heard.looked_up == 1 && heard.result == kOTNoError);
    CHECK(heard.cookie == &async_info);
    CHECK(async_info.addrs[0] == 0x7F000001);
    CHECK(OTCloseProvider(inet) == kOTNoError);
    BBDetachFromMachine();
    return NULL;
}

/* The no-copy receive: OTRcv's and OTRcvUData's chains of OTBuffer. */
const char *sdk_test_ot_nocopy(void)
{
    int port = start_server();
    if (port < 0)
        return "the test's server did not start";
    BBAttachToMachine();
    memset(&heard, 0, sizeof heard);
    CHECK(InitOpenTransport() == noErr);
    OSStatus err = -1;

    /* TCP: the reply as chains, read with OTReadBuffer into one buffer. */
    EndpointRef ep = OTOpenEndpoint(OTCreateConfiguration(kTCPName), 0, NULL, &err);
    CHECK(ep != NULL && err == kOTNoError);
    CHECK(OTSetBlocking(ep) == kOTNoError && OTBind(ep, NULL, NULL) == kOTNoError);
    InetAddress addr;
    OTInitInetAddress(&addr, (InetPort)port, 0x7F000001);
    TCall call;
    memset(&call, 0, sizeof call);
    call.addr.buf = (UInt8 *)&addr;
    call.addr.len = sizeof addr;
    CHECK(OTConnect(ep, &call, NULL) == kOTNoError);
    const char *req = "GET /data HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    CHECK(OTSnd(ep, (void *)req, (OTByteCount)strlen(req), 0) == (OTResult)strlen(req));
    static unsigned char got[BODY + 4096];
    long n = 0;
    int chains = 0;
    for (;;) {
        OTBuffer *chain = (OTBuffer *)(uintptr_t)1;
        OTFlags flags = 0;
        OTResult r = OTRcv(ep, &chain, kOTNetbufDataIsOTBufferStar, &flags);
        if (r == kOTLookErr) {
            CHECK(OTLook(ep) == T_ORDREL);
            CHECK(OTRcvOrderlyDisconnect(ep) == kOTNoError);
            break;
        }
        CHECK(r > 0 && chain != NULL);
        CHECK(OTBufferDataSize(chain) == (OTByteCount)r);
        CHECK(chain->fType == M_DATA && chain->fData == (UInt8 *)(chain + 1));
        OTBufferInfo info;
        OTInitBufferInfo(&info, chain);
        OTByteCount len = sizeof got - (OTByteCount)n;
        CHECK(OTReadBuffer(&info, got + n, &len) && len == (OTByteCount)r && info.fBuffer == NULL);
        n += (long)len;
        chains++;
        OTReleaseBuffer(chain);
    }
    CHECK(chains >= 1 && n > BODY && !memcmp(got, "HTTP/1.0 200", 12));
    CHECK(!memcmp(got + n - BODY, body, BODY));
    CHECK(OTCloseProvider(ep) == kOTNoError);

    /* OTReadBuffer by pieces across a chain of the program's own. */
    OTBuffer b2 = { 0 }, b1 = { 0 };
    UInt8 d1[3] = { 1, 2, 3 }, d2[4] = { 4, 5, 6, 7 };
    b1.fData = d1;
    b1.fLen = 3;
    b1.fNext = &b2;
    b2.fData = d2;
    b2.fLen = 4;
    CHECK(OTBufferDataSize(&b1) == 7);
    OTBufferInfo bi;
    OTInitBufferInfo(&bi, &b1);
    UInt8 piece[8];
    OTByteCount want = 2;
    CHECK(!OTReadBuffer(&bi, piece, &want) && want == 2 && piece[0] == 1 && piece[1] == 2);
    want = 4;
    CHECK(!OTReadBuffer(&bi, piece, &want) && want == 4 && piece[0] == 3 && piece[3] == 6);
    CHECK(bi.fBuffer == &b2 && bi.fOffset == 3);
    want = 8;
    CHECK(OTReadBuffer(&bi, piece, &want) && want == 1 && piece[0] == 7 && bi.fBuffer == NULL);
    OTReleaseBuffer(&b1); /* not ours: left alone */

    /* UDP: a datagram into a chain. */
    EndpointRef udp = OTOpenEndpoint(OTCreateConfiguration(kUDPName), 0, NULL, &err);
    CHECK(udp != NULL && OTSetBlocking(udp) == kOTNoError);
    InetAddress here, mine, from;
    OTInitInetAddress(&here, 0, 0x7F000001);
    TBind ureq = { { sizeof here, sizeof here, (UInt8 *)&here }, 0 }, uret = { { sizeof mine, 0, (UInt8 *)&mine }, 0 };
    CHECK(OTBind(udp, &ureq, &uret) == kOTNoError);
    TUnitData ud;
    memset(&ud, 0, sizeof ud);
    ud.addr.buf = (UInt8 *)&mine;
    ud.addr.len = sizeof mine;
    ud.udata.buf = (UInt8 *)"datagram";
    ud.udata.len = 8;
    CHECK(OTSndUData(udp, &ud) == kOTNoError);
    OTBuffer *dchain = NULL;
    memset(&ud, 0, sizeof ud);
    ud.addr.buf = (UInt8 *)&from;
    ud.addr.maxlen = sizeof from;
    ud.udata.maxlen = kOTNetbufDataIsOTBufferStar;
    ud.udata.buf = (UInt8 *)&dchain;
    OTFlags uflags = 0;
    CHECK(OTRcvUData(udp, &ud, &uflags) == kOTNoError);
    CHECK(ud.udata.len == 8 && dchain != NULL && OTBufferDataSize(dchain) == 8);
    CHECK(!memcmp(dchain->fData, "datagram", 8));
    CHECK(from.fAddressType == AF_INET_OT && from.fHost == 0x7F000001 && from.fPort == mine.fPort);
    OTReleaseBuffer(dchain);
    CHECK(OTCloseProvider(udp) == kOTNoError);
    BBDetachFromMachine();
    return NULL;
}

/* ---- The Apple Event Manager's descriptors, lists and records ---- */

const char *sdk_test_apple_events(void)
{
    BBAttachToMachine();
    AEDesc d;
    AEInitializeDesc(&d);
    CHECK(d.descriptorType == typeNull && d.dataHandle == NULL);
    CHECK(AECreateDesc(typeChar, "hello", 5, &d) == noErr);
    CHECK(d.descriptorType == typeChar && d.dataHandle != NULL);
    CHECK((uintptr_t)d.dataHandle < 0x100000000ull); /* the Toolbox's handle */
    char text[8] = { 0 };
    CHECK(AEGetDescDataSize(&d) == 5 && AEGetDescData(&d, text, sizeof text) == noErr && !strcmp(text, "hello"));
    AEDesc copy;
    CHECK(AEDuplicateDesc(&d, &copy) == noErr && copy.dataHandle != d.dataHandle);
    CHECK(AEReplaceDescData(typeChar, "bye", 3, &copy) == noErr && AEGetDescDataSize(&copy) == 3);

    /* A list: items put by pointer and by descriptor, read back by number. */
    AEDescList list;
    CHECK(AECreateList(NULL, 0, false, &list) == noErr && list.descriptorType == typeAEList);
    SInt32 n32 = 0x12345678;
    CHECK(AEPutPtr(&list, 0, typeSInt32, &n32, sizeof n32) == noErr);
    CHECK(AEPutDesc(&list, 0, &d) == noErr);
    SInt32 items = 0;
    CHECK(AECountItems(&list, &items) == noErr && items == 2);
    AEKeyword key = 0;
    DescType type = 0;
    Size size = 0;
    SInt32 got = 0;
    CHECK(AEGetNthPtr(&list, 1, typeSInt32, &key, &type, &got, sizeof got, &size) == noErr);
    CHECK(got == 0x12345678 && type == typeSInt32 && size == 4);
    /* The buffer's bytes past what the call wrote are left as they were. */
    char buf[16];
    memset(buf, 'x', sizeof buf);
    CHECK(AEGetNthPtr(&list, 2, typeChar, &key, &type, buf, sizeof buf, &size) == noErr);
    CHECK(size == 5 && !memcmp(buf, "hellox", 6));
    AEDesc second;
    CHECK(AEGetNthDesc(&list, 2, typeWildCard, &key, &second) == noErr && second.descriptorType == typeChar);
    CHECK(AESizeOfNthItem(&list, 2, &type, &size) == noErr && size == 5);
    CHECK(AEDeleteItem(&list, 1) == noErr && AECountItems(&list, &items) == noErr && items == 1);
    /* Coercion: a short to a long. */
    SInt16 s16 = 300;
    AEDesc coerced;
    CHECK(AECoercePtr(typeSInt16, &s16, sizeof s16, typeSInt32, &coerced) == noErr);
    CHECK(coerced.descriptorType == typeSInt32 && AEGetDescData(&coerced, &got, sizeof got) == noErr && got == 300);

    /* An Apple event: its parameters and attributes. */
    AppleEvent ev;
    AEAddressDesc target;
    OSType sig = 'TEST';
    CHECK(AECreateDesc(typeApplSignature, &sig, sizeof sig, &target) == noErr);
    CHECK(AECreateAppleEvent(kCoreEventClass, kAEOpenDocuments, &target, kAutoGenerateReturnID, kAnyTransactionID,
                             &ev) == noErr);
    CHECK(AEPutParamDesc(&ev, keyDirectObject, &list) == noErr);
    CHECK(AEPutParamPtr(&ev, 'numb', typeSInt32, &n32, sizeof n32) == noErr);
    got = 0;
    CHECK(AEGetParamPtr(&ev, 'numb', typeSInt32, &type, &got, sizeof got, &size) == noErr && got == 0x12345678);
    AEDescList back;
    CHECK(AEGetParamDesc(&ev, keyDirectObject, typeAEList, &back) == noErr);
    CHECK(AECountItems(&back, &items) == noErr && items == 1);
    CHECK(AESizeOfParam(&ev, 'numb', &type, &size) == noErr && size == 4);
    CHECK(AEDeleteParam(&ev, 'numb') == noErr && AESizeOfParam(&ev, 'numb', &type, &size) == errAEDescNotFound);
    AEEventID id = 0;
    CHECK(AEGetAttributePtr(&ev, keyEventIDAttr, typeType, &type, &id, sizeof id, &size) == noErr);
    CHECK(id == kAEOpenDocuments);

    AEDisposeDesc(&back);
    AEDisposeDesc(&ev);
    AEDisposeDesc(&target);
    AEDisposeDesc(&coerced);
    AEDisposeDesc(&second);
    AEDisposeDesc(&list);
    AEDisposeDesc(&copy);
    CHECK(AEDisposeDesc(&d) == noErr && d.dataHandle == NULL && d.descriptorType == typeNull);
    BBDetachFromMachine();
    return NULL;
}

/* ---- Navigation Services, answered with a host path ---- */

static machine_file_request seen;

static bool answer_nav(const machine_file_request *rq, char *path, size_t pathsize, void *ctx)
{
    (void)ctx;
    seen = *rq;
    snprintf(path, pathsize, "%s", answer);
    return true;
}

const char *sdk_test_navigation(const char *dir)
{
    BBAttachToMachine();
    CHECK(NavServicesAvailable() && NavLoad() == noErr);
    NavDialogOptions opts;
    memset(&opts, 0xAA, sizeof opts);
    CHECK(NavGetDefaultDialogOptions(&opts) == noErr);
    CHECK(opts.dialogOptionFlags == kNavDefaultNavDlogOptions && opts.savedFileName[0] == 0);
    pstr(opts.savedFileName, "Saved by Nav");
    pstr(opts.message, "Save the document as:");

    /* Save: the reply's selection is one FSSpec, of the answered file. */
    snprintf(answer, sizeof answer, "%s/nav-saved.txt", dir);
    machine_set_file_handler(answer_nav, NULL);
    NavReplyRecord reply;
    memset(&reply, 0, sizeof reply);
    OSErr e = NavPutFile(NULL, &reply, &opts, NULL, 'TEXT', 'ttxt', NULL);
    machine_set_file_handler(NULL, NULL);
    CHECK(e == noErr);
    CHECK(seen.save && !strcmp(seen.default_name, "Saved by Nav") && !strcmp(seen.prompt, "Save the document as:"));
    CHECK(reply.validRecord && !reply.replacing);
    SInt32 items = 0;
    CHECK(AECountItems(&reply.selection, &items) == noErr && items == 1);
    FSSpec spec;
    AEKeyword key;
    DescType type;
    Size size;
    CHECK(AEGetNthPtr(&reply.selection, 1, typeFSS, &key, &type, &spec, sizeof spec, &size) == noErr);
    CHECK(spec.name[0] == 13 && !memcmp(spec.name + 1, "nav-saved.txt", 13));
    CHECK(FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript) == noErr);
    SInt16 ref;
    CHECK(FSpOpenDF(&spec, fsRdWrPerm, &ref) == noErr);
    long count = 5;
    CHECK(FSWrite(ref, &count, "saved") == noErr && FSClose(ref) == noErr);
    CHECK(NavCompleteSave(&reply, kNavTranslateInPlace) == noErr);
    CHECK(NavDisposeReply(&reply) == noErr && !reply.validRecord);

    /* Open, the types from a native handle's NavTypeList. */
    Handle types = NewHandleClear(sizeof(NavTypeList) + sizeof(OSType));
    NavTypeList *tl = (NavTypeList *)*types;
    tl->componentSignature = 'ttxt';
    tl->osTypeCount = 2;
    tl->osType[0] = 'TEXT';
    tl->osType[1] = 'PICT';
    memset(&reply, 0, sizeof reply);
    machine_set_file_handler(answer_nav, NULL);
    e = NavGetFile(NULL, &reply, NULL, NULL, NULL, NULL, types, NULL);
    machine_set_file_handler(NULL, NULL);
    DisposeHandle(types);
    CHECK(e == noErr && !seen.save && seen.ntypes == 2 && seen.types[0] == 'TEXT' && seen.types[1] == 'PICT');
    CHECK(reply.validRecord);
    CHECK(AEGetNthPtr(&reply.selection, 1, typeFSS, &key, &type, &spec, sizeof spec, &size) == noErr);
    CHECK(FSpOpenDF(&spec, fsRdPerm, &ref) == noErr);
    char five[6] = { 0 };
    count = 5;
    CHECK(FSRead(ref, &count, five) == noErr && !strcmp(five, "saved") && FSClose(ref) == noErr);
    CHECK(NavDisposeReply(&reply) == noErr);

    /* A folder, with the default location an FSSpec of the file. */
    AEDesc where;
    CHECK(AECreateDesc(typeFSS, &spec, sizeof spec, &where) == noErr);
    snprintf(answer, sizeof answer, "%s", dir);
    memset(&reply, 0, sizeof reply);
    machine_set_file_handler(answer_nav, NULL);
    e = NavChooseFolder(&where, &reply, NULL, NULL, NULL, NULL);
    machine_set_file_handler(NULL, NULL);
    AEDisposeDesc(&where);
    CHECK(e == noErr && seen.folders && seen.directory[0]);
    CHECK(reply.validRecord && NavDisposeReply(&reply) == noErr);

    /* Asked to save changes, headless: the default button, Save. */
    NavAskSaveChangesResult answer_given = 0;
    CHECK(NavAskSaveChanges(&opts, kNavSaveChangesClosingDocument, &answer_given, NULL, NULL) == noErr);
    CHECK(answer_given == kNavAskSaveChangesSave);
    BBDetachFromMachine();
    return NULL;
}
