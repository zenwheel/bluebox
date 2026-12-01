/*
 * The Sound Manager's formats for native programs (BlueBoxSDK_Sound.h,
 * docs/SDK.md): the Sound Converter on the program's host buffers, MACE,
 * compression information, 'snd ' and AIFF headers, the Sound Manager's
 * own settings and the sound components' preferences.
 *
 * Each call copies what it needs into guest memory, calls the same code a
 * 68k or PowerPC program's call reaches (sndconvert.c, sound.c,
 * os9rest_sound.c, os9svc_sound.c), and copies the results back.  A
 * converter's fill procedure is called through a stub of ours, its host
 * SoundComponentData given to the converter as a guest copy.
 */
#include <stdlib.h>
#include <string.h>

#include "sdk_internal.h"

/* sndconvert.c (tb_internal.h's; that header is not the SDK's) */
int16_t sndconv_open(gaddr in, gaddr out, gaddr scp);
int16_t sndconv_close(uint32_t sc);
int16_t sndconv_buffer_sizes(uint32_t sc, uint32_t target, gaddr framesp, gaddr bytesp, gaddr outp);
int16_t sndconv_begin(uint32_t sc);
int16_t sndconv_convert(uint32_t sc, gaddr inp, uint32_t frames, gaddr outp, gaddr framesp, gaddr bytesp);
int16_t sndconv_end(uint32_t sc, gaddr framesp, gaddr bytesp);
uint32_t sndconv_frame_bytes(uint32_t sc, bool output);
uint32_t sndconv_out_frames(uint32_t sc, uint32_t in_frames);
int16_t snd_parse_header(gaddr h, gaddr info, gaddr framesp, gaddr offsetp);

/* SoundComponentData (guest): flags 0, format 4, numChannels 8,
 * sampleSize 10, sampleRate 12, sampleCount 16, buffer 20, reserved 24. */
enum { SCD_SIZE = 28 };

static void scd_in(gaddr g, const SoundComponentData *h, gaddr buffer)
{
    wr32(g, (uint32_t)h->flags);
    wr32(g + 4, h->format);
    wr16(g + 8, (uint16_t)h->numChannels);
    wr16(g + 10, (uint16_t)h->sampleSize);
    wr32(g + 12, h->sampleRate);
    wr32(g + 16, (uint32_t)h->sampleCount);
    wr32(g + 20, buffer);
    wr32(g + 24, 0);
}

static void scd_out(SoundComponentData *h, gaddr g, UInt8 *buffer)
{
    h->flags = (long)(int32_t)rd32(g);
    h->format = rd32(g + 4);
    h->numChannels = (SInt16)rd16(g + 8);
    h->sampleSize = (SInt16)rd16(g + 10);
    h->sampleRate = rd32(g + 12);
    h->sampleCount = (long)rd32(g + 16);
    h->buffer = buffer;
    h->reserved = 0;
}

static NumVersion version_of(uint32_t v)
{
    NumVersion n = { .majorRev = (UInt8)(v >> 24), .minorAndBugRev = (UInt8)(v >> 16), .stage = (UInt8)(v >> 8),
                     .nonRelRev = (UInt8)v };
    return n;
}

/* A guest handle holding a copy of a native handle's data (0 for none). */
static gaddr guest_handle(Handle h)
{
    Size n = h && *h ? GetHandleSize(h) : 0;
    if (!h || n < 0 || n > 0x7FFF0000)
        return 0;
    gaddr g = tb_NewHandle((int32_t)n, false, false);
    if (g && n && rd32(g))
        gput(rd32(g), *h, (uint32_t)n);
    return g;
}

