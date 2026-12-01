/*
 * The Sound Manager for native programs (docs/SDK.md), on Blue Box's (the
 * same channels, synthesizers and host output a 68k or PowerPC program
 * plays through).  Included by BlueBoxSDK.h.
 *
 * As in the classic interfaces, except:
 *  - A channel is the Toolbox's, behind a reference: SndNewChannel always
 *    makes it (a channel record the program allocated is not used), and
 *    its userInfo is pointer-wide (Get/SetSndChannelUserInfo).
 *  - A SndCommand's param2 is pointer-wide.  For the commands that point
 *    at something the pointer is a host one: bufferCmd's and soundCmd's
 *    sound header, waveTableCmd's wave, and the getters' result
 *    (getAmpCmd's short, getVolumeCmd's long, getRateCmd's and
 *    getRateMultiplierCmd's Fixed).  callBackCmd's param2 comes back to
 *    the callback as it was given.
 *  - A sound header a command points to is either one inside a 'snd '
 *    resource's data (a handle from GetResource or SetupSndHeader, the
 *    pointer GetSoundHeaderOffset leads to): the Mac's bytes, as they are;
 *    or a host record of the program's (SoundHeader, ExtSoundHeader,
 *    CmpSoundHeader below: host order, samplePtr a host pointer, or NULL
 *    for samples following the record in sampleArea).  A record's 16-bit
 *    samples are in host order (as the program's own code computes them);
 *    a CmpSoundHeader's are as its format says ('twos' big-endian, as an
 *    AIFF file has them, 'sowt' little-endian).  The samples are copied
 *    when the command is given, so the buffer can be used again at once.
 *  - SndPlay's handle is a 'snd ' resource's data (the Mac's bytes).
 *  - A double buffer's 16-bit samples are in host order.
 *  - Callbacks (SndCallBackUPP, SndDoubleBackUPP, FilePlayCompletionUPP)
 *    run on the machine's thread at the next safe point after their time
 *    comes (an Event Manager call, TickCount, SystemTask), as the Sound
 *    Manager's interrupt-time completions are run for any program.
 */
#ifndef BLUEBOXSDK_SOUND_H
#define BLUEBOXSDK_SOUND_H

#ifndef __MACTYPES__ /* else MacTypes.h's, the same */
typedef UInt32 UnsignedFixed;
typedef SInt32 Fixed;
typedef struct extended80 {
    SInt16 exp;
    UInt16 man[4];
} extended80;
/* In the host's byte order as Apple's MacTypes.h has it, so a program that
 * also sees MacTypes.h (Swift, through Darwin) finds the same struct, and
 * the four bytes read as one number either way. */
typedef struct NumVersion {
#if defined(__BIG_ENDIAN__) && __BIG_ENDIAN__
    UInt8 majorRev;
    UInt8 minorAndBugRev;
    UInt8 stage;
    UInt8 nonRelRev;
#else
    UInt8 nonRelRev;
    UInt8 stage;
    UInt8 minorAndBugRev;
    UInt8 majorRev;
#endif
} NumVersion;
#endif

typedef struct OpaqueSndChannel *SndChannelPtr;
typedef Handle SndListHandle;

typedef struct SndCommand {
    UInt16 cmd;
    SInt16 param1;
    long param2; /* pointer-wide */
} SndCommand;

