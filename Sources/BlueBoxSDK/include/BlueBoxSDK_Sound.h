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

#endif
