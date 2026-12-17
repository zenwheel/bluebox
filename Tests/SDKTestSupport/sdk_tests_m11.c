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
    /* Drawn by itself; a pointer-wide refCon (a host pointer past 4 GB on
     * 64-bit hosts) kept as a window's is; the variant and title. */
    cd.msgs &= ~(1u << drawCntl);
    Draw1Control(ctl);
    CHECK(cd.msgs & (1u << drawCntl));
    static int state;
    SRefCon wide = sizeof(void *) > 4 ? (SRefCon)((uintptr_t)&state | (uintptr_t)1 << 40) : (SRefCon)&state;
    SetControlReference(ctl, wide);
    CHECK(GetControlReference(ctl) == wide && GetCRefCon(ctl) == wide);
    SetCRefCon(ctl, (SRefCon)7);
    CHECK(GetControlReference(ctl) == (SRefCon)7);
    Str255 ctitle;
    SetControlTitle(ctl, P("\x05" "Press"));
    GetControlTitle(ctl, ctitle);
    CHECK(ctitle[0] == 5 && !memcmp(ctitle + 1, "Press", 5));
    ControlRef var3 = NewControl(w, &cr, P("\x00"), true, 0, 0, 1, 201 * 16 + 3, 0);
    CHECK(var3 != NULL && GetControlVariant(var3) == 3);
    DisposeControl(var3);
    DisposeControl(ctl);
    CHECK(cd.msgs & (1u << dispCntl));

    /* A menu measured by a native MDEF. */
    MenuRef menu = NewMenu(300, P("\x04Menu"));
    AppendMenu(menu, P("\x05" "First"));
    MenuDefSpec ms = { kMenuDefProcPtr, { NewMenuDefUPP(my_mdef) } };
    CHECK(SetMenuDefinition(menu, &ms) == noErr);
    CHECK(md.sizes >= 1 && md.host_rect);
    CHECK(GetMenuWidth(menu) == 123 && GetMenuHeight(menu) == 45);
    int sizes = md.sizes;
    CalcMenuSize(menu); /* measured by the MDEF again */
    CHECK(md.sizes == sizes + 1);
    SetItemCmd(menu, 1, 'F');
    SInt16 key = 0;
    GetItemCmd(menu, 1, &key);
    CHECK(key == 'F');
    CHECK(IsMenuItemEnabled(menu, 1));
    DisableItem(menu, 1);
    CHECK(!IsMenuItemEnabled(menu, 1));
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
/* SndAddModifier */

static struct {
    int inits, frees, amp_seen, requests, nulls;
    long init_param2;
    SInt16 amp_param1;
    long info_seen;
} mod_a, mod_b;

/* The first modifier added is the last the command reaches: it sees what
 * the second one (b, added later, so in front) has made of it. */
static Boolean modifier_a(SndChannelPtr chan, SndCommand *cmd, ModifierStubPtr mod)
{
    (void)chan;
    switch (cmd->cmd) {
    case initCmd: mod_a.inits++; mod_a.init_param2 = cmd->param2; mod->userInfo = 4242; break;
    case freeCmd: mod_a.frees++; break;
    case ampCmd: mod_a.amp_seen++; mod_a.amp_param1 = cmd->param1; mod_a.info_seen = mod->userInfo; break;
    case requestNextCmd: mod_a.requests++; break;
    default: break;
    }
    return false;
}

static Boolean modifier_b(SndChannelPtr chan, SndCommand *cmd, ModifierStubPtr mod)
{
    (void)chan;
    switch (cmd->cmd) {
    case initCmd: mod_b.inits++; mod_b.init_param2 = cmd->param2; break;
    case freeCmd: mod_b.frees++; break;
    case ampCmd:
        mod_b.amp_seen++;
        cmd->param1 += 1; /* changed on its way down */
        return mod->userInfo == 0 && mod_b.amp_seen == 1; /* once: a request for another command */
    case requestNextCmd:
        mod_b.requests++;
        cmd->cmd = ampCmd; /* its own command, which passes down the chain */
        cmd->param1 = 77;
        return false;
    case freqCmd: mod_b.nulls++; cmd->cmd = nullCmd; break; /* dropped */
    default: break;
    }
    return false;
}

