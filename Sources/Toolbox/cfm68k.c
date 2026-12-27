/*
 * CFM-68K: the Code Fragment Manager's runtime for 68k code in PEF
 * containers (Mac OS Runtime Architectures, "CFM-68K Runtime
 * Architecture"), as the CFM-68K Runtime Enabler gave a 68k Mac.
 *
 * A CFM-68K application keeps its fragment in the data fork, named by a
 * 'cfrg' 0 member of architecture 'm68k'; its resource fork has a CODE 0
 * and a CODE resource ("CFM Launch") whose code asks the Code Fragment
 * Manager, through private _CodeFragmentDispatch selectors, to prepare the
 * application and then jumps to main.  The process is made as a classic
 * application's (seg_launch: the A5 world CODE 0 asks for, the stack), and
 * the fragment is prepared here directly: its sections instantiated, its
 * imports bound (loading the 68k libraries it needs), its relocations run.
 * Then its init routines run, libraries' first, and main.
 *
 * The 68k fragment's data section holds its A5 world: its globals below
 * A5, and above it the application's parameters and jump table, as a
 * classic application's.  A transition vector is two longs, the code and
 * the A5 of the fragment the routine belongs to.  A call through one loads
 * A1 with the vector's address plus 4 and jumps to the code (MOVEA.L
 * (A1)+,A0; JSR (A0)); the routine sets its own A5 from (A1) and the
 * caller puts back its A5 from its frame afterwards.  Arguments are pushed
 * last first, each a long, and the routine called pops them (RTD), the
 * result in D0; a routine with a variable argument list leaves them to its
 * caller.  (These are what the corpus's fragments do: Apple's
 * ObjectSupportLib, Metrowerks' and Microsoft's code.)
 *
 * Imports from InterfaceLib and Blue Box's other libraries bind to
 * transition vectors of ours whose code hands the call to the PowerPC
 * export of the same name (cfm.c's natives), the arguments where a
 * PowerPC caller would have put them, so 68k and PowerPC programs share
 * one implementation.  The glue has to pop the arguments, so it needs
 * their number: cfm68k_gen.c has it for every routine the interface
 * definitions know, and the table below for the rest.  Mixed Mode's
 * routine descriptors carry the CFM-68K routines (kCFM68kRTA) and their
 * procInfo, which says how their callers pass arguments.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cfm68k.h"
#include "forks.h"
#include "machine.h"
#include "ppc_bridge.h"
#include "tb_internal.h"
#include "trap.h"

enum { kImportLibraryCFrag = 0, kApplicationCFrag = 1 };
enum { kMemoryCFragLocator = 0, kDataForkCFragLocator = 1, kResourceCFragLocator = 2 };
enum { kCodeCFragSymbol = 0, kDataCFragSymbol = 1, kTVectorCFragSymbol = 2 };
enum {
    cfragConnectionIDErr = -2801,
    cfragNoSymbolErr = -2802,
    cfragNoLibraryErr = -2804,
    cfragFragmentFormatErr = -2806,
    cfragArchitectureErr = -2813,
    cfragInitFunctionErr = -2833,
};
enum { kCode = 0, kUnpackedData, kPatternData, kConstant, kLoader, kDebug, kExecData, kException, kTraceback };
enum { ARCH_M68K = 0x6D36386Bu /* m68k */, ARCH_PWPC = 0x70777063u /* pwpc */, ARCH_ANY = 0x3F3F3F3Fu };
/* Connection IDs of 68k fragments: apart from cfm.c's (an index + 1). */
#define CONN_BASE 0x68000000u
/* The one context, as cfm.c's. */
#define CFM_CONTEXT 1

/* Mixed Mode's procInfo conventions (MixedMode.h). */
enum { kPascalStackBased = 0, kCStackBased = 1, kRegisterBased = 2, kThinkCStackBased = 5,
       kD0DispatchedPascalStackBased = 8, kD0DispatchedCStackBased = 9, kD1DispatchedPascalStackBased = 12,
       kStackDispatchedPascalStackBased = 14, kSpecialCase = 15 };
enum { kM68kISA = 0, kCFM68kRTA = 0x10 };

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* Floating-point values in guest memory (the 68k stack, a result's hidden
 * pointer): a double is eight big-endian bytes, a float four. */
static double bits_to_double(uint64_t b) { double d; memcpy(&d, &b, 8); return d; }
static uint64_t double_to_bits(double d) { uint64_t b; memcpy(&b, &d, 8); return b; }
static uint32_t float_to_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static double rd_double_g(gaddr p) { return bits_to_double((uint64_t)rd32(p) << 32 | rd32(p + 4)); }
static float rd_float_g(gaddr p) { uint32_t u = rd32(p); float f; memcpy(&f, &u, 4); return f; }

static void pname_to_c(const uint8_t *p, char *out, size_t outsize)
{
    size_t n = p[0] < outsize - 1 ? p[0] : outsize - 1;
    memcpy(out, p + 1, n);
    out[n] = 0;
}

/* ---------------------------------------------------------------------- */
/* Fragments */

typedef struct {
    char *name;
    gaddr addr;
    uint8_t cls;
} frag68_export;

#define MAX_FRAG68_SECTIONS 8
typedef struct {
    char name[64];     /* the fragment's name, "" for the application */
    char app_name[64]; /* the application's name in its 'cfrg' */
    char path[1024];   /* the file it came from ("" from memory) */
    uint32_t offset, length;
    gaddr memory;      /* a container prepared from memory: where it was */
    uint32_t rtype;    /* a segmented one's: the resource its 'cfrg' names */
    int16_t rid;
    gaddr main_tv, init_tv, term_tv;
    frag68_export *exports;
    uint32_t nexports;
    bool native;       /* a library of ours (InterfaceLib ...) */
    bool termed;
    gaddr code, data;
    uint32_t code_size, data_size;
    gaddr sections[MAX_FRAG68_SECTIONS];
    uint32_t section_sizes[MAX_FRAG68_SECTIONS];
} frag68;

#define MAX_FRAG68 64
static frag68 frags68[MAX_FRAG68];
static int nfrags68;
static char app68_dir[1024], app68_file[1024];
/* Init routines still to run at launch, in order. */
static int init68_queue[MAX_FRAG68];
static int ninit68, init68_next, init68_running = -1;
static gaddr app68_a5;

static frag68 *connection68(uint32_t id)
{
    return id > CONN_BASE && id <= CONN_BASE + (uint32_t)nfrags68 ? &frags68[id - CONN_BASE - 1] : NULL;
}

static const char *frag_label(const frag68 *f)
{
    if (f->name[0])
        return f->name;
    if (f->app_name[0])
        return f->app_name;
    const char *slash = strrchr(f->path, '/');
    return slash ? slash + 1 : f->path;
}

/* ---------------------------------------------------------------------- */
/* Glue: guest memory for transition vectors, import records and code */

static gaddr glue68_area;
static uint32_t glue68_used, glue68_size;

static gaddr glue68_alloc(uint32_t n)
{
    n = (n + 3) & ~3u;
    if (!glue68_area || glue68_used + n > glue68_size) {
        glue68_size = 0x8000;
        glue68_area = tb_NewPtr((int32_t)glue68_size, true, true);
        glue68_used = 0;
        if (!glue68_area)
            return 0;
    }
    gaddr p = glue68_area + glue68_used;
    glue68_used += n;
    return p;
}

/* An import's record, which its transition vector's code passes in A0. */
enum {
    R_PPC_TV = 0,  /* the PowerPC export's transition vector (cfm.c's native), 0 if none */
    R_NARGS = 4,   /* the longs of arguments it pops, -1 if not known */
    R_FLAGS = 6,
    R_OWN = 8,     /* RF_OWN: the index of our own 68k routine for it */
    R_NAME = 12,   /* "symbol from library" (a C string's address) */
    R_SIZE = 16,
};
enum { RF_OWN = 1, RF_CALLER_POPS = 2, RF_MISSING = 4, RF_NO_LIBRARY = 8 };
BB_LAYOUT("cfm68k.c import record", R_SIZE);

/* The routines InterfaceLib's glue for CFM-68K has to do on its own: the
 * ones about the Code Fragment Manager and Mixed Mode, whose PowerPC forms
 * speak of PowerPC code, and the ones about A5.  Each gets the stack as
 * its caller left it (sp: the return address, then the arguments) and
 * answers in D0; false hands the call to the PowerPC export after all. */
typedef bool (*own_fn)(cpu68k *c, gaddr sp);
typedef struct {
    const char *name;
    own_fn fn;
    int8_t nargs;       /* -1: a variable list, which the caller pops */
} own_routine;
static int own_find(const char *name, int *nargs);
static bool own_call(unsigned i, cpu68k *c, gaddr sp);

/* Names whose arguments the interface definitions don't give (the File
 * Manager's and the Component Manager's glue, the string conversions and
 * the rest of what InterfaceLib exports by hand: cfm.c's tables), or give
 * as the 68k inline glue has them, not the routine (GetFrontProcess's
 * pushes a dummy long after the pointer).  These come first. */