/* The command numbers */
enum {
    nullCmd = 0, initCmd = 1, freeCmd = 2, quietCmd = 3, flushCmd = 4, reInitCmd = 5, waitCmd = 10,
    pauseCmd = 11, resumeCmd = 12, callBackCmd = 13, syncCmd = 14, emptyCmd = 15, tickleCmd = 20,
    requestNextCmd = 21, howOftenCmd = 22, wakeUpCmd = 23, availableCmd = 24, versionCmd = 25,
    totalLoadCmd = 26, loadCmd = 27, freqDurationCmd = 40, restCmd = 41, freqCmd = 42, ampCmd = 43,
    timbreCmd = 44, getAmpCmd = 45, volumeCmd = 46, getVolumeCmd = 47, waveTableCmd = 60, soundCmd = 80,
    bufferCmd = 81, rateCmd = 82, continueCmd = 83, doubleBufferCmd = 84, getRateCmd = 85,
    rateMultiplierCmd = 86, getRateMultiplierCmd = 87, sizeCmd = 90, convertCmd = 91,
};
enum { noteCmd = freqDurationCmd };
/* Synthesizers and channel initialisation */
enum { squareWaveSynth = 1, waveTableSynth = 3, sampledSynth = 5 };
enum {
    initChanLeft = 0x0002, initChanRight = 0x0003, initNoInterp = 0x0004, initNoDrop = 0x0008, initMono = 0x0080,
    initStereo = 0x00C0, initMACE3 = 0x0300, initMACE6 = 0x0400, initPanMask = 0x0003, initSRateMask = 0x0030,
    initStereoMask = 0x00C0, initCompMask = 0xFF00,
};
enum { stdQLength = 128 };
/* Sound headers' encodings, and sample rates */
enum { stdSH = 0x00, extSH = 0xFF, cmpSH = 0xFE };
enum { notCompressed = 0, fixedCompression = -1, variableCompression = -2, threeToOne = 3, sixToOne = 4 };
#define rate48khz ((UnsignedFixed)0xBB800000u)
#define rate44khz ((UnsignedFixed)0xAC440000u)
#define rate32khz ((UnsignedFixed)0x7D000000u)
#define rate22050hz ((UnsignedFixed)0x56220000u)
#define rate22khz ((UnsignedFixed)0x56EE8BA3u)
#define rate16khz ((UnsignedFixed)0x3E800000u)
#define rate11khz ((UnsignedFixed)0x2B7745D1u)
#define rate11025hz ((UnsignedFixed)0x2B110000u)
#define rate8khz ((UnsignedFixed)0x1F400000u)
enum {
    kSoundNotCompressed = 'NONE', k8BitOffsetBinaryFormat = 'raw ', k16BitBigEndianFormat = 'twos',
    k16BitLittleEndianFormat = 'sowt', kMACE3Compression = 'MAC3', kMACE6Compression = 'MAC6',
    kIMACompression = 'ima4', kULawCompression = 'ulaw', kALawCompression = 'alaw',
};
/* Errors */
enum {
    noHardwareErr = -200, notEnoughHardwareErr = -201, queueFull = -203, resProblem = -204, badChannel = -205,
    badFormat = -206, notEnoughBufferSpace = -207, badFileFormat = -208, channelBusy = -209, buffersTooSmall = -210,
    channelNotBusy = -211, noMoreRealTime = -212, siInvalidSampleRate = -225, siInvalidSampleSize = -226,
    siUnknownInfoType = -231,
};

/* The program's own sound headers (host records; see above). */
typedef struct SoundHeader {
    Ptr samplePtr;          /* the samples, or NULL: in sampleArea */
    UInt32 length;          /* bytes (8-bit mono) */
    UnsignedFixed sampleRate;
    UInt32 loopStart;
    UInt32 loopEnd;
    UInt8 encode;           /* stdSH */
    UInt8 baseFrequency;
    UInt8 sampleArea[1];
} SoundHeader;
typedef SoundHeader *SoundHeaderPtr;

typedef struct ExtSoundHeader {
    Ptr samplePtr;
    UInt32 numChannels;
    UnsignedFixed sampleRate;
    UInt32 loopStart;
    UInt32 loopEnd;
    UInt8 encode;           /* extSH */
    UInt8 baseFrequency;
    UInt32 numFrames;
    extended80 AIFFSampleRate;
    Ptr markerChunk;
    Ptr instrumentChunks;
    Ptr AESRecording;
    UInt16 sampleSize;      /* 8 or 16 */
    UInt16 futureUse1;
    UInt32 futureUse2;
    UInt32 futureUse3;
    UInt32 futureUse4;
    UInt8 sampleArea[1];
} ExtSoundHeader;
typedef ExtSoundHeader *ExtSoundHeaderPtr;

