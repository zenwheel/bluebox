/*
 * The Sound Input Manager for native programs (BlueBoxSDK_Sound.h,
 * docs/SDK.md): sound_input.c's one device, its recordings made in guest
 * memory and copied into the program's host buffer as they come.
 *
 * A recording's guest SPB is ours, pointing at a guest buffer of the
 * program's buffer's length, with natives of ours as its interrupt and
 * completion routines: the interrupt routine copies each new piece into
 * the program's buffer (and calls the program's own interrupt routine on
 * it there, copying back what that changed); the completion routine of an
 * asynchronous recording copies the SPB's results back, calls the
 * program's, and lets the guest copies go.  The program's routines are
 * plain host functions.
 */
#include <stdlib.h>
#include <string.h>

#include "sdk_internal.h"

uint32_t sound_input_recorded(void); /* sound_input.c */

/* SPB (guest, two-byte alignment): inRefNum 0, count 4, milliseconds 8,
 * bufferLength 12, bufferPtr 16, completionRoutine 20, interruptRoutine
 * 24, userLong 28, error 32, unused1 34. */
enum { SPB_inRefNum = 0, SPB_count = 4, SPB_milliseconds = 8, SPB_bufferLength = 12, SPB_bufferPtr = 16,
       SPB_completionRoutine = 20, SPB_interruptRoutine = 24, SPB_error = 32, SPB_SIZE = 38 };

enum { MAX_RECORDINGS = 4 };
static struct {
    bool used;
    SPBPtr host;
    gaddr g, buffer;
    uint32_t seen; /* sound_input_recorded() when the last piece was copied */
} recs[MAX_RECORDINGS];
static gaddr completion_stub, interrupt_stub;

static int rec_of(gaddr g)
{
    for (int i = 0; i < MAX_RECORDINGS; i++)
        if (recs[i].used && recs[i].g == g)
            return i;
    return -1;
}

static void rec_free(int i)
{
    if (recs[i].buffer)
        tb_DisposePtr(recs[i].buffer);
    if (recs[i].g)
        tb_DisposePtr(recs[i].g);
    memset(&recs[i], 0, sizeof recs[i]);
}

/* The SPB's results into the program's, and the rest of the recording into
 * its buffer. */
static void rec_finish(int i)
{
    SPBPtr h = recs[i].host;
    gaddr g = recs[i].g;
    h->count = rd32(g + SPB_count);
    h->milliseconds = rd32(g + SPB_milliseconds);
    h->error = (OSErr)rd16(g + SPB_error);
    if (h->bufferPtr && recs[i].buffer) {
        unsigned long n = h->count < h->bufferLength ? h->count : h->bufferLength;
        gget(h->bufferPtr, recs[i].buffer, (uint32_t)n);
    }
}

/* Register based: the SPB in A0, the piece in A1, the peak in D0.W, the
 * sample size in D1.L. */
static void interrupt_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    int i = rec_of(c->a[0]);
    if (i < 0)
        return;
    gaddr at = c->a[1];
    SInt16 peak = (SInt16)(c->d[0] & 0xFFFF);
    long size = (long)(int32_t)c->d[1];
    uint32_t done = sound_input_recorded();
    uint32_t n = done - recs[i].seen;
    recs[i].seen = done;
    SPBPtr h = recs[i].host;
    sdk_owner saved;
    if (h->bufferPtr && recs[i].buffer && at >= recs[i].buffer) {
        uint32_t off = at - recs[i].buffer;
        if (off >= h->bufferLength)
            return;
        if (n > h->bufferLength - off)
            n = (uint32_t)(h->bufferLength - off);
        gget(h->bufferPtr + off, at, n);
        if (h->interruptRoutine) {
            saved = sdk_callback_enter();
            h->interruptRoutine(h, h->bufferPtr + off, peak, size);
            sdk_callback_leave(saved);
            gput(at, h->bufferPtr + off, n);
        }
    } else if (h->interruptRoutine && n) { /* the device's own buffer */
        char *piece = malloc(n);
        if (!piece)
            return;
        gget(piece, at, n);
        saved = sdk_callback_enter();
        h->interruptRoutine(h, piece, peak, size);
        sdk_callback_leave(saved);
        free(piece);
    }
}