/* A guest handle's data into a native handle, resized to it. */
static OSErr native_from(Handle h, gaddr g)
{
    int32_t n = g ? tb_GetHandleSize(g) : 0;
    SetHandleSize(h, n);
    if (MemError())
        return MemError();
    if (n && rd32(g))
        gget(*h, rd32(g), (uint32_t)n);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* Settings */

OSErr SoundManagerGetInfo(OSType selector, void *infoPtr)
{
    sdk_frame f;
    sdk_enter(&f, "SoundManagerGetInfo");
    gaddr g = infoPtr ? sdk_alloc(&f, 16) : 0;
    OSErr err = tb_SoundManagerGetInfo((int32_t)selector, g);
    sdk_leave(&f);
    return err;
}

OSErr SoundManagerSetInfo(OSType selector, const void *infoPtr)
{
    sdk_frame f;
    sdk_enter(&f, "SoundManagerSetInfo");
    gaddr g = infoPtr ? sdk_alloc(&f, 16) : 0;
    OSErr err = tb_SoundManagerSetInfo((int32_t)selector, g);
    sdk_leave(&f);
    return err;
}

OSErr SetSoundPreference(OSType theType, ConstStr255Param name, Handle settings)
{
    if (!settings)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SetSoundPreference");
    gaddr gh = guest_handle(settings);
    OSErr err = gh ? tb_SetSoundPreference((int32_t)theType, sdk_pstr_in(&f, name), gh) : memFullErr;
    if (gh)
        tb_DisposeHandle(gh);
    sdk_leave(&f);
    return err;
}

OSErr GetSoundPreference(OSType theType, Str255 name, Handle settings)
{
    if (!settings)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "GetSoundPreference");
    gaddr gh = tb_NewHandle(0, false, false);
    gaddr gn = name ? sdk_alloc(&f, 256) : 0;
    if (gn)
        wr8(gn, 0);
    OSErr err = gh ? tb_GetSoundPreference((int32_t)theType, gn, gh) : memFullErr;
    if (err == noErr) {
        err = native_from(settings, gh);
        if (gn)
            sdk_pstr_out(gn, name);
    }
    if (gh)
        tb_DisposeHandle(gh);
    sdk_leave(&f);
    return err;
}

/* ---------------------------------------------------------------------- */
/* Formats and compression */

UnsignedFixed UnsignedFixedMulDiv(UnsignedFixed value, UnsignedFixed multiplier, UnsignedFixed divisor)
{
    sdk_frame f;
    sdk_enter(&f, "UnsignedFixedMulDiv");
    UnsignedFixed r = tb_UnsignedFixedMulDiv(value, multiplier, divisor);
    sdk_leave(&f);
    return r;
}

OSErr GetCompressionInfo(SInt16 compressionID, OSType format, SInt16 numChannels, SInt16 sampleSize,
                         CompressionInfoPtr cp)
{
    if (!cp)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "GetCompressionInfo");
    gaddr g = sdk_alloc(&f, 20);
    gmemset(g, 0, 20);
    OSErr err = tb_GetCompressionInfo(compressionID, (int32_t)format, numChannels, sampleSize, g);
    if (err == noErr) {
        cp->recordSize = (long)sizeof *cp;
        cp->format = rd32(g + 4);
        cp->compressionID = (SInt16)rd16(g + 8);
        cp->samplesPerPacket = rd16(g + 10);
        cp->bytesPerPacket = rd16(g + 12);
        cp->bytesPerFrame = rd16(g + 14);
        cp->bytesPerSample = rd16(g + 16);
        cp->futureUse1 = 0;
    }
    sdk_leave(&f);
    return err;
}

OSErr GetCompressionName(OSType compressionType, Str255 compressionName)
{
    if (!compressionName)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "GetCompressionName");
    gaddr g = sdk_alloc(&f, 256);
    wr8(g, 0);
    OSErr err = tb_GetCompressionName((int32_t)compressionType, g);
    sdk_pstr_out(g, compressionName);
    sdk_leave(&f);
    return err;
}

NumVersion MACEVersion(void)
{
    sdk_frame f;
    sdk_enter(&f, "MACEVersion");
    uint32_t v = (uint32_t)tb_MACEVersion();
    sdk_leave(&f);
    return version_of(v);
}

/* A StateBlock: 64 words, host order on the program's side. */
static void state_in(gaddr g, const StateBlock *s)
{
    for (uint32_t i = 0; i < 64; i++)
        wr16(g + 2 * i, s ? (uint16_t)s->stateVar[i] : 0);
}

static void state_out(StateBlock *s, gaddr g)
{
    if (s)
        for (uint32_t i = 0; i < 64; i++)
            s->stateVar[i] = (SInt16)rd16(g + 2 * i);
}

typedef void (*mace_fn)(gaddr, gaddr, int32_t, gaddr, gaddr, int32_t, int32_t);

/* in_bytes and out_bytes for the call's cnt; the output's other channels
 * are kept, so it goes in as well as out. */