typedef struct CmpSoundHeader {
    Ptr samplePtr;
    UInt32 numChannels;
    UnsignedFixed sampleRate;
    UInt32 loopStart;
    UInt32 loopEnd;
    UInt8 encode;           /* cmpSH */
    UInt8 baseFrequency;
    UInt32 numFrames;
    extended80 AIFFSampleRate;
    Ptr markerChunk;
    OSType format;          /* 'twos', 'sowt', 'raw ', 'ima4', 'MAC3' ... */
    UInt32 futureUse2;
    void *stateVars;
    void *leftOverSamples;
    SInt16 compressionID;
    UInt16 packetSize;
    UInt16 snthID;
    UInt16 sampleSize;
    UInt8 sampleArea[1];
} CmpSoundHeader;
typedef CmpSoundHeader *CmpSoundHeaderPtr;

/* Procedures the Sound Manager calls */
typedef void (*SndCallBackProcPtr)(SndChannelPtr chan, SndCommand *cmd);
typedef struct OpaqueSndCallBackUPP *SndCallBackUPP;
SndCallBackUPP NewSndCallBackUPP(SndCallBackProcPtr proc);
void DisposeSndCallBackUPP(SndCallBackUPP upp);
/* The procedure called as the Sound Manager calls it. */
void InvokeSndCallBackUPP(SndChannelPtr chan, SndCommand *cmd, SndCallBackUPP userUPP);

/* A modifier (SndAddModifier): a routine each command passes through
 * before the ones added earlier and the synthesizer.  It may change the
 * command, make it nullCmd to drop it, or answer TRUE to be called again
 * with requestNextCmd (param1 counting the calls) to send another.  The
 * program's own initCmd comes first, with SndAddModifier's init as param2;
 * freeCmd comes when the channel goes.  mod is a host record the modifier
 * keeps its own state in (userInfo, count, every, flags); a command's
 * param2 is a pointer-wide value, but where it points at something (a
 * sound header, a wave table, a getter's result) it is the Toolbox's guest
 * address, to be passed on, not followed. */
typedef struct ModifierStub ModifierStub;
typedef ModifierStub *ModifierStubPtr;
typedef Boolean (*SndModifierProcPtr)(SndChannelPtr chan, SndCommand *cmd, ModifierStubPtr mod);
typedef struct OpaqueSndModifierUPP *SndModifierUPP;
struct ModifierStub {
    ModifierStubPtr nextStub;
    SndModifierUPP code;
    long userInfo;          /* pointer-wide */
    long count;
    SInt16 every;
    UInt8 flags;
    UInt8 hState;
};
SndModifierUPP NewSndModifierUPP(SndModifierProcPtr proc);
void DisposeSndModifierUPP(SndModifierUPP upp);

typedef struct SndDoubleBuffer {
    SInt32 dbNumFrames;
    SInt32 dbFlags;
    long dbUserInfo[2];     /* pointer-wide, the program's */
    SInt8 dbSoundData[1];
} SndDoubleBuffer;
typedef SndDoubleBuffer *SndDoubleBufferPtr;
enum { dbBufferReady = 0x00000001, dbLastBuffer = 0x00000004 };

typedef void (*SndDoubleBackProcPtr)(SndChannelPtr channel, SndDoubleBufferPtr doubleBufferPtr);
typedef struct OpaqueSndDoubleBackUPP *SndDoubleBackUPP;
SndDoubleBackUPP NewSndDoubleBackUPP(SndDoubleBackProcPtr proc);
void DisposeSndDoubleBackUPP(SndDoubleBackUPP upp);
void InvokeSndDoubleBackUPP(SndChannelPtr channel, SndDoubleBufferPtr doubleBufferPtr, SndDoubleBackUPP userUPP);

typedef struct SndDoubleBufferHeader {
    SInt16 dbhNumChannels;
    SInt16 dbhSampleSize;
    SInt16 dbhCompressionID; /* 0 */
    SInt16 dbhPacketSize;
    UnsignedFixed dbhSampleRate;
    SndDoubleBufferPtr dbhBufferPtr[2];
    SndDoubleBackUPP dbhDoubleBack;
} SndDoubleBufferHeader;
typedef SndDoubleBufferHeader *SndDoubleBufferHeaderPtr;