/* Pascal (SPBPtr): an asynchronous recording is done. */
static void completion_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    uint32_t ret = cpu_pop32(c);
    int i = rec_of(cpu_pop32(c));
    if (i >= 0) {
        rec_finish(i);
        SPBPtr h = recs[i].host;
        rec_free(i);
        if (h->completionRoutine) {
            sdk_owner saved = sdk_callback_enter();
            h->completionRoutine(h);
            sdk_callback_leave(saved);
        }
    }
    cpu_push32(c, ret);
}

static OSErr record(const char *name, SInt16 fRefNum, bool to_file, SPBPtr h, Boolean async)
{
    if (!h)
        return paramErr;
    if (!completion_stub) {
        completion_stub = native_register(completion_native, "native SICompletionUPP", 0);
        interrupt_stub = native_register(interrupt_native, "native SIInterruptUPP", 0);
    }
    if (h->bufferLength > 0x40000000u || h->count > 0xFFFFFFFFu || h->milliseconds > 0xFFFFFFFFu)
        return siNoBufferSpecified;
    for (int i = 0; i < MAX_RECORDINGS; i++) /* the program's SPB used again: the last is over */
        if (recs[i].used && recs[i].host == h)
            rec_free(i);
    int i = -1;
    for (int k = 0; k < MAX_RECORDINGS && i < 0; k++)
        if (!recs[k].used)
            i = k;
    if (i < 0)
        return siDeviceBusyErr;
    sdk_frame f;
    sdk_enter(&f, name);
    recs[i].used = true;
    recs[i].host = h;
    recs[i].g = tb_NewPtr(SPB_SIZE + 2, false, true);
    bool buffered = !to_file && h->bufferPtr && h->bufferLength;
    if (buffered)
        recs[i].buffer = tb_NewPtr((int32_t)h->bufferLength, false, false);
    gaddr g = recs[i].g;
    if (!g || (buffered && !recs[i].buffer)) {
        rec_free(i);
        sdk_leave(&f);
        return memFullErr;
    }
    recs[i].seen = 0;
    wr32(g + SPB_inRefNum, (uint32_t)h->inRefNum);
    wr32(g + SPB_count, (uint32_t)h->count);
    wr32(g + SPB_milliseconds, (uint32_t)h->milliseconds);
    wr32(g + SPB_bufferLength, buffered ? (uint32_t)h->bufferLength : 0);
    wr32(g + SPB_bufferPtr, recs[i].buffer);
    wr32(g + SPB_completionRoutine, async ? completion_stub : 0);
    wr32(g + SPB_interruptRoutine, buffered || h->interruptRoutine ? interrupt_stub : 0);
    OSErr err = to_file ? tb_SPBRecordToFile(fRefNum, g, async ? 1 : 0) : tb_SPBRecord(g, async ? 1 : 0);
    if (async && err == noErr && (i = rec_of(g)) >= 0) {
        h->error = (OSErr)rd16(g + SPB_error); /* in progress, unless it is done already */
    } else if ((i = rec_of(g)) >= 0) {
        rec_finish(i);
        rec_free(i);
    }
    sdk_leave(&f);
    return err;
}

OSErr SPBRecord(SPBPtr inParamPtr, Boolean asynchFlag) { return record("SPBRecord", 0, false, inParamPtr, asynchFlag); }

OSErr SPBRecordToFile(SInt16 fRefNum, SPBPtr inParamPtr, Boolean asynchFlag)
{
    return record("SPBRecordToFile", fRefNum, true, inParamPtr, asynchFlag);
}

/* ---------------------------------------------------------------------- */
/* Devices */

