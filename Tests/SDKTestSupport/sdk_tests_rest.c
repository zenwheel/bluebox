/*
 * The native SDK's tests for M11's leftovers (sdk_tests_rest.h): OTAlloc
 * and the rest of Open Transport's option management, the Sound Manager's
 * formats, converter, recording and preferences, the print job's idle
 * procedure and the Invoke calls.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "BlueBoxSDK.h"
#include "machine.h"
#include "sdk_tests_rest.h"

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
/* Open Transport: OTAlloc, OTRcvUDErr, the time stamps */

/* The size OTAlloc gives a field from a limit the endpoint says. */
static OTByteCount expected(OTDataSize v, OTByteCount none, bool data)
{
    if (data && v <= 0)
        v = 4096;
    return v > 0 ? (v > 65536 ? 65536 : (OTByteCount)v) : none;
}

const char *sdk_test_ot_alloc(void)
{
    BBAttachToMachine();
    CHECK(InitOpenTransport() == noErr);
    OSStatus err = -1;
    TEndpointInfo info;
    EndpointRef ep = OTOpenEndpoint(OTCreateConfiguration(kUDPName), 0, &info, &err);
    CHECK(ep != NULL && err == kOTNoError);

    /* Every field's buffer, sized from the endpoint. */
    TUnitData *ud = OTAlloc(ep, T_UNITDATA, T_ALL, &err);
    CHECK(ud != NULL && err == kOTNoError);
    CHECK(ud->addr.buf && ud->addr.maxlen == expected(info.addr, 16, false) && ud->addr.len == 0);
    CHECK(ud->opt.buf && ud->opt.maxlen == expected(info.options, 1024, false));
    CHECK(ud->udata.buf && ud->udata.maxlen == expected(info.tsdu, 1024, true));
    CHECK(OTFree(ud, T_UNITDATA) == kOTNoError);

    /* Only the fields asked for; a record with none; a type that is not. */
    TCall *call = OTAlloc(ep, T_CALL, T_ADDR, &err);
    CHECK(call && err == kOTNoError && call->addr.buf && !call->opt.buf && !call->udata.buf);
    CHECK(OTFree(call, T_CALL) == kOTNoError);
    TEndpointInfo *ti = OTAllocInContext(ep, T_INFO, T_ALL, &err, NULL);
    CHECK(ti && err == kOTNoError);
    CHECK(OTFree(ti, T_INFO) == kOTNoError);
    CHECK(OTAlloc(ep, 99, T_ALL, &err) == NULL && err == kOTNoStructureTypeErr);
    CHECK(OTFree(NULL, 99) == kOTNoStructureTypeErr);
    TUnitReply *rep = OTAlloc(NULL, T_UNITREPLY, T_ALL, &err); /* no endpoint: the plain sizes */
    CHECK(rep && rep->opt.maxlen == 1024 && rep->udata.maxlen == 1024);
    CHECK(OTFree(rep, T_UNITREPLY) == kOTNoError);

    /* The records work in the calls: a bind's address comes back... */
    TBind *bound = OTAlloc(ep, T_BIND, T_ADDR, &err);
    CHECK(bound && err == kOTNoError);
    CHECK(OTBind(ep, NULL, bound) == kOTNoError);
    CHECK(bound->addr.len == sizeof(InetAddress));
    InetAddress a;
    memcpy(&a, bound->addr.buf, sizeof a);
    CHECK(a.fAddressType == AF_INET_OT && bound->addr.maxlen == expected(info.addr, 16, false));

    /* ...and an option's value, in host order. */
    TOptMgmt *req = OTAlloc(ep, T_OPTMGMT, T_OPT, &err), *ret = OTAlloc(ep, T_OPTMGMT, T_OPT, &err);
    CHECK(req && ret && req->opt.buf && ret->opt.buf);
    TOption *o = (TOption *)req->opt.buf;
    o->len = kOTFourByteOptionSize;
    o->level = XTI_GENERIC;
    o->name = XTI_SNDBUF;
    o->status = 0;
    o->value[0] = 0;
    req->opt.len = kOTFourByteOptionSize;
    req->flags = T_CURRENT;
    CHECK(OTOptionManagement(ep, req, ret) == kOTNoError);
    o = OTFindOption(ret->opt.buf, ret->opt.len, XTI_GENERIC, XTI_SNDBUF);
    CHECK(o && o->value[0] > 0 && o->value[0] < 0x01000000);
    CHECK(OTFree(req, T_OPTMGMT) == kOTNoError && OTFree(ret, T_OPTMGMT) == kOTNoError);

    /* No datagram error waits. */
    TUDErr *uderr = OTAlloc(ep, T_UDERROR, T_ALL, &err);
    CHECK(uderr && uderr->addr.buf && uderr->opt.buf);
    CHECK(OTRcvUDErr(ep, uderr) == kOTNoUDErrErr);
    CHECK(OTRcvUDErr(ep, NULL) == kOTNoUDErrErr);
    CHECK(OTFree(uderr, T_UDERROR) == kOTNoError);
    CHECK(OTFree(bound, T_BIND) == kOTNoError);
    CHECK(OTCloseProvider(ep) == kOTNoError);

    /* Time stamps: the later first. */
    OTTimeStamp later = 5000, earlier = 2000, delta = 0;
    CHECK(OTSubtractTimeStamps(&delta, &later, &earlier) == &delta && delta == 3000);
    CHECK(OTTimeStampInMicroseconds(&delta) == 3000 && OTTimeStampInMilliseconds(&delta) == 3);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* Printing: the job's idle procedure, the Invoke calls, the driver calls */

static int idles, pages;

static void my_idle(void) { idles++; }

static bool count_pages(const machine_print_job *job, void *ctx)
{
    (void)ctx;
    pages += job->npages;
    return true;
}

static THPrint init_given;

static TPPrDlg my_init(THPrint h)
{
    init_given = h;
    return PrJobInit(h);
}

const char *sdk_test_print_idle(void)
{
    BBAttachToMachine();
    idles = pages = 0;
    init_given = NULL;
    machine_set_print_handlers(count_pages, NULL, NULL);
    PrOpen();
    CHECK(PrLoadDriver() == noErr);
    PrNoPurge();
    PrPurge();
    THPrint h = (THPrint)NewHandleClear(sizeof(TPrint));
    PrintDefault(h);
    PrIdleUPP idle = NewPrIdleUPP(my_idle);
    CHECK(idle != NULL);
    (**h).prJob.pIdleProc = idle;

    /* Two pages: the idle procedure after each, as a driver spools. */
    TPPrPort port = PrOpenDoc(h, NULL, NULL);
    CHECK(port && PrError() == noErr);
    for (int i = 0; i < 2; i++) {
        PrOpenPage(port, NULL);
        Rect r = { 20, 20, 120, 220 };
        FrameRect(&r);
        PrClosePage(port);
        CHECK(idles == i + 1);
    }
    PrCloseDoc(port);
    CHECK(PrError() == noErr && pages == 2 && idles == 2);
    CHECK((**h).prJob.pIdleProc == idle);
    InvokePrIdleUPP(idle);
    CHECK(idles == 3);

    /* A host pointer left in the record is not called. */
    (**h).prJob.pIdleProc = (PrIdleUPP)(void *)&my_idle;
    port = PrOpenDoc(h, NULL, NULL);
    PrOpenPage(port, NULL);
    PrClosePage(port);
    PrCloseDoc(port);
    CHECK(idles == 3 && pages == 3);
    DisposePrIdleUPP(idle);

    /* The init procedure called as PrDlgMain would: the program's record. */
    PDlgInitUPP init = NewPDlgInitUPP(my_init);
    TPPrDlg d = InvokePDlgInitUPP(h, init);
    CHECK(d != NULL && init_given == h && GetPrDlgPrintRecord(d) == h);
    CHECK(InvokePDlgInitUPP(h, NULL) == NULL);
    DisposePDlgInitUPP(init);
    PrClose();
    DisposeHandle((Handle)h);
    machine_set_print_handlers(NULL, NULL, NULL);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* The scrap's promise keeper called directly */

static struct {
    int calls;
    ScrapFlavorType type;
    void *data;
} kept;

static OSStatus keeper(ScrapRef scrap, ScrapFlavorType type, void *data)
{
    (void)scrap;
    kept.calls++;
    kept.type = type;
    kept.data = data;
    return noErr;
}

const char *sdk_test_scrap_invoke(void)
{
    BBAttachToMachine();
    memset(&kept, 0, sizeof kept);
    ScrapRef scrap = NULL;
    CHECK(GetCurrentScrap(&scrap) == noErr);
    ScrapPromiseKeeperUPP upp = NewScrapPromiseKeeperUPP(keeper);
    int marker = 0;
    CHECK(InvokeScrapPromiseKeeperUPP(scrap, 'TEXT', &marker, upp) == noErr);
    CHECK(kept.calls == 1 && kept.type == 'TEXT' && kept.data == &marker);
    CHECK(InvokeScrapPromiseKeeperUPP(scrap, 'TEXT', NULL, NULL) == paramErr);
    DisposeScrapPromiseKeeperUPP(upp);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* The Sound Manager's formats, converter and preferences */

static int sound_calls;
static void snd_cb(SndChannelPtr chan, SndCommand *cmd)
{
    (void)chan;
    sound_calls += cmd->param1;
}
static void snd_db(SndChannelPtr chan, SndDoubleBufferPtr b)
{
    (void)chan;
    sound_calls += (int)b->dbNumFrames;
}
static void snd_fp(SndChannelPtr chan)
{
    (void)chan;
    sound_calls += 100;
}

/* The fill procedure: chunks of 100 frames of 16-bit samples, then no more. */
static struct {
    int given, chunks;
    SoundComponentData scd;
    int16_t samples[100];
} fill;

static Boolean my_fill(SoundComponentDataPtr *data, void *refCon)
{
    if (refCon != &fill || fill.given == fill.chunks)
        return false;
    fill.given++;
    for (int i = 0; i < 100; i++) /* 'twos': big-endian */
        fill.samples[i] = (int16_t)(((0x40 + fill.given) << 8 | (0x40 + fill.given)) & 0xFFFF);
    fill.scd = (SoundComponentData){ 0, k16BitBigEndianFormat, 1, 16, rate22050hz, 100, (UInt8 *)fill.samples, 0 };
    *data = &fill.scd;
    return true;
}

const char *sdk_test_sound_formats(void)
{
    BBAttachToMachine();

    /* The Invoke calls reach the program's procedures. */
    sound_calls = 0;
    SndCallBackUPP cb = NewSndCallBackUPP(snd_cb);
    SndCommand cmd = { callBackCmd, 5, 0 };
    InvokeSndCallBackUPP(NULL, &cmd, cb);
    SndDoubleBackUPP db = NewSndDoubleBackUPP(snd_db);
    SndDoubleBuffer buf = { 20, 0, { 0, 0 }, { 0 } };
    InvokeSndDoubleBackUPP(NULL, &buf, db);
    FilePlayCompletionUPP fp = NewFilePlayCompletionUPP(snd_fp);
    InvokeFilePlayCompletionUPP(NULL, fp);
    CHECK(sound_calls == 125);
    DisposeSndCallBackUPP(cb);
    DisposeSndDoubleBackUPP(db);
    DisposeFilePlayCompletionUPP(fp);

    /* Rates, compression information and names. */
    CHECK(UnsignedFixedMulDiv(rate44khz, 0x00010000u, 0x00020000u) == rate22050hz);
    CHECK(MACEVersion().majorRev == 3);
    CompressionInfo ci;
    CHECK(GetCompressionInfo(fixedCompression, kMACE3Compression, 1, 8, &ci) == noErr);
    CHECK(ci.format == kMACE3Compression && ci.samplesPerPacket == 6 && ci.bytesPerPacket == 2);
    CHECK(GetCompressionInfo(fixedCompression, kIMACompression, 2, 16, &ci) == noErr);
    CHECK(ci.samplesPerPacket == 64 && ci.bytesPerPacket == 34 && ci.recordSize == (long)sizeof ci);
    CHECK(GetCompressionInfo(notCompressed, 0, 1, 16, &ci) == noErr && ci.format == k16BitBigEndianFormat);
    CHECK(GetCompressionInfo(fixedCompression, 'zzzz', 1, 16, &ci) == siInvalidCompression);
    Str255 name;
    CHECK(GetCompressionName(kMACE3Compression, name) == noErr && name[0] > 0);
    long v = 0;
    CHECK(SoundManagerGetInfo('zzzz', &v) == siUnknownInfoType);

    /* MACE 3:1 and back: a slow wave stays near itself; stereo leaves the
     * other channel's bytes alone; the state is carried. */
    enum { PACKETS = 100, SAMPLES = PACKETS * 6 };
    static UInt8 wave[SAMPLES], mace[PACKETS * 2], back[SAMPLES];
    for (int i = 0; i < SAMPLES; i++)
        wave[i] = (UInt8)(128 + ((i / 30) % 2 ? 40 : -40));
    StateBlock in_state, out_state;
    memset(&in_state, 0, sizeof in_state);
    memset(&out_state, 0, sizeof out_state);
    Comp3to1(wave, mace, PACKETS, &in_state, &out_state, 1, 1);
    int moved = 0;
    for (int i = 0; i < 64; i++)
        moved |= out_state.stateVar[i];
    CHECK(moved);
    Exp1to3(mace, back, PACKETS, NULL, NULL, 1, 1);
    long err_sum = 0;
    for (int i = 60; i < SAMPLES; i++)
        err_sum += abs((int)back[i] - (int)wave[i]);
    CHECK(err_sum / (SAMPLES - 60) < 24);
    static UInt8 stereo[SAMPLES * 2];
    memset(stereo, 0xAA, sizeof stereo);
    Exp1to6(mace, stereo, PACKETS / 2, NULL, NULL, 2, 2);
    for (int i = 0; i < (PACKETS / 2) * 6; i++)
        CHECK(stereo[i * 2] == 0xAA);

    /* A 'snd ' made by SetupSndHeader, parsed: buffer points into it. */
    Handle snd = NewHandle(0);
    SInt16 hlen = 0;
    CHECK(SetupSndHeader(snd, 1, rate22khz, 8, kSoundNotCompressed, 60, 100, &hlen) == noErr && hlen > 0);
    SetHandleSize(snd, hlen + 100);
    memset(*snd + hlen, 0x90, 100);
    SoundComponentData info;
    unsigned long frames = 0, offset = 0;
    CHECK(ParseSndHeader(snd, &info, &frames, &offset) == noErr);
    CHECK(info.format == k8BitOffsetBinaryFormat && info.numChannels == 1 && info.sampleSize == 8);
    CHECK(info.sampleRate == rate22khz && frames == 100 && offset == (unsigned long)hlen);
    CHECK(info.buffer == (UInt8 *)*snd + hlen && info.buffer[0] == 0x90);
    DisposeHandle(snd);

    /* The Sound Converter: 16-bit big-endian to 8-bit offset binary. */
    SoundComponentData from = { 0, k16BitBigEndianFormat, 1, 16, rate22050hz, 0, NULL, 0 };
    SoundComponentData to = { 0, k8BitOffsetBinaryFormat, 1, 8, rate22050hz, 0, NULL, 0 };
    SoundConverter sc = NULL;
    CHECK(SoundConverterOpen(&from, &to, &sc) == noErr && sc != NULL);
    SInt16 size = 0, chans = 0;
    OSType comp = 0;
    UnsignedFixed srat = 0;
    CHECK(SoundConverterGetInfo(sc, siSampleSize, &size) == noErr && size == 8);
    CHECK(SoundConverterGetInfo(sc, siNumberChannels, &chans) == noErr && chans == 1);
    CHECK(SoundConverterGetInfo(sc, siCompressionType, &comp) == noErr && comp == k8BitOffsetBinaryFormat);
    CHECK(SoundConverterGetInfo(sc, siSampleRate, &srat) == noErr && srat == rate22050hz);
    CHECK(SoundConverterSetInfo(sc, siRateConverterRollOffSlope, (void *)(uintptr_t)50) == noErr);
    CHECK(SoundConverterSetInfo(sc, siRateConverterRollOffSlope, (void *)(uintptr_t)10) == paramErr);
    unsigned long in_frames = 0, in_bytes = 0, out_bytes = 0;
    CHECK(SoundConverterGetBufferSizes(sc, 1000, &in_frames, &in_bytes, &out_bytes) == noErr);
    CHECK(in_frames == 500 && in_bytes == 1000 && out_bytes == 500);
    static UInt8 be16[200], out8[400];
    for (int i = 0; i < 100; i++)
        be16[i * 2] = 0x40, be16[i * 2 + 1] = 0x00;
    unsigned long out_frames = 0;
    CHECK(SoundConverterBeginConversion(sc) == noErr);
    CHECK(SoundConverterConvertBuffer(sc, be16, 100, out8, &out_frames, &out_bytes) == noErr);
    CHECK(out_frames == 100 && out_bytes == 100 && out8[0] == 0xC0 && out8[99] == 0xC0);
    CHECK(SoundConverterEndConversion(sc, out8, &out_frames, &out_bytes) == noErr && out_frames == 0);

    /* Filled by a native procedure: three chunks, then none; a small
     * buffer keeps what did not fit for the next call. */
    SoundConverterFillBufferDataUPP fill_upp = NewSoundConverterFillBufferDataUPP(my_fill);
    memset(&fill, 0, sizeof fill);
    fill.chunks = 3;
    SoundComponentDataPtr given = NULL;
    CHECK(InvokeSoundConverterFillBufferDataUPP(&given, &fill, fill_upp) && given == &fill.scd);
    fill.given = 0;
    unsigned long written = 0, flags = 0;
    CHECK(SoundConverterBeginConversion(sc) == noErr);
    memset(out8, 0, sizeof out8);
    CHECK(SoundConverterFillBuffer(sc, fill_upp, &fill, out8, sizeof out8, &written, &out_frames, &flags) == noErr);
    CHECK(written == 300 && out_frames == 300 && (flags & kSoundConverterDidntFillBuffer));
    CHECK(out8[0] == 0xC1 && out8[100] == 0xC2 && out8[299] == 0xC3);
    memset(&fill, 0, sizeof fill);
    fill.chunks = 1;
    CHECK(SoundConverterBeginConversion(sc) == noErr);
    CHECK(SoundConverterFillBuffer(sc, fill_upp, &fill, out8, 60, &written, &out_frames, &flags) == noErr);
    CHECK(written == 60 && (flags & kSoundConverterHasLeftOverData) && !(flags & kSoundConverterDidntFillBuffer));
    CHECK(SoundConverterFillBuffer(sc, fill_upp, &fill, out8, 60, &written, &out_frames, &flags) == noErr);
    CHECK(written == 40 && !(flags & kSoundConverterHasLeftOverData));
    DisposeSoundConverterFillBufferDataUPP(fill_upp);
    CHECK(SoundConverterClose(sc) == noErr);
    CHECK(SoundConverterClose(sc) == paramErr);

    /* At half the rate: about half the frames. */
    SoundComponentData half = { 0, k16BitBigEndianFormat, 1, 16, rate22050hz / 2, 0, NULL, 0 };
    CHECK(SoundConverterOpen(&from, &half, &sc) == noErr);
    static UInt8 big[2000], halved[2000];
    memset(big, 0, sizeof big);
    CHECK(SoundConverterBeginConversion(sc) == noErr);
    CHECK(SoundConverterConvertBuffer(sc, big, 1000, halved, &out_frames, &out_bytes) == noErr);
    CHECK(out_frames >= 495 && out_frames <= 502 && out_bytes == out_frames * 2);
    CHECK(SoundConverterClose(sc) == noErr);

    /* A sound component's preferences, kept and read back. */
    Handle settings = NewHandle(4);
    memcpy(*settings, "\x01\x02\x03\x04", 4);
    CHECK(SetSoundPreference('tEsT', P("\x07Testing"), settings) == noErr);
    memcpy(*settings, "\x05\x06\x07\x08\x09", 4);
    CHECK(SetSoundPreference('tEsT', P("\x07Testing"), settings) == noErr); /* replaced */
    Handle got = NewHandle(0);
    Str255 kept_as;
    CHECK(GetSoundPreference('tEsT', kept_as, got) == noErr);
    CHECK(GetHandleSize(got) == 4 && !memcmp(*got, "\x05\x06\x07\x08", 4));
    CHECK(kept_as[0] == 7 && !memcmp(kept_as + 1, "Testing", 7));
    CHECK(GetSoundPreference('nOnE', kept_as, got) == resNotFound);
    DisposeHandle(got);
    DisposeHandle(settings);
    BBDetachFromMachine();
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* Recording (headless: silence) and AIFF */

static char answer[1024];

static bool answer_file(const machine_file_request *rq, char *path, size_t pathsize, void *ctx)
{
    (void)rq, (void)ctx;
    snprintf(path, pathsize, "%s", answer);
    return true;
}

static struct {
    int interrupts, completions, filter_calls;
    bool outside;
    SPBPtr seen;
    Ptr lo, hi;
} heard;

static void my_interrupt(SPBPtr pb, Ptr data, SInt16 peak, long sampleSize)
{
    (void)peak;
    heard.interrupts++;
    heard.seen = pb;
    if (sampleSize != 16 || data < heard.lo || data >= heard.hi)
        heard.outside = true;
    else
        data[0] = 0x7F; /* changed here: back in the recording */
}

static void my_completion(SPBPtr pb)
{
    heard.completions++;
    heard.seen = pb;
}

/* SndRecord's dialog: Record, then (later) Stop, then Save. */
static Boolean record_filter(DialogRef d, EventRecord *e, SInt16 *item)
{
    (void)d, (void)e;
    int n = ++heard.filter_calls;
    if (n == 1)
        *item = 3; /* Record */
    else if (n == 400)
        *item = 4; /* Stop */
    else if (n > 400)
        *item = n < 2000 ? 1 : 2; /* Save; Cancel if nothing was recorded */
    else
        return false;
    return true;
}

const char *sdk_test_recording(const char *dir)
{
    BBAttachToMachine();
    memset(&heard, 0, sizeof heard);
    NumVersion ver = SPBVersion();
    CHECK(ver.majorRev == 3);
    Str255 name;
    Handle icon = NULL;
    CHECK(SPBGetIndexedDevice(1, name, &icon) == noErr);
    CHECK(name[0] == 8 && !memcmp(name + 1, "Built-in", 8));
    CHECK(icon && GetHandleSize(icon) == 256);
    DisposeHandle(icon);
    CHECK(SPBGetIndexedDevice(2, name, NULL) == siBadSoundInDevice);

    long ref = 0;
    CHECK(SPBOpenDevice(NULL, siWritePermission, &ref) == noErr && ref != 0);
    CHECK(SPBOpenDevice(P("\x05Other"), siReadPermission, NULL) == siBadDeviceName);
    UnsignedFixed rate = 0;
    CHECK(SPBGetDeviceInfo(ref, siSampleRate, &rate) == noErr && rate == rate22khz);
    SoundInfoList rates = { 0, NULL };
    CHECK(SPBGetDeviceInfo(ref, siSampleRateAvailable, &rates) == noErr && rates.count == 6 && rates.infoHandle);
    UnsignedFixed r0;
    memcpy(&r0, *rates.infoHandle, 4);
    CHECK(r0 == rate11khz);
    DisposeHandle(rates.infoHandle);
    SInt16 bits = 16, meter[2] = { -1, -1 };
    CHECK(SPBSetDeviceInfo(ref, siSampleSize, &bits) == noErr);
    bits = 0;
    CHECK(SPBGetDeviceInfo(ref, siSampleSize, &bits) == noErr && bits == 16);
    bits = 12;
    CHECK(SPBSetDeviceInfo(ref, siSampleSize, &bits) == siInvalidSampleSize);
    CHECK(SPBGetDeviceInfo(ref, siLevelMeterOnOff, meter) == noErr && meter[0] >= 0 && meter[1] >= 0);
    CHECK(SPBGetDeviceInfo(ref, siDeviceName, name) == noErr && name[0] == 8);
    Handle sources = NULL;
    CHECK(SPBGetDeviceInfo(ref, siInputSourceNames, &sources) == noErr && sources && GetHandleSize(sources) > 2);
    DisposeHandle(sources);
    CHECK(SPBGetDeviceInfo(ref, 'zzzz', name) == siUnknownInfoType);
    long bytes = 1000;
    CHECK(SPBMillisecondsToBytes(ref, &bytes) == noErr && bytes > 44000 && bytes < 45000);
    CHECK(SPBBytesToMilliseconds(ref, &bytes) == noErr && bytes >= 999 && bytes <= 1000);

    /* A recording into the program's buffer, each piece seen (and changed)
     * by a native interrupt routine where it lies. */
    enum { N = 4000 };
    static char buffer[N];
    memset(buffer, 0x55, sizeof buffer);
    heard.lo = buffer;
    heard.hi = buffer + N;
    SPB spb;
    memset(&spb, 0, sizeof spb);
    spb.inRefNum = ref;
    spb.count = N;
    spb.bufferLength = N;
    spb.bufferPtr = buffer;
    spb.interruptRoutine = NewSIInterruptUPP(my_interrupt);
    spb.userLong = (long)(uintptr_t)&heard;
    CHECK(SPBRecord(&spb, false) == noErr);
    CHECK(spb.error == noErr && spb.count == N && spb.milliseconds >= 85 && spb.milliseconds <= 95);
    CHECK(heard.interrupts >= 1 && !heard.outside && heard.seen == &spb);
    CHECK(buffer[0] == 0x7F && buffer[N - 1] == 0); /* silence, the routine's mark kept */

    /* Asynchronous: back at once, the completion later. */
    memset(buffer, 0x55, sizeof buffer);
    spb.count = 2000;
    spb.milliseconds = 0; /* (the last recording's: the longer would be taken) */
    spb.interruptRoutine = NULL;
    spb.completionRoutine = NewSICompletionUPP(my_completion);
    heard.seen = NULL;
    CHECK(SPBRecord(&spb, true) == noErr);
    CHECK(spb.error == 1); /* in progress */
    for (int i = 0; i < 400000 && !heard.completions; i++)
        TickCount();
    CHECK(heard.completions == 1 && heard.seen == &spb && spb.error == noErr && spb.count == 2000);
    CHECK(buffer[0] == 0 && buffer[1999] == 0 && buffer[2000] == 0x55);
    SInt16 status = -1;
    unsigned long total = 1, done = 0;
    CHECK(SPBGetRecordingStatus(ref, &status, NULL, &total, &done, NULL, NULL) == noErr && status == 0);

    /* Into an AIFF file after SetupAIFFHeader's header, parsed back. */
    snprintf(answer, sizeof answer, "%s/recorded.aiff", dir);
    machine_set_file_handler(answer_file, NULL);
    StandardFileReply reply;
    memset(&reply, 0, sizeof reply);
    StandardPutFile(P("\x05Save:"), P("\x08Untitled"), &reply);
    machine_set_file_handler(NULL, NULL);
    CHECK(reply.sfGood);
    CHECK(FSpCreate(&reply.sfFile, 'BBox', 'AIFF', smSystemScript) == noErr);
    SInt16 file = 0;
    CHECK(FSpOpenDF(&reply.sfFile, fsRdWrPerm, &file) == noErr);
    CHECK(SetupAIFFHeader(file, 1, rate22khz, 16, kSoundNotCompressed, 1000, 500) == noErr);
    memset(&spb, 0, sizeof spb);
    spb.inRefNum = ref;
    spb.count = 1000;
    CHECK(SPBRecordToFile(file, &spb, false) == noErr && spb.count == 1000);
    CHECK(SetFPos(file, fsFromStart, 0) == noErr);
    SoundComponentData info;
    unsigned long frames = 0, offset = 0;
    CHECK(ParseAIFFHeader(file, &info, &frames, &offset) == noErr);
    CHECK(info.numChannels == 1 && info.sampleSize == 16 && frames == 500 && offset > 0 && info.buffer == NULL);
    long eof = 0;
    CHECK(GetEOF(file, &eof) == noErr && eof == (long)offset + 1000);
    FSClose(file);
    CHECK(SPBCloseDevice(ref) == noErr);

    /* SndRecord's own dialog, driven by a filter: a 'snd ' comes back. */
    ModalFilterUPP filter = NewModalFilterUPP(record_filter);
    Point corner = { 0, 0 };
    SndListHandle recorded = NULL;
    OSErr rec_err = SndRecord(filter, corner, siGoodQuality, &recorded);
    CHECK(rec_err == noErr && recorded && GetHandleSize(recorded) > 42);
    long at = 0;
    CHECK(GetSoundHeaderOffset(recorded, &at) == noErr && at > 0);
    DisposeHandle(recorded);
    CHECK(SndRecord(filter, corner, 'zzzz', &recorded) == siUnknownQuality);
    DisposeModalFilterUPP(filter);
    BBDetachFromMachine();
    return NULL;
}