typedef void (*FilePlayCompletionProcPtr)(SndChannelPtr chan);
typedef struct OpaqueFilePlayCompletionUPP *FilePlayCompletionUPP;
FilePlayCompletionUPP NewFilePlayCompletionUPP(FilePlayCompletionProcPtr proc);
void DisposeFilePlayCompletionUPP(FilePlayCompletionUPP upp);
void InvokeFilePlayCompletionUPP(SndChannelPtr chan, FilePlayCompletionUPP userUPP);

typedef struct SCStatus {
    UnsignedFixed scStartTime;
    UnsignedFixed scEndTime;
    UnsignedFixed scCurrentTime;
    Boolean scChannelBusy;
    Boolean scChannelDisposed;
    Boolean scChannelPaused;
    Boolean scUnused;
    UInt32 scChannelAttributes;
    SInt32 scCPULoad;
} SCStatus;
typedef SCStatus *SCStatusPtr;

typedef struct SMStatus {
    SInt16 smMaxCPULoad;
    SInt16 smNumChannels;
    SInt16 smCurCPULoad;
} SMStatus;
typedef SMStatus *SMStatusPtr;

typedef struct AudioSelection {
    long unitType;          /* unitTypeSeconds */
    UnsignedFixed selStart;
    UnsignedFixed selEnd;
} AudioSelection;
typedef AudioSelection *AudioSelectionPtr;
enum { unitTypeNoSelection = 0xFFFF, unitTypeSeconds = 0x0000 };

/* SndGetInfo's lists ('srav', 'ssav', 'chav', 'cmav'): a native handle of
 * the items in host order (UnsignedFixed rates, SInt16 sizes and channel
 * counts, OSType formats); the program disposes of it. */
typedef struct SoundInfoList {
    SInt16 count;
    Handle infoHandle;
} SoundInfoList;
enum {
    siSampleRate = 'srat', siSampleRateAvailable = 'srav', siSampleSize = 'ssiz', siSampleSizeAvailable = 'ssav',
    siNumberChannels = 'chan', siChannelAvailable = 'chav', siCompressionType = 'comp',
    siCompressionAvailable = 'cmav', siQuality = 'qual', siVolume = 'volu', siHardwareVolume = 'hvol',
    siHardwareMute = 'hmut', siSpeakerMute = 'smut', siRateMultiplier = 'rmul', siPreMixerSoundComponent = 'prmx',
};

/* ---- Channels and commands ---- */

OSErr SndNewChannel(SndChannelPtr *chan, SInt16 synth, long init, SndCallBackUPP userRoutine);
/* modifier NULL: id is a synthesizer's (squareWaveSynth, waveTableSynth,
 * sampledSynth), as Sound Manager 3 takes it; any other names a 'snth'
 * resource, which cannot run (resProblem). */
OSErr SndAddModifier(SndChannelPtr chan, SndModifierUPP modifier, SInt16 id, long init);
OSErr SndDisposeChannel(SndChannelPtr chan, Boolean quietNow);
OSErr SndDoCommand(SndChannelPtr chan, const SndCommand *cmd, Boolean noWait);
/* At once, ahead of the queue; a getter's result comes back through its
 * param2 (or, for availableCmd and versionCmd, in cmd itself). */
OSErr SndDoImmediate(SndChannelPtr chan, const SndCommand *cmd);
OSErr SndControl(SInt16 id, SndCommand *cmd);
OSErr SndChannelStatus(SndChannelPtr chan, SInt16 theLength, SCStatusPtr theStatus);
OSErr SndManagerStatus(SInt16 theLength, SMStatusPtr theStatus);
NumVersion SndSoundManagerVersion(void);
SRefCon GetSndChannelUserInfo(SndChannelPtr chan);
void SetSndChannelUserInfo(SndChannelPtr chan, SRefCon userInfo);

/* ---- Playing ---- */

/* chan NULL: a channel of its own, and the call waits for the sound. */
OSErr SndPlay(SndChannelPtr chan, SndListHandle sndHandle, Boolean async);
OSErr SndPlayDoubleBuffer(SndChannelPtr chan, SndDoubleBufferHeaderPtr theParams);
/* An AIFF or AIFF-C file (fRefNum) or a 'snd ' resource (resNum); the
 * buffer is the Sound Manager's own (bufferPtr is not used). */