static const cfm68k_arg_count more_arg_counts[] = {
    { "GetFrontProcess", 1 },
    { "C2PStr", 1 },
    { "CloseComponent", 1 },
    { "ComponentFunctionImplemented", 2 },
    { "CountComponents", 1 },
    { "DirCreate", 4 },
    { "FindNextComponent", 2 },
    { "GetAppFont", 0 },
    { "GetComponentInfo", 5 },
    { "GetComponentVersion", 1 },
    { "GetDefFontSize", 0 },
    { "GetGrayRgn", 0 },
    { "GetMyZone", 0 },
    { "GetNodeAddress", 2 },
    { "GetSysFont", 0 },
    { "HCreate", 5 },
    { "HDelete", 3 },
    { "HGetFInfo", 4 },
    { "HGetVol", 3 },
    { "HOpen", 5 },
    { "HOpenDF", 5 },
    { "HOpenRF", 5 },
    { "HRename", 4 },
    { "HRstFLock", 3 },
    { "HSetFInfo", 4 },
    { "HSetFLock", 3 },
    { "HSetVol", 3 },
    { "IUCompPString", 3 },
    { "IUEqualPString", 3 },
    { "InlineGetHandleSize", 1 },
    { "IsCmdChar", 2 },
    { "LMGetSysFontSize", 0 },
    { "LMSetSysFontSize", 1 },
    { "LockMemory", 2 },
    { "LowerText", 2 },
    { "Microseconds", 1 },
    { "NBPExtract", 5 },
    { "NBPSetEntity", 4 },
    { "OpenADefaultComponent", 3 },
    { "OpenComponent", 1 },
    { "OpenDefaultComponent", 2 },
    { "P2CStr", 1 },
    { "PBControlImmed", 1 },
    { "PKillNBP", 2 },
    { "PLookupName", 2 },
    { "PSendRequest", 2 },
    { "ReadLocation", 1 },
    { "RegisterComponentResourceFile", 2 },
    { "ResolveComponentAlias", 1 },
    { "SleepQInstall", 1 },
    { "SleepQRemove", 1 },
    { "StdFilterProc", 3 },
    { "SysBreak", 0 },
    { "SysBreakStr", 1 },
    { "UnlockMemory", 2 },
    { "UnregisterComponent", 1 },
    { "UpperText", 2 },
    { "YieldToAnyThread", 0 },
    { "GetEventQueue", 0 },
    { "FlushInstructionCache", 0 },
    { "FlushDataCache", 0 },
    { "FlushCodeCacheRange", 2 },
    { "MakeDataExecutable", 2 },
    /* Internet Config (InternetConfig.h), and its component calls. */
    { "ICStart", 2 }, { "ICStop", 1 }, { "ICFindConfigFile", 3 }, { "ICFindUserConfigFile", 2 },
    { "ICGeneralFindConfigFile", 5 }, { "ICChooseConfig", 1 }, { "ICChooseNewConfig", 1 },
    { "ICGetConfigName", 3 }, { "ICGetConfigReference", 2 }, { "ICSetConfigReference", 3 },
    { "ICSpecifyConfigFile", 2 }, { "ICGetSeed", 2 }, { "ICGetPerm", 2 }, { "ICDefaultFileName", 2 },
    { "ICGetComponentInstance", 2 }, { "ICBegin", 2 }, { "ICGetPref", 5 }, { "ICSetPref", 5 },
    { "ICFindPrefHandle", 4 }, { "ICGetPrefHandle", 4 }, { "ICSetPrefHandle", 4 }, { "ICCountPref", 2 },
    { "ICGetIndPref", 3 }, { "ICDeletePref", 2 }, { "ICEnd", 1 }, { "ICEditPreferences", 2 },
    { "ICParseURL", 7 }, { "ICLaunchURL", 6 }, { "ICMapFilename", 3 }, { "ICMapTypeCreator", 5 },
    { "ICGetVersion", 3 },
    { "ICCStart", 2 }, { "ICCStop", 1 }, { "ICCFindConfigFile", 3 }, { "ICCGetPref", 5 }, { "ICCSetPref", 5 },
    { "ICCBegin", 2 }, { "ICCEnd", 1 }, { "ICCLaunchURL", 6 }, { "ICCParseURL", 7 }, { "ICCMapFilename", 3 },
    { "ICCMapTypeCreator", 5 }, { "ICCGetSeed", 2 }, { "ICCEditPreferences", 2 }, { "ICCFindPrefHandle", 4 },
    /* Open Transport (OpenTransport.h, OpenTptInternet.h). */
    { "InitOpenTransport", 0 }, { "CloseOpenTransport", 0 }, { "OTOpenEndpoint", 4 },
    { "OTAsyncOpenEndpoint", 5 }, { "OTOpenMapper", 3 }, { "OTAsyncOpenMapper", 4 }, { "OTBind", 3 },
    { "OTUnbind", 1 }, { "OTConnect", 3 }, { "OTRcvConnect", 2 }, { "OTListen", 2 }, { "OTAccept", 3 },
    { "OTSndDisconnect", 2 }, { "OTSndOrderlyDisconnect", 1 }, { "OTRcvDisconnect", 2 },
    { "OTRcvOrderlyDisconnect", 1 }, { "OTRcv", 4 }, { "OTSnd", 4 }, { "OTSndUData", 2 }, { "OTRcvUData", 3 },
    { "OTRcvUDErr", 2 }, { "OTLook", 1 }, { "OTCloseProvider", 1 }, { "OTSetAsynchronous", 1 },
    { "OTSetSynchronous", 1 }, { "OTSetBlocking", 1 }, { "OTSetNonBlocking", 1 }, { "OTIsBlocking", 1 },
    { "OTIsSynchronous", 1 }, { "OTInstallNotifier", 3 }, { "OTRemoveNotifier", 1 }, { "OTIoctl", 3 },
    { "OTOptionManagement", 3 }, { "OTGetEndpointInfo", 2 }, { "OTGetEndpointState", 1 },
    { "OTCountDataBytes", 2 }, { "OTGetProtAddress", 3 }, { "OTResolveAddress", 4 }, { "OTAlloc", 4 },
    { "OTFree", 2 }, { "OTCreateConfiguration", 1 }, { "OTDestroyConfiguration", 1 },
    { "OTCloneConfiguration", 1 }, { "OTAllocMem", 1 }, { "OTFreeMem", 1 }, { "OTDelay", 1 }, { "OTIdle", 0 },
    { "OTEnterNotifier", 1 }, { "OTLeaveNotifier", 1 }, { "OTAckSends", 1 }, { "OTDontAckSends", 1 },
    { "OTIsAckingSends", 1 }, { "OTCancelSynchronousCalls", 2 }, { "OTSendIoctl", 3 }, { "OTRegisterName", 3 },
    { "OTDeleteName", 2 }, { "OTDeleteNameByID", 2 }, { "OTLookupName", 3 },
    { "OTOpenInternetServices", 3 }, { "OTAsyncOpenInternetServices", 4 }, { "OTInetStringToHost", 2 },
    { "OTInetHostToString", 2 }, { "OTInetStringToAddress", 3 }, { "OTInetAddressToName", 3 },
    { "OTInetSysInfo", 3 }, { "OTInetMailExchange", 4 }, { "OTInetQuery", 9 }, { "OTInitInetAddress", 3 },
    { "OTInitDNSAddress", 2 }, { "OTInetGetInterfaceInfo", 2 }, { "OTInetGetSecondaryAddresses", 3 },
    { "OTGetTimeStamp", 1 }, { "OTElapsedMilliseconds", 1 }, { "OTElapsedMicroseconds", 1 },
    { "OTGetClockTimeInSecs", 0 }, { "OTSubtractTimeStamps", 3 }, { "OTTimeStampInMilliseconds", 1 },
    { "OTTimeStampInMicroseconds", 1 }, { "OTMemzero", 2 }, { "OTMemcpy", 3 }, { "OTMemmove", 3 },
    { "OTMemcmp", 3 }, { "OTMemset", 3 }, { "OTStrLength", 1 }, { "OTStrCopy", 2 }, { "OTStrCat", 2 },
    { "OTStrEqual", 2 }, { "OTCreateTimerTask", 2 }, { "OTScheduleTimerTask", 2 }, { "OTCancelTimerTask", 1 },
    { "OTDestroyTimerTask", 1 }, { "OTCreateDeferredTask", 2 }, { "OTScheduleDeferredTask", 1 },
    { "OTDestroyDeferredTask", 1 }, { "OTCreateSystemTask", 2 }, { "OTScheduleSystemTask", 1 },
    { "OTDestroySystemTask", 1 }, { "OTAtomicSetBit", 2 }, { "OTAtomicClearBit", 2 }, { "OTAtomicTestBit", 2 },
    { "OTAtomicAdd32", 2 }, { "OTCompareAndSwap32", 3 }, { "OTCompareAndSwapPtr", 3 }, { "OTEnqueue", 3 },
    { "OTDequeue", 2 }, { "OTLIFOEnqueue", 2 }, { "OTLIFODequeue", 1 }, { "OTLIFOStealList", 1 },
    { "OTReverseList", 1 }, { "OTCanMakeSyncCall", 0 }, { "OTCanLoadLibraries", 0 },
    /* The Network Setup library (NetworkSetup.h, CfgOpenTpt). */
    { "OTCfgOpenDatabase", 1 }, { "OTCfgCloseDatabase", 1 }, { "OTCfgGetAreasCount", 2 }, { "OTCfgGetAreasList", 4 },
    { "OTCfgGetCurrentArea", 2 }, { "OTCfgSetCurrentArea", 2 }, { "OTCfgCreateArea", 3 }, { "OTCfgDeleteArea", 2 },
    { "OTCfgDuplicateArea", 3 }, { "OTCfgSetAreaName", 4 }, { "OTCfgGetAreaName", 3 }, { "OTCfgOpenArea", 2 },
    { "OTCfgCloseArea", 2 }, { "OTCfgBeginAreaModifications", 3 }, { "OTCfgCommitAreaModifications", 3 },
    { "OTCfgAbortAreaModifications", 2 }, { "OTCfgGetEntitiesCount", 5 }, { "OTCfgGetEntitiesList", 7 },
    { "OTCfgCreateEntity", 4 }, { "OTCfgDeleteEntity", 2 }, { "OTCfgDuplicateEntity", 3 },
    { "OTCfgSetEntityName", 4 }, { "OTCfgGetEntityArea", 2 }, { "OTCfgGetEntityName", 2 },
    { "OTCfgGetEntityLogicalName", 3 }, { "OTCfgChangeEntityArea", 2 }, { "OTCfgIsSameEntityRef", 3 },
    { "OTCfgIsSameAreaID", 2 }, { "OTCfgOpenPrefs", 4 }, { "OTCfgClosePrefs", 1 }, { "OTCfgSetPrefs", 4 },
    { "OTCfgDeletePrefs", 2 }, { "OTCfgGetPrefs", 4 }, { "OTCfgGetPrefsSize", 3 }, { "OTCfgGetTemplate", 5 },
    { "OTCfgGetDefault", 3 }, { "OTCfgGetPrefsTOCCount", 2 }, { "OTCfgGetPrefsTOC", 3 },
    { "OTCfgInstallNotifier", 5 }, { "OTCfgRemoveNotifier", 3 }, { "OTCfgEncrypt", 3 }, { "OTCfgDecrypt", 3 },
    /* NetSprocket 1.7 (NetSprocket.h). */
    { "NSpInitialize", 5 }, { "NSpProtocol_New", 2 }, { "NSpProtocol_Dispose", 1 },
    { "NSpProtocol_ExtractDefinitionString", 2 }, { "NSpProtocolList_New", 2 }, { "NSpProtocolList_Dispose", 1 },
    { "NSpProtocolList_Append", 2 }, { "NSpProtocolList_Remove", 2 }, { "NSpProtocolList_RemoveIndexed", 2 },
    { "NSpProtocolList_GetCount", 1 }, { "NSpProtocolList_GetIndexedRef", 2 }, { "NSpProtocol_CreateAppleTalk", 4 },
    { "NSpProtocol_CreateIP", 3 }, { "NSpDoModalJoinDialog", 5 }, { "NSpDoModalHostDialog", 5 },
    { "NSpGame_Host", 9 }, { "NSpGame_Join", 8 }, { "NSpGame_EnableAdvertising", 3 }, { "NSpGame_Dispose", 2 },
    { "NSpGame_GetInfo", 2 }, { "NSpMessage_Send", 3 }, { "NSpMessage_Get", 1 }, { "NSpMessage_Release", 2 },
    { "NSpMessage_SendTo", 6 }, { "NSpPlayer_ChangeType", 3 }, { "NSpPlayer_Remove", 2 },
    { "NSpPlayer_GetAddress", 3 }, { "NSpPlayer_GetMyID", 1 }, { "NSpPlayer_GetInfo", 3 },
    { "NSpPlayer_ReleaseInfo", 2 }, { "NSpPlayer_GetEnumeration", 2 }, { "NSpPlayer_ReleaseEnumeration", 2 },
    { "NSpPlayer_GetRoundTripTime", 2 }, { "NSpPlayer_GetThruput", 2 }, { "NSpGroup_New", 2 },
    { "NSpGroup_Dispose", 2 }, { "NSpGroup_AddPlayer", 3 }, { "NSpGroup_RemovePlayer", 3 },
    { "NSpGroup_GetInfo", 3 }, { "NSpGroup_ReleaseInfo", 2 }, { "NSpGroup_GetEnumeration", 2 },
    { "NSpGroup_ReleaseEnumeration", 2 }, { "NSpSetConnectTimeout", 1 }, { "NSpClearMessageHeader", 1 },
    { "NSpGetCurrentTimeStamp", 1 }, { "NSpConvertOTAddrToAddressReference", 1 },
    { "NSpConvertAddressReferenceToOTAddr", 1 }, { "NSpReleaseAddressReference", 1 },
    { "NSpInstallJoinRequestHandler", 2 }, { "NSpInstallAsyncMessageHandler", 2 }, { "NSpInstallCallbackHandler", 2 },
    /* DrawSprocket 1.7 (DrawSprocket.h). */
    { "DSpStartup", 0 }, { "DSpShutdown", 0 }, { "DSpGetFirstContext", 2 }, { "DSpGetNextContext", 2 },
    { "DSpGetCurrentContext", 2 }, { "DSpFindBestContext", 2 }, { "DSpFindBestContextOnDisplayID", 3 },
    { "DSpCanUserSelectContext", 2 }, { "DSpUserSelectContext", 4 }, { "DSpProcessEvent", 2 },
    { "DSpSetBlankingColor", 1 }, { "DSpSetDebugMode", 1 }, { "DSpFindContextFromPoint", 2 }, { "DSpGetMouse", 1 },
    { "DSpAltBuffer_New", 4 }, { "DSpAltBuffer_Dispose", 1 }, { "DSpAltBuffer_InvalRect", 2 },
    { "DSpAltBuffer_GetCGrafPtr", 4 }, { "DSpContext_GetAttributes", 2 }, { "DSpContext_Reserve", 2 },
    { "DSpContext_Queue", 3 }, { "DSpContext_Switch", 2 }, { "DSpContext_Release", 1 }, { "DSpContext_Dispose", 1 },
    { "DSpContext_GetDisplayID", 2 }, { "DSpContext_GlobalToLocal", 2 }, { "DSpContext_LocalToGlobal", 2 },
    { "DSpContext_SetVBLProc", 3 }, { "DSpContext_GetFlattenedSize", 2 }, { "DSpContext_Flatten", 2 },
    { "DSpContext_Restore", 2 }, { "DSpContext_GetMonitorFrequency", 2 }, { "DSpContext_SetMaxFrameRate", 2 },
    { "DSpContext_GetMaxFrameRate", 2 }, { "DSpContext_SetState", 2 }, { "DSpContext_GetState", 2 },
    { "DSpContext_IsBusy", 2 }, { "DSpContext_SetCLUTEntries", 4 }, { "DSpContext_GetCLUTEntries", 4 },
    { "DSpContext_FadeGammaOut", 2 }, { "DSpContext_FadeGammaIn", 2 }, { "DSpContext_FadeGamma", 3 },
    { "DSpContext_SwapBuffers", 3 }, { "DSpContext_GetBackBuffer", 3 }, { "DSpContext_GetFrontBuffer", 2 },
    { "DSpContext_SetDirtyRect", 2 }, { "DSpContext_InvalBackBufferRect", 2 },
    { "DSpContext_SetUnderlayAltBuffer", 2 }, { "DSpContext_GetUnderlayAltBuffer", 2 }, { "DSpBlit_Faster", 2 },
    { "DSpBlit_Fastest", 2 },
    /* InputSprocket 1.7 (InputSprocket.h). */
    { "ISpStartup", 0 }, { "ISpShutdown", 0 }, { "ISpStop", 0 }, { "ISpSuspend", 0 }, { "ISpResume", 0 },
    { "ISpTickle", 0 }, { "ISpInit", 8 }, { "ISpConfigure", 1 }, { "ISpElement_NewVirtual", 3 },
    { "ISpElement_NewVirtualFromNeeds", 4 }, { "ISpElement_DisposeVirtual", 2 }, { "ISpElement_GetDevice", 2 },
    { "ISpElement_GetGroup", 2 }, { "ISpElement_GetInfo", 2 }, { "ISpElement_GetConfigurationInfo", 3 },
    { "ISpElement_GetSimpleState", 2 }, { "ISpElement_GetComplexState", 3 }, { "ISpElement_GetNextEvent", 4 },
    { "ISpElement_Flush", 1 }, { "ISpElementList_New", 4 }, { "ISpElementList_Dispose", 1 },
    { "ISpGetGlobalElementList", 1 }, { "ISpElementList_AddElements", 4 }, { "ISpElementList_RemoveElements", 3 },
    { "ISpElementList_Extract", 4 }, { "ISpElementList_ExtractByKind", 5 }, { "ISpElementList_ExtractByLabel", 5 },
    { "ISpElementList_GetNextEvent", 4 }, { "ISpElementList_Flush", 1 }, { "ISpDevices_Extract", 3 },
    { "ISpDevices_ExtractByClass", 4 }, { "ISpDevices_ExtractByIdentifier", 4 }, { "ISpDevices_ActivateClass", 1 },
    { "ISpDevices_DeactivateClass", 1 }, { "ISpDevices_Activate", 2 }, { "ISpDevices_Deactivate", 2 },
    { "ISpDevice_IsActive", 2 }, { "ISpDevice_GetDefinition", 3 }, { "ISpDevice_GetElementList", 2 },
    { "ISpTimeToMicroseconds", 2 },
    { "c2pstr", 1 },
    { "debugstr", 1 },
    { "equalstring", 4 },
    { "getindstring", 3 },
    { "p2cstr", 1 },
};