static void mace(const char *name, mace_fn fn, const void *in, void *out, UInt32 cnt, StateBlockPtr ins,
                 StateBlockPtr outs, UInt32 nch, UInt32 which, uint64_t in_bytes, uint64_t out_bytes)
{
    if (!in || !out || !cnt || !nch || in_bytes > 0x40000000u || out_bytes > 0x40000000u)
        return;
    sdk_frame f;
    sdk_enter(&f, name);
    gaddr gi = tb_NewPtr((int32_t)in_bytes, false, false), go = tb_NewPtr((int32_t)out_bytes, false, false);
    gaddr gs = sdk_alloc(&f, 256);
    if (gi && go) {
        gput(gi, in, (uint32_t)in_bytes);
        gput(go, out, (uint32_t)out_bytes);
        state_in(gs, ins);
        state_in(gs + 128, outs);
        fn(gi, go, (int32_t)cnt, gs, gs + 128, (int32_t)nch, (int32_t)which);
        gget(out, go, (uint32_t)out_bytes);
        state_out(ins, gs);
        state_out(outs, gs + 128);
    }
    if (gi)
        tb_DisposePtr(gi);
    if (go)
        tb_DisposePtr(go);
    sdk_leave(&f);
}

void Comp3to1(const void *inBuffer, void *outBuffer, UInt32 cnt, StateBlockPtr inState, StateBlockPtr outState,
              UInt32 numChannels, UInt32 whichChannel)
{
    mace("Comp3to1", tb_Comp3to1, inBuffer, outBuffer, cnt, inState, outState, numChannels, whichChannel,
         (uint64_t)cnt * 6 * numChannels, (uint64_t)cnt * 2 * numChannels);
}

void Exp1to3(const void *inBuffer, void *outBuffer, UInt32 cnt, StateBlockPtr inState, StateBlockPtr outState,
             UInt32 numChannels, UInt32 whichChannel)
{
    mace("Exp1to3", tb_Exp1to3, inBuffer, outBuffer, cnt, inState, outState, numChannels, whichChannel,
         (uint64_t)cnt * 2 * numChannels, (uint64_t)cnt * 6 * numChannels);
}

void Comp6to1(const void *inBuffer, void *outBuffer, UInt32 cnt, StateBlockPtr inState, StateBlockPtr outState,
              UInt32 numChannels, UInt32 whichChannel)
{
    mace("Comp6to1", tb_Comp6to1, inBuffer, outBuffer, cnt, inState, outState, numChannels, whichChannel,
         (uint64_t)cnt * 6 * numChannels, (uint64_t)cnt * numChannels);
}

void Exp1to6(const void *inBuffer, void *outBuffer, UInt32 cnt, StateBlockPtr inState, StateBlockPtr outState,
             UInt32 numChannels, UInt32 whichChannel)
{
    mace("Exp1to6", tb_Exp1to6, inBuffer, outBuffer, cnt, inState, outState, numChannels, whichChannel,
         (uint64_t)cnt * numChannels, (uint64_t)cnt * 6 * numChannels);
}

/* ---------------------------------------------------------------------- */
/* Headers */

OSErr ParseSndHeader(SndListHandle sndHandle, SoundComponentData *sndInfo, unsigned long *numFrames,
                     unsigned long *dataOffset)
{
    if (!sndHandle || !*sndHandle)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "ParseSndHeader");
    gaddr gh = guest_handle(sndHandle);
    gaddr gi = sdk_alloc(&f, SCD_SIZE + 8);
    gmemset(gi, 0, SCD_SIZE + 8);
    OSErr err = gh ? snd_parse_header(gh, gi, gi + SCD_SIZE, gi + SCD_SIZE + 4) : memFullErr;
    if (err == noErr) {
        uint32_t off = rd32(gi + SCD_SIZE + 4);
        if (sndInfo)
            scd_out(sndInfo, gi, (UInt8 *)*sndHandle + off);
        if (numFrames)
            *numFrames = rd32(gi + SCD_SIZE);
        if (dataOffset)
            *dataOffset = off;
    }
    if (gh)
        tb_DisposeHandle(gh);
    sdk_leave(&f);
    return err;
}