OSErr SndStartFilePlay(SndChannelPtr chan, SInt16 fRefNum, SInt16 resNum, long bufferSize, void *theBuffer,
                       AudioSelectionPtr theSelection, FilePlayCompletionUPP theCompletion, Boolean async);
OSErr SndPauseFilePlay(SndChannelPtr chan);
OSErr SndStopFilePlay(SndChannelPtr chan, Boolean quietNow);

/* ---- 'snd ' resources ---- */

/* Where the sound header is in a 'snd ' resource's data. */
OSErr GetSoundHeaderOffset(SndListHandle sndHandle, long *offset);
/* Makes sndHandle a format 1 'snd ' (one bufferCmd) with a header for
 * numBytes of samples, which go at *headerLen. */
OSErr SetupSndHeader(SndListHandle sndHandle, SInt16 numChannels, UnsignedFixed sampleRate, SInt16 sampleSize,
                     OSType compressionType, SInt16 baseNote, unsigned long numBytes, SInt16 *headerLen);

/* ---- Settings ---- */

void SndGetSysBeepState(SInt16 *sysBeepState);
OSErr SndSetSysBeepState(SInt16 sysBeepState);
OSErr GetSysBeepVolume(long *level);
OSErr SetSysBeepVolume(long level);
OSErr GetDefaultOutputVolume(long *level);
OSErr SetDefaultOutputVolume(long level);
/* By selector (the si... above): a channel's, passed on to the output
 * device for what is not the channel's own. */
OSErr SndGetInfo(SndChannelPtr chan, OSType selector, void *infoPtr);
OSErr SndSetInfo(SndChannelPtr chan, OSType selector, const void *infoPtr);
/* The output device's (outputDevice NULL: the default one). */
OSErr GetSoundOutputInfo(void *outputDevice, OSType selector, void *infoPtr);
OSErr SetSoundOutputInfo(void *outputDevice, OSType selector, const void *infoPtr);
/* The Sound Manager's own settings: none it keeps (siUnknownInfoType). */
OSErr SoundManagerGetInfo(OSType selector, void *infoPtr);
OSErr SoundManagerSetInfo(OSType selector, const void *infoPtr);
/* A sound component's settings, kept by type in "Sound Preferences" in
 * the Preferences folder: settings (a native handle) is sized to them and
 * given them, name the name they were kept under; resNotFound when there
 * are none of that type. */
OSErr SetSoundPreference(OSType theType, ConstStr255Param name, Handle settings);
OSErr GetSoundPreference(OSType theType, Str255 name, Handle settings);

/* ---- Formats and compression ---- */

/* value * multiplier / divisor, in UnsignedFixed (a rate taken to another). */
UnsignedFixed UnsignedFixedMulDiv(UnsignedFixed value, UnsignedFixed multiplier, UnsignedFixed divisor);

typedef struct CompressionInfo {
    long recordSize;
    OSType format;
    SInt16 compressionID;
    UInt16 samplesPerPacket;
    UInt16 bytesPerPacket;
    UInt16 bytesPerFrame;
    UInt16 bytesPerSample;
    UInt16 futureUse1;
} CompressionInfo;
typedef CompressionInfo *CompressionInfoPtr;
typedef CompressionInfoPtr *CompressionInfoHandle;
/* A format's packets (compressionID fixedCompression: by format), for
 * numChannels of sampleSize bits. */
OSErr GetCompressionInfo(SInt16 compressionID, OSType format, SInt16 numChannels, SInt16 sampleSize,
                         CompressionInfoPtr cp);
OSErr GetCompressionName(OSType compressionType, Str255 compressionName);

/* MACE: 8-bit offset binary samples to and from 3:1 (two bytes for six
 * samples) and 6:1 (one byte for six).  cnt is packets of six samples;
 * whichChannel (from 1) of numChannels, whose samples and packets are
 * interleaved, so the other channels' bytes in outBuffer are left as they
 * were.  The StateBlocks carry the coder's state from call to call (host
 * order; zeroed to start). */