/* Imports whose PowerPC exports use the floating-point registers (MathLib
 * above all).  A CFM-68K caller keeps floating-point arguments on the stack
 * (a float four bytes, a double eight) and expects a double or extended
 * result through a hidden pointer it pushes after the visible arguments,
 * the address answered in D0 (Mac OS Runtime Architectures, "CFM-68K
 * Runtime Conventions", the function-value-return and parameter sections);
 * our PowerPC exports take the arguments in f1 on and answer in f1.  These
 * signatures say which arguments and which result are floating point so the
 * glue can move them between the stack and the registers.  Each letter of
 * `args`: 'i' a long (an integer or a pointer, including a pointer to a
 * float or double), 'f' a float (four stack bytes, a double in a register),
 * 'd' a double (eight stack bytes, two register slots).  `ret`: 'v' none,
 * 'i' a long in D0, 'f' a float's bits in D0, 'd' a double stored through
 * the hidden pointer.  MathLib's long double is a double-double held in two
 * FP registers, which a 68k extended (ten or twelve stack bytes) is not, so
 * the long double routines are left out and still halt if a program imports
 * them. */
typedef struct {
    const char *name;
    const char *args;
    char ret;
} fp_sig;
static const fp_sig fp_sigs[] = {
    /* double f(double) */
    { "acos", "d", 'd' }, { "acosh", "d", 'd' }, { "asin", "d", 'd' }, { "asinh", "d", 'd' },
    { "atan", "d", 'd' }, { "atanh", "d", 'd' }, { "cbrt", "d", 'd' }, { "ceil", "d", 'd' },
    { "cos", "d", 'd' }, { "cosh", "d", 'd' }, { "erf", "d", 'd' }, { "erfc", "d", 'd' },
    { "exp", "d", 'd' }, { "exp2", "d", 'd' }, { "expm1", "d", 'd' }, { "fabs", "d", 'd' },
    { "floor", "d", 'd' }, { "gamma", "d", 'd' }, { "lgamma", "d", 'd' }, { "log", "d", 'd' },
    { "log10", "d", 'd' }, { "log1p", "d", 'd' }, { "log2", "d", 'd' }, { "logb", "d", 'd' },
    { "nearbyint", "d", 'd' }, { "rint", "d", 'd' }, { "round", "d", 'd' }, { "sin", "d", 'd' },
    { "sinh", "d", 'd' }, { "sqrt", "d", 'd' }, { "tan", "d", 'd' }, { "tanh", "d", 'd' },
    { "trunc", "d", 'd' },
    /* double f(double, double) */
    { "annuity", "dd", 'd' }, { "atan2", "dd", 'd' }, { "compound", "dd", 'd' }, { "copysign", "dd", 'd' },
    { "fdim", "dd", 'd' }, { "fmax", "dd", 'd' }, { "fmin", "dd", 'd' }, { "fmod", "dd", 'd' },
    { "hypot", "dd", 'd' }, { "nextafterd", "dd", 'd' }, { "pow", "dd", 'd' }, { "remainder", "dd", 'd' },
    /* double f(double, integer or pointer); remquo(double, double, int *) */
    { "ldexp", "di", 'd' }, { "scalb", "di", 'd' }, { "frexp", "di", 'd' }, { "modf", "di", 'd' },
    { "remquo", "ddi", 'd' },
    /* a double result from a pointer or no argument */
    { "__inf", "", 'd' }, { "randomx", "i", 'd' }, { "x80tod", "i", 'd' }, { "dec2num", "i", 'd' },
    { "nan", "i", 'd' },
    /* floats */
    { "modff", "fi", 'f' }, { "nextafterf", "ff", 'f' }, { "nanf", "i", 'f' }, { "dec2f", "i", 'f' },
    /* a long or relation from a double or float argument */
    { "rinttol", "d", 'i' }, { "roundtol", "d", 'i' }, { "relation", "dd", 'i' },
    { "__fpclassifyd", "d", 'i' }, { "__isfinited", "d", 'i' }, { "__isnan", "d", 'i' },
    { "__isnand", "d", 'i' }, { "__isnormald", "d", 'i' }, { "__signbitd", "d", 'i' },
    { "__isnanf", "f", 'i' }, { "__fpclassifyf", "f", 'i' }, { "__isfinitef", "f", 'i' },
    { "__isnormalf", "f", 'i' }, { "__signbitf", "f", 'i' },
    /* void f(..., double, ...), so the glue sets the register even though the
     * result is nothing */
    { "num2dec", "idi", 'v' },
};

static const fp_sig *fp_sig_find(const char *name)
{
    for (unsigned i = 0; i < sizeof fp_sigs / sizeof fp_sigs[0]; i++)
        if (!strcmp(fp_sigs[i].name, name))
            return &fp_sigs[i];
    return NULL;
}

/* The longs such a routine's caller pushes: its arguments (a double two
 * each, the rest one) and, for a double result, the hidden pointer. */
static int fp_sig_longs(const fp_sig *s)
{
    int n = s->ret == 'd' ? 1 : 0;
    for (const char *a = s->args; *a; a++)
        n += *a == 'd' ? 2 : 1;
    return n;
}

/* Whether the glue has to touch the FP registers at all. */
static bool fp_sig_is_fp(const fp_sig *s)
{
    if (s->ret == 'f' || s->ret == 'd')
        return true;
    for (const char *a = s->args; *a; a++)
        if (*a == 'f' || *a == 'd')
            return true;
    return false;
}

/* A floating-point import was called from CFM-68K code: marshal its stack
 * arguments into the PowerPC registers its export reads (the floating-point
 * ones into f1 on) and move its result back as CFM-68K wants it.  The
 * caller's return address is at sp, its arguments above; ppc_tv is the
 * export's transition vector. */
static void fp_import(cpu68k *c, gaddr sp, gaddr ret, gaddr ppc_tv, const fp_sig *s, const char *name)
{
    int longs = fp_sig_longs(s);
    /* A double result's hidden pointer is pushed after the visible
     * arguments, so it is the first word; the arguments follow it. */
    gaddr hidden = s->ret == 'd' ? rd32(sp + 4) : 0;
    gaddr base = sp + 4 + (s->ret == 'd' ? 4u : 0u);
    ppc_cpu regs;
    memset(&regs, 0, sizeof regs);
    for (int i = 0; i < 8; i++)
        regs.gpr[3 + i] = rd32(base + 4u * (uint32_t)i);
    regs.gpr[1] = base - 24; /* the rest read at 24(r1) on */
    regs.lr = ret;
    int w = 0, fi = 0;
    for (const char *a = s->args; *a; a++) {
        if (*a == 'f')
            ppc_set_fpr(&regs, 1 + fi++, (double)rd_float_g(base + 4u * (uint32_t)w));
        else if (*a == 'd')
            ppc_set_fpr(&regs, 1 + fi++, rd_double_g(base + 4u * (uint32_t)w));
        w += *a == 'd' ? 2 : 1;
    }
    bool ppc_was_halted = g_ppc.halted;
    /* The registers a CFM-68K caller keeps (D3-D7, A2-A6), as the integer
     * glue does. */
    uint32_t kept[10];
    memcpy(kept, &c->d[3], 5 * sizeof kept[0]);
    memcpy(kept + 5, &c->a[2], 5 * sizeof kept[0]);
    cfm_call_native(&regs, ppc_tv);
    memcpy(&c->d[3], kept, 5 * sizeof kept[0]);
    memcpy(&c->a[2], kept + 5, 5 * sizeof kept[0]);
    if (!ppc_was_halted && g_ppc.halted && !regs.halted) {
        regs.halted = true;
        snprintf(regs.halt_reason, sizeof regs.halt_reason, "%s", g_ppc.halt_reason);
        g_ppc.halted = false;
    }
    if (regs.halted) {
        if (!c->halted)
            cpu_halt(c, "%s", regs.halt_reason);
        return;
    }
    if (c->halted)
        return;
    if (regs.stop) {
        /* A drain abandoned the call: made again when the machine goes on
         * (A0 still has the record, the stack untouched). */
        c->pc = c->op_pc;
        c->stopped = true;
        return;
    }
    if (regs.pc != ret) {
        cpu_halt(c, "%s went to %08X, not back to its CFM-68K caller", name, regs.pc);
        return;
    }
    if (s->ret == 'd') {
        uint64_t b = double_to_bits(ppc_fpr(&regs, 1));
        if (hidden) {
            wr32(hidden, (uint32_t)(b >> 32));
            wr32(hidden + 4, (uint32_t)b);
        }
        c->d[0] = c->a[0] = hidden;
    } else if (s->ret == 'f') {
        c->d[0] = float_to_bits((float)ppc_fpr(&regs, 1));
    } else {
        c->d[0] = c->a[0] = regs.gpr[3];
    }
    LOGF(LOG_TRAPS, "  CFM-68K %s -> (floating point)\n", name);
    c->a[7] = sp + 4 + 4u * (uint32_t)longs;
    c->pc = ret;
}

/* The longs of arguments a routine of ours takes, -1 if not known. */
static int arg_longs(const char *name)
{
    const fp_sig *fs = fp_sig_find(name);
    if (fs)
        return fp_sig_longs(fs);
    for (unsigned i = 0; i < sizeof more_arg_counts / sizeof more_arg_counts[0]; i++)
        if (!strcmp(more_arg_counts[i].name, name))
            return more_arg_counts[i].longs;
    unsigned lo = 0, hi = cfm68k_arg_count_n;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        int c = strcmp(cfm68k_arg_counts[mid].name, name);
        if (!c)
            return cfm68k_arg_counts[mid].longs;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return -1;
}

int cfm68k_arg_longs(const char *name) { return arg_longs(name); }

/* The import glue's 68k routine and the stub it jumps to. */
static void import_native(cpu68k *c, uint16_t tw);
static gaddr import_stub(void) { return native_stub_for(import_native, "CFM-68K import", 0); }

/* Our transition vectors, one per name (so a routine has one address
 * whoever imports it). */
#define MAX_OUR_TVS 1024
static struct {
    char name[48];
    gaddr tv;
} our_tvs[MAX_OUR_TVS];
static int nour_tvs;

/* A transition vector whose code calls the import glue with record rec in
 * A0: MOVEA.L #rec,A0; JMP stub. */