OSErr ParseAIFFHeader(SInt16 fRefNum, SoundComponentData *sndInfo, unsigned long *numFrames,
                      unsigned long *dataOffset)
{
    sdk_frame f;
    sdk_enter(&f, "ParseAIFFHeader");
    gaddr gi = sdk_alloc(&f, SCD_SIZE + 8);
    gmemset(gi, 0, SCD_SIZE + 8);
    OSErr err = tb_ParseAIFFHeader(fRefNum, gi, gi + SCD_SIZE, gi + SCD_SIZE + 4);
    if (err == noErr) {
        if (sndInfo)
            scd_out(sndInfo, gi, NULL);
        if (numFrames)
            *numFrames = rd32(gi + SCD_SIZE);
        if (dataOffset)
            *dataOffset = rd32(gi + SCD_SIZE + 4);
    }
    sdk_leave(&f);
    return err;
}

OSErr SetupAIFFHeader(SInt16 fRefNum, SInt16 numChannels, UnsignedFixed sampleRate, SInt16 sampleSize,
                      OSType compressionType, unsigned long numBytes, unsigned long numFrames)
{
    sdk_frame f;
    sdk_enter(&f, "SetupAIFFHeader");
    OSErr err = tb_SetupAIFFHeader(fRefNum, numChannels, (int32_t)sampleRate, sampleSize, (int32_t)compressionType,
                                   (int32_t)numBytes, (int32_t)numFrames);
    sdk_leave(&f);
    return err;
}

/* ---------------------------------------------------------------------- */
/* The Sound Converter: a converter is sndconvert.c's tag */

#define SC_TAG(sc) ((uint32_t)(uintptr_t)(sc))

OSErr SoundConverterOpen(const SoundComponentData *inputFormat, const SoundComponentData *outputFormat,
                         SoundConverter *sc)
{
    if (sc)
        *sc = NULL;
    if (!inputFormat || !outputFormat || !sc)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SoundConverterOpen");
    gaddr g = sdk_alloc(&f, 2 * SCD_SIZE + 4);
    scd_in(g, inputFormat, 0);
    scd_in(g + SCD_SIZE, outputFormat, 0);
    wr32(g + 2 * SCD_SIZE, 0);
    OSErr err = sndconv_open(g, g + SCD_SIZE, g + 2 * SCD_SIZE);
    *sc = (SoundConverter)(uintptr_t)rd32(g + 2 * SCD_SIZE);
    sdk_leave(&f);
    return err;
}

OSErr SoundConverterClose(SoundConverter sc)
{
    sdk_frame f;
    sdk_enter(&f, "SoundConverterClose");
    OSErr err = sndconv_close(SC_TAG(sc));
    sdk_leave(&f);
    return err;
}

OSErr SoundConverterGetInfo(SoundConverter sc, OSType selector, void *infoPtr)
{
    if (!infoPtr)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SoundConverterGetInfo");
    gaddr g = sdk_alloc(&f, 4);
    wr32(g, 0);
    OSErr err = tb_SoundConverterGetInfo((int32_t)SC_TAG(sc), (int32_t)selector, g);
    if (err == noErr) {
        if (selector == siSampleSize || selector == siNumberChannels) {
            SInt16 v = (SInt16)rd16(g);
            memcpy(infoPtr, &v, 2);
        } else {
            UInt32 v = rd32(g);
            memcpy(infoPtr, &v, 4);
        }
    }
    sdk_leave(&f);
    return err;
}

/* A 'wave' atom's bytes, or the atoms that would be in it up to their
 * terminator, as sndconvert.c reads them: how many. */
static uint32_t wave_bytes(const UInt8 *p)
{
    uint32_t len = 0;
#define BE32(q) ((uint32_t)(q)[0] << 24 | (uint32_t)(q)[1] << 16 | (uint32_t)(q)[2] << 8 | (q)[3])
    if (BE32(p + 4) == siDecompressionParams)
        len = BE32(p);
    else {
        uint32_t sz;
        while (len < 4096 && (sz = BE32(p + len)) >= 8 && BE32(p + len + 4))
            len += sz;
        len += 8; /* the terminator */
    }
#undef BE32
    return len > 4096 + 8 ? 4096 + 8 : len;
}

OSErr SoundConverterSetInfo(SoundConverter sc, OSType selector, void *infoPtr)
{
    sdk_frame f;
    sdk_enter(&f, "SoundConverterSetInfo");
    OSErr err;
    if (selector == siDecompressionParams) {
        gaddr g = infoPtr ? sdk_buf_in(&f, infoPtr, wave_bytes(infoPtr)) : 0;
        err = tb_SoundConverterSetInfo((int32_t)SC_TAG(sc), (int32_t)selector, g);
    } else { /* the roll-off, as the pointer */
        err = tb_SoundConverterSetInfo((int32_t)SC_TAG(sc), (int32_t)selector, (gaddr)(uintptr_t)infoPtr);
    }
    sdk_leave(&f);
    return err;
}