typedef struct StateBlock {
    SInt16 stateVar[64];
} StateBlock;
typedef StateBlock *StateBlockPtr;
NumVersion MACEVersion(void);
void Comp3to1(const void *inBuffer, void *outBuffer, UInt32 cnt, StateBlockPtr inState, StateBlockPtr outState,
              UInt32 numChannels, UInt32 whichChannel);
void Exp1to3(const void *inBuffer, void *outBuffer, UInt32 cnt, StateBlockPtr inState, StateBlockPtr outState,
             UInt32 numChannels, UInt32 whichChannel);
void Comp6to1(const void *inBuffer, void *outBuffer, UInt32 cnt, StateBlockPtr inState, StateBlockPtr outState,
              UInt32 numChannels, UInt32 whichChannel);
void Exp1to6(const void *inBuffer, void *outBuffer, UInt32 cnt, StateBlockPtr inState, StateBlockPtr outState,
             UInt32 numChannels, UInt32 whichChannel);

/* A sound's description: its format and where its samples are.  buffer is
 * a host pointer; the samples are bytes as the format says ('twos'
 * big-endian, 'sowt' little-endian, 'raw ' offset binary, 'NONE' either
 * by sampleSize). */
typedef struct SoundComponentData {
    long flags;
    OSType format;
    SInt16 numChannels;
    SInt16 sampleSize;
    UnsignedFixed sampleRate;
    long sampleCount;
    UInt8 *buffer;
    long reserved;
} SoundComponentData;
typedef SoundComponentData *SoundComponentDataPtr;
enum { kNoSampleRateConversion = 1 << 1, kNoChannelConversion = 1 << 3, kNoDecompression = 1 << 4 };

/* A 'snd ' resource's first sound (sndHandle a native handle of the Mac's
 * bytes): its format, buffer pointing into the handle (valid until it
 * moves), its frames (packets when compressed), and the samples' offset in
 * the handle. */
OSErr ParseSndHeader(SndListHandle sndHandle, SoundComponentData *sndInfo, unsigned long *numFrames,
                     unsigned long *dataOffset);
/* An AIFF or AIFF-C file's sound (fRefNum at its start), the offset of its
 * samples in the file; buffer NULL.  SetupAIFFHeader writes such a header
 * for numBytes of samples at the file's mark. */
OSErr ParseAIFFHeader(SInt16 fRefNum, SoundComponentData *sndInfo, unsigned long *numFrames,
                      unsigned long *dataOffset);
OSErr SetupAIFFHeader(SInt16 fRefNum, SInt16 numChannels, UnsignedFixed sampleRate, SInt16 sampleSize,
                      OSType compressionType, unsigned long numBytes, unsigned long numFrames);

/* ---- The Sound Converter ---- */

/* From one format to another, buffer by buffer, in the program's host
 * buffers: the input decoded (8-, 16-, 24- and 32-bit integers, 32- and
 * 64-bit floats, u-law, a-law, IMA 4:1, MACE 3:1 and 6:1, QDesign once its
 * 'wave' parameters are set), mixed to the output's channels, taken to its
 * rate, written uncompressed (8 or 16 bits). */
typedef struct OpaqueSoundConverter *SoundConverter;
enum { kSoundConverterDidntFillBuffer = 1 << 0, kSoundConverterHasLeftOverData = 1 << 1 };
enum { siRateConverterRollOffSlope = 'rcdb', siDecompressionParams = 'wave' };
OSErr SoundConverterOpen(const SoundComponentData *inputFormat, const SoundComponentData *outputFormat,
                         SoundConverter *sc);
OSErr SoundConverterClose(SoundConverter sc);
/* 'srat' (UnsignedFixed), 'ssiz' and 'chan' (SInt16), 'comp' (OSType), the
 * output's; siRateConverterRollOffSlope (SInt32). */
OSErr SoundConverterGetInfo(SoundConverter sc, OSType selector, void *infoPtr);
/* siRateConverterRollOffSlope: the slope (20 to 90) as the pointer, as on
 * a Mac; siDecompressionParams: a 'wave' atom's bytes (big-endian, as a
 * file has them). */