NumVersion SPBVersion(void)
{
    sdk_frame f;
    sdk_enter(&f, "SPBVersion");
    uint32_t v = (uint32_t)tb_SPBVersion();
    sdk_leave(&f);
    NumVersion n = { .majorRev = (UInt8)(v >> 24), .minorAndBugRev = (UInt8)(v >> 16), .stage = (UInt8)(v >> 8),
                     .nonRelRev = (UInt8)v };
    return n;
}

/* A guest handle's data as a new native handle (the guest's disposed of). */
static Handle native_copy(gaddr g)
{
    if (!g)
        return NULL;
    int32_t n = tb_GetHandleSize(g);
    Handle h = NewHandle(n > 0 ? n : 0);
    if (h && n > 0 && rd32(g))
        gget(*h, rd32(g), (uint32_t)n);
    tb_DisposeHandle(g);
    return h;
}

OSErr SPBGetIndexedDevice(SInt16 count, Str255 deviceName, Handle *deviceIconHandle)
{
    sdk_frame f;
    sdk_enter(&f, "SPBGetIndexedDevice");
    gaddr gn = sdk_alloc(&f, 256), gi = sdk_alloc(&f, 4);
    wr8(gn, 0);
    wr32(gi, 0);
    OSErr err = tb_SPBGetIndexedDevice(count, gn, deviceIconHandle ? gi : 0);
    if (deviceName)
        sdk_pstr_out(gn, deviceName);
    if (deviceIconHandle)
        *deviceIconHandle = native_copy(rd32(gi));
    sdk_leave(&f);
    return err;
}

OSErr SPBOpenDevice(ConstStr255Param deviceName, SInt16 permission, long *inRefNum)
{
    sdk_frame f;
    sdk_enter(&f, "SPBOpenDevice");
    gaddr gr = sdk_alloc(&f, 4);
    wr32(gr, 0);
    OSErr err = tb_SPBOpenDevice(sdk_pstr_in(&f, deviceName), permission, gr);
    if (inRefNum)
        *inRefNum = (long)(int32_t)rd32(gr);
    sdk_leave(&f);
    return err;
}

static OSErr by_ref(const char *name, int16_t (*fn)(int32_t), long refnum)
{
    sdk_frame f;
    sdk_enter(&f, name);
    OSErr err = fn((int32_t)refnum);
    sdk_leave(&f);
    return err;
}

OSErr SPBCloseDevice(long inRefNum) { return by_ref("SPBCloseDevice", tb_SPBCloseDevice, inRefNum); }
OSErr SPBPauseRecording(long inRefNum) { return by_ref("SPBPauseRecording", tb_SPBPauseRecording, inRefNum); }
OSErr SPBResumeRecording(long inRefNum) { return by_ref("SPBResumeRecording", tb_SPBResumeRecording, inRefNum); }
OSErr SPBStopRecording(long inRefNum) { return by_ref("SPBStopRecording", tb_SPBStopRecording, inRefNum); }

OSErr SPBSignInDevice(SInt16 deviceRefNum, ConstStr255Param deviceName)
{
    sdk_frame f;
    sdk_enter(&f, "SPBSignInDevice");
    OSErr err = tb_SPBSignInDevice(deviceRefNum, sdk_pstr_in(&f, deviceName));
    sdk_leave(&f);
    return err;
}

OSErr SPBSignOutDevice(SInt16 deviceRefNum)
{
    sdk_frame f;
    sdk_enter(&f, "SPBSignOutDevice");
    OSErr err = tb_SPBSignOutDevice(deviceRefNum);
    sdk_leave(&f);
    return err;
}