static gaddr glue_tvector(gaddr rec)
{
    gaddr code = glue68_alloc(12), tv = glue68_alloc(8);
    if (!code || !tv)
        return 0;
    wr16(code, 0x207C);
    wr32(code + 2, rec);
    wr16(code + 6, 0x4EF9);
    wr32(code + 8, import_stub());
    wr32(tv, code);
    wr32(tv + 4, rec);
    return tv;
}

static gaddr guest_cstring(const char *s)
{
    size_t n = strlen(s) + 1;
    gaddr p = glue68_alloc((uint32_t)n);
    if (p)
        gput(p, s, (uint32_t)n);
    return p;
}

/* The transition vector for routine sname of our library lname (or of one
 * not there, li < 0): our own 68k routine, the PowerPC export, or a stub
 * that stops naming it. */
static gaddr native_import(const char *lname, const char *sname, bool library_found)
{
    char key[48];
    snprintf(key, sizeof key, "%s", sname);
    for (int i = 0; i < nour_tvs; i++)
        if (!strcmp(our_tvs[i].name, key))
            return our_tvs[i].tv;
    gaddr rec = glue68_alloc(R_SIZE);
    if (!rec)
        return 0;
    char both[160];
    snprintf(both, sizeof both, "%s from %s", sname, lname);
    uint16_t flags = 0;
    int nargs = -1;
    int own = own_find(sname, &nargs);
    if (own >= 0) {
        flags |= RF_OWN;
        wr16(rec + R_OWN, (uint16_t)own);
        if (nargs < 0)
            flags |= RF_CALLER_POPS, nargs = 0;
    }
    void (*fn)(struct ppc_cpu *) = library_found ? cfm_library_export_fn(lname, sname) : NULL;
    gaddr ppc_tv = fn ? cfm_native_tvector(fn, sname) : 0;
    if (!(flags & RF_OWN)) {
        nargs = arg_longs(sname);
        if (!strcmp(sname, "CallUniversalProc") || !strcmp(sname, "CallOSTrapUniversalProc"))
            flags |= RF_CALLER_POPS, nargs = 0;
    }
    if (!ppc_tv && !(flags & RF_OWN)) {
        flags |= library_found ? RF_MISSING : RF_NO_LIBRARY;
        LOGF(LOG_UNIMPL, "cfm68k: %s not provided\n", both);
    } else if (nargs < 0) {
        LOGF(LOG_UNIMPL, "cfm68k: %s: its arguments are not known\n", both);
    }
    wr32(rec + R_PPC_TV, ppc_tv);
    wr16(rec + R_NARGS, (uint16_t)(int16_t)nargs);
    wr16(rec + R_FLAGS, flags);
    wr32(rec + R_NAME, guest_cstring(both));
    gaddr tv = glue_tvector(rec);
    /* (One not there is made again for each library: another may have it.) */
    if (tv && (ppc_tv || own >= 0) && nour_tvs < MAX_OUR_TVS) {
        snprintf(our_tvs[nour_tvs].name, sizeof our_tvs[0].name, "%s", key);
        our_tvs[nour_tvs++].tv = tv;
    }
    return tv;
}

/* A transition vector's routine was called: the arguments at sp + 4 on,
 * each a long, as a PowerPC caller passes them in r3 to r10 and then at
 * 24(r1) on; r1 is put where the ninth would be read. */
static void import_native(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr rec = c->a[0], sp = c->a[7];
    gaddr ret = rd32(sp);
    int nargs = (int16_t)rd16(rec + R_NARGS);
    uint16_t flags = rd16(rec + R_FLAGS);
    char name[160];
    gaddr np = rd32(rec + R_NAME);
    uint32_t k = 0;
    while (np && k + 1 < sizeof name && rd8(np + k))
        name[k] = (char)rd8(np + k), k++;
    name[k] = 0;
    if (flags & RF_NO_LIBRARY) {
        cpu_halt(c, "library not found: %s (CFM-68K import)", name);
        return;
    }
    if (flags & RF_MISSING) {
        cpu_halt(c, "unimplemented: %s (CFM-68K import)", name);
        return;
    }
    if (nargs < 0) {
        cpu_halt(c, "unimplemented: %s (CFM-68K import: its arguments are not known)", name);
        return;
    }
    LOGF(LOG_TRAPS, "%08X CFM-68K %s (%08X %08X %08X %08X)\n", ret, name, rd32(sp + 4), rd32(sp + 8), rd32(sp + 12),
         rd32(sp + 16));
    /* A floating-point import (MathLib): its arguments and result move
     * between the stack and the FP registers (fp_import).  The record's
     * name is "symbol from library"; take the symbol. */
    char bare[64];
    size_t bl = 0;
    while (bl + 1 < sizeof bare && name[bl] && name[bl] != ' ')
        bare[bl] = name[bl], bl++;
    bare[bl] = 0;
    const fp_sig *fs = fp_sig_find(bare);
    if (fs && fp_sig_is_fp(fs)) {
        gaddr tv = rd32(rec + R_PPC_TV);
        if (!tv) {
            cpu_halt(c, "unimplemented: %s (CFM-68K import)", name);
            return;
        }
        fp_import(c, sp, ret, tv, fs, name);
        return;
    }
    bool done = false;
    if (flags & RF_OWN) {
        gaddr pc = c->pc;
        done = own_call(rd16(rec + R_OWN), c, sp);
        if (c->halted || c->pc != pc) /* it went elsewhere (ExitToShell) */
            return;
    }
    if (!done) {
        gaddr tv = rd32(rec + R_PPC_TV);
        if (!tv) {
            cpu_halt(c, "unimplemented: %s (CFM-68K import)", name);
            return;
        }
        ppc_cpu regs;
        memset(&regs, 0, sizeof regs);
        for (int i = 0; i < 8; i++)
            regs.gpr[3 + i] = rd32(sp + 4 + 4 * (uint32_t)i);
        regs.gpr[1] = sp + 4 - 24;
        regs.lr = ret;
        bool ppc_was_halted = g_ppc.halted;
        /* The registers a CFM-68K caller keeps (D3-D7, A2-A6): a PowerPC
         * export's code has its own registers to keep, and uses the 68k
         * processor's as it likes (HTML Scout's A2 came back as a
         * frame's address). */
        uint32_t kept[10];
        memcpy(kept, &c->d[3], 5 * sizeof kept[0]);
        memcpy(kept + 5, &c->a[2], 5 * sizeof kept[0]);
        cfm_call_native(&regs, tv);
        memcpy(&c->d[3], kept, 5 * sizeof kept[0]);
        memcpy(&c->a[2], kept + 5, 5 * sizeof kept[0]);
        if (!ppc_was_halted && g_ppc.halted && !regs.halted) {
            regs.halted = true;
            snprintf(regs.halt_reason, sizeof regs.halt_reason, "%s", g_ppc.halt_reason);
            g_ppc.halted = false;
        }
        if (regs.halted) {
            if (!c->halted)
                cpu_halt(c, "%s", regs.halt_reason);
            return;
        }
        if (c->halted)
            return;
        if (regs.stop) {
            /* A drain abandoned the call: made again when the machine goes
             * on (A0 still has the record). */
            c->pc = c->op_pc;
            c->stopped = true;
            return;
        }
        if (regs.pc != ret) {
            cpu_halt(c, "%s went to %08X, not back to its CFM-68K caller", name, regs.pc);
            return;
        }
        c->d[0] = regs.gpr[3];
        c->a[0] = regs.gpr[3];
        LOGF(LOG_TRAPS, "  CFM-68K %s -> %08X\n", name, regs.gpr[3]);
    }
    /* The routine pops its arguments (unless its list is variable) and
     * returns. */
    c->a[7] = sp + 4 + ((flags & RF_CALLER_POPS) ? 0 : 4u * (uint32_t)nargs);
    c->pc = ret;
}

/* ---------------------------------------------------------------------- */
/* Calling CFM-68K routines */

/* The number of arguments procInfo describes (a dispatched call's
 * selector among them); -1 for a special case. */
static int pi_nargs(uint32_t pi)
{
    int conv = (int)(pi & 0xF), n = 0;
    if (conv == kD0DispatchedPascalStackBased || conv == kD0DispatchedCStackBased ||
        conv == kD1DispatchedPascalStackBased || conv == kStackDispatchedPascalStackBased) {
        while (n < 12 && ((pi >> (8 + 2 * n)) & 3))
            n++;
        return n + 1;
    }
    if (conv == kSpecialCase)
        return -1;
    if (conv == kRegisterBased) {
        while (n < 4 && ((pi >> (11 + 5 * n)) & 3))
            n++;
        return n;
    }
    while (n < 13 && ((pi >> (6 + 2 * n)) & 3))
        n++;
    return n;
}

static uint32_t widen(int code, uint32_t v)
{
    return code == 1 ? (v & 0xFF) : code == 2 ? (uint32_t)(int32_t)(int16_t)v : v;
}

/* Native code calls a CFM-68K routine: the arguments pushed as its
 * caller would, the last first, a long each; A1 at the vector's A5 and A0
 * at the code, as the callers' glue leaves them.  The registers are put
 * back afterwards (A5 among them). */
uint32_t cfm68k_call(gaddr tv, uint32_t pi, const uint32_t *args, int nargs)
{
    cpu68k *c = g_cpu;
    gaddr code = rd32(tv);
    LOGF(LOG_TRAPS, "cfm68k: calling %08X (vector %08X), procInfo %08X, %d arguments\n", code, tv, pi, nargs);
    ppc_trap_begin();
    for (int i = nargs - 1; i >= 0; i--)
        cpu_push32(c, args[i]);
    c->a[1] = tv + 4;
    c->a[0] = code;
    guest_call_regs(code);
    uint32_t r = c->d[0];
    ppc_trap_end();
    int rcode = (int)((pi >> 4) & 3);
    if ((pi & 0xF) == kRegisterBased || (pi & 0xF) == kSpecialCase)
        rcode = (int)((pi >> 4) & 3);
    return rcode ? widen(rcode, r) : r;
}

/* 68k code called a CFM-68K routine through a routine descriptor: the
 * call is made on the guest, the arguments copied as the routine takes
 * them, and its return comes to a frame of ours, which puts back the
 * caller's A5 (and, for a register-based call, the registers an OS trap's
 * caller keeps) and gives the result as procInfo says. */
enum {
    F_CODE = 0,     /* JSR stub.l */
    F_INUSE = 8,
    F_RET = 12,     /* the caller's return address */
    F_A5 = 16,
    F_PI = 20,
    F_RET_SP = 24,  /* the stack the caller gets back */
    F_SP = 28,      /* the stack when called (stale frames are taken again) */
    F_REGS = 32,    /* D1, D2, A0, A1 */
    F_SIZE = 48,
    NFRAMES = 64,
};
BB_LAYOUT("cfm68k.c return frame", F_SIZE * 256 + NFRAMES);
static gaddr frames68;

static void returned_native(cpu68k *c, uint16_t tw);

static gaddr new_frame(cpu68k *c)
{
    if (!frames68) {
        frames68 = tb_NewPtr(F_SIZE * NFRAMES, true, true);
        if (!frames68)
            return 0;
        gaddr stub = native_stub_for(returned_native, "CFM-68K return", 0);
        for (int i = 0; i < NFRAMES; i++) {
            gaddr f = frames68 + (gaddr)i * F_SIZE;
            wr16(f + F_CODE, 0x4EB9);
            wr32(f + F_CODE + 2, stub);
        }
    }
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < NFRAMES; i++) {
            gaddr f = frames68 + (gaddr)i * F_SIZE;
            /* The second time round, frames below the stack now were left
             * (a longjmp out of the routine) and are taken again. */
            if (!rd32(f + F_INUSE) || (pass && rd32(f + F_SP) < c->a[7])) {
                wr32(f + F_INUSE, 1);
                return f;
            }
        }
    return 0;
}

static uint32_t *reg68(cpu68k *c, int which) { return which < 4 ? &c->d[which] : &c->a[which - 4]; }

static uint32_t *result_reg68(cpu68k *c, int loc)
{
    if (loc < 8)
        return reg68(c, loc);
    if (loc < 12)
        return &c->d[loc - 4];
    if (loc < 15)
        return &c->a[loc - 8];
    return NULL;
}