OSErr SoundConverterGetBufferSizes(SoundConverter sc, unsigned long inputBytesTarget, unsigned long *inputFrames,
                                   unsigned long *inputBytes, unsigned long *outputBytes)
{
    sdk_frame f;
    sdk_enter(&f, "SoundConverterGetBufferSizes");
    gaddr g = sdk_alloc(&f, 12);
    gmemset(g, 0, 12);
    uint32_t target = inputBytesTarget > 0x7FFF0000u ? 0x7FFF0000u : (uint32_t)inputBytesTarget;
    OSErr err = sndconv_buffer_sizes(SC_TAG(sc), target, g, g + 4, g + 8);
    if (inputFrames)
        *inputFrames = rd32(g);
    if (inputBytes)
        *inputBytes = rd32(g + 4);
    if (outputBytes)
        *outputBytes = rd32(g + 8);
    sdk_leave(&f);
    return err;
}

OSErr SoundConverterBeginConversion(SoundConverter sc)
{
    sdk_frame f;
    sdk_enter(&f, "SoundConverterBeginConversion");
    OSErr err = sndconv_begin(SC_TAG(sc));
    sdk_leave(&f);
    return err;
}

OSErr SoundConverterConvertBuffer(SoundConverter sc, const void *inputPtr, unsigned long inputFrames,
                                  void *outputPtr, unsigned long *outputFrames, unsigned long *outputBytes)
{
    uint32_t tag = SC_TAG(sc);
    uint64_t in_bytes = (uint64_t)inputFrames * sndconv_frame_bytes(tag, false);
    uint64_t out_room = (uint64_t)sndconv_out_frames(tag, (uint32_t)inputFrames) * sndconv_frame_bytes(tag, true) + 4;
    if (!sndconv_frame_bytes(tag, false) || !inputPtr || !outputPtr)
        return paramErr;
    if (inputFrames > 0x7FFF0000u || in_bytes > 0x40000000u || out_room > 0x40000000u)
        return notEnoughBufferSpace;
    sdk_frame f;
    sdk_enter(&f, "SoundConverterConvertBuffer");
    gaddr gi = tb_NewPtr((int32_t)(in_bytes ? in_bytes : 1), false, false);
    gaddr go = tb_NewPtr((int32_t)out_room, false, false);
    gaddr gr = sdk_alloc(&f, 8);
    gmemset(gr, 0, 8);
    OSErr err = gi && go ? noErr : memFullErr;
    if (!err) {
        gput(gi, inputPtr, (uint32_t)in_bytes);
        err = sndconv_convert(tag, gi, (uint32_t)inputFrames, go, gr, gr + 4);
        if (!err)
            gget(outputPtr, go, rd32(gr + 4));
    }
    if (outputFrames)
        *outputFrames = rd32(gr);
    if (outputBytes)
        *outputBytes = rd32(gr + 4);
    if (gi)
        tb_DisposePtr(gi);
    if (go)
        tb_DisposePtr(go);
    sdk_leave(&f);
    return err;
}

OSErr SoundConverterEndConversion(SoundConverter sc, void *outputPtr, unsigned long *outputFrames,
                                  unsigned long *outputBytes)
{
    (void)outputPtr; /* nothing is held back */
    sdk_frame f;
    sdk_enter(&f, "SoundConverterEndConversion");
    gaddr g = sdk_alloc(&f, 8);
    OSErr err = sndconv_end(SC_TAG(sc), g, g + 4);
    if (outputFrames)
        *outputFrames = rd32(g);
    if (outputBytes)
        *outputBytes = rd32(g + 4);
    sdk_leave(&f);
    return err;
}

/* The fill procedure: Pascal FUNCTION (VAR data: SoundComponentDataPtr;
 * refCon): Boolean.  What the program gives is copied (its record and its
 * samples) for the converter, which copies the samples at once; the copy
 * goes at the next call or when the fill is done. */
static int kind_fill = -1;
static uint32_t fill_converter;
static gaddr fill_copy;