OSErr SPBGetRecordingStatus(long inRefNum, SInt16 *recordingStatus, SInt16 *meterLevel,
                            unsigned long *totalSamplesToRecord, unsigned long *numberOfSamplesRecorded,
                            unsigned long *totalMsecsToRecord, unsigned long *numberOfMsecsRecorded)
{
    sdk_frame f;
    sdk_enter(&f, "SPBGetRecordingStatus");
    gaddr g = sdk_alloc(&f, 20);
    gmemset(g, 0, 20);
    OSErr err = tb_SPBGetRecordingStatus((int32_t)inRefNum, g, g + 2, g + 4, g + 8, g + 12, g + 16);
    if (recordingStatus)
        *recordingStatus = (SInt16)rd16(g);
    if (meterLevel)
        *meterLevel = (SInt16)rd16(g + 2);
    if (totalSamplesToRecord)
        *totalSamplesToRecord = rd32(g + 4);
    if (numberOfSamplesRecorded)
        *numberOfSamplesRecorded = rd32(g + 8);
    if (totalMsecsToRecord)
        *totalMsecsToRecord = rd32(g + 12);
    if (numberOfMsecsRecorded)
        *numberOfMsecsRecorded = rd32(g + 16);
    sdk_leave(&f);
    return err;
}

static OSErr convert(const char *name, int16_t (*fn)(int32_t, gaddr), long refnum, long *value)
{
    if (!value)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, name);
    gaddr g = sdk_alloc(&f, 4);
    wr32(g, (uint32_t)*value);
    OSErr err = fn((int32_t)refnum, g);
    if (err == noErr)
        *value = (long)rd32(g);
    sdk_leave(&f);
    return err;
}

OSErr SPBMillisecondsToBytes(long inRefNum, long *milliseconds)
{
    return convert("SPBMillisecondsToBytes", tb_SPBMillisecondsToBytes, inRefNum, milliseconds);
}

OSErr SPBBytesToMilliseconds(long inRefNum, long *byteCount)
{
    return convert("SPBBytesToMilliseconds", tb_SPBBytesToMilliseconds, inRefNum, byteCount);
}

/* How a selector's information is laid out on the program's side. */
typedef enum { DI_SHORT, DI_SHORT2, DI_LONG, DI_LONG2, DI_STR, DI_HANDLE, DI_LIST2, DI_LIST4, DI_NONE } di_kind;

static di_kind di_of(OSType sel)
{
    switch (sel) {
    case siDeviceName: return DI_STR;
    case siDeviceIcon: case siInputSourceNames: return DI_HANDLE;
    case siSampleRate: case siCompressionType: case siRecordingQuality: case siInputGain: case siDeviceBufferInfo:
        return DI_LONG;
    case siStereoInputGain: return DI_LONG2;
    case siLevelMeterOnOff: return DI_SHORT2;
    case siSampleRateAvailable: case siCompressionAvailable: return DI_LIST4;
    case siSampleSizeAvailable: return DI_LIST2;
    case siSampleSize: case siNumberChannels: case siChannelAvailable: case siAGCOnOff: case siPlayThruOnOff:
    case siTwosComplementOnOff: case siContinuous: case siAsync: case siDeviceConnected: case siOptionsDialog:
    case siInputSource:
        return DI_SHORT;
    default: return DI_NONE;
    }
}

OSErr SPBGetDeviceInfo(long inRefNum, OSType infoType, void *infoData)
{
    if (!infoData)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SPBGetDeviceInfo");
    gaddr g = sdk_alloc(&f, 256);
    gmemset(g, 0, 256);
    OSErr err = tb_SPBGetDeviceInfo((int32_t)inRefNum, (int32_t)infoType, g);
    if (err == noErr) {
        switch (di_of(infoType)) {
        case DI_SHORT2: {
            SInt16 v[2] = { (SInt16)rd16(g), (SInt16)rd16(g + 2) };
            memcpy(infoData, v, sizeof v);
            break;
        }
        case DI_SHORT: {
            SInt16 v = (SInt16)rd16(g);
            memcpy(infoData, &v, 2);
            break;
        }
        case DI_LONG2: {
            UInt32 v[2] = { rd32(g), rd32(g + 4) };
            memcpy(infoData, v, sizeof v);
            break;
        }
        case DI_LONG: {
            UInt32 v = rd32(g);
            memcpy(infoData, &v, 4);
            break;
        }
        case DI_STR: sdk_pstr_out(g, infoData); break;
        case DI_HANDLE: {
            Handle h = native_copy(rd32(g));
            memcpy(infoData, &h, sizeof h);
            break;
        }
        case DI_LIST2:
        case DI_LIST4: { /* the guest's handle of items, as a native one in host order */
            int size = di_of(infoType) == DI_LIST2 ? 2 : 4;
            SoundInfoList *l = infoData;
            int n = (SInt16)rd16(g);
            gaddr gh = rd32(g + 2);
            l->count = (SInt16)n;
            l->infoHandle = NewHandle(n > 0 ? (Size)n * size : 0);
            for (int k = 0; l->infoHandle && gh && rd32(gh) && k < n; k++) {
                if (size == 2) {
                    SInt16 v = (SInt16)rd16(rd32(gh) + (uint32_t)k * 2);
                    memcpy(*l->infoHandle + k * 2, &v, 2);
                } else {
                    UInt32 v = rd32(rd32(gh) + (uint32_t)k * 4);
                    memcpy(*l->infoHandle + k * 4, &v, 4);
                }
            }
            if (gh)
                tb_DisposeHandle(gh);
            break;
        }
        case DI_NONE: break;
        }
    }
    sdk_leave(&f);
    return err;
}