void cfm68k_enter(cpu68k *c, gaddr tv, uint32_t pi)
{
    int conv = (int)(pi & 0xF);
    gaddr sp = c->a[7];
    uint32_t args[16];
    int n = 0;
    gaddr ret_sp = sp + 4; /* C and register-based: the caller pops its own */
    if (conv == kPascalStackBased || conv == kD0DispatchedPascalStackBased || conv == kD1DispatchedPascalStackBased ||
        conv == kStackDispatchedPascalStackBased) {
        /* Pascal: the last argument nearest, a byte in a word's high half,
         * the result's room above them; a dispatched call's selector
         * first (in D0 or D1, or pushed last). */
        int first = conv == kPascalStackBased ? 6 : 8;
        int codes[13], m = 0;
        while (m < 13 && first + 2 * m < 32 && ((pi >> (first + 2 * m)) & 3))
            codes[m] = (int)((pi >> (first + 2 * m)) & 3), m++;
        uint32_t off = 4;
        if (conv != kPascalStackBased) {
            int scode = (int)((pi >> 6) & 3);
            uint32_t s;
            if (conv == kStackDispatchedPascalStackBased) {
                s = scode == 3 ? rd32(sp + off) : scode == 1 ? (uint32_t)(rd16(sp + off) >> 8) : rd16(sp + off);
                off += scode == 3 ? 4 : 2;
            } else {
                s = conv == kD1DispatchedPascalStackBased ? c->d[1] : c->d[0];
            }
            args[n++] = scode ? widen(scode, s) : s;
        }
        for (int i = m - 1; i >= 0; i--) {
            if (codes[i] == 3) {
                args[n + i] = rd32(sp + off);
                off += 4;
            } else {
                uint16_t w = rd16(sp + off);
                args[n + i] = widen(codes[i], codes[i] == 1 ? (uint32_t)(w >> 8) : w);
                off += 2;
            }
        }
        n += m;
        ret_sp = sp + off;
    } else if (conv == kCStackBased || conv == kThinkCStackBased || conv == kD0DispatchedCStackBased) {
        int first = conv == kD0DispatchedCStackBased ? 8 : 6;
        if (conv == kD0DispatchedCStackBased)
            args[n++] = widen((int)((pi >> 6) & 3), c->d[0]);
        uint32_t off = 4;
        for (int i = 0; i < 13 && first + 2 * i < 32 && ((pi >> (first + 2 * i)) & 3); i++) {
            int code = (int)((pi >> (first + 2 * i)) & 3);
            if (code == 3 || conv != kThinkCStackBased) {
                args[n++] = widen(code, rd32(sp + off));
                off += 4;
            } else {
                args[n++] = widen(code, code == 1 ? (uint32_t)(rd16(sp + off) >> 8) : rd16(sp + off));
                off += 2;
            }
        }
    } else if (conv == kRegisterBased) {
        for (int i = 0; i < 4; i++) {
            unsigned f = (pi >> (11 + 5 * i)) & 31;
            if (!(f & 3))
                break;
            args[n++] = widen((int)(f & 3), *reg68(c, (int)(f >> 2)));
        }
    } else {
        cpu_halt(c, "Mixed Mode: calling convention %d (procInfo %08X) to a CFM-68K routine", conv, pi);
        return;
    }
    gaddr f = new_frame(c);
    if (!f) {
        cpu_halt(c, "Mixed Mode: CFM-68K calls nested too deeply");
        return;
    }
    wr32(f + F_RET, rd32(sp));
    wr32(f + F_A5, c->a[5]);
    wr32(f + F_PI, pi);
    wr32(f + F_RET_SP, ret_sp);
    wr32(f + F_SP, sp);
    wr32(f + F_REGS, c->d[1]);
    wr32(f + F_REGS + 4, c->d[2]);
    wr32(f + F_REGS + 8, c->a[0]);
    wr32(f + F_REGS + 12, c->a[1]);
    LOGF(LOG_TRAPS, "Mixed Mode: CFM-68K routine %08X (vector %08X), procInfo %08X, called from %08X\n", rd32(tv), tv,
         pi, rd32(sp));
    /* The copy goes below the caller's stack, the frame's code as its
     * return address. */
    c->a[7] = sp;
    for (int i = n - 1; i >= 0; i--)
        cpu_push32(c, args[i]);
    cpu_push32(c, f + F_CODE);
    c->a[1] = tv + 4;
    c->a[0] = rd32(tv);
    /* The trap dispatcher returns to what is on top of the stack. */
    cpu_push32(c, rd32(tv));
}

/* A CFM-68K routine a descriptor called returned to its frame (the JSR
 * there pushed the frame's address + 6). */
static void returned_native(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr f = cpu_pop32(c) - 6;
    if (!frames68 || f < frames68 || f >= frames68 + F_SIZE * NFRAMES || !rd32(f + F_INUSE)) {
        cpu_halt(c, "CFM-68K return to an unknown frame (%08X)", f);
        return;
    }
    uint32_t pi = rd32(f + F_PI), r = c->d[0];
    int conv = (int)(pi & 0xF), rcode = (int)((pi >> 4) & 3);
    c->a[5] = rd32(f + F_A5);
    gaddr ret_sp = rd32(f + F_RET_SP);
    if (conv == kRegisterBased) {
        c->d[1] = rd32(f + F_REGS);
        c->d[2] = rd32(f + F_REGS + 4);
        c->a[0] = rd32(f + F_REGS + 8);
        c->a[1] = rd32(f + F_REGS + 12);
        int loc = (int)((pi >> 6) & 31);
        uint32_t *out = result_reg68(c, loc);
        if (rcode && out)
            *out = rcode == 1 ? (*out & ~0xFFu) | (r & 0xFF) : rcode == 2 ? (*out & ~0xFFFFu) | (r & 0xFFFF) : r;
        else if (rcode && loc >= 16 && loc <= 20)
            c->sr = (uint16_t)(widen(rcode, r) ? c->sr | (1u << (loc - 16)) : c->sr & ~(1u << (loc - 16)));
    } else if (conv != kCStackBased && conv != kThinkCStackBased && conv != kD0DispatchedCStackBased && rcode) {
        if (rcode == 1)
            wr8(ret_sp, (uint8_t)r);
        else if (rcode == 2)
            wr16(ret_sp, (uint16_t)r);
        else
            wr32(ret_sp, r);
    }
    c->a[7] = ret_sp;
    c->pc = rd32(f + F_RET);
    wr32(f + F_INUSE, 0);
}

/* A pointer CFM-68K code passed where a routine was wanted, without a
 * routine descriptor: one of its transition vectors (a function pointer
 * is one in CFM-68K code), whose code is in a 68k fragment. */
bool cfm68k_is_tvector(gaddr p)
{
    if (!p || (p & 1))
        return false;
    for (int i = 0; i < nfrags68; i++) {
        const frag68 *f = &frags68[i];
        if (f->native || !f->data || p < f->data || p - f->data + 8 > f->data_size)
            continue;
        /* Its A5 the fragment's (in its data), its code even: code in a
         * segmented program's 'CODE' resource is in none of the sections. */
        gaddr code = rd32(p), a5 = rd32(p + 4);
        return code && !(code & 1) && a5 >= f->data && a5 - f->data <= f->data_size;
    }
    return false;
}

/* ---------------------------------------------------------------------- */
/* Loading */

static int library68_named(const char *name, uint32_t old_imp, uint32_t cur, char *err, size_t errlen);

/* Whether a library of ours has routine sname: a PowerPC export of that
 * name, or one of our own. */
static bool ours_provides(const char *lname, const char *sname)
{
    int nargs;
    return own_find(sname, &nargs) >= 0 || cfm_library_export_fn(lname, sname) != NULL;
}

static bool frag68_find_export(const frag68 *f, const char *name, gaddr *addr, uint8_t *cls)
{
    for (uint32_t i = 0; i < f->nexports; i++)
        if (!strcmp(f->exports[i].name, name)) {
            *addr = f->exports[i].addr;
            if (cls)
                *cls = f->exports[i].cls;
            return true;
        }
    return false;
}

/* What an import of sname (class cls) from library lname (fragment li, or
 * -1 where it wasn't found) binds to: an address, or 0 for a missing weak
 * one. */
static gaddr bind68(const char *lname, int li, const char *sname, int cls, bool weak, bool weak_lib)
{
    if (li >= 0 && !frags68[li].native) {
        gaddr addr;
        if (frag68_find_export(&frags68[li], sname, &addr, NULL))
            return addr;
        if (weak)
            return 0;
        LOGF(LOG_UNIMPL, "cfm68k: %s not exported by %s\n", sname, lname);
        return native_import(lname, sname, true);
    }
    if (li >= 0) {
        if (cls == kDataCFragSymbol)
            return cfm_data_symbol(sname);
        if (weak && !ours_provides(lname, sname))
            return 0;
        return native_import(lname, sname, true);
    }
    if (weak || weak_lib)
        return 0;
    return native_import(lname, sname, false);
}

static void add_export68(frag68 *f, const uint8_t *loader, uint32_t strings, const uint8_t *keys,
                         const uint8_t *esyms, uint32_t i, gaddr addr)
{
    uint32_t namelen = be32(keys + i * 4) >> 16;
    uint32_t cn = be32(esyms + i * 10);
    frag68_export *x = &f->exports[f->nexports++];
    x->name = bb_strndup((const char *)loader + strings + (cn & 0xFFFFFF), namelen);
    x->addr = addr;
    x->cls = (uint8_t)(cn >> 24) & 0x0F;
}

/* Load a 68k PEF container into fragment f: sections, imports (loading the
 * libraries it needs), relocations, exports.  With an image of the
 * container in guest memory (at), its code and unpacked data are used
 * where they are. */
