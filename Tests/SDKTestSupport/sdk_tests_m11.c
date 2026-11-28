/*
 * The native SDK's tests for M11's last slice (sdk_tests.h): Open
 * Transport's options, the Sound Manager, the Scrap Manager, the classic
 * print dialogs' hooks, definition procedures and user items as native
 * callbacks.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "BlueBoxSDK.h"
#include "machine.h"
#include "sdk_tests.h"

static char why[512];

#define P(s) ((ConstStr255Param)(s))

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            snprintf(why, sizeof why, "%s:%d: %s", __FILE__, __LINE__, #cond);                               \
            BBDetachFromMachine();                                                                           \
            return why;                                                                                      \
        }                                                                                                    \
    } while (0)

/* ---------------------------------------------------------------------- */
/* Open Transport's options */

/* An option of four bytes, in host order. */
static UInt32 put_long_option(UInt8 *buf, UInt32 at, OTXTILevel level, OTXTIName name, UInt32 value)
{
    TOption *o = (TOption *)(buf + at);
    o->len = kOTFourByteOptionSize;
    o->level = level;
    o->name = name;
    o->status = 0;
    o->value[0] = value;
    return at + kOTFourByteOptionSize;
}

const char *sdk_test_ot_options(void)
{
    BBAttachToMachine();
    CHECK(InitOpenTransport() == noErr);
    OSStatus err = -1;
    EndpointRef ep = OTOpenEndpoint(OTCreateConfiguration(kTCPName), 0, NULL, &err);
    CHECK(ep != NULL && err == kOTNoError);

    /* Negotiate two options of longs and one of a byte; read them back. */
    UInt8 req_buf[64], ret_buf[128];
    UInt32 n = put_long_option(req_buf, 0, INET_TCP, kTCP_NODELAY, T_YES);
    n = put_long_option(req_buf, n, XTI_GENERIC, XTI_RCVBUF, 65536);
    TOption *ttl = (TOption *)(req_buf + n);
    ttl->len = kOTOneByteOptionSize;
    ttl->level = INET_IP;
    ttl->name = kIP_TTL;
    ttl->status = 0;
    *(UInt8 *)ttl->value = 33;
    n += T_ALIGN(kOTOneByteOptionSize);
    TOptMgmt req = { { sizeof req_buf, n, req_buf }, T_NEGOTIATE };
    TOptMgmt ret = { { sizeof ret_buf, 0, ret_buf }, 0 };
    CHECK(OTOptionManagement(ep, &req, &ret) == kOTNoError);
    CHECK(ret.flags == T_SUCCESS);
    TOption *o = OTFindOption(ret_buf, ret.opt.len, INET_TCP, kTCP_NODELAY);
    CHECK(o && o->len == kOTFourByteOptionSize && o->status == T_SUCCESS && o->value[0] == T_YES);
    o = OTFindOption(ret_buf, ret.opt.len, INET_IP, kIP_TTL);
    CHECK(o && o->len == kOTOneByteOptionSize && *(UInt8 *)o->value == 33);

    /* T_CURRENT reads what was negotiated, in host order. */
    n = put_long_option(req_buf, 0, INET_TCP, kTCP_NODELAY, 0);
    n = put_long_option(req_buf, n, XTI_GENERIC, XTI_RCVBUF, 0);
    req.opt.len = n;
    req.flags = T_CURRENT;
    ret.opt.len = 0;
    CHECK(OTOptionManagement(ep, &req, &ret) == kOTNoError);
    o = OTFindOption(ret_buf, ret.opt.len, INET_TCP, kTCP_NODELAY);
    CHECK(o && o->value[0] == T_YES);
    o = OTFindOption(ret_buf, ret.opt.len, XTI_GENERIC, XTI_RCVBUF);
    CHECK(o && o->value[0] >= 65536);

    /* OTNextOption walks the host buffer and says where it ends. */
    TOption *walk = NULL;
    int count = 0;
    while (OTNextOption(ret_buf, ret.opt.len, &walk) == kOTNoError)
        count++;
    CHECK(count == 2);
    walk = NULL;
    CHECK(OTNextOption(ret_buf, 10, &walk) == kOTBadOptionErr);

    /* Options from text, and back to text. */
    char text[] = "NoDelay=0 RcvBuf=4096", *at = text;
    UInt8 made[64];
    TNetbuf nb = { sizeof made, 0, made };
    CHECK(OTCreateOptions(kTCPName, &at, &nb) == kOTNoError);
    CHECK(*at == 0 && nb.len == 2 * kOTFourByteOptionSize);
    o = OTFindOption(made, nb.len, XTI_GENERIC, XTI_RCVBUF);
    CHECK(o && o->value[0] == 4096);
    TOption *first = (TOption *)made;
    char str[64];
    CHECK(OTCreateOptionString(kTCPName, &first, made + nb.len, str, sizeof str) == kOTNoError);
    CHECK(!strcmp(str, "TCP_NODELAY=no"));
    CHECK(first == (TOption *)(made + kOTFourByteOptionSize));
    CHECK(OTCreateOptionString(kTCPName, &first, made + nb.len, str, sizeof str) == kOTNoError);
    CHECK(!strcmp(str, "XTI_RCVBUF=4096") && first == NULL);
    CHECK(OTCloseProvider(ep) == kOTNoError);

    /* A UDP datagram's options go with it, converted. */
    EndpointRef udp = OTOpenEndpoint(OTCreateConfiguration(kUDPName), 0, NULL, &err);
    CHECK(udp != NULL && err == kOTNoError);
    n = put_long_option(req_buf, 0, INET_IP, kIP_BROADCAST, T_YES);
    req.opt.len = n;
    req.flags = T_NEGOTIATE;
    ret.opt.len = 0;
    CHECK(OTOptionManagement(udp, &req, &ret) == kOTNoError);
    o = OTFindOption(ret_buf, ret.opt.len, INET_IP, kIP_BROADCAST);
    CHECK(o && o->status == T_SUCCESS && o->value[0] == T_YES);
    CHECK(OTCloseProvider(udp) == kOTNoError);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* The Sound Manager */

static struct {
    int sounds;
    long frames;
    int16_t first, last;
    int channels;
} played;

static void sound_heard(int channel, const int16_t *pcm, int frames, int channels, double rate, float volume,
                        void *ctx)
{
    (void)channel, (void)rate, (void)volume, (void)ctx;
    if (frames <= 0)
        return;
    played.sounds++;
    played.frames += frames;
    played.first = pcm[0];
    played.last = pcm[frames * channels - 1];
    played.channels = channels;
}

static struct {
    int calls;
    SndChannelPtr chan;
    long param2;
    SInt16 param1;
} called;

static void sound_callback(SndChannelPtr chan, SndCommand *cmd)
{
    called.calls++;
    called.chan = chan;
    called.param1 = cmd->param1;
    called.param2 = cmd->param2;
}

enum { DB_FRAMES = 256 };
static int refills;

static void double_back(SndChannelPtr chan, SndDoubleBufferPtr buf)
{
    (void)chan;
    if (++refills > 3)
        return; /* the last is queued: this one is not refilled */
    int16_t *s = (int16_t *)buf->dbSoundData;
    for (int i = 0; i < DB_FRAMES; i++)
        s[i] = (int16_t)(1000 * (refills + 1));
    buf->dbNumFrames = DB_FRAMES;
    buf->dbFlags |= dbBufferReady;
    if (refills == 3)
        buf->dbFlags |= dbLastBuffer;
}

/* Time for the Sound Manager: its queue runs at safe points. */
static void let_it_play(int *until, int want)
{
    for (int i = 0; i < 200000 && *until < want; i++)
        TickCount();
}

const char *sdk_test_sound(void)
{
    BBAttachToMachine();
    memset(&played, 0, sizeof played);
    memset(&called, 0, sizeof called);
    refills = 0;
    machine_set_sound_handler(sound_heard, NULL);
    NumVersion v = SndSoundManagerVersion();
    CHECK(v.majorRev == 3);

    SndCallBackUPP cb = NewSndCallBackUPP(sound_callback);
    CHECK(cb != NULL);
    SndChannelPtr chan = NULL;
    CHECK(SndNewChannel(&chan, sampledSynth, initMono, cb) == noErr && chan != NULL);
    int marker = 0;
    SetSndChannelUserInfo(chan, &marker);
    CHECK(GetSndChannelUserInfo(chan) == &marker);

    /* A host record's 16-bit samples, in host order; the buffer is used
     * again at once, as the samples were copied. */
    enum { FRAMES = 1000 };
    ExtSoundHeader *eh = (ExtSoundHeader *)NewPtrClear(sizeof(ExtSoundHeader) + FRAMES * 2);
    CHECK(eh != NULL);
    eh->numChannels = 1;
    eh->sampleRate = rate22050hz;
    eh->encode = extSH;
    eh->baseFrequency = 60;
    eh->numFrames = FRAMES;
    eh->sampleSize = 16;
    int16_t *samples = (int16_t *)eh->sampleArea;
    for (int i = 0; i < FRAMES; i++)
        samples[i] = 0x1234;
    SndCommand cmd = { bufferCmd, 0, (long)eh };
    CHECK(SndDoCommand(chan, &cmd, false) == noErr);
    for (int i = 0; i < FRAMES; i++)
        samples[i] = 0;
    SndCommand back = { callBackCmd, 7, (long)&marker };
    CHECK(SndDoCommand(chan, &back, false) == noErr);
    let_it_play(&called.calls, 1);
    CHECK(called.calls == 1 && called.chan == chan && called.param1 == 7 && called.param2 == (long)&marker);
    CHECK(played.sounds >= 1 && played.first == 0x1234 && played.last == 0x1234);
    DisposePtr((Ptr)eh);

    /* A getter's answer comes back through its host pointer. */
    SndCommand vol = { volumeCmd, 0, 0x00800080 };
    CHECK(SndDoImmediate(chan, &vol) == noErr);
    long level = 0;
    SndCommand get = { getVolumeCmd, 0, (long)&level };
    CHECK(SndDoImmediate(chan, &get) == noErr && level == 0x00800080);
    SndCommand ver = { versionCmd, 0, 0 };
    CHECK(SndDoImmediate(chan, &ver) == noErr && ver.param2 == 0x00030000);

    /* A 'snd ' resource: SetupSndHeader's 8-bit samples (offset binary),
     * played by SndPlay on a channel of its own, and through a pointer
     * into its data, the Mac's bytes. */
    enum { BYTES = 500 };
    SInt16 hlen = 0;
    CHECK(SetupSndHeader(NULL, 1, rate22khz, 8, kSoundNotCompressed, 60, BYTES, &hlen) == noErr && hlen > 20);
    SndListHandle snd = NewHandleClear(hlen + BYTES);
    CHECK(SetupSndHeader(snd, 1, rate22khz, 8, kSoundNotCompressed, 60, BYTES, &hlen) == noErr);
    memset(*snd + hlen, 0xC0, BYTES);
    played.sounds = 0;
    CHECK(SndPlay(NULL, snd, false) == noErr);
    CHECK(played.sounds >= 1 && played.first == 0x4000);
    long offset = 0;
    CHECK(GetSoundHeaderOffset(snd, &offset) == noErr && offset == 20);
    HLock(snd);
    memset(*snd + hlen, 0x40, BYTES);
    SndCommand buf = { bufferCmd, 0, (long)(*snd + offset) };
    played.sounds = 0;
    CHECK(SndDoCommand(chan, &buf, false) == noErr);
    called.calls = 0;
    CHECK(SndDoCommand(chan, &back, false) == noErr);
    let_it_play(&called.calls, 1);
    CHECK(played.sounds >= 1 && played.first == -0x4000);
    CHECK(SndPlay(chan, snd, true) == noErr); /* queued, its copy freed after */
    DisposeHandle(snd);

    /* Double buffering: the program's doubleBack refills host buffers
     * (16-bit samples in host order) until its last. */
    SndDoubleBufferHeader dbh;
    memset(&dbh, 0, sizeof dbh);
    dbh.dbhNumChannels = 1;
    dbh.dbhSampleSize = 16;
    dbh.dbhSampleRate = rate22050hz;
    dbh.dbhDoubleBack = NewSndDoubleBackUPP(double_back);
    for (int i = 0; i < 2; i++) {
        SndDoubleBufferPtr b = (SndDoubleBufferPtr)NewPtrClear(sizeof(SndDoubleBuffer) + DB_FRAMES * 2);
        CHECK(b != NULL);
        int16_t *s = (int16_t *)b->dbSoundData;
        for (int k = 0; k < DB_FRAMES; k++)
            s[k] = 1000;
        b->dbNumFrames = DB_FRAMES;
        b->dbFlags = dbBufferReady;
        dbh.dbhBufferPtr[i] = b;
    }
    played.sounds = 0;
    CHECK(SndPlayDoubleBuffer(chan, &dbh) == noErr);
    let_it_play(&refills, 3);
    for (int i = 0; i < 200000 && played.last != 4000; i++)
        TickCount();
    CHECK(refills == 4);
    CHECK(played.sounds >= 5 && played.last == 4000);
    SCStatus st;
    CHECK(SndChannelStatus(chan, sizeof st, &st) == noErr);

    /* Settings by selector, and the lists as native handles. */
    SInt16 nch = 0;
    CHECK(SndGetInfo(chan, siNumberChannels, &nch) == noErr && nch >= 1);
    SoundInfoList sizes = { 0, NULL };
    CHECK(SndGetInfo(chan, siSampleSizeAvailable, &sizes) == noErr && sizes.count == 2 && sizes.infoHandle);
    CHECK(((SInt16 *)*sizes.infoHandle)[1] == 16);
    DisposeHandle(sizes.infoHandle);
    UnsignedFixed rate = 0;
    CHECK(GetSoundOutputInfo(NULL, siSampleRate, &rate) == noErr && rate != 0);
    SInt16 beep = -1;
    SndGetSysBeepState(&beep);
    CHECK(beep == 1);
    SysBeep(1);

    CHECK(SndDisposeChannel(chan, true) == noErr);
    DisposePtr((Ptr)dbh.dbhBufferPtr[0]);
    DisposePtr((Ptr)dbh.dbhBufferPtr[1]);
    DisposeSndDoubleBackUPP(dbh.dbhDoubleBack);
    DisposeSndCallBackUPP(cb);
    machine_set_sound_handler(NULL, NULL);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* The Scrap Manager */

static int promises_kept;

static OSStatus keep_promise(ScrapRef scrap, ScrapFlavorType type, void *userData)
{
    promises_kept++;
    const char *text = userData;
    return PutScrapFlavor(scrap, type, kScrapFlavorMaskNone, (Size)strlen(text), text);
}

const char *sdk_test_scrap(void)
{
    BBAttachToMachine();
    /* The classic calls: entries in, a native handle out. */
    CHECK(ZeroScrap() == noErr);
    CHECK(PutScrap(5, 'TEXT', "hello") == noErr);
    CHECK(PutScrap(3, 'DATA', "\x01\x02\x03") == noErr);
    Handle h = NewHandle(0);
    SInt32 offset = -1;
    CHECK(GetScrap(h, 'TEXT', &offset) == 5 && GetHandleSize(h) == 5 && !memcmp(*h, "hello", 5) && offset == 8);
    CHECK(GetScrap(NULL, 'DATA', &offset) == 3 && offset == 8 + 6 + 8);
    CHECK(GetScrap(h, 'none', &offset) == noTypeErr);
    ScrapStuffPtr info = InfoScrap();
    CHECK(info && info->scrapSize == 8 + 6 + 8 + 4 && info->scrapHandle != NULL);
    char raw[32];
    CHECK(TBHandleCopy(info->scrapHandle, raw, sizeof raw) == info->scrapSize && !memcmp(raw + 8, "hello", 5));
    SInt16 count = info->scrapCount;
    CHECK(LoadScrap() == noErr && UnloadScrap() == noErr);

    /* Carbon's: the same scrap, flavours with flags, a promise kept by a
     * native procedure with the program's pointer. */
    ScrapRef scrap = NULL;
    CHECK(GetCurrentScrap(&scrap) == noErr && scrap != NULL);
    Size size = 0;
    CHECK(GetScrapFlavorSize(scrap, 'TEXT', &size) == noErr && size == 5);
    CHECK(ClearCurrentScrap() == noErr);
    CHECK(InfoScrap()->scrapCount != count);
    ScrapRef old = scrap;
    CHECK(GetScrapFlavorSize(old, 'TEXT', &size) == badScrapRefErr);
    CHECK(GetCurrentScrap(&scrap) == noErr);
    CHECK(PutScrapFlavor(scrap, 'TEXT', kScrapFlavorMaskNone, 4, "abcd") == noErr);
    CHECK(PutScrapFlavor(scrap, 'LATE', kScrapFlavorMaskSenderOnly, kScrapFlavorSizeUnknown, NULL) == noErr);
    ScrapPromiseKeeperUPP keeper = NewScrapPromiseKeeperUPP(keep_promise);
    static const char late[] = "kept later";
    CHECK(SetScrapPromiseKeeper(scrap, keeper, late) == noErr);
    ScrapFlavorFlags flags = 0;
    CHECK(GetScrapFlavorFlags(scrap, 'LATE', &flags) == noErr && flags == kScrapFlavorMaskSenderOnly);
    UInt32 n = 0;
    CHECK(GetScrapFlavorCount(scrap, &n) == noErr && n >= 2);
    ScrapFlavorInfo list[8];
    n = 8;
    CHECK(GetScrapFlavorInfoList(scrap, &n, list) == noErr && n >= 2 && list[0].flavorType == 'TEXT');
    char buf[32];
    size = sizeof buf;
    promises_kept = 0;
    CHECK(GetScrapFlavorData(scrap, 'LATE', &size, buf) == noErr);
    CHECK(promises_kept == 1 && size == (Size)strlen(late) && !memcmp(buf, late, (size_t)size));
    size = 2;
    CHECK(GetScrapFlavorData(scrap, 'TEXT', &size, buf) == noErr && size == 4 && !memcmp(buf, "ab", 2));
    CHECK(GetScrap(h, 'TEXT', &offset) == 4 && !memcmp(*h, "abcd", 4)); /* the classic call sees it */
    CHECK(CallInScrapPromises() == noErr);
    DisposeScrapPromiseKeeperUPP(keeper);
    DisposeHandle(h);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* The classic print dialogs' hooks */

static struct {
    THPrint given;
    PItemUPP saved;
    int items, first_item, filters;
    SInt16 count;
} hooks;

static void my_item(DialogRef d, SInt16 item)
{
    if (!hooks.items++)
        hooks.first_item = item;
    InvokePItemUPP(d, item, hooks.saved); /* the Printing Manager's own */
}

static Boolean my_filter(DialogRef d, EventRecord *e, SInt16 *item)
{
    (void)d, (void)e;
    hooks.filters++;
    *item = 1; /* Print */
    return true;
}

static TPPrDlg my_init(THPrint h)
{
    hooks.given = h;
    TPPrDlg d = PrJobInit(h);
    if (!d)
        return NULL;
    /* An item of the program's own at the bottom: a check box. */
    static const unsigned char ditl[] = { 0, 0, 0, 0, 0, 0, 0, 10, 0, 16, 0, 26, 0, 200, 5, 5, 'E', 'x', 't', 'r', 'a', 0 };
    TBHandle items = TBNewHandle(ditl, sizeof ditl);
    AppendDITL(d, items, appendDITLBottom);
    TBDisposeHandle(items);
    hooks.count = CountDITL(d);
    hooks.saved = GetPrDlgItemProc(d);
    static PItemUPP item_upp;
    static ModalFilterUPP filter_upp;
    if (!item_upp) {
        item_upp = NewPItemUPP(my_item);
        filter_upp = NewModalFilterUPP(my_filter);
    }
    SetPrDlgItemProc(d, item_upp);
    SetPrDlgFilterProc(d, filter_upp);
    return d;
}

const char *sdk_test_print_hooks(void)
{
    BBAttachToMachine();
    memset(&hooks, 0, sizeof hooks);
    PrOpen();
    THPrint h = (THPrint)NewHandleClear(sizeof(TPrint));
    PrintDefault(h);
    PDlgInitUPP init = NewPDlgInitUPP(my_init);
    CHECK(PrDlgMain(h, init));
    CHECK(hooks.given == h);
    CHECK(hooks.count == 5);
    CHECK(hooks.filters >= 1 && hooks.items >= 1 && hooks.first_item == 1);
    CHECK((*h)->prJob.iFstPage == 1 && (*h)->prJob.iLstPage == 9999);

    /* The style dialog by hand: its fields through the accessors. */
    TPPrDlg d = PrStlInit(h);
    CHECK(d != NULL && GetPrDlgPrintRecord(d) == h);
    CHECK(!GetPrDlgDone(d));
    SetPrDlgDoIt(d, true);
    CHECK(GetPrDlgDoIt(d));
    DisposePDlgInitUPP(init);
    PrClose();
    DisposeHandle((Handle)h);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* Definition procedures and user items */

static const Rect wdef_rect = { 80, 60, 180, 260 };
static struct {
    int news, calcs, draws, hits, disposes;
} wd;

static long my_wdef(SInt16 var, WindowRef w, SInt16 message, long param)
{
    (void)var;
    switch (message) {
    case wNew: wd.news++; break;
    case wCalcRgns: { /* a plain box: content, and a frame of 4 around it */
        wd.calcs++;
        Rect s = wdef_rect;
        InsetRect(&s, -4, -4);
        RectRgn(GetWindowContentRegion(w), &wdef_rect);
        RectRgn(GetWindowStructureRegion(w), &s);
        break;
    }
    case wDraw: wd.draws++; break;
    case wHit: {
        wd.hits++;
        Point p = { (short)(param >> 16), (short)param };
        return PtInRect(p, &wdef_rect) ? wInContent : wInDrag;
    }
    case wDispose: wd.disposes++; break;
    default: break;
    }
    return 0;
}

static struct {
    unsigned msgs;
    int tests;
} cd;

static long my_cdef(SInt16 var, ControlRef c, SInt16 message, long param)
{
    (void)var;
    if (message >= 0 && message < 32)
        cd.msgs |= 1u << message;
    Rect r;
    GetControlBounds(c, &r);
    switch (message) {
    case testCntl: {
        cd.tests++;
        Point p = { (short)(param >> 16), (short)param };
        return PtInRect(p, &r) ? 12 : 0;
    }
    case calcCRgns:
    case calcCntlRgn:
        RectRgn((RgnHandle)(uintptr_t)((unsigned long)param & 0x7FFFFFFFu), &r);
        return 0;
    case kControlMsgTestNewMsgSupport: return kControlSupportsNewMessages;
    case kControlMsgGetFeatures: return kControlSupportsCalcBestRect;
    case kControlMsgCalcBestRect: { /* a host record for the Toolbox's */
        ControlCalcSizeRec *size = (ControlCalcSizeRec *)param;
        size->width = 77;
        size->height = 22;
        size->baseLine = 5;
        return 0;
    }
    default: return 0;
    }
}

static struct {
    int sizes;
    Boolean host_rect;
} md;

static void my_mdef(SInt16 message, MenuRef menu, Rect *menuRect, Point hitPt, SInt16 *whichItem)
{
    (void)hitPt, (void)whichItem;
    if (message == mSizeMsg) {
        md.sizes++;
        md.host_rect = menuRect != NULL;
        SetMenuWidth(menu, 123);
        SetMenuHeight(menu, 45);
    }
}

static struct {
    int inits, draws, closes;
    char data[16];
    Rect rect;
} ld;

static void my_ldef(SInt16 message, Boolean sel, Rect *r, Cell cell, SInt16 off, SInt16 len, ListHandle list)
{
    (void)sel, (void)off;
    switch (message) {
    case lInitMsg: ld.inits++; break;
    case lDrawMsg: {
        ld.draws++;
        ld.rect = *r;
        SInt16 n = sizeof ld.data - 1;
        LGetCell(ld.data, &n, cell, list);
        ld.data[n > 0 ? n : 0] = 0;
        if (n != len)
            ld.data[0] = '?';
        break;
    }
    case lCloseMsg: ld.closes++; break;
    default: break;
    }
}

static int user_draws;
static SInt16 user_item_no;

static void draw_user_item(DialogRef d, SInt16 item)
{
    (void)d;
    user_draws++;
    user_item_no = item;
}

const char *sdk_test_definitions(void)
{
    BBAttachToMachine();
    memset(&wd, 0, sizeof wd);
    memset(&cd, 0, sizeof cd);
    memset(&md, 0, sizeof md);
    memset(&ld, 0, sizeof ld);

    /* A window drawn and hit-tested by a native WDEF. */
    WindowDefSpec ws = { kWindowDefProcPtr, { NewWindowDefUPP(my_wdef) } };
    CHECK(RegisterWindowDefinition(200, &ws) == noErr);
    Str255 title = "\x06" "Custom";
    WindowRef w = NewWindow(NULL, &wdef_rect, title, true, 200 * 16, (WindowRef)-1, true, 0);
    CHECK(w != NULL);
    CHECK(wd.news == 1 && wd.calcs >= 1);
    DrawGrowIcon(w);
    SetPort(w);
    Point inside = { 100, 100 };
    WindowRef found = NULL;
    CHECK(FindWindow(inside, &found) == inContent && found == w);
    CHECK(wd.hits >= 1);

    /* A control of a native CDEF: hit-tested, its best rectangle through a
     * host record. */
    ControlDefSpec cs = { kControlDefProcPtr, { NewControlDefUPP(my_cdef) } };
    CHECK(RegisterControlDefinition(201, &cs, NULL) == noErr);
    Rect cr = { 10, 10, 30, 90 };
    ControlRef ctl = NewControl(w, &cr, P("\x02OK"), true, 0, 0, 1, 201 * 16, 0);
    CHECK(ctl != NULL);
    CHECK(cd.msgs & (1u << initCntl));
    Point pt = { 20, 20 };
    CHECK(TestControl(ctl, pt) == 12 && cd.tests >= 1);
    Rect best;
    SInt16 base = 0;
    CHECK(GetBestControlRect(ctl, &best, &base) == noErr);
    CHECK(best.right - best.left == 77 && best.bottom - best.top == 22 && base == 5);
    DisposeControl(ctl);
    CHECK(cd.msgs & (1u << dispCntl));

    /* A menu measured by a native MDEF. */
    MenuRef menu = NewMenu(300, P("\x04Menu"));
    AppendMenu(menu, P("\x05" "First"));
    MenuDefSpec ms = { kMenuDefProcPtr, { NewMenuDefUPP(my_mdef) } };
    CHECK(SetMenuDefinition(menu, &ms) == noErr);
    CHECK(md.sizes >= 1 && md.host_rect);
    CHECK(GetMenuWidth(menu) == 123 && GetMenuHeight(menu) == 45);
    CHECK(RegisterMenuDefinition(202, &ms) == noErr);

    /* A list drawn by a native LDEF, its cells' data read back. */
    ListDefSpec ls = { kListDefUserProcType, { NewListDefUPP(my_ldef) } };
    CHECK(RegisterListDefinition(203, &ls) == noErr);
    Rect view = { 40, 10, 90, 150 }, bounds = { 0, 0, 0, 1 };
    Point cellSize = { 16, 140 };
    ListHandle list = LNew(&view, &bounds, cellSize, 203, w, true, false, false, false);
    CHECK(list != NULL && ld.inits == 1);
    CHECK(LAddRow(2, 0, list) == 0);
    Cell c0 = { 0, 0 }, c1 = { 1, 0 };
    LSetCell("alpha", 5, c0, list);
    LSetCell("beta", 4, c1, list);
    ld.draws = 0;
    LDraw(c1, list);
    CHECK(ld.draws == 1 && !strcmp(ld.data, "beta"));
    Rect want;
    LRect(&want, c1, list);
    CHECK(EqualRect(&want, &ld.rect));
    char got[8];
    SInt16 n = sizeof got;
    LGetCell(got, &n, c0, list);
    CHECK(n == 5 && !memcmp(got, "alpha", 5));
    LDispose(list);
    CHECK(ld.closes == 1);
    ListHandle custom = NULL;
    CHECK(CreateCustomList(&view, &bounds, cellSize, &ls, w, true, false, false, false, &custom) == noErr);
    CHECK(custom != NULL && ld.inits == 2);
    LDispose(custom);

    /* A dialog's user item drawn by a native procedure. */
    static const unsigned char ditl[] = { 0, 0, 0, 0, 0, 0, 0, 10, 0, 10, 0, 40, 0, 100, 0, 0 };
    Rect dr = { 60, 60, 160, 260 };
    DialogRef d = NewDialog(NULL, &dr, P("\x00"), true, dBoxProc, (WindowRef)-1, false, 0, TBNewHandle(ditl, sizeof ditl));
    CHECK(d != NULL);
    Rect ir = { 10, 10, 40, 100 };
    UserItemUPP user = NewUserItemUPP(draw_user_item);
    SetDialogItem(d, 1, userItem, (TBHandle)user, &ir);
    DrawDialog(d);
    CHECK(user_draws >= 1 && user_item_no == 1);
    DisposeDialog(d);

    DisposeWindow(w);
    CHECK(wd.disposes == 1);
    CHECK(RegisterWindowDefinition(200, NULL) == noErr);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* The Swift overlay's closures, called by the Toolbox */

const char *sdk_test_swift_closures(void *filter, void *sound_callback, int *heard)
{
    /* (attached already: the closures' UPPs were made on the machine) */
    CHECK(filter != NULL && sound_callback != NULL);
    /* ModalDialog asks the filter (a Swift closure), which answers item 1. */
    static const unsigned char ditl[] = { 0, 0, 0, 0, 0, 0, 0, 10, 0, 10, 0, 30, 0, 80, 4, 2, 'O', 'K' };
    Rect dr = { 60, 60, 160, 260 };
    DialogRef d = NewDialog(NULL, &dr, P("\x00"), true, dBoxProc, (WindowRef)-1, false, 0, TBNewHandle(ditl, sizeof ditl));
    CHECK(d != NULL);
    SInt16 item = 0;
    ModalDialog((ModalFilterUPP)filter, &item);
    CHECK(item == 1);
    DisposeDialog(d);
    /* A sound channel's callback (another closure) hears a callBackCmd. */
    SndChannelPtr chan = NULL;
    CHECK(SndNewChannel(&chan, sampledSynth, initMono, (SndCallBackUPP)sound_callback) == noErr);
    SndCommand cmd = { callBackCmd, 3, 0 };
    CHECK(SndDoCommand(chan, &cmd, false) == noErr);
    for (int i = 0; i < 100000 && !*heard; i++)
        TickCount();
    CHECK(*heard == 3);
    CHECK(SndDisposeChannel(chan, true) == noErr);
    return NULL;
}