OSErr SPBSetDeviceInfo(long inRefNum, OSType infoType, const void *infoData)
{
    if (!infoData)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SPBSetDeviceInfo");
    gaddr g = sdk_alloc(&f, 16);
    gmemset(g, 0, 16);
    switch (di_of(infoType)) {
    case DI_SHORT:
    case DI_SHORT2: {
        SInt16 v;
        memcpy(&v, infoData, 2);
        wr16(g, (uint16_t)v);
        break;
    }
    case DI_LONG:
    case DI_LONG2: {
        UInt32 v;
        memcpy(&v, infoData, 4);
        wr32(g, v);
        break;
    }
    default: break;
    }
    OSErr err = tb_SPBSetDeviceInfo((int32_t)inRefNum, (int32_t)infoType, g);
    sdk_leave(&f);
    return err;
}

/* ---------------------------------------------------------------------- */
/* The Sound Manager's recording dialog */

static uint32_t corner_of(Point p) { return (uint32_t)(uint16_t)p.v << 16 | (uint16_t)p.h; }

OSErr SndRecord(ModalFilterUPP filterProc, Point corner, OSType quality, SndListHandle *sndHandle)
{
    sdk_frame f;
    sdk_enter(&f, "SndRecord");
    gaddr cell = sdk_alloc(&f, 4);
    Handle given = sndHandle ? *sndHandle : NULL;
    gaddr gh = 0;
    if (given) { /* the program's handle: as long as it is, no longer */
        Size n = GetHandleSize(given);
        gh = n >= 0 && n <= 0x7FFF0000 ? tb_NewHandle((int32_t)n, false, false) : 0;
        if (!gh) {
            sdk_leave(&f);
            return memFullErr;
        }
    }
    wr32(cell, gh);
    OSErr err = tb_SndRecord(SDK_G(filterProc), corner_of(corner), (int32_t)quality, sndHandle ? cell : 0);
    if (err == noErr && sndHandle) {
        gaddr out = rd32(cell);
        if (given) {
            int32_t n = tb_GetHandleSize(out);
            SetHandleSize(given, n);
            if (MemError() == noErr && n > 0)
                gget(*given, rd32(out), (uint32_t)n);
            else if (MemError())
                err = MemError();
        } else {
            *sndHandle = native_copy(out);
            out = 0;
        }
        if (out && out != gh)
            tb_DisposeHandle(out);
    }
    if (gh)
        tb_DisposeHandle(gh);
    sdk_leave(&f);
    return err;
}

OSErr SndRecordToFile(ModalFilterUPP filterProc, Point corner, OSType quality, SInt16 fRefNum)
{
    sdk_frame f;
    sdk_enter(&f, "SndRecordToFile");
    OSErr err = tb_SndRecordToFile(SDK_G(filterProc), corner_of(corner), (int32_t)quality, fRefNum);
    sdk_leave(&f);
    return err;
}