static bool pef68_load(const uint8_t *pef, size_t len, gaddr at, frag68 *f, char *err, size_t errlen)
{
    if (len < 40 || memcmp(pef, "Joy!peff", 8)) {
        snprintf(err, errlen, "not a PEF container");
        return false;
    }
    if (be32(pef + 8) != ARCH_M68K) {
        snprintf(err, errlen, "PEF for %.4s, not 68k", (const char *)pef + 8);
        return false;
    }
    int nsect = be16(pef + 32), ninst = be16(pef + 34);
    if (40 + (size_t)nsect * 28 > len || ninst > MAX_FRAG68_SECTIONS) {
        snprintf(err, errlen, "truncated PEF");
        return false;
    }
    gaddr base[MAX_FRAG68_SECTIONS] = { 0 };
    uint32_t size[MAX_FRAG68_SECTIONS] = { 0 }, delta[MAX_FRAG68_SECTIONS] = { 0 };
    int kinds[MAX_FRAG68_SECTIONS] = { 0 };
    const uint8_t *loader = NULL;
    uint32_t loader_len = 0;
    for (int s = 0; s < nsect; s++) {
        const uint8_t *h = pef + 40 + s * 28;
        uint32_t total = be32(h + 8), unpacked = be32(h + 12), packed = be32(h + 16), off = be32(h + 20);
        int kind = h[24];
        if (off + (size_t)packed > len) {
            snprintf(err, errlen, "section %d beyond the container", s);
            return false;
        }
        if (kind == kLoader) {
            loader = pef + off;
            loader_len = packed;
            continue;
        }
        if (s >= ninst)
            continue;
        kinds[s] = kind;
        size[s] = total;
        if (at && (kind == kCode || kind == kUnpackedData) && packed == total) {
            base[s] = at + off;
            delta[s] = base[s] - be32(h + 4);
            continue;
        }
        gaddr b = tb_NewPtr((int32_t)(total + 16), false, true);
        if (!b) {
            snprintf(err, errlen, "no memory for section %d (%u bytes)", s, total);
            return false;
        }
        b = (b + 15) & ~15u;
        gmemset(b, 0, total);
        base[s] = b;
        delta[s] = b - be32(h + 4);
        LOGF(LOG_SEG, "cfm68k: section %d (kind %d) at %08X, %u bytes\n", s, kind, b, total);
        if (kind == kPatternData) {
            if (!cfm_pef_unpack(pef + off, pef + off + packed, b, unpacked)) {
                snprintf(err, errlen, "the fragment is damaged: section %d's pattern data does not decode", s);
                return false;
            }
        } else {
            gput(b, pef + off, packed < total ? packed : total);
        }
    }
    if (!loader || loader_len < 56) {
        snprintf(err, errlen, "no loader section");
        return false;
    }
    int32_t main_sect = (int32_t)be32(loader), init_sect = (int32_t)be32(loader + 8);
    int32_t term_sect = (int32_t)be32(loader + 16);
    uint32_t main_off = be32(loader + 4), init_off = be32(loader + 12), term_off = be32(loader + 20);
    uint32_t nlibs = be32(loader + 24), nsyms = be32(loader + 28), nreloc = be32(loader + 32);
    uint32_t reloc_off = be32(loader + 36), strings = be32(loader + 40);
    uint32_t hash_off = be32(loader + 44), hash_power = be32(loader + 48), nexports = be32(loader + 52);

    /* Exports first: a library it loads may import from it in turn. */
    const uint8_t *keys = loader + hash_off + (4u << hash_power);
    const uint8_t *esyms = keys + nexports * 4;
    f->exports = bb_calloc(nexports ? nexports : 1, sizeof *f->exports, BB_TAG(frag68_export));
    f->nexports = 0;
    for (uint32_t i = 0; i < nexports; i++) {
        const uint8_t *e = esyms + i * 10;
        uint32_t value = be32(e + 4);
        int16_t sect = (int16_t)be16(e + 8);
        if (sect >= 0 && sect < ninst)
            add_export68(f, loader, strings, keys, esyms, i, base[sect] + value);
        else if (sect == -2)
            add_export68(f, loader, strings, keys, esyms, i, value);
    }

    gaddr *imports = bb_calloc(nsyms ? 2 * (size_t)nsyms : 1, sizeof *imports, BB_BYTES);
    const uint8_t *libs = loader + 56, *syms = libs + nlibs * 24;
    for (uint32_t l = 0; l < nlibs; l++) {
        const uint8_t *lib = libs + l * 24;
        const char *lname = (const char *)loader + strings + be32(lib);
        uint32_t count = be32(lib + 12), first = be32(lib + 16);
        bool weak_lib = (lib[20] & 0x40) != 0;
        char lerr[256];
        int li = library68_named(lname, be32(lib + 4), be32(lib + 8), lerr, sizeof lerr);
        if (li < 0)
            LOGF(weak_lib ? LOG_SEG : LOG_UNIMPL, "cfm68k: library %s: %s\n", lname, lerr);
        for (uint32_t k = first; k < first + count && k < nsyms; k++) {
            uint32_t w = be32(syms + k * 4);
            const char *sname = (const char *)loader + strings + (w & 0xFFFFFF);
            int cls = (w >> 24) & 0x0F;
            imports[k] = bind68(lname, li, sname, cls, (w >> 24) & 0x80, weak_lib);
            imports[nsyms + k] = cls != kDataCFragSymbol && cls != 3;
        }
    }
    const uint8_t *rhead = syms + nsyms * 4;
    for (uint32_t r = 0; r < nreloc; r++) {
        const uint8_t *rh = rhead + r * 12;
        int target = be16(rh);
        uint32_t count = be32(rh + 4), first = be32(rh + 8);
        if (target >= ninst || !base[target])
            continue;
        if (!cfm_pef_relocate(loader + reloc_off + first, count, delta, ninst, base[target], imports,
                              imports + nsyms, nsyms, err, errlen)) {
            bb_free(imports);
            return false;
        }
    }
    for (uint32_t i = 0; i < nexports; i++) {
        const uint8_t *e = esyms + i * 10;
        uint32_t value = be32(e + 4);
        if ((int16_t)be16(e + 8) == -3 && value < nsyms)
            add_export68(f, loader, strings, keys, esyms, i, imports[value]);
    }
    bb_free(imports);
    /* Its code (a segmented program's segment loader is executable data)
     * and its data, the first of each. */
    for (int i = ninst - 1; i >= 0; i--) {
        if (kinds[i] == kCode || kinds[i] == kExecData)
            f->code = base[i], f->code_size = size[i];
        else if (base[i] && (kinds[i] == kUnpackedData || kinds[i] == kPatternData))
            f->data = base[i], f->data_size = size[i];
    }
    for (int i = 0; i < ninst; i++) {
        f->sections[i] = base[i];
        f->section_sizes[i] = size[i];
        if (kinds[i] == kCode && base[i])
            code_check_add(base[i], size[i], f->name[0] ? f->name : "the application's code");
    }
    f->main_tv = main_sect >= 0 && main_sect < ninst ? base[main_sect] + main_off : 0;
    f->init_tv = init_sect >= 0 && init_sect < ninst ? base[init_sect] + init_off : 0;
    f->term_tv = term_sect >= 0 && term_sect < ninst ? base[term_sect] + term_off : 0;
    return true;
}

/* A new fragment slot, or NULL. */
static frag68 *new_frag68(void)
{
    if (nfrags68 >= MAX_FRAG68)
        return NULL;
    frag68 *f = &frags68[nfrags68++];
    memset(f, 0, sizeof *f);
    return f;
}

/* A fragment loaded (or not): its slot kept, its init routine queued. */
static int loaded68(frag68 *f, bool ok)
{
    int i = (int)(f - frags68);
    if (!ok) {
        if (i == nfrags68 - 1)
            nfrags68--;
        else
            memset(f, 0, sizeof *f), snprintf(f->name, sizeof f->name, "(failed)");
        return -1;
    }
    if (f->init_tv && ninit68 < MAX_FRAG68)
        init68_queue[ninit68++] = i;
    LOGF(LOG_SEG, "cfm68k: loaded %s (main %08X, init %08X, code %08X, data %08X)\n", frag_label(f), f->main_tv,
         f->init_tv, f->code, f->data);
    return i;
}

/* ---- 'cfrg' members ---- */

typedef struct {
    int usage, where;
    uint32_t offset, length, rtype;
    int16_t rid;
    char name[64];
} member68;

/* The 68k member of a 'cfrg' 0 resource: the application's (want NULL) or
 * the import library of that name. */
static bool cfrg_m68k_member(const uint8_t *p, size_t len, const char *want, member68 *out)
{
    if (len < 32)
        return false;
    uint32_t n = be32(p + 28);
    size_t at = 32;
    for (uint32_t i = 0; i < n && at + 43 <= len; i++) {
        const uint8_t *m = p + at;
        uint16_t size = be16(m + 40);
        if (be32(m) == ARCH_M68K) {
            member68 cm = { .usage = m[22], .where = m[23], .offset = be32(m + 24), .length = be32(m + 28),
                            .rtype = be32(m + 24), .rid = (int16_t)be32(m + 28) };
            pname_to_c(m + 42, cm.name, sizeof cm.name);
            if (want ? (cm.usage == kImportLibraryCFrag && !strcmp(cm.name, want)) : cm.usage == kApplicationCFrag) {
                *out = cm;
                return true;
            }
        }
        if (!size)
            break;
        at += size;
    }
    return false;
}

/* A resource of a file read (host memory, malloc'd; decompressed). */
static uint8_t *file_rsrc(const mac_file *mf, uint32_t type, int16_t id, size_t *len)
{
    rsrc_index idx;
    char err[128];
    if (!mf->rsrc || !rsrc_parse(mf->rsrc, mf->rsrc_len, &idx, err, sizeof err))
        return NULL;
    uint8_t *out = NULL;
    for (size_t i = 0; i < idx.count && !out; i++)
        if (idx.entries[i].type == type && idx.entries[i].id == id) {
            const uint8_t *data = rsrc_data(mf->rsrc, &idx, &idx.entries[i]);
            size_t n = idx.entries[i].data_len;
            if (rsrc_is_compressed(data, n) && rsrc_decompress(data, n, &out, len, err, sizeof err))
                continue;
            out = bb_malloc(n ? n : 1, BB_BYTES);
            memcpy(out, data, n);
            *len = n;
        }
    rsrc_index_free(&idx);
    return out;
}

static bool file_member(const mac_file *mf, const char *want, member68 *out)
{
    size_t clen = 0;
    uint8_t *cfrg = file_rsrc(mf, 0x63667267u /* cfrg */, 0, &clen);
    bool ok = cfrg && cfrg_m68k_member(cfrg, clen, want, out);
    bb_free(cfrg);
    return ok;
}

static bool file_has_library68(const char *path, const char *name)
{
    mac_file mf;
    if (!appledouble_read_meta(path, &mf))
        return false;
    member68 m;
    bool ok = file_member(&mf, name, &m);
    mac_file_free(&mf);
    return ok;
}

/* Look for a file holding a 68k library in a folder (and the folders in
 * it, depth deep). */
static bool find_library68(const char *dir, const char *name, int depth, char *out, size_t outsize)
{
    DIR *d = opendir(dir);
    if (!d)
        return false;
    struct dirent *e;
    bool found = false;
    char (*sub)[1024] = bb_malloc(32 * sizeof *sub, BB_BYTES);
    int nsub = 0;
    while (!found && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st))
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth > 0 && sub && nsub < 32)
                snprintf(sub[nsub++], sizeof sub[0], "%s", path);
            continue;
        }
        if (file_has_library68(path, name)) {
            snprintf(out, outsize, "%s", path);
            found = true;
        }
    }
    closedir(d);
    for (int i = 0; i < nsub && !found; i++)
        found = find_library68(sub[i], name, depth - 1, out, outsize);
    bb_free(sub);
    return found;
}

/* The bytes of a member (host memory, malloc'd).  A segmented
 * application's member names an 'rseg' header ("JOA!rseg", Metrowerks'
 * CFM-68K segmented model): the container is the 'rseg' resource whose ID
 * the header gives at $30 (our reading of it: 1 in every one seen), its
 * code in 'CODE' resources, which the container's own segment loader
 * (its executable data section) gets with GetResource as the first call
 * through its jump table is made, and its transition vectors pointed at
 * them. */
static uint8_t *member68_bytes(const mac_file *mf, const member68 *m, size_t *len)
{
    if (m->where == kResourceCFragLocator) {
        uint8_t *r = file_rsrc(mf, m->rtype, m->rid, len);
        if (r && *len >= 0x32 && !memcmp(r, "JOA!", 4)) {
            int16_t id = (int16_t)be16(r + 0x30);
            bb_free(r);
            r = file_rsrc(mf, m->rtype, id, len);
            for (int16_t i = 0; i < 16 && (!r || *len < 8 || memcmp(r, "Joy!peff", 8)); i++) {
                bb_free(r);
                r = file_rsrc(mf, m->rtype, i, len);
            }
        }
        return r;
    }
    if (m->where != kDataForkCFragLocator || m->offset > mf->data_len)
        return NULL;
    size_t avail = mf->data_len - m->offset;
    size_t take = m->length && m->length < avail ? m->length : avail;
    uint8_t *bytes = bb_malloc(take ? take : 1, BB_BYTES);
    memcpy(bytes, mf->data + m->offset, take);
    *len = take;
    return bytes;
}

/* Load the 68k fragment `want` (NULL: the application's) from a file;
 * its index or -1. */
static int load68_from_file(const char *path, const char *want, char *err, size_t errlen)
{
    mac_file mf;
    if (!appledouble_read(path, &mf, err, errlen))
        return -1;
    member68 m;
    if (!file_member(&mf, want, &m)) {
        mac_file_free(&mf);
        snprintf(err, errlen, "no 68k fragment %s in %s", want ? want : "(application)", path);
        return -1;
    }
    size_t len = 0;
    uint8_t *pef = member68_bytes(&mf, &m, &len);
    mac_file_free(&mf);
    frag68 *f = pef ? new_frag68() : NULL;
    if (!f) {
        bb_free(pef);
        snprintf(err, errlen, "can't read fragment %s", m.name);
        return -1;
    }
    snprintf(f->name, sizeof f->name, "%s", want ? m.name : "");
    snprintf(f->app_name, sizeof f->app_name, "%s", want ? "" : m.name);
    snprintf(f->path, sizeof f->path, "%s", path);
    f->offset = m.where == kDataForkCFragLocator ? m.offset : 0;
    f->length = (uint32_t)len;
    if (m.where == kResourceCFragLocator)
        f->rtype = m.rtype, f->rid = m.rid;
    bool ok = pef68_load(pef, len, 0, f, err, errlen);
    bb_free(pef);
    if (ok && want)
        fm_grant(path, false); /* a library's init routine may open its own file */
    return loaded68(f, ok);
}

/* The fragment index of a 68k library, loading it if need be: one already
 * loaded, one of ours, one in the application's file, its folder, the
 * folders of the fragments loaded from elsewhere, the Extensions folder,
 * and the folders above the application's (as cfm.c searches for
 * PowerPC ones). */
/* Open Transport's CFM-68K libraries, by the names of their PowerPC
 * counterparts, whose exports ours are. */
static const char *ours_as(const char *name)
{
    static const char *const ot[][2] = {
        { "OpenTpt68KClientLib", "OpenTptClientLib" },   { "OpenTpt68KInetLib", "OpenTptInternetLib" },
        { "OpenTpt68KUtilLib", "OpenTptUtilityLib" },    { "OpenTpt68KAppleTalkLib", "OpenTptAppleTalkLib" },
        { "OpenTpt68KConfigLib", "OTConfigLib" },
    };
    for (unsigned i = 0; i < sizeof ot / sizeof ot[0]; i++)
        if (!strcmp(ot[i][0], name))
            return ot[i][1];
    return name;
}