const char *sdk_test_sound_modifier(void)
{
    BBAttachToMachine();
    memset(&mod_a, 0, sizeof mod_a);
    memset(&mod_b, 0, sizeof mod_b);
    SndChannelPtr chan = NULL;
    CHECK(SndNewChannel(&chan, sampledSynth, initMono, NULL) == noErr && chan != NULL);

    /* A synthesizer's id without a routine is accepted; another is a 'snth'. */
    CHECK(SndAddModifier(chan, NULL, sampledSynth, 0) == noErr);
    CHECK(SndAddModifier(chan, NULL, 123, 0) == resProblem);
    CHECK(SndAddModifier(NULL, NULL, sampledSynth, 0) == badChannel);

    SndModifierUPP ua = NewSndModifierUPP(modifier_a), ub = NewSndModifierUPP(modifier_b);
    CHECK(ua != NULL && ub != NULL);
    CHECK(SndAddModifier(chan, ua, 0, 1111) == noErr);
    CHECK(mod_a.inits == 1 && mod_a.init_param2 == 1111);
    CHECK(SndAddModifier(chan, ub, 0, 2222) == noErr);
    CHECK(mod_b.inits == 1 && mod_b.init_param2 == 2222 && mod_a.inits == 1);

    /* ampCmd 100 goes through b (which makes it 101 and asks to be called
     * again), then a, which sees 101 and the userInfo it set; the request
     * gives b's own ampCmd 77, which a sees next. */
    SndCommand amp = { ampCmd, 100, 0 };
    CHECK(SndDoCommand(chan, &amp, false) == noErr);
    for (int i = 0; i < 100000 && mod_a.amp_seen < 2; i++)
        TickCount();
    CHECK(mod_b.amp_seen == 1 && mod_b.requests == 1);
    CHECK(mod_a.amp_seen == 2 && mod_a.amp_param1 == 77 && mod_a.info_seen == 4242);

    /* a command a modifier drops goes no further (a sees no freqCmd) */
    SndCommand freq = { freqCmd, 60, 0 };
    CHECK(SndDoCommand(chan, &freq, false) == noErr);
    CHECK(mod_b.nulls == 1);

    CHECK(SndDisposeChannel(chan, true) == noErr);
    CHECK(mod_a.frees == 1 && mod_b.frees == 1);
    DisposeSndModifierUPP(ua);
    DisposeSndModifierUPP(ub);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* PBHGetVolParms */

const char *sdk_test_vol_parms(void)
{
    BBAttachToMachine();
    GetVolParmsInfoBuffer info;
    HParamBlockRec pb;
    memset(&info, 0xAA, sizeof info);
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioVRefNum = 0; /* the default volume */
    pb.ioParam.ioBuffer = (Ptr)&info;
    pb.ioParam.ioReqCount = sizeof info;
    CHECK(PBHGetVolParmsSync(&pb) == noErr);
    CHECK(pb.ioParam.ioResult == noErr && pb.ioParam.ioActCount == (SInt32)sizeof info);
    CHECK(info.vMVersion == 2);
    CHECK((info.vMAttrib & (1 << bHasDesktopMgr)) && (info.vMAttrib & (1 << bHasCatSearch)) &&
          (info.vMAttrib & (1 << bHasOpenDeny)) && (info.vMAttrib & (1 << bHasFileIDs)));
    CHECK(!(info.vMAttrib & (1 << bLocalWList)));
    CHECK(info.vMLocalHand == NULL && info.vMServerAdr == 0 && info.vMVolumeGrade == 0 &&
          info.vMForeignPrivID == 0);

    /* A short buffer gets what fits, and the bytes after it are left alone. */
    UInt8 small[16];
    memset(small, 0x55, sizeof small);
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioBuffer = (Ptr)small;
    pb.ioParam.ioReqCount = 6;
    CHECK(PBHGetVolParms(&pb, false) == noErr);
    CHECK(pb.ioParam.ioActCount == 6 && small[0] == 2 && small[6] == 0x55);

    /* Asynchronously: the completion routine hears it. */
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioBuffer = (Ptr)&info;
    pb.ioParam.ioReqCount = sizeof info;
    CHECK(PBHGetVolParmsAsync(&pb) == noErr);

    /* A volume that is not there. */
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioVRefNum = -77;
    pb.ioParam.ioBuffer = (Ptr)&info;
    pb.ioParam.ioReqCount = sizeof info;
    CHECK(PBHGetVolParmsSync(&pb) == nsvErr && pb.ioParam.ioActCount == 0);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* Carbon's custom windows and controls, and Collections */

static uint32_t be32(uint32_t v) { return __builtin_bswap32(v); }

const char *sdk_test_custom_definitions(void)
{
    BBAttachToMachine();
    memset(&wd, 0, sizeof wd);
    memset(&cd, 0, sizeof cd);

    /* The Collection Manager: items by tag and id and by index. */
    Collection coll = NewCollection();
    CHECK(coll != NULL && CountCollectionItems(coll) == 0);
    const char text[] = "hello";
    CHECK(AddCollectionItem(coll, 'abcd', 1, 6, text) == noErr);
    CHECK(AddCollectionItem(coll, 'abcd', 2, 3, "xy") == noErr && CountCollectionItems(coll) == 2);
    char buf[16] = { 0 };
    SInt32 size = 4; /* room for only four */
    CHECK(GetCollectionItem(coll, 'abcd', 1, &size, buf) == noErr && size == 6 && !memcmp(buf, "hell", 4) && !buf[4]);
    size = 0;
    CHECK(GetCollectionItem(coll, 'abcd', 1, &size, NULL) == noErr && size == 6);
    SInt32 index = 0, attrs = -1;
    CHECK(GetCollectionItemInfo(coll, 'abcd', 2, &index, &size, &attrs) == noErr && index == 2 && size == 3);
    OSType tag = 0;
    SInt32 id = 0;
    CHECK(GetIndexedCollectionItemInfo(coll, 1, &tag, &id, &size, &attrs) == noErr && tag == 'abcd' && id == 1);
    CHECK(ReplaceIndexedCollectionItem(coll, 1, 2, "Z") == noErr);
    size = sizeof buf;
    CHECK(GetIndexedCollectionItem(coll, 1, &size, buf) == noErr && size == 2 && buf[0] == 'Z');
    CHECK(GetCollectionItem(coll, 'abcd', 9, &size, buf) == collectionItemNotFoundErr);
    CHECK(GetIndexedCollectionItem(coll, 5, &size, buf) == collectionIndexRangeErr);
    Collection copy = CloneCollection(coll);
    CHECK(copy != NULL && CountCollectionItems(copy) == 2);
    CHECK(RemoveCollectionItem(coll, 'abcd', 1) == noErr && CountCollectionItems(coll) == 1);
    DisposeCollection(copy);
    DisposeCollection(coll);

    /* A window of the program's own definition, no resource: made by
     * CreateCustomWindow, drawn and hit by the procedure. */
    WindowDefSpec ws = { kWindowDefProcPtr, { NewWindowDefUPP(my_wdef) } };
    WindowRef w = NULL;
    CHECK(CreateCustomWindow(&ws, kDocumentWindowClass, kWindowStandardDocumentAttributes, &wdef_rect, &w) == noErr);
    CHECK(w != NULL && wd.news >= 1 && wd.calcs >= 1);
    ShowWindow(w); /* (a Carbon window starts hidden) */
    SetPort(w);
    Point inside = { 100, 100 };
    WindowRef found = NULL;
    CHECK(FindWindow(inside, &found) == inContent && found == w);
    CHECK(wd.hits >= 1);
    WindowDefSpec bad = { 77, { NULL } };
    WindowRef none = (WindowRef)1;
    CHECK(CreateCustomWindow(&bad, kDocumentWindowClass, 0, &wdef_rect, &none) == paramErr && none == (WindowRef)1);

    /* The same without a custom definition. */
    WindowRef plain = NULL;
    CHECK(CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &wdef_rect, &plain) == noErr);
    CHECK(plain != NULL && plain != w);
    DisposeWindow(plain);

    /* A control of the program's own definition, its settings from a
     * Collection (numbers big-endian, as the Toolbox reads them). */
    Collection init = NewCollection();
    uint32_t v = be32(7), mn = be32(1), mx = be32(9), rc = be32(0x1234);
    CHECK(AddCollectionItem(init, kControlCollectionTagValue, 0, 4, &v) == noErr);
    CHECK(AddCollectionItem(init, kControlCollectionTagMinimum, 0, 4, &mn) == noErr);
    CHECK(AddCollectionItem(init, kControlCollectionTagMaximum, 0, 4, &mx) == noErr);
    CHECK(AddCollectionItem(init, kControlCollectionTagRefCon, 0, 4, &rc) == noErr);
    CHECK(AddCollectionItem(init, kControlCollectionTagTitle, 0, 5, "Hello") == noErr);
    ControlDefSpec cs = { kControlDefProcPtr, { NewControlDefUPP(my_cdef) } };
    Rect cr = { 10, 10, 30, 90 };
    ControlRef ctl = NULL;
    CHECK(CreateCustomControl(w, &cr, &cs, init, &ctl) == noErr && ctl != NULL);
    CHECK(cd.msgs & (1u << initCntl));
    CHECK(GetControlValue(ctl) == 7 && GetControlMinimum(ctl) == 1 && GetControlMaximum(ctl) == 9);
    Point pt = { 20, 20 };
    CHECK(TestControl(ctl, pt) == 12 && cd.tests >= 1);
    Rect best;
    SInt16 base = 0;
    CHECK(GetBestControlRect(ctl, &best, &base) == noErr && best.right - best.left == 77 && base == 5);
    DisposeControl(ctl);
    CHECK(cd.msgs & (1u << dispCntl));
    /* without settings */
    CHECK(CreateCustomControl(w, &cr, &cs, NULL, &ctl) == noErr && ctl != NULL && GetControlMaximum(ctl) == 0);
    DisposeControl(ctl);
    ControlDefSpec badc = { 5, { NULL } };
    CHECK(CreateCustomControl(w, &cr, &badc, NULL, &ctl) == paramErr && ctl == NULL);
    DisposeCollection(init);

    DisposeWindow(w);
    CHECK(wd.disposes == 1);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* CustomGetFile and CustomPutFile */

static struct {
    int first, last, nulls, items, filters, modals, activations;
    SInt16 last_item;
    void *data[8];
    int ndata;
    Boolean hidden_a, hidden_b, hid_seen_ioname;
    char answer[1024], dir[1024];
    int hit_result;
    DialogRef dialog;
    Boolean cancel;
    const char *prompt_seen;
} sf;

static void note_data(void *p)
{
    if (sf.ndata < 8)
        sf.data[sf.ndata++] = p;
}

/* Hides what is not called keep...; sees the file's name in the pb. */
static Boolean sf_file_filter(CInfoPBRec *pb, void *yd)
{
    note_data(yd);
    sf.filters++;
    const unsigned char *n = pb->hFileInfo.ioNamePtr;
    sf.hid_seen_ioname = n && n[0] > 0;
    return !(n && n[0] >= 4 && !memcmp(n + 1, "keep", 4));
}

static SInt16 sf_hook(SInt16 item, DialogRef d, void *yd)
{
    note_data(yd);
    sf.dialog = d;
    sf.last_item = item;
    if (item == sfHookFirstCall)
        sf.first++;
    else if (item == sfHookLastCall)
        sf.last++;
    else if (item == sfHookNullEvent)
        sf.nulls++;
    else
        sf.items++;
    return item == 12 ? 1 : item; /* item 12 asks for Open */
}

static void sf_activate(DialogRef d, SInt16 item, Boolean activating, void *yd)
{
    (void)d, (void)item, (void)activating;
    note_data(yd);
    sf.activations++;
}

static Boolean sf_modal(DialogRef d, EventRecord *ev, SInt16 *hit, void *yd)
{
    (void)d;
    note_data(yd);
    sf.modals++;
    if (sf.modals > 1)
        return false; /* later idles get the hook's null event */
    *hit = 11; /* an item of the program's: the hook is told */
    return ev != NULL;
}

static bool sf_answer(const machine_file_request *rq, char *path, size_t pathsize, void *ctx)
{
    (void)rq, (void)ctx;
    char a[1100], b[1100];
    snprintf(a, sizeof a, "%s/keep.txt", sf.dir);
    snprintf(b, sizeof b, "%s/other.txt", sf.dir);
    sf.hidden_a = machine_file_filtered(a);
    sf.hidden_b = machine_file_filtered(b);
    machine_file_idle();
    machine_file_idle();
    sf.hit_result = machine_file_item_hit(12, NULL);
    if (sf.cancel)
        return false;
    snprintf(path, pathsize, "%s", sf.answer);
    return true;
}

void fm_grant(const char *path, bool tree); /* the File Manager's: the panel's folder is the program's */

const char *sdk_test_custom_file(const char *dir)
{
    BBAttachToMachine();
    fm_grant(dir, true);
    memset(&sf, 0, sizeof sf);
    snprintf(sf.dir, sizeof sf.dir, "%s", dir);
    snprintf(sf.answer, sizeof sf.answer, "%s/keep.txt", dir);
    for (int i = 0; i < 2; i++) {
        char path[1100];
        snprintf(path, sizeof path, "%s/%s", dir, i ? "other.txt" : "keep.txt");
        FILE *f = fopen(path, "w");
        CHECK(f != NULL);
        fputs("x", f);
        fclose(f);
    }
    int mine = 0; /* the program's own data, a host pointer */
    FileFilterYDUPP ff = NewFileFilterYDUPP(sf_file_filter);
    DlgHookYDUPP hook = NewDlgHookYDUPP(sf_hook);
    ModalFilterYDUPP mf = NewModalFilterYDUPP(sf_modal);
    ActivateYDUPP act = NewActivateYDUPP(sf_activate);
    CHECK(ff && hook && mf && act);
    Point where = { 80, 80 };
    const OSType types[1] = { 'TEXT' };
    SInt16 order[3] = { 2, 10, 11 };

    /* The host's panel with the program's procedures (stdfile native): the
     * classic dialog's are StandardFileClassic's. */
    machine_set_stdfile_mode(MACHINE_STDFILE_NATIVE);
    machine_set_file_handler(sf_answer, NULL);
    StandardFileReply reply;
    memset(&reply, 0xAA, sizeof reply);
    CustomGetFile(ff, 1, types, &reply, 0, where, hook, mf, order, act, &mine);
    machine_set_file_handler(NULL, NULL);
    CHECK(reply.sfGood && reply.sfFile.name[0] == 8 && !memcmp(reply.sfFile.name + 1, "keep.txt", 8));
    /* every procedure got the program's own pointer */
    CHECK(sf.ndata >= 6);
    for (int i = 0; i < sf.ndata; i++)
        CHECK(sf.data[i] == &mine);
    CHECK(sf.first == 1 && sf.last == 1 && sf.nulls >= 1 && sf.items >= 1);
    CHECK(sf.filters == 2 && !sf.hidden_a && sf.hidden_b && sf.hid_seen_ioname);
    CHECK(sf.modals >= 1); /* the idle's null event went to the modal filter, its item to the hook */
    CHECK(sf.dialog != NULL);
    CHECK(sf.hit_result == 1); /* the hook's answer to item 12 */

    /* Cancelled: the hook sees the Cancel button (2) before the end. */
    memset(&sf, 0, sizeof sf);
    sf.cancel = true;
    snprintf(sf.dir, sizeof sf.dir, "%s", dir);
    machine_set_file_handler(sf_answer, NULL);
    memset(&reply, 0, sizeof reply);
    CustomGetFile(NULL, 0, NULL, &reply, 0, where, hook, NULL, NULL, NULL, &mine);
    machine_set_file_handler(NULL, NULL);
    CHECK(!reply.sfGood && sf.first == 1 && sf.last == 1);
    CHECK(sf.filters == 0 && sf.modals == 0);

    /* The save side. */
    sf.cancel = false;
    snprintf(sf.answer, sizeof sf.answer, "%s/saved.txt", dir);
    machine_set_file_handler(sf_answer, NULL);
    memset(&reply, 0, sizeof reply);
    sf.first = sf.last = 0;
    CustomPutFile(P("\x05" "Save:"), P("\x08" "Untitled"), &reply, 0, where, hook, NULL, NULL, NULL, &mine);
    machine_set_file_handler(NULL, NULL);
    CHECK(reply.sfGood && reply.sfFile.name[0] == 9 && !memcmp(reply.sfFile.name + 1, "saved.txt", 9));
    CHECK(sf.first == 1 && sf.last == 1);

    /* A procedure that is not the SDK's is refused. */
    memset(&reply, 0xAA, sizeof reply);
    CustomGetFile(NULL, 0, NULL, &reply, 0, where, (DlgHookYDUPP)(uintptr_t)0x1234, NULL, NULL, NULL, NULL);
    CHECK(!reply.sfGood);
    DisposeFileFilterYDUPP(ff);
    DisposeDlgHookYDUPP(hook);
    DisposeModalFilterYDUPP(mf);
    DisposeActivateYDUPP(act);
    machine_set_stdfile_mode(MACHINE_STDFILE_AUTO);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* The Swift overlay's closures, called by the Toolbox */

const char *sdk_test_swift_closures(void *filter, void *sound_callback, int *heard, void *modifier, int *init_seen)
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
    /* a Swift closure as a modifier hears initCmd with the init value */
    CHECK(SndAddModifier(chan, (SndModifierUPP)modifier, 0, 55) == noErr && *init_seen == 55);
    CHECK(SndDisposeChannel(chan, true) == noErr);
    return NULL;
}