static void fill_copy_free(void)
{
    if (fill_copy)
        tb_DisposePtr(fill_copy);
    fill_copy = 0;
}

static void fill_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    SoundConverterFillBufferDataProcPtr proc =
        (SoundConverterFillBufferDataProcPtr)sdk_callback_proc(kind_fill, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    uint32_t refcon = cpu_pop32(c);
    gaddr slot = cpu_pop32(c);
    Boolean more = false;
    fill_copy_free();
    if (proc) {
        SoundComponentDataPtr data = NULL;
        sdk_owner saved = sdk_callback_enter();
        more = proc(&data, sdk_refcon_out(refcon));
        sdk_callback_leave(saved);
        gaddr g = 0;
        if (more && data) {
            uint64_t n = data->sampleCount > 0 && data->buffer
                             ? (uint64_t)data->sampleCount * sndconv_frame_bytes(fill_converter, false)
                             : 0;
            if (n <= 0x40000000u)
                g = tb_NewPtr((int32_t)(SCD_SIZE + n), false, false);
            if (g) {
                scd_in(g, data, n ? g + SCD_SIZE : 0);
                if (!n)
                    wr32(g + 16, 0);
                gput(g + SCD_SIZE, data->buffer, (uint32_t)n);
                fill_copy = g;
            }
        }
        if (slot)
            wr32(slot, g);
        more = more && g;
    }
    wr16(c->a[7], (uint16_t)((more ? 1u : 0u) << 8));
    cpu_push32(c, ret);
}

SoundConverterFillBufferDataUPP NewSoundConverterFillBufferDataUPP(SoundConverterFillBufferDataProcPtr proc)
{
    if (kind_fill < 0)
        kind_fill = sdk_callback_kind_add("native SoundConverterFillBufferDataUPP", fill_native);
    return (SoundConverterFillBufferDataUPP)SDK_N(sdk_callback_new(kind_fill, (void (*)(void))proc));
}

void DisposeSoundConverterFillBufferDataUPP(SoundConverterFillBufferDataUPP upp)
{
    sdk_callback_dispose(kind_fill, SDK_G(upp));
}

Boolean InvokeSoundConverterFillBufferDataUPP(SoundComponentDataPtr *data, void *refCon,
                                              SoundConverterFillBufferDataUPP userUPP)
{
    int slot = kind_fill >= 0 && userUPP ? sdk_callback_slot_of(SDK_G(userUPP)) : -1;
    SoundConverterFillBufferDataProcPtr proc =
        slot >= 0 ? (SoundConverterFillBufferDataProcPtr)sdk_callback_proc(kind_fill, slot) : NULL;
    return proc ? proc(data, refCon) : false;
}

OSErr SoundConverterFillBuffer(SoundConverter sc, SoundConverterFillBufferDataUPP fillBufferDataUPP,
                               void *fillBufferDataRefCon, void *outputBuffer, unsigned long outputBufferByteSize,
                               unsigned long *bytesWritten, unsigned long *framesWritten,
                               unsigned long *outputFlags)
{
    if (!fillBufferDataUPP || !outputBuffer)
        return paramErr;
    if (outputBufferByteSize > 0x40000000u)
        outputBufferByteSize = 0x40000000u;
    sdk_frame f;
    sdk_enter(&f, "SoundConverterFillBuffer");
    gaddr go = tb_NewPtr((int32_t)(outputBufferByteSize ? outputBufferByteSize : 1), false, false);
    gaddr gr = sdk_alloc(&f, 12);
    gmemset(gr, 0, 12);
    OSErr err = go ? noErr : memFullErr;
    if (go) {
        uint32_t was = fill_converter;
        fill_converter = SC_TAG(sc);
        err = tb_SoundConverterFillBuffer((int32_t)SC_TAG(sc), SDK_G(fillBufferDataUPP),
                                          sdk_refcon_in(fillBufferDataRefCon), go, (uint32_t)outputBufferByteSize,
                                          gr, gr + 4, gr + 8);
        fill_converter = was;
        fill_copy_free();
        if (!err)
            gget(outputBuffer, go, rd32(gr));
        tb_DisposePtr(go);
    }
    if (bytesWritten)
        *bytesWritten = rd32(gr);
    if (framesWritten)
        *framesWritten = rd32(gr + 4);
    if (outputFlags)
        *outputFlags = rd32(gr + 8);
    sdk_leave(&f);
    return err;
}