static int library68_named(const char *name, uint32_t old_imp, uint32_t cur, char *err, size_t errlen)
{
    for (int i = 0; i < nfrags68; i++)
        if (!strcmp(frags68[i].name, name) || (frags68[i].app_name[0] && !strcmp(frags68[i].app_name, name)))
            return i;
    if (cfm_answers_library(ours_as(name), old_imp, cur)) {
        frag68 *f = new_frag68();
        if (!f)
            return -1;
        snprintf(f->name, sizeof f->name, "%s", name);
        f->native = true;
        return (int)(f - frags68);
    }
    if (app68_file[0] && file_has_library68(app68_file, name))
        return load68_from_file(app68_file, name, err, errlen);
    char path[1024], dir[1024];
    if (app68_dir[0] && find_library68(app68_dir, name, 2, path, sizeof path))
        return load68_from_file(path, name, err, errlen);
    for (int i = nfrags68 - 1; i >= 0; i--) {
        if (frags68[i].native || !frags68[i].path[0])
            continue;
        snprintf(dir, sizeof dir, "%s", frags68[i].path);
        char *slash = strrchr(dir, '/');
        if (!slash)
            continue;
        *slash = 0;
        if (strcmp(dir, app68_dir) && find_library68(dir, name, 0, path, sizeof path))
            return load68_from_file(path, name, err, errlen);
    }
    char ext[1100];
    snprintf(ext, sizeof ext, "%s/Extensions", fm_system_folder_host());
    if (find_library68(ext, name, 2, path, sizeof path))
        return load68_from_file(path, name, err, errlen);
    snprintf(dir, sizeof dir, "%s", app68_dir);
    for (int up = 0; up < 2 && dir[0]; up++) {
        char *slash = strrchr(dir, '/');
        if (!slash || slash == dir)
            break;
        *slash = 0;
        if (find_library68(dir, name, up == 0 ? 2 : 0, path, sizeof path))
            return load68_from_file(path, name, err, errlen);
    }
    snprintf(err, errlen, "library %s not found", name);
    return -1;
}

/* ---------------------------------------------------------------------- */
/* Init and term routines */

/* The CFragInitBlock for a fragment: the context, its closure and
 * connection, its locator (an FSSpec of its file, or where it is in
 * memory) and name. */
static gaddr init_block68(const frag68 *f)
{
    gaddr b = tb_NewPtr(64, false, true);
    gaddr spec = tb_NewPtr(80, false, true);
    gaddr name = tb_NewPtr(64, false, true);
    if (!b || !spec || !name)
        return b;
    uint32_t conn = CONN_BASE + (uint32_t)(f - frags68) + 1;
    size_t n = strlen(f->name);
    wr32(b, CFM_CONTEXT);
    wr32(b + 4, conn);
    wr32(b + 8, conn);
    if (f->memory) {
        wr32(b + 12, kMemoryCFragLocator);
        wr32(b + 16, f->memory);
        wr32(b + 20, f->length);
        wr8(b + 24, 0);
    } else {
        if (f->path[0])
            fm_spec_for_path(f->path, spec);
        /* kOnDiskSegmented: the file, and the resource's type and ID. */
        wr32(b + 12, f->rtype ? kResourceCFragLocator : kDataForkCFragLocator);
        wr32(b + 16, spec);
        wr32(b + 20, f->rtype ? f->rtype : f->offset);
        if (f->rtype)
            wr32(b + 24, (uint32_t)(uint16_t)f->rid << 16);
        else
            wr32(b + 24, f->length);
    }
    wr8(name, (uint8_t)n);
    gput(name + 1, f->name, (uint32_t)n);
    wr32(b + 28, name);
    return b;
}

/* pascal OSErr init(const CFragInitBlock *), in CFM-68K's convention. */
enum { INIT_PROCINFO = 0x00E1 /* kCStackBased, a short result, one long */ };

/* Run the init routines of fragments loaded since `from` (now, nested)
 * and take them off the queue; false (and the error) if one failed. */
static bool run_new_inits68(int from, int16_t *failed)
{
    int end = ninit68;
    bool ok = true;
    for (int q = from; q < end; q++) {
        frag68 *f = &frags68[init68_queue[q]];
        uint32_t block = init_block68(f);
        int16_t e = (int16_t)cfm68k_call(f->init_tv, INIT_PROCINFO, &block, 1);
        if (e && ok) {
            LOGF(LOG_SEG, "cfm68k: %s's init routine failed (%d)\n", frag_label(f), e);
            *failed = e;
            ok = false;
        }
    }
    ninit68 = from;
    return ok;
}

/* The term routines, the last loaded first, once each. */
static void run_terms68(void)
{
    for (int i = nfrags68 - 1; i >= 0; i--) {
        frag68 *f = &frags68[i];
        if (f->native || !f->term_tv || f->termed)
            continue;
        f->termed = true;
        LOGF(LOG_SEG, "cfm68k: %s's term routine\n", frag_label(f));
        cfm68k_call(f->term_tv, 0, NULL, 0);
        if (g_cpu->halted)
            return;
    }
}

static gaddr app68_main;
static gaddr exit_code; /* _ExitToShell, run as the program's own call would */

static void exit_to_shell(cpu68k *c)
{
    run_terms68();
    if (c->halted)
        return;
    if (!exit_code && (exit_code = glue68_alloc(4)) != 0) {
        wr16(exit_code, 0xA9F4);
        wr16(exit_code + 2, 0x4E75);
    }
    if (!exit_code) {
        cpu_halt(c, "ExitToShell");
        return;
    }
    c->pc = exit_code;
}

/* main returned: the term routines, then ExitToShell. */
static void main_returned68(cpu68k *c, uint16_t tw)
{
    (void)tw;
    LOGF(LOG_SEG, "cfm68k: main returned\n");
    exit_to_shell(c);
}

static void next_init68(cpu68k *c, uint16_t tw);
static gaddr next_init_stub(void) { return native_stub_for(next_init68, "CFM-68K next init", 0); }

/* The launch's init routines, one after another (each returns here), then
 * main, which returns to main_returned68. */
static void next_init68(cpu68k *c, uint16_t tw)
{
    (void)tw;
    if (init68_running >= 0 && (int16_t)c->d[0] != 0) {
        cpu_halt(c, "the init routine of %s failed (error %d)", frag_label(&frags68[init68_running]),
                 (int16_t)c->d[0]);
        return;
    }
    if (init68_next < ninit68) {
        int i = init68_queue[init68_next++];
        frag68 *f = &frags68[i];
        init68_running = i;
        LOGF(LOG_SEG, "cfm68k: %s's init routine\n", frag_label(f));
        cpu_push32(c, init_block68(f));
        cpu_push32(c, next_init_stub());
        c->a[1] = f->init_tv + 4;
        c->a[0] = rd32(f->init_tv);
        c->pc = rd32(f->init_tv);
        return;
    }
    init68_running = -1;
    ninit68 = init68_next = 0;
    LOGF(LOG_SEG, "cfm68k: main (code %08X, A5 %08X)\n", rd32(app68_main), rd32(app68_main + 4));
    cpu_push32(c, native_stub_for(main_returned68, "CFM-68K main returned", 0));
    c->a[1] = app68_main + 4;
    c->a[0] = rd32(app68_main);
    c->pc = rd32(app68_main);
}

/* ---------------------------------------------------------------------- */
/* Launching */

void cfm68k_reset(void)
{
    for (int i = 0; i < nfrags68; i++) {
        for (uint32_t j = 0; j < frags68[i].nexports; j++)
            bb_free(frags68[i].exports[j].name);
        bb_free(frags68[i].exports);
    }
    nfrags68 = ninit68 = init68_next = 0;
    init68_running = -1;
    nour_tvs = 0;
    glue68_area = 0;
    glue68_used = glue68_size = 0;
    frames68 = 0;
    exit_code = 0;
    app68_main = app68_a5 = 0;
    app68_dir[0] = app68_file[0] = 0;
}

bool cfm68k_has_app_fragment(void)
{
    gaddr h = tb_Get1Resource((int32_t)fourcc("cfrg"), 0);
    if (!h || !rd32(h))
        return false;
    uint32_t len = (uint32_t)tb_GetHandleSize(h);
    uint8_t *bytes = bb_malloc(len ? len : 1, BB_BYTES);
    gget(bytes, rd32(h), len);
    member68 m;
    bool ok = cfrg_m68k_member(bytes, len, NULL, &m);
    bb_free(bytes);
    return ok;
}

gaddr cfm68k_launch(const char *app_path, gaddr a5, char *err, size_t errlen)
{
    cfm68k_reset();
    snprintf(app68_file, sizeof app68_file, "%s", app_path);
    snprintf(app68_dir, sizeof app68_dir, "%s", app_path);
    char *slash = strrchr(app68_dir, '/');
    if (slash)
        *slash = 0;
    else
        app68_dir[0] = 0;
    /* A 68k Mac with the CFM-68K runtime: the Code Fragment Manager's trap
     * and Gestalt selector, and a system it came with.  Mac OS 8.1, the
     * last for 68k Macs, has it built in (Desktop Cleaner wants 7.5 at
     * least, with ObjectSupportLib and the Runtime Enabler). */
    cfm_install_68k_trap();
    gestalt_set(fourcc("cfrg"), 0x1); /* gestaltCFMPresent */
    /* Its Thread Manager has the library (ThreadsLib), and Mixed Mode
     * knows CFM-68K routines, with its trap and its state calls
     * (gestaltMixedModeCFM68K, ...HasTrap, ...HasState): PowerPlant's
     * threads look for the first (HotlineHelper). */
    gestalt_set(fourcc("thds"), gestalt_value(fourcc("thds"), 0x3) | 0x4); /* gestaltThreadsLibraryPresent */
    gestalt_set(fourcc("mixd"), 0xE);
    if (gestalt_value(fourcc("sysv"), 0) < 0x0810) {
        gestalt_set(fourcc("sysv"), 0x0810);
        wr16(LM_SysVersion, 0x0810); /* SysEnvirons reads it */
    }
    int a = load68_from_file(app_path, NULL, err, errlen);
    if (a < 0)
        return 0;
    frag68 *app = &frags68[a];
    if (!app->main_tv) {
        snprintf(err, errlen, "the CFM-68K fragment has no main routine");
        return 0;
    }
    app68_main = app->main_tv;
    /* The fragment's A5 world is the application's: CurrentA5 there, with
     * the Finder's information the Segment Loader left in the one CODE 0
     * asked for. */
    app68_a5 = rd32(app->main_tv + 4);
    if (!app68_a5 || app68_a5 < app->data || app68_a5 - app->data > app->data_size) {
        snprintf(err, errlen, "the CFM-68K fragment's main has no A5 in its data (%08X)", app68_a5);
        return 0;
    }
    if (app68_a5 + 32 <= app->data + app->data_size)
        wr32(app68_a5 + 16, rd32(a5 + 16));
    wr32(LM_CurrentA5, app68_a5);
    g_cpu->a[5] = app68_a5;
    /* main is called by our stub, not by the Segment Loader's. */
    cpu_pop32(g_cpu);
    LOGF(LOG_SEG, "cfm68k: application %s: A5 %08X, %d fragments, %d init routines\n", frag_label(app), app68_a5,
         nfrags68, ninit68);
    return next_init_stub();
}

/* ---------------------------------------------------------------------- */
/* The Code Fragment Manager's calls for 68k fragments */

static void connect_result68(int i, gaddr conn_p, gaddr main_p, gaddr err_p, const char *err)
{
    if (i < 0) {
        if (err_p) {
            size_t n = strlen(err) > 255 ? 255 : strlen(err);
            wr8(err_p, (uint8_t)n);
            gput(err_p + 1, err, (uint32_t)n);
        }
        return;
    }
    if (conn_p)
        wr32(conn_p, CONN_BASE + (uint32_t)i + 1);
    if (main_p)
        wr32(main_p, frags68[i].main_tv);
    if (err_p)
        wr8(err_p, 0);
}

/* The arguments of a call as PowerPC code passes them (r3 on), the result
 * an OSErr; false if the call is not for a 68k fragment. */