OSErr SoundConverterSetInfo(SoundConverter sc, OSType selector, void *infoPtr);
OSErr SoundConverterGetBufferSizes(SoundConverter sc, unsigned long inputBytesTarget, unsigned long *inputFrames,
                                   unsigned long *inputBytes, unsigned long *outputBytes);
OSErr SoundConverterBeginConversion(SoundConverter sc);
OSErr SoundConverterConvertBuffer(SoundConverter sc, const void *inputPtr, unsigned long inputFrames,
                                  void *outputPtr, unsigned long *outputFrames, unsigned long *outputBytes);
OSErr SoundConverterEndConversion(SoundConverter sc, void *outputPtr, unsigned long *outputFrames,
                                  unsigned long *outputBytes);
/* The fill procedure gives the converter its input: *data set to a
 * SoundComponentData of its own (sampleCount frames at buffer, which must
 * last until it is called again), TRUE while there is more. */
typedef Boolean (*SoundConverterFillBufferDataProcPtr)(SoundComponentDataPtr *data, void *refCon);
typedef struct OpaqueSoundConverterFillBufferDataUPP *SoundConverterFillBufferDataUPP;
SoundConverterFillBufferDataUPP NewSoundConverterFillBufferDataUPP(SoundConverterFillBufferDataProcPtr proc);
void DisposeSoundConverterFillBufferDataUPP(SoundConverterFillBufferDataUPP upp);
Boolean InvokeSoundConverterFillBufferDataUPP(SoundComponentDataPtr *data, void *refCon,
                                              SoundConverterFillBufferDataUPP userUPP);
/* Fills outputBuffer from what the procedure gives; what it gave and did
 * not fit waits for the next call (kSoundConverterHasLeftOverData). */
OSErr SoundConverterFillBuffer(SoundConverter sc, SoundConverterFillBufferDataUPP fillBufferDataUPP,
                               void *fillBufferDataRefCon, void *outputBuffer, unsigned long outputBufferByteSize,
                               unsigned long *bytesWritten, unsigned long *framesWritten,
                               unsigned long *outputFlags);

/* ---- Recording (the Sound Input Manager) ---- */

/* One device, "Built-in": the host's microphone in a windowed run (macOS
 * asks the user the first time), silence where there is none (headless).
 * The recording is the Toolbox's, copied into the program's buffer as it
 * comes; the completion and interrupt routines are ordinary host
 * functions, called on the machine's thread with the program's SPB.  An
 * interrupt routine is given each new piece where it lies in the
 * program's buffer (or, recording into none, a piece of its own), and may
 * change it. */