static bool cfm68k_cfm_call(int sel, const uint32_t *a, bool from_cfm68k, int16_t *result)
{
    char err[256] = "";
    switch (sel) {
    case 1: { /* GetSharedLibrary(libName, archType, loadFlags, *connID, *mainAddr, errMessage) */
        if (a[1] != ARCH_M68K && !(from_cfm68k && a[1] == ARCH_ANY))
            return false;
        char name[64];
        pname_to_c(gptr(a[0]), name, sizeof name);
        int before = ninit68;
        int i = library68_named(name, 0, 0xFFFFFFFFu, err, sizeof err);
        int16_t failed = 0;
        if (i >= 0 && !run_new_inits68(before, &failed)) {
            snprintf(err, sizeof err, "the init routine of %s failed", name);
            i = -1;
        }
        LOGF(LOG_SEG, "cfm68k: GetSharedLibrary %s: %s\n", name, i >= 0 ? "loaded" : err);
        connect_result68(i, a[3], a[4], a[5], err);
        *result = i >= 0 ? 0 : failed ? cfragInitFunctionErr : cfragNoLibraryErr;
        return true;
    }
    case 2: { /* GetDiskFragment(fileSpec, offset, length, fragName, loadFlags, *connID, *mainAddr, errMessage) */
        gaddr spec = a[0];
        char path[1024];
        if (!spec || !fm_host_path((int16_t)rd16(spec), (int32_t)rd32(spec + 2), spec + 6, true, path, sizeof path))
            return false;
        mac_file mf;
        if (!appledouble_read(path, &mf, err, sizeof err))
            return false;
        uint32_t off = a[1], len = a[2];
        size_t avail = off <= mf.data_len ? mf.data_len - off : 0;
        size_t take = len && len < avail ? len : avail;
        if (take < 40 || memcmp(mf.data + off, "Joy!peff", 8) || be32(mf.data + off + 8) != ARCH_M68K) {
            mac_file_free(&mf);
            return false;
        }
        frag68 *f = new_frag68();
        int i = -1;
        int16_t failed = 0;
        if (f) {
            if (a[3])
                pname_to_c(gptr(a[3]), f->name, sizeof f->name);
            if (!f->name[0])
                snprintf(f->name, sizeof f->name, "%s#%d", path, (int)(f - frags68));
            snprintf(f->path, sizeof f->path, "%s", path);
            f->offset = off;
            f->length = (uint32_t)take;
            int before = ninit68;
            i = loaded68(f, pef68_load(mf.data + off, take, 0, f, err, sizeof err));
            if (i >= 0 && !run_new_inits68(before, &failed))
                i = -1;
        }
        mac_file_free(&mf);
        connect_result68(i, a[5], a[6], a[7], err);
        *result = i >= 0 ? 0 : failed ? cfragInitFunctionErr : cfragFragmentFormatErr;
        return true;
    }
    case 3: { /* GetMemFragment(memAddr, length, fragName, loadFlags, *connID, *mainAddr, errMessage) */
        gaddr mem = a[0];
        uint32_t len = a[1];
        if (!mem || rd32(mem) != 0x4A6F7921u /* Joy! */ || rd32(mem + 8) != ARCH_M68K)
            return false;
        if (len < 40) { /* kCFragGoesToEOF: to its last section */
            len = 40 + 28u * rd16(mem + 32);
            for (int s = 0; s < rd16(mem + 32); s++) {
                gaddr h = mem + 40 + 28 * (gaddr)s;
                if (rd32(h + 20) + rd32(h + 16) > len)
                    len = rd32(h + 20) + rd32(h + 16);
            }
        }
        for (int i = 0; i < nfrags68; i++)
            if (frags68[i].memory == mem) {
                connect_result68(i, a[4], a[5], a[6], err);
                *result = 0;
                return true;
            }
        uint8_t *bytes = bb_malloc(len, BB_BYTES);
        gget(bytes, mem, len);
        frag68 *f = new_frag68();
        int i = -1;
        int16_t failed = 0;
        if (f) {
            if (a[2])
                pname_to_c(gptr(a[2]), f->name, sizeof f->name);
            if (!f->name[0])
                snprintf(f->name, sizeof f->name, "(fragment at %08X)", mem);
            f->memory = mem;
            f->length = len;
            int before = ninit68;
            /* Its code and data where they are, as the Code Fragment
             * Manager used a container in memory. */
            i = loaded68(f, pef68_load(bytes, len, mem, f, err, sizeof err));
            if (i >= 0 && !run_new_inits68(before, &failed))
                i = -1;
        }
        bb_free(bytes);
        connect_result68(i, a[4], a[5], a[6], err);
        *result = i >= 0 ? 0 : failed ? cfragInitFunctionErr : cfragFragmentFormatErr;
        return true;
    }
    case 4: { /* CloseConnection(*connID): the fragment stays */
        if (!a[0] || !connection68(rd32(a[0])))
            return false;
        *result = 0;
        return true;
    }
    case 5: { /* FindSymbol(connID, symName, *symAddr, *symClass) */
        frag68 *f = connection68(a[0]);
        if (!f)
            return false;
        char name[256];
        pname_to_c(gptr(a[1]), name, sizeof name);
        gaddr addr = 0;
        uint8_t cls = kTVectorCFragSymbol;
        bool ok;
        if (f->native) {
            ok = ours_provides(f->name, name) && (addr = native_import(f->name, name, true)) != 0;
        } else {
            ok = frag68_find_export(f, name, &addr, &cls);
        }
        if (!ok)
            LOGF(LOG_UNIMPL, "cfm68k: FindSymbol %s in %s: not there\n", name, frag_label(f));
        if (a[2])
            wr32(a[2], ok ? addr : 0);
        if (a[3])
            wr8(a[3], cls);
        *result = ok ? 0 : cfragNoSymbolErr;
        return true;
    }
    case 6: { /* CountSymbols(connID, *symCount) */
        frag68 *f = connection68(a[0]);
        if (!f)
            return false;
        if (a[1])
            wr32(a[1], f->nexports);
        *result = 0;
        return true;
    }
    case 7: { /* GetIndSymbol(connID, symIndex, symName, *symAddr, *symClass) */
        frag68 *f = connection68(a[0]);
        if (!f)
            return false;
        if (a[1] >= f->nexports) {
            *result = cfragNoSymbolErr;
            return true;
        }
        const frag68_export *x = &f->exports[a[1]];
        if (a[2]) {
            size_t n = strlen(x->name) > 255 ? 255 : strlen(x->name);
            wr8(a[2], (uint8_t)n);
            gput(a[2] + 1, x->name, (uint32_t)n);
        }
        if (a[3])
            wr32(a[3], x->addr);
        if (a[4])
            wr8(a[4], x->cls);
        *result = 0;
        return true;
    }
    }
    return false;
}

bool cfm68k_dispatch(uint16_t sel, struct ppc_cpu *regs)
{
    int16_t r = 0;
    if (!cfm68k_cfm_call(sel, regs->gpr + 3, false, &r))
        return false;
    regs->gpr[3] = (uint32_t)(int32_t)r;
    return true;
}

bool cfm68k_describe(gaddr a, char *frag, size_t fn, uint32_t *frag_off)
{
    for (int i = 0; i < nfrags68; i++) {
        const frag68 *f = &frags68[i];
        if (f->code && a >= f->code && a - f->code < f->code_size) {
            snprintf(frag, fn, "%s", frag_label(f));
            *frag_off = a - f->code;
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------------- */
/* Our own routines for CFM-68K callers */

static void args_at(gaddr sp, uint32_t *a, int n)
{
    for (int i = 0; i < n; i++)
        a[i] = rd32(sp + 4 + 4 * (uint32_t)i);
}

static bool own_cfm(cpu68k *c, gaddr sp, int sel, int n)
{
    uint32_t a[8] = { 0 };
    args_at(sp, a, n);
    int16_t r = 0;
    if (cfm68k_cfm_call(sel, a, true, &r)) {
        c->d[0] = (uint32_t)(int32_t)r;
        return true;
    }
    /* A PowerPC fragment's: the PowerPC export's, the PowerPC processor
     * set up first for its init routine. */
    if (!cfm_ppc_cpu()) {
        c->d[0] = (uint32_t)(int32_t)cfragNoLibraryErr;
        return true;
    }
    return false;
}

static bool own_GetSharedLibrary(cpu68k *c, gaddr sp) { return own_cfm(c, sp, 1, 6); }
static bool own_GetDiskFragment(cpu68k *c, gaddr sp) { return own_cfm(c, sp, 2, 8); }
static bool own_GetMemFragment(cpu68k *c, gaddr sp) { return own_cfm(c, sp, 3, 7); }
static bool own_CloseConnection(cpu68k *c, gaddr sp) { return own_cfm(c, sp, 4, 1); }
static bool own_FindSymbol(cpu68k *c, gaddr sp) { return own_cfm(c, sp, 5, 4); }
static bool own_CountSymbols(cpu68k *c, gaddr sp) { return own_cfm(c, sp, 6, 2); }
static bool own_GetIndSymbol(cpu68k *c, gaddr sp) { return own_cfm(c, sp, 7, 5); }

/* CallUniversalProc(theProc, procInfo, ...): a routine descriptor's
 * routine (PowerPC, CFM-68K or classic 68k), or a plain 68k procedure
 * pointer, or (a CFM-68K program's own) one of its transition vectors. */
static bool own_CallUniversalProc(cpu68k *c, gaddr sp)
{
    gaddr upp = rd32(sp + 4);
    uint32_t pi = rd32(sp + 8);
    int n = pi_nargs(pi);
    if (n < 0) {
        cpu_halt(c, "CallUniversalProc: special case procInfo %08X from CFM-68K code", pi);
        return true;
    }
    uint32_t args[16];
    for (int i = 0; i < n && i < 16; i++)
        args[i] = rd32(sp + 12 + 4 * (uint32_t)i);
    if (!upp) {
        cpu_halt(c, "CallUniversalProc: NULL routine");
        return true;
    }
    uint32_t r;
    if (!mm_is_descriptor(upp) && cfm68k_is_tvector(upp)) {
        r = cfm68k_call(upp, pi, args, n);
    } else {
        if (mm_is_descriptor(upp) && !cfm_ppc_cpu()) {
            cpu_halt(c, "Mixed Mode: no memory for the PowerPC stack");
            return true;
        }
        r = mm_call(upp, pi, args, n);
    }
    c->d[0] = r;
    return true;
}

/* CallOSTrapUniversalProc: as CallUniversalProc, A1, D1 and D2 kept. */
static bool own_CallOSTrapUniversalProc(cpu68k *c, gaddr sp)
{
    uint32_t a1 = c->a[1], d1 = c->d[1], d2 = c->d[2];
    own_CallUniversalProc(c, sp);
    c->a[1] = a1;
    c->d[1] = d1;
    c->d[2] = d2;
    return true;
}

/* GetCurrentArchitecture: 68k code under the CFM-68K runtime. */
static bool own_GetCurrentArchitecture(cpu68k *c, gaddr sp)
{
    (void)sp;
    c->d[0] = kM68kISA | kCFM68kRTA;
    return true;
}

static bool own_GetCurrentISA(cpu68k *c, gaddr sp)
{
    (void)sp;
    c->d[0] = kM68kISA;
    return true;
}

/* SetCurrentA5 and SetA5: the register, which a CFM-68K caller puts back
 * from its frame afterwards anyway; the old value answered. */
static bool own_SetCurrentA5(cpu68k *c, gaddr sp)
{
    (void)sp;
    c->d[0] = c->a[5];
    c->a[5] = rd32(LM_CurrentA5);
    return true;
}

static bool own_SetA5(cpu68k *c, gaddr sp)
{
    c->d[0] = c->a[5];
    c->a[5] = rd32(sp + 4);
    return true;
}

/* ExitToShell: the fragments' term routines, then the trap. */
static bool own_ExitToShell(cpu68k *c, gaddr sp)
{
    (void)sp;
    exit_to_shell(c);
    return true;
}

static const own_routine own_routines[] = {
    { "CallOSTrapUniversalProc", own_CallOSTrapUniversalProc, -1 },
    { "CallUniversalProc", own_CallUniversalProc, -1 },
    { "CloseConnection", own_CloseConnection, 1 },
    { "CountSymbols", own_CountSymbols, 2 },
    { "ExitToShell", own_ExitToShell, 0 },
    { "FindSymbol", own_FindSymbol, 4 },
    { "GetCurrentArchitecture", own_GetCurrentArchitecture, 0 },
    { "GetCurrentISA", own_GetCurrentISA, 0 },
    { "GetDiskFragment", own_GetDiskFragment, 8 },
    { "GetIndSymbol", own_GetIndSymbol, 5 },
    { "GetMemFragment", own_GetMemFragment, 7 },
    { "GetSharedLibrary", own_GetSharedLibrary, 6 },
    { "SetA5", own_SetA5, 1 },
    { "SetCurrentA5", own_SetCurrentA5, 0 },
};

static int own_find(const char *name, int *nargs)
{
    for (unsigned i = 0; i < sizeof own_routines / sizeof own_routines[0]; i++)
        if (!strcmp(own_routines[i].name, name)) {
            *nargs = own_routines[i].nargs;
            return (int)i;
        }
    return -1;
}

static bool own_call(unsigned i, cpu68k *c, gaddr sp)
{
    return i < sizeof own_routines / sizeof own_routines[0] && own_routines[i].fn(c, sp);
}