typedef struct SPB SPB;
typedef SPB *SPBPtr;
typedef void (*SICompletionProcPtr)(SPBPtr inParamPtr);
typedef void (*SIInterruptProcPtr)(SPBPtr inParamPtr, Ptr dataBuffer, SInt16 peakAmplitude, long sampleSize);
typedef SICompletionProcPtr SICompletionUPP;
typedef SIInterruptProcPtr SIInterruptUPP;
#define NewSICompletionUPP(proc) ((SICompletionUPP)(proc))
#define NewSIInterruptUPP(proc) ((SIInterruptUPP)(proc))
#define DisposeSICompletionUPP(upp) ((void)(upp))
#define DisposeSIInterruptUPP(upp) ((void)(upp))
#define InvokeSICompletionUPP(pb, upp) ((upp)(pb))
#define InvokeSIInterruptUPP(pb, buf, peak, size, upp) ((upp)((pb), (buf), (peak), (size)))
struct SPB {
    long inRefNum;
    unsigned long count;          /* bytes to record; recorded, when done */
    unsigned long milliseconds;
    unsigned long bufferLength;
    Ptr bufferPtr;                /* the program's, or NULL */
    SICompletionUPP completionRoutine;
    SIInterruptUPP interruptRoutine;
    long userLong;                /* pointer-wide, the program's */
    OSErr error;                  /* 1 (inProgress) while an asynchronous one runs */
    long unused1;
};
enum { siReadPermission = 0, siWritePermission = 1 };
enum {
    siActiveChannels = 'chac', siActiveLevels = 'lmac', siAGCOnOff = 'agc ', siAsync = 'asyn',
    siContinuous = 'cont', siDeviceBufferInfo = 'dbin', siDeviceConnected = 'dcon',
    siDeviceIcon = 'icon', siDeviceName = 'name', siInputGain = 'gain', siInputSource = 'sour',
    siInputSourceNames = 'snam', siLevelMeterOnOff = 'lmet', siOptionsDialog = 'optd', siPlayThruOnOff = 'plth',
    siRecordingQuality = 'qual', siStereoInputGain = 'sgai', siTwosComplementOnOff = 'twos',
};
enum { siBetterQuality = 'betr', siBestQuality = 'best', siGoodQuality = 'good', siNoneQuality = 'none' };
enum { siDeviceIsConnected = 1, siDeviceNotConnected = 0, siDontKnowIfConnected = -1 };
enum {
    siNoSoundInHardware = -220, siBadSoundInDevice = -221, siNoBufferSpecified = -222, siInvalidCompression = -223,
    siHardDriveTooSlow = -224, siDeviceBusyErr = -227, siBadDeviceName = -228, siBadRefNum = -229,
    siInputDeviceErr = -230, siUnknownQuality = -232,
};
NumVersion SPBVersion(void);
/* deviceIconHandle (may be NULL): a native handle of the device's icon
 * and mask ('ICN#'), the program's. */
OSErr SPBGetIndexedDevice(SInt16 count, Str255 deviceName, Handle *deviceIconHandle);
OSErr SPBOpenDevice(ConstStr255Param deviceName, SInt16 permission, long *inRefNum);
OSErr SPBCloseDevice(long inRefNum);
OSErr SPBSignInDevice(SInt16 deviceRefNum, ConstStr255Param deviceName);
OSErr SPBSignOutDevice(SInt16 deviceRefNum);
/* async: returns at once; the completion routine runs when it is done
 * (the SPB must last until then). */
OSErr SPBRecord(SPBPtr inParamPtr, Boolean asynchFlag);
OSErr SPBRecordToFile(SInt16 fRefNum, SPBPtr inParamPtr, Boolean asynchFlag);
OSErr SPBPauseRecording(long inRefNum);
OSErr SPBResumeRecording(long inRefNum);
OSErr SPBStopRecording(long inRefNum);
OSErr SPBGetRecordingStatus(long inRefNum, SInt16 *recordingStatus, SInt16 *meterLevel,
                            unsigned long *totalSamplesToRecord, unsigned long *numberOfSamplesRecorded,
                            unsigned long *totalMsecsToRecord, unsigned long *numberOfMsecsRecorded);
/* By selector (siDeviceName a Str255; siDeviceIcon and siInputSourceNames
 * a native Handle (the Mac's bytes: 'ICN#', 'STR#'); siSampleRate,
 * siCompressionType, siRecordingQuality, siInputGain and
 * siDeviceBufferInfo 32 bits; siStereoInputGain two; siLevelMeterOnOff two
 * SInt16s (on, level); the lists a SoundInfoList; the rest SInt16). */
OSErr SPBGetDeviceInfo(long inRefNum, OSType infoType, void *infoData);
OSErr SPBSetDeviceInfo(long inRefNum, OSType infoType, const void *infoData);
OSErr SPBMillisecondsToBytes(long inRefNum, long *milliseconds);
OSErr SPBBytesToMilliseconds(long inRefNum, long *byteCount);
/* The Sound Manager's own recording dialog (Record, Stop, Play, Save or
 * Cancel), at corner (the top left; 0,0: centred); quality siBestQuality
 * and the rest.  *sndHandle: NULL for a new native handle of a 'snd ', or
 * the program's, resized; SndRecordToFile writes an AIFF file. */
OSErr SndRecord(ModalFilterUPP filterProc, Point corner, OSType quality, SndListHandle *sndHandle);
OSErr SndRecordToFile(ModalFilterUPP filterProc, Point corner, OSType quality, SInt16 fRefNum);

#endif
