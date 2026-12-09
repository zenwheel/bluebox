/*
 * Blue Box's native SDK (M11): the classic Toolbox for native 64-bit
 * programs.  docs/SDK.md has the design; in short:
 *
 *  - The program's main goes to BBRun, which starts a Blue Box machine and
 *    calls it back on the machine's thread; every Toolbox call is made on
 *    that thread.
 *  - The Toolbox's objects (windows, menus, controls, TextEdit records,
 *    regions) are opaque references; the program reads them through
 *    accessors (GetPortBounds, TEGetSelStart ...).
 *  - Records (Rect, Point, EventRecord, RGBColor ...) and Pascal strings
 *    are the program's own, in host byte order; they are copied at the
 *    call.
 *  - NewPtr and NewHandle are host memory (64-bit sizes).  A TBHandle is a
 *    handle the Toolbox made (a dialog item's, TEGetText's): read it with
 *    TBGetHandleSize and TBHandleCopy.
 *
 * The routines generated from Blue Box's definitions are in
 * BlueBoxSDK_gen.h, included below.
 */
#ifndef BLUEBOXSDK_H
#define BLUEBOXSDK_H

#include <stdbool.h> /* true and false */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Basic types ----
 * Spelt as the host's MacTypes.h (macOS) spells them, with the same
 * Point and Rect, so a program (or a Swift module) that also sees the
 * system's has one definition of each.  Included after MacTypes.h, this
 * header leaves them to it. */

#ifndef __MACTYPES__
typedef signed char SInt8;
typedef unsigned char UInt8;
typedef signed short SInt16;
typedef unsigned short UInt16;
typedef signed int SInt32;
typedef unsigned int UInt32;
typedef signed long long SInt64;
typedef unsigned long long UInt64;
#ifdef __APPLE__
typedef unsigned char Boolean;
#else
/* Swift brings MacTypes' Boolean in as Bool on Darwin alone; elsewhere
 * C's bool, the same one byte, gives Swift the same Bool. */
typedef bool Boolean;
#endif
typedef SInt16 OSErr;
typedef SInt32 OSStatus;
typedef UInt32 FourCharCode;
typedef FourCharCode OSType;
typedef FourCharCode ResType;
typedef unsigned char Str255[256];
typedef unsigned char Str63[64];
typedef unsigned char Str31[32];
typedef unsigned char *StringPtr;
typedef const unsigned char *ConstStringPtr;
typedef const unsigned char *ConstStr255Param;
/* The program's memory: host pointers, 64-bit sizes. */
typedef char *Ptr;
typedef Ptr *Handle;
typedef long Size;
/* A value kept for the program (a window's refCon): pointer-wide. */
typedef void *SRefCon;
typedef SInt16 ScriptCode;
#endif

/* The Apple Event Manager's and Navigation Services' scalar types. */
typedef ResType DescType;
typedef FourCharCode AEKeyword;
typedef FourCharCode AEEventClass;
typedef FourCharCode AEEventID;
typedef SInt16 AEReturnID;
typedef SInt32 AETransactionID;
typedef UInt32 NavDialogOptionFlags;
typedef UInt32 NavAskSaveChangesAction;
typedef UInt32 NavAskSaveChangesResult;
typedef UInt32 NavAskDiscardChangesResult;
typedef UInt32 NavTranslationOptions;

/* A print job's idle procedure, named by the job's record (TPrJob's
 * pIdleProc) before its other declarations below. */
typedef struct OpaquePrIdleUPP *PrIdleUPP;

#include "BlueBoxSDK_gen.h"

/* An AEDesc's other names (the record is in BlueBoxSDK_gen.h: its
 * dataHandle is the Toolbox's handle, read with AEGetDescData or
 * TBHandleCopy). */
typedef AEDesc AEDescList;
typedef AEDesc AERecord;
typedef AEDesc AEAddressDesc;
typedef AEDesc AppleEvent;
typedef AEDesc *AEDescPtr;

/* ---- Constants (Inside Macintosh's) ---- */

#ifndef __MACTYPES__
enum { noErr = 0 };
#endif
enum {
    paramErr = -50,
    memFullErr = -108,
    nilHandleErr = -109,
    memWZErr = -111,
    memLockedErr = -117,
    resNotFound = -192,
};

/* Events */
enum {
    nullEvent = 0, mouseDown = 1, mouseUp = 2, keyDown = 3, keyUp = 4, autoKey = 5, updateEvt = 6,
    diskEvt = 7, activateEvt = 8, osEvt = 15, kHighLevelEvent = 23,
};
enum {
    mDownMask = 1 << mouseDown, mUpMask = 1 << mouseUp, keyDownMask = 1 << keyDown, keyUpMask = 1 << keyUp,
    autoKeyMask = 1 << autoKey, updateMask = 1 << updateEvt, activMask = 1 << activateEvt,
    everyEvent = 0xFFFF,
};
enum { charCodeMask = 0x000000FF, keyCodeMask = 0x0000FF00 };
enum {
    activeFlag = 0x0001, btnState = 0x0080, cmdKey = 0x0100, shiftKey = 0x0200, alphaLock = 0x0400,
    optionKey = 0x0800, controlKey = 0x1000,
};
enum { suspendResumeMessage = 1, resumeFlag = 1 };

/* FindWindow's parts, window and control kinds */
enum {
    inDesk = 0, inMenuBar = 1, inSysWindow = 2, inContent = 3, inDrag = 4, inGrow = 5, inGoAway = 6,
    inZoomIn = 7, inZoomOut = 8,
};
enum {
    documentProc = 0, dBoxProc = 1, plainDBox = 2, altDBoxProc = 3, noGrowDocProc = 4,
    movableDBoxProc = 5, zoomDocProc = 8, zoomNoGrow = 12, rDocProc = 16,
};
enum { pushButProc = 0, checkBoxProc = 1, radioButProc = 2, scrollBarProc = 16 };
enum {
    inButton = 10, inCheckBox = 11, inUpButton = 20, inDownButton = 21, inPageUp = 22, inPageDown = 23,
    inThumb = 129,
};

/* Dialogs */
enum { ok = 1, cancel = 2 };
enum { kAlertStopAlert = 0, kAlertNoteAlert = 1, kAlertCautionAlert = 2, kAlertPlainAlert = 3 };
enum {
    ctrlItem = 4, btnCtrl = 0, chkCtrl = 1, radCtrl = 2, statText = 8, editText = 16, iconItem = 32,
    picItem = 64, userItem = 0, itemDisable = 128,
};

/* QuickDraw */
enum {
    blackColor = 33, whiteColor = 30, redColor = 205, greenColor = 341, blueColor = 409, cyanColor = 273,
    magentaColor = 137, yellowColor = 69,
};
#ifndef __MACTYPES__
enum { normal = 0, bold = 1, italic = 2, underline = 4, outline = 8, shadow = 16, condense = 32, extend = 64 };
#endif
enum {
    srcCopy = 0, srcOr = 1, srcXor = 2, srcBic = 3, patCopy = 8, patOr = 9, patXor = 10, patBic = 11,
};
enum { systemFont = 0, applFont = 1, kFontIDNewYork = 2, kFontIDGeneva = 3, kFontIDMonaco = 4 };

/* TextEdit */
enum { teJustLeft = 0, teJustCenter = 1, teJustRight = -1 };

/* The File Manager */
enum {
    dskFulErr = -34, nsvErr = -35, ioErr = -36, bdNamErr = -37, fnOpnErr = -38, eofErr = -39, posErr = -40,
    tmfoErr = -42, fnfErr = -43, wPrErr = -44, fLckdErr = -45, vLckdErr = -46, fBsyErr = -47, dupFNErr = -48,
    opWrErr = -49, rfNumErr = -51, permErr = -54, wrPermErr = -61, dirNFErr = -120, userCanceledErr = -128,
};
enum { fsCurPerm = 0, fsRdPerm = 1, fsWrPerm = 2, fsRdWrPerm = 3, fsRdWrShPerm = 4 };
enum { fsAtMark = 0, fsFromStart = 1, fsFromLEOF = 2, fsFromMark = 3 };
enum { fsRtParID = 1, fsRtDirID = 2 };
enum { smSystemScript = -1 };
/* FindFolder */
enum { kOnSystemDisk = -32768, kCreateFolder = 1, kDontCreateFolder = 0 };
enum {
    kSystemFolderType = 'macs', kDesktopFolderType = 'desk', kTrashFolderType = 'trsh',
    kPreferencesFolderType = 'pref', kTemporaryFolderType = 'temp', kDocumentsFolderType = 'docs',
    kApplicationSupportFolderType = 'asup', kExtensionFolderType = 'extn', kControlPanelFolderType = 'ctrl',
    kStartupFolderType = 'strt', kAppleMenuFolderType = 'amnu', kFontsFolderType = 'font',
};
/* Finder flags (FInfo's fdFlags) */
enum { kIsOnDesk = 0x0001, kHasCustomIcon = 0x0400, kIsStationery = 0x0800, kNameLocked = 0x1000,
       kHasBundle = 0x2000, kIsInvisible = 0x4000, kIsAlias = 0x8000 };

/* The Apple Event Manager */
enum {
    typeNull = 'null', typeWildCard = '****', typeBoolean = 'bool', typeChar = 'TEXT', typeSInt16 = 'shor',
    typeSInt32 = 'long', typeIEEE64BitFloatingPoint = 'doub', typeType = 'type', typeEnumerated = 'enum',
    typeQDPoint = 'qdpt', typeQDRectangle = 'qdrt', typeFSS = 'fss ', typeAlias = 'alis', typeAEList = 'list', typeAERecord = 'reco', typeAppleEvent = 'aevt',
    typeProcessSerialNumber = 'psn ', typeApplSignature = 'sign', typeKeyword = 'keyw',
    keyDirectObject = '----', keyErrorNumber = 'errn', keyErrorString = 'errs',
    keyEventClassAttr = 'evcl', keyEventIDAttr = 'evid', keyAddressAttr = 'addr', keyReturnIDAttr = 'rtid',
    kCoreEventClass = 'aevt', kAEOpenApplication = 'oapp', kAEOpenDocuments = 'odoc', kAEPrintDocuments = 'pdoc',
    kAEQuitApplication = 'quit',
};
enum { kAutoGenerateReturnID = -1, kAnyTransactionID = 0 };
enum {
    errAECoercionFail = -1700, errAEDescNotFound = -1701, errAECorruptData = -1702, errAEWrongDataType = -1703,
    errAENotAEDesc = -1704, errAEBadListItem = -1705, errAENewerVersion = -1706, errAENotAppleEvent = -1707,
};

/* Navigation Services */
enum { kNavDialogOptionsVersion = 0, kNavReplyRecordVersion = 0 };
enum {
    kNavDefaultNavDlogOptions = 0x000000E4, kNavNoTypePopup = 0x00000001, kNavDontAutoTranslate = 0x00000002,
    kNavDontAddTranslateItems = 0x00000004, kNavAllFilesInPopup = 0x00000010, kNavAllowStationery = 0x00000020,
    kNavAllowPreviews = 0x00000040, kNavAllowMultipleFiles = 0x00000080, kNavAllowInvisibleFiles = 0x00000100,
    kNavDontResolveAliases = 0x00000200, kNavSelectDefaultLocation = 0x00000400, kNavSelectAllReadableItem = 0x00000800,
};
enum { kNavSaveChangesClosingDocument = 1, kNavSaveChangesQuittingApplication = 2, kNavSaveChangesOther = 0 };
enum { kNavAskSaveChangesSave = 1, kNavAskSaveChangesCancel = 2, kNavAskSaveChangesDontSave = 3 };
enum { kNavAskDiscardChanges = 1, kNavAskDiscardChangesCancel = 2 };
enum { kNavTranslateInPlace = 0, kNavTranslateCopy = 1 };
/* The file types an open panel offers: a native handle (NewHandle) holding
 * one in host order (an 'open' resource from GetResource is the Mac's
 * bytes: its fields swapped first). */
typedef struct NavTypeList {
    OSType componentSignature;
    SInt16 reserved;
    SInt16 osTypeCount;
    OSType osType[1];
} NavTypeList;
typedef NavTypeList *NavTypeListPtr;
typedef Handle NavTypeListHandle;
/* What the event procedure hears: the panel coming up (kNavCBStart), the
 * user's answer (kNavCBAccept or kNavCBCancel, userAction saying which)
 * and its going (kNavCBTerminate).  The panels are the host's, so there is
 * no customising area, no events of the dialog's own and no preview area:
 * a preview procedure is taken and never called. */
enum {
    kNavCBEvent = 0, kNavCBCustomize = 1, kNavCBStart = 2, kNavCBTerminate = 3, kNavCBAdjustRect = 4,
    kNavCBNewLocation = 5, kNavCBShowDesktop = 6, kNavCBSelectEntry = 7, kNavCBPopupMenuSelect = 8,
    kNavCBAccept = 9, kNavCBCancel = 10, kNavCBAdjustPreview = 11, kNavCBUserAction = 12,
};
enum {
    kNavUserActionNone = 0, kNavUserActionCancel = 1, kNavUserActionOpen = 2, kNavUserActionSaveAs = 3,
    kNavUserActionChoose = 4, kNavUserActionNewFolder = 5, kNavUserActionSaveChanges = 6,
    kNavUserActionDontSaveChanges = 7, kNavUserActionDiscardChanges = 8,
};
enum { kNavFilteringBrowserList = 0, kNavFilteringFavorites = 1, kNavFilteringRecents = 2,
       kNavFilteringShortCutVolumes = 3, kNavFilteringLocationPopup = 4 };
typedef struct OpaqueNavContext *NavContext;
typedef union NavEventDataInfo {
    EventRecord *event; /* a copy of the event, for the call */
    void *param;
} NavEventDataInfo;
typedef struct NavEventData {
    NavEventDataInfo eventDataParms;
    SInt16 itemHit;
} NavEventData;
struct NavCBRec {
    UInt16 version;
    NavContext context;
    WindowRef window;
    Rect customRect;
    Rect previewRect;
    NavEventData eventData;
    UInt32 userAction;
    char reserved[218];
};
typedef NavCBRec *NavCBRecPtr;
/* An object filter's information about the file or folder it is asked
 * about. */
struct NavFileOrFolderInfo {
    UInt16 version;
    Boolean isFolder;
    Boolean visible;
    UInt32 creationDate;
    UInt32 modificationDate;
    union {
        struct {
            Boolean locked, resourceOpen, dataOpen, reserved1;
            UInt32 dataSize;
            UInt32 resourceSize;
            FInfo finderInfo;
            FXInfo finderXInfo;
        } fileInfo;
        struct {
            Boolean shareable, sharePoint, mounted, readable, writeable, reserved2;
            UInt32 numberOfFiles;
            DInfo finderDInfo;
            DXInfo finderDXInfo;
            OSType folderType;
            OSType folderCreator;
            char reserved3[206];
        } folderInfo;
    } fileAndFolder;
};
typedef NavFileOrFolderInfo *NavFileOrFolderInfoPtr;

/* The Apple Event Manager's sending and handling */
enum {
    kAENoReply = 0x00000001, kAEQueueReply = 0x00000002, kAEWaitReply = 0x00000003, kAEDontReconnect = 0x00000080,
    kAEWantReceipt = 0x00000200, kAENeverInteract = 0x00000010, kAECanInteract = 0x00000020,
    kAEAlwaysInteract = 0x00000030, kAECanSwitchLayer = 0x00000040, kAEDontRecord = 0x00001000,
    kAEDontExecute = 0x00002000, kAEProcessNonReplyEvents = 0x00008000,
};
enum { kAENormalPriority = 0, kAEHighPriority = 1 };
enum { kAEDefaultTimeout = -1, kNoTimeOut = -2 };
enum { kAEInteractWithSelf = 0, kAEInteractWithLocal = 1, kAEInteractWithAll = 2 };
enum { errAEEventNotHandled = -1708, errAEReplyNotValid = -1709, errAEUnknownSendMode = -1710,
       errAEWaitCanceled = -1711, errAETimeout = -1712, errAENoUserInteraction = -1713,
       errAENotASpecialFunction = -1714, errAEParamMissed = -1715, errAEUnknownAddressType = -1716,
       errAEHandlerNotFound = -1717, errAEReplyNotArrived = -1718, errAEIllegalIndex = -1719,
       procNotFound = -600 };
enum { keyMissedKeywordAttr = 'miss', keyTransactionIDAttr = 'tran', keyOriginalAddressAttr = 'from',
       typeAppParameters = 'appa', kAEAnswer = 'ansr', kAEApplicationDied = 'obit' };
/* AEResumeTheCurrentEvent's dispatchers other than a handler. */
#define kAENoDispatch ((AEEventHandlerUPP)0)
#define kAEUseStandardDispatch ((AEEventHandlerUPP)(uintptr_t)0xFFFFFFFFu)
/* The Process Manager: this process, and none */
enum { kNoProcess = 0, kSystemProcess = 1, kCurrentProcess = 2 };

/* ---- The Process Manager's LaunchApplication ----
 * Starts a classic application (a run of Blue Box of its own) or another
 * native program (its executable, with the documents as --open), as the
 * shell starts them.  launchAppParameters is NULL or the program's copy
 * (host memory) of an AppParameters as the Toolbox makes it: an event
 * coerced to typeAppParameters, its data copied out with TBHandleCopy
 * (the Mac's bytes, as they are). */
enum { extendedBlock = 0x4C43, extendedBlockLen = 32 };
enum {
    launchContinue = 0x4000, launchNoFileFlags = 0x0800, launchUseMinimum = 0x0400, launchDontSwitch = 0x0200,
    launchAllow24Bit = 0x0100, launchInhibitDaemon = 0x0080,
};
#pragma pack(push, 2)
typedef struct LaunchParamBlockRec {
    SInt32 reserved1;
    SInt16 reserved2;
    UInt16 launchBlockID;
    UInt32 launchEPBLength;
    UInt16 launchFileFlags;
    UInt16 launchControlFlags;
    FSSpec *launchAppSpec;
    ProcessSerialNumber launchProcessSN;
    UInt32 launchPreferredSize;
    UInt32 launchMinimumSize;
    UInt32 launchAvailableSize;
    void *launchAppParameters;
} LaunchParamBlockRec;
#pragma pack(pop)
typedef LaunchParamBlockRec *LaunchPBPtr;
/* PBHGetVolParms's buffer (a host record: vMLocalHand is a host pointer,
 * always NULL, as no volume is a local one).  Pass its size as ioReqCount;
 * ioActCount comes back as the bytes filled in. */
#pragma pack(push, 2)
typedef struct GetVolParmsInfoBuffer {
    SInt16 vMVersion;
    SInt32 vMAttrib;
    void *vMLocalHand;
    SInt32 vMServerAdr;
    SInt32 vMVolumeGrade;
    SInt16 vMForeignPrivID;
} GetVolParmsInfoBuffer;
#pragma pack(pop)
enum {
    bLimitFCBs = 31, bLocalWList = 30, bNoMiniFndr = 29, bNoVNEdit = 28, bNoLclSync = 27, bTrshOffLine = 26,
    bNoSwitchTo = 25, bNoDeskItems = 20, bNoBootBlks = 19, bAccessCntl = 18, bNoSysDir = 17, bHasExtFSVol = 16,
    bHasOpenDeny = 15, bHasCopyFile = 14, bHasMoveRename = 13, bHasDesktopMgr = 12, bHasShortName = 11,
    bHasFolderLock = 10, bHasPersonalAccessPrivileges = 9, bHasUserGroupList = 8, bHasCatSearch = 7,
    bHasFileIDs = 6, bHasBTreeMgr = 5, bHasBlankAccessPrivileges = 4, bSupportsAsyncRequests = 3,
    bSupportsTrashVolumeCache = 2,
};
OSErr LaunchApplication(LaunchPBPtr launchParams);
/* Whether path is a native program (a host executable) rather than a
 * classic application. */
Boolean BBIsNativeProgram(const char *path);
/* The command LaunchApplication starts path with (argv, NULL-terminated,
 * at most max entries; exe the executable): Blue Box's `bluebox run` for a
 * classic application ($BLUEBOX, the bluebox beside this program, or the
 * PATH's), the program itself with --open for each document for a native
 * one; headless adds --headless --realtime.  Returns the count. */
int BBLaunchCommand(const char *path, const char *const *docs, int ndocs, Boolean headless, char **argv, int max,
                    char *exe, size_t exesize);

/* ---- The Printing Manager ----
 * A THPrint is the program's own handle (NewHandleClear(sizeof(TPrint))),
 * in host order; the other calls are in BlueBoxSDK_gen.h.  The pages go
 * where Blue Box's printing goes: the Chooser's printer, the host's print
 * panel, a PDF file (headless: --print-to FILE). */
enum { bDraftLoop = 0, bSpoolLoop = 1, bUser1Loop = 2, bUser2Loop = 3 };
enum { iPrPgFract = 120, iPrPgFst = 1, iPrPgMax = 9999, iPrRelease = 3, iPrSavPFil = -1, iPrAbort = 0x0080,
       iIOAbort = -27, iPfMaxPgs = 128 };
enum { iPrDevCtl = 7, iPrBitsCtl = 4, iPrIOCtl = 5, iPrEvtCtl = 6 };
enum { lPrReset = 0x00010000, lPrLineFeed = 0x00030000, lPrLFStd = 0x0003FFFF, lPrLFSixth = 0x0003FFFF,
       lPrPageEnd = 0x00020000, lPrDocOpen = 0x00010000, lPrPageOpen = 0x00040000, lPrPageClose = 0x00020000,
       lPrDocClose = 0x00050000, lScreenBits = 0, lPaintBits = 1, lHiScreenBits = 0x00000010,
       lHiPaintBits = 0x00000011 };
/* Opens a document's printing port (port and pIOBuf: NULL, the driver's
 * own); the record is kept until PrCloseDoc. */
TPPrPort PrOpenDoc(THPrint hPrint, TPPrPort pPrPort, Ptr pIOBuf);
/* The pages drawn since PrOpenDoc printed. */
void PrCloseDoc(TPPrPort pPrPort);
/* The page ends; then the job's idle procedure (pIdleProc, made with
 * NewPrIdleUPP) is called, as a driver calls it while it spools: it may
 * stop the job with PrSetError(iPrAbort). */
void PrClosePage(TPPrPort pPrPort);
void InvokePrIdleUPP(PrIdleUPP userUPP);
/* The classic dialogs, for a program that adds to them: PrJobInit and
 * PrStlInit make the dialog (a dialog reference: AppendDITL and the other
 * dialog calls take it), the program puts its own item procedure (and
 * filter) in it through the accessors, calling the one it replaced with
 * InvokePItemUPP, and PrDlgMain runs it, with the program's init procedure
 * (given the program's THPrint) or PrJobInit.  The record is the
 * program's handle throughout. */
typedef DialogRef TPPrDlg;
typedef TPPrDlg (*PDlgInitProcPtr)(THPrint hPrint);
typedef struct OpaquePDlgInitUPP *PDlgInitUPP;
PDlgInitUPP NewPDlgInitUPP(PDlgInitProcPtr proc);
void DisposePDlgInitUPP(PDlgInitUPP upp);
TPPrDlg PrJobInit(THPrint hPrint);
TPPrDlg PrStlInit(THPrint hPrint);
/* pDlgInit NULL: PrJobInit's dialog.  True if the user said Print (or OK). */
Boolean PrDlgMain(THPrint hPrint, PDlgInitUPP pDlgInit);
/* The TPrDlg's fields (pItemProc, pFltrProc, hPrintUsr, fDoIt, fDone). */
PItemUPP GetPrDlgItemProc(TPPrDlg dialog);
void SetPrDlgItemProc(TPPrDlg dialog, PItemUPP itemProc);
ModalFilterUPP GetPrDlgFilterProc(TPPrDlg dialog);
void SetPrDlgFilterProc(TPPrDlg dialog, ModalFilterUPP filterProc);
THPrint GetPrDlgPrintRecord(TPPrDlg dialog);
Boolean GetPrDlgDoIt(TPPrDlg dialog);
void SetPrDlgDoIt(TPPrDlg dialog, Boolean doIt);
Boolean GetPrDlgDone(TPPrDlg dialog);
void SetPrDlgDone(TPPrDlg dialog, Boolean done);
void InvokePItemUPP(DialogRef theDialog, SInt16 item, PItemUPP userUPP);
/* An init procedure called as PrDlgMain calls it (the program's own, or
 * one it was given): the dialog it made. */
TPPrDlg InvokePDlgInitUPP(THPrint hPrint, PDlgInitUPP userUPP);
/* AppendDITL's methods */
enum { overlayDITL = 0, appendDITLRight = 1, appendDITLBottom = 2 };

/* PrGeneral's blocks: the resolutions, choosing one, the draft bits and
 * the orientation. */
enum { getRslDataOp = 4, setRslOp = 5, draftBitsOp = 6, noDraftBitsOp = 7, getRotnOp = 8 };
enum { noSuchRsl = 1, opNotImpl = 2, rgType1 = 1 };
typedef struct TGnlData {
    SInt16 iOpCode;
    SInt16 iError;
    SInt32 lReserved;
} TGnlData;
typedef struct TRslRg {
    SInt16 iMin;
    SInt16 iMax;
} TRslRg;
typedef struct TRslRec {
    SInt16 iXRsl;
    SInt16 iYRsl;
} TRslRec;
typedef struct TGetRslBlk {
    SInt16 iOpCode;
    SInt16 iError;
    SInt32 lReserved;
    SInt16 iRgType;
    TRslRg xRslRg;
    TRslRg yRslRg;
    SInt16 iRslRecCnt;
    TRslRec rgRslRec[27];
} TGetRslBlk;
typedef struct TSetRslBlk {
    SInt16 iOpCode;
    SInt16 iError;
    SInt32 lReserved;
    THPrint hPrint;
    SInt16 iXRsl;
    SInt16 iYRsl;
} TSetRslBlk;
typedef struct TDftBitsBlk {
    SInt16 iOpCode;
    SInt16 iError;
    SInt32 lReserved;
    THPrint hPrint;
} TDftBitsBlk;
typedef struct TGetRotnBlk {
    SInt16 iOpCode;
    SInt16 iError;
    SInt32 lReserved;
    THPrint hPrint;
    Boolean fLandscape;
    SInt8 bXtra;
} TGetRotnBlk;
/* pData: one of the blocks above, as its iOpCode says. */
void PrGeneral(Ptr pData);

/* ---- The Carbon Printing Manager's session calls ----
 * On the same printing (carbon_print.c): sessions, page formats and print
 * settings are the Toolbox's objects, behind references; rectangles and
 * resolutions are in points, as doubles.  The graphics context is
 * QuickDraw's: PMSessionGetGraphicsContext's type is NULL, and the context
 * a GrafPtr. */
typedef struct OpaquePMPrintSession *PMPrintSession;
typedef struct OpaquePMPageFormat *PMPageFormat;
typedef struct OpaquePMPrintSettings *PMPrintSettings;
typedef struct OpaquePMPrintContext *PMPrintContext;
typedef void *PMObject;
typedef UInt16 PMOrientation;
enum { kPMPortrait = 1, kPMLandscape = 2, kPMReversePortrait = 3, kPMReverseLandscape = 4 };
enum { kPMNoError = 0, kPMGeneralError = -30870, kPMOutOfScope = -30871, kPMInvalidParameter = -50,
       kPMNotImplemented = -30873, kPMNoSuchEntry = -30874, kPMInvalidPrintSettings = -30875,
       kPMInvalidPageFormat = -30876, kPMValueOutOfRange = -30877, kPMInvalidPrintSession = -30879,
       kPMCancel = 0x0080 };
enum { kPMPrintAllPages = -1 };
typedef struct PMRect {
    double top, left, bottom, right;
} PMRect;
typedef struct PMResolution {
    double hRes, vRes;
} PMResolution;
OSStatus PMRetain(PMObject object);
OSStatus PMRelease(PMObject object);
OSStatus PMCreateSession(PMPrintSession *session);
OSStatus PMCreatePageFormat(PMPageFormat *pageFormat);
OSStatus PMCreatePrintSettings(PMPrintSettings *printSettings);
OSStatus PMSessionDefaultPageFormat(PMPrintSession session, PMPageFormat pageFormat);
OSStatus PMSessionDefaultPrintSettings(PMPrintSession session, PMPrintSettings printSettings);
OSStatus PMSessionValidatePageFormat(PMPrintSession session, PMPageFormat pageFormat, Boolean *changed);
OSStatus PMSessionValidatePrintSettings(PMPrintSession session, PMPrintSettings printSettings, Boolean *changed);
OSStatus PMSessionPageSetupDialog(PMPrintSession session, PMPageFormat pageFormat, Boolean *accepted);
OSStatus PMSessionPrintDialog(PMPrintSession session, PMPrintSettings printSettings, PMPageFormat pageFormat,
                              Boolean *accepted);
OSStatus PMSessionBeginDocument(PMPrintSession session, PMPrintSettings printSettings, PMPageFormat pageFormat);
OSStatus PMSessionEndDocument(PMPrintSession session);
OSStatus PMSessionBeginPage(PMPrintSession session, PMPageFormat pageFormat, const PMRect *pageFrame);
OSStatus PMSessionEndPage(PMPrintSession session);
OSStatus PMSessionGetGraphicsContext(PMPrintSession session, const void *graphicsContextType, void **graphicsContext);
OSStatus PMSessionError(PMPrintSession session);
OSStatus PMSessionSetError(PMPrintSession session, OSStatus printError);
OSStatus PMGetAdjustedPageRect(PMPageFormat pageFormat, PMRect *pageRect);
OSStatus PMGetAdjustedPaperRect(PMPageFormat pageFormat, PMRect *paperRect);
OSStatus PMGetUnadjustedPageRect(PMPageFormat pageFormat, PMRect *pageRect);
OSStatus PMGetUnadjustedPaperRect(PMPageFormat pageFormat, PMRect *paperRect);
OSStatus PMGetResolution(PMPageFormat pageFormat, PMResolution *res);
OSStatus PMSetResolution(PMPageFormat pageFormat, const PMResolution *res);
OSStatus PMGetScale(PMPageFormat pageFormat, double *scale);
OSStatus PMSetScale(PMPageFormat pageFormat, double scale);
OSStatus PMGetOrientation(PMPageFormat pageFormat, PMOrientation *orientation);
OSStatus PMSetOrientation(PMPageFormat pageFormat, PMOrientation orientation, Boolean lock);
OSStatus PMGetFirstPage(PMPrintSettings printSettings, UInt32 *first);
OSStatus PMSetFirstPage(PMPrintSettings printSettings, UInt32 first, Boolean lock);
OSStatus PMGetLastPage(PMPrintSettings printSettings, UInt32 *last);
OSStatus PMSetLastPage(PMPrintSettings printSettings, UInt32 last, Boolean lock);
OSStatus PMSetPageRange(PMPrintSettings printSettings, UInt32 minPage, UInt32 maxPage);
OSStatus PMGetPageRange(PMPrintSettings printSettings, UInt32 *minPage, UInt32 *maxPage);
OSStatus PMGetCopies(PMPrintSettings printSettings, UInt32 *copies);
OSStatus PMSetCopies(PMPrintSettings printSettings, UInt32 copies, Boolean lock);
/* A classic print record (a native THPrint, NewHandle'd) from a page
 * format and print settings, and the other way. */
OSStatus PMSessionMakeOldPrintRecord(PMPrintSession session, PMPrintSettings printSettings, PMPageFormat pageFormat,
                                     THPrint *printRecord);
OSStatus PMSessionConvertOldPrintRecord(PMPrintSession session, THPrint printRecord, PMPrintSettings *printSettings,
                                        PMPageFormat *pageFormat);

/* ---- The debugger ----
 * Debugger and DebugStr (BlueBoxSDK_gen.h) stop in MacsBug when it is on
 * (--debugger stop), as a 68k program's do; the programmer's switch (the
 * host's break) stops a native program at its next Toolbox call. */

/* ---- Printing to a file ----
 * Headless, --print-to FILE prints every document to FILE (a folder: a
 * file in it for each) as PDF, through the host's renderer, which a
 * program linking BlueBoxSDKWindowed has (BBUseShellHost registers it);
 * a FILE ending .ps is PostScript, which needs none.  job is the
 * Toolbox's machine_print_job. */
typedef Boolean (*BBPrintToFileProc)(const void *job, const char *path);
void BBSetPrintToFileHost(BBPrintToFileProc proc);

#define HiWord(x) ((SInt16)(((UInt32)(x)) >> 16))
#define LoWord(x) ((SInt16)((UInt32)(x) & 0xFFFF))

/* ---- The runtime ---- */

/* The program's main, called on the machine's thread once it is running,
 * with the arguments the runtime did not take. */
typedef int (*BBMainProc)(int argc, char **argv);

/* Start a machine, run main on it, and end: returns main's result.  Takes
 * the runtime's own options out of argv (as `bluebox run` takes them):
 *   --headless             no window: the machine on this thread, on the
 *                          instruction clock.  Without it the program runs
 *                          in windows (rootless, the host's menu bar), for a
 *                          program linking BlueBoxSDKWindowed: the shell's
 *                          host takes this thread (AppKit's) and main runs on
 *                          its emulator thread; BBRun does not return
 *   --keys S               scripted input, comma separated (wait:N, click:x/y,
 *                          rclick:x/y (a right-click: Control-click),
 *                          drag:x1/y1/x2/y2, text:abc, cmd-x, menu:ID/item,
 *                          return, tab, a key's name, keydown:K, keyup:K,
 *                          snap:F.png ...: bluebox help run)
 *   --instructions N       the run's length in instructions (its clock;
 *                          headless only)
 *   --screen WxH           the screen's size (windowed: the whole screen in
 *                          a window that size, as `bluebox run --screen`)
 *   --speech-record FILE   speech logged to FILE ("-": stderr), not spoken
 *   --resources FILE       resources for the program (a file's resource fork:
 *                          AppleDouble, or a bare fork in the data)
 *   --name NAME            the program's name (by default argv[0]'s)
 *   --log L                Blue Box's log (traps, mem, rsrc ...)
 *   --file-answer P        answer the next open or save dialog (StandardGetFile,
 *                          StandardPutFile ...) with host path P, without a
 *                          panel (repeatable, taken in order)
 *   --open FILE            a document to open: Open Documents is the first
 *                          Apple event (repeatable; without it, Open
 *                          Application)
 *   --print FILE           a document to print: Print Documents
 *   --print-to FILE        print to FILE (a folder: a file in it for each
 *                          document) as PDF, or PostScript for a .ps name
 *   --realtime             headless on the wall's clock, not the instructions'
 *                          (for a program other programs talk to)
 *   --signature CODE       the program's creator code, by which other
 *                          programs address their Apple events to it
 *   --debugger MODE        what Debugger and DebugStr do: log, halt, quiet,
 *                          or stop (MacsBug)
 * An argument the runtime does not know is the program's. */
int BBRun(int argc, char **argv, BBMainProc main);

/* The windowed host BBRun hands a run without --headless to
 * (BlueBoxSDKWindowed registers the shell's): it runs the stub application
 * app as `bluebox run` runs a program, with options (bluebox run's), and
 * calls body on its emulator thread in place of the machine's own run.
 * The shell's never returns; a host that does (a test's) has BBRun return
 * main's result. */
typedef void (*BBWindowedHostProc)(const char *app, int noptions, const char *const *options, void (*body)(void));
void BBSetWindowedHost(BBWindowedHostProc host);

/* For a host that has booted a machine and launched a program itself
 * (Blue Box's tests): this thread owns it from now on, and the managers
 * are initialised as BBRun does; detached, no call may be made. */
void BBAttachToMachine(void);
void BBDetachFromMachine(void);

/* True once the run is over (the headless run's length is reached, or
 * ExitToShell called): the program's event loop should end. */
Boolean BBQuitRequested(void);

/* Ends the program here (main does not return).  Windowed, the host then
 * ends the process, as for a classic program's quit. */
void ExitToShell(void) __attribute__((noreturn));

/* A resource for the program's resource fork; before BBRun (or before the
 * machine starts, from nowhere else).  data is copied. */
OSErr BBAddResource(ResType type, SInt16 id, const char *name, const void *data, Size len);

/* The managers are initialised by BBRun; the classic calls are kept so
 * classic code compiles, and do nothing. */
void InitGraf(void *globalPtr);
void InitFonts(void);
void InitWindows(void);
void InitMenus(void);
void TEInit(void);
void InitDialogs(void *resumeProc);
void FlushEvents(SInt16 whichMask, SInt16 stopMask);
void Delay(long ticks, unsigned long *finalTicks);
void MaxApplZone(void);
void MoreMasters(void);

/* ---- QuickDraw's globals (Carbon's accessors) ---- */

GrafPtr GetQDGlobalsThePort(void);
Pattern *GetQDGlobalsBlack(Pattern *pat);
Pattern *GetQDGlobalsWhite(Pattern *pat);
Pattern *GetQDGlobalsGray(Pattern *pat);
Pattern *GetQDGlobalsLightGray(Pattern *pat);
Pattern *GetQDGlobalsDarkGray(Pattern *pat);
/* screenBits.bounds */
Rect *GetQDGlobalsScreenBounds(Rect *bounds);
/* A window's, a dialog's and a port's references are one. */
GrafPtr GetWindowPort(WindowRef window);
WindowRef GetDialogWindow(DialogRef dialog);
DialogRef GetDialogFromWindow(WindowRef window);
void SetPortWindowPort(WindowRef window);
void SetWRefCon(WindowRef window, SRefCon refCon);
SRefCon GetWRefCon(WindowRef window);
/* A control's refCon, pointer-wide as a window's is (NewControl's own
 * argument is the record's 32 bits); SetCRefCon and GetCRefCon are the
 * classic names. */
void SetControlReference(ControlRef control, SRefCon refCon);
SRefCon GetControlReference(ControlRef control);
void SetCRefCon(ControlRef control, SRefCon refCon);
SRefCon GetCRefCon(ControlRef control);
/* An update or activate event's window. */
WindowRef BBEventWindow(const EventRecord *event);

/* Mac OS 8.5's names for EnableItem, DisableItem and CheckItem. */
void EnableMenuItem(MenuRef menu, SInt16 item);
void DisableMenuItem(MenuRef menu, SInt16 item);
void CheckMenuItem(MenuRef menu, SInt16 item, Boolean checked);

/* ---- Procedures' contexts ----
 * A procedure the Toolbox calls (a UPP from New...UPP) can carry a context
 * of the program's: set it with BBSetCallbackContext; while the procedure
 * is called, BBCallbackContext gives it (read it first: a procedure called
 * from within takes its place).  For languages whose functions carry their
 * own state (BlueBoxSDKSwift's closures). */
void BBSetCallbackContext(const void *upp, void *context);
void *BBGetCallbackContext(const void *upp);
void *BBCallbackContext(void);

/* ---- Strings ---- */

void CopyCStringToPascal(const char *src, Str255 dst);
void CopyPascalStringToC(ConstStr255Param src, char *dst);

/* ---- The Memory Manager: host memory ---- */

Ptr NewPtr(Size byteCount);
Ptr NewPtrClear(Size byteCount);
void DisposePtr(Ptr p);
Size GetPtrSize(Ptr p);
void SetPtrSize(Ptr p, Size newSize);
Handle NewHandle(Size byteCount);
Handle NewHandleClear(Size byteCount);
Handle NewEmptyHandle(void);
void DisposeHandle(Handle h);
Size GetHandleSize(Handle h);
void SetHandleSize(Handle h, Size newSize);
void EmptyHandle(Handle h);
void ReallocateHandle(Handle h, Size byteCount);
void HLock(Handle h);
void HUnlock(Handle h);
void HPurge(Handle h);
void HNoPurge(Handle h);
void HLockHi(Handle h);
void MoveHHi(Handle h);
SInt8 HGetState(Handle h);
void HSetState(Handle h, SInt8 flags);
OSErr HandToHand(Handle *theHndl);
OSErr PtrToHand(const void *srcPtr, Handle *dstHndl, long size);
OSErr PtrToXHand(const void *srcPtr, Handle dstHndl, long size);
OSErr HandAndHand(Handle hand1, Handle hand2);
OSErr PtrAndHand(const void *ptr1, Handle hand2, long size);
void BlockMove(const void *srcPtr, void *destPtr, Size byteCount);
void BlockMoveData(const void *srcPtr, void *destPtr, Size byteCount);
OSErr MemError(void);
long FreeMem(void);
long MaxMem(Size *grow);

/* ---- Handles the Toolbox made ---- */

Size TBGetHandleSize(TBHandle h);
/* Up to max bytes of its data into dst; returns how many. */
Size TBHandleCopy(TBHandle h, void *dst, Size max);
/* A native copy (NULL if h is empty). */
Handle TBHandleToHandle(TBHandle h);
/* A guest handle holding a copy of data (a DITL for NewDialog ...). */
TBHandle TBNewHandle(const void *data, Size len);
void TBDisposeHandle(TBHandle h);

/* ---- The File Manager's high-level calls (on the parameter block calls) ----
 * The FSSpec calls (FSMakeFSSpec, FSpOpenDF, FSpCreate ...), FindFolder and
 * the PB...Sync / PB...Async calls are in BlueBoxSDK_gen.h.  Counts and
 * positions are longs, as in classic code; a fork is at most 2 GB. */

OSErr FSOpen(ConstStr255Param fileName, SInt16 vRefNum, SInt16 *refNum);
OSErr OpenDF(ConstStr255Param fileName, SInt16 vRefNum, SInt16 *refNum);
OSErr OpenRF(ConstStr255Param fileName, SInt16 vRefNum, SInt16 *refNum);
OSErr HOpen(SInt16 vRefNum, long dirID, ConstStr255Param fileName, SInt8 permission, SInt16 *refNum);
OSErr HOpenDF(SInt16 vRefNum, long dirID, ConstStr255Param fileName, SInt8 permission, SInt16 *refNum);
OSErr HOpenRF(SInt16 vRefNum, long dirID, ConstStr255Param fileName, SInt8 permission, SInt16 *refNum);
OSErr FSRead(SInt16 refNum, long *count, void *buffPtr);
OSErr FSWrite(SInt16 refNum, long *count, const void *buffPtr);
OSErr FSClose(SInt16 refNum);
OSErr GetEOF(SInt16 refNum, long *logEOF);
OSErr SetEOF(SInt16 refNum, long logEOF);
OSErr GetFPos(SInt16 refNum, long *filePos);
OSErr SetFPos(SInt16 refNum, SInt16 posMode, long posOff);
OSErr Allocate(SInt16 refNum, long *count);
OSErr AllocContig(SInt16 refNum, long *count);
OSErr GetVRefNum(SInt16 refNum, SInt16 *vRefNum);
OSErr Create(ConstStr255Param fileName, SInt16 vRefNum, OSType creator, OSType fileType);
OSErr HCreate(SInt16 vRefNum, long dirID, ConstStr255Param fileName, OSType creator, OSType fileType);
OSErr FSDelete(ConstStr255Param fileName, SInt16 vRefNum);
OSErr HDelete(SInt16 vRefNum, long dirID, ConstStr255Param fileName);
OSErr Rename(ConstStr255Param oldName, SInt16 vRefNum, ConstStr255Param newName);
OSErr HRename(SInt16 vRefNum, long dirID, ConstStr255Param oldName, ConstStr255Param newName);
OSErr GetFInfo(ConstStr255Param fileName, SInt16 vRefNum, FInfo *fndrInfo);
OSErr SetFInfo(ConstStr255Param fileName, SInt16 vRefNum, const FInfo *fndrInfo);
OSErr HGetFInfo(SInt16 vRefNum, long dirID, ConstStr255Param fileName, FInfo *fndrInfo);
OSErr HSetFInfo(SInt16 vRefNum, long dirID, ConstStr255Param fileName, const FInfo *fndrInfo);
OSErr DirCreate(SInt16 vRefNum, long parentDirID, ConstStr255Param directoryName, long *createdDirID);
OSErr CatMove(SInt16 vRefNum, long dirID, ConstStr255Param oldName, long newDirID, ConstStr255Param newName);
OSErr GetVol(StringPtr volName, SInt16 *vRefNum);
OSErr SetVol(ConstStr255Param volName, SInt16 vRefNum);
OSErr FlushVol(ConstStr255Param volName, SInt16 vRefNum);
OSErr HGetVol(StringPtr volName, SInt16 *vRefNum, long *dirID);
OSErr HSetVol(ConstStr255Param volName, SInt16 vRefNum, long dirID);
OSErr GetVInfo(SInt16 drvNum, StringPtr volName, SInt16 *vRefNum, long *freeBytes);

/* ---- Apple Event descriptors' data by pointer ----
 * The rest of the Apple Event Manager's calls are in BlueBoxSDK_gen.h.  A
 * descriptor's data is the Toolbox's, kept as a Mac keeps it; the data of
 * the types with numbers in them (typeSInt16, typeSInt32, typeType,
 * typeEnumerated, typeIEEE64BitFloatingPoint, typeProcessSerialNumber,
 * typeQDPoint, typeQDRectangle, typeFSS ...) is converted at these calls,
 * so the program's side is in host order (an FSSpec its host record, whose
 * size is sizeof(FSSpec)); other data is bytes, as it comes. */

OSErr AECreateDesc(DescType typeCode, const void *dataPtr, Size dataSize, AEDesc *result);
OSErr AECoercePtr(DescType typeCode, const void *dataPtr, Size dataSize, DescType toType, AEDesc *result);
OSErr AEPutPtr(AEDescList *theAEDescList, SInt32 index, DescType typeCode, const void *dataPtr, Size dataSize);
OSErr AEPutParamPtr(AERecord *theAERecord, AEKeyword theAEKeyword, DescType typeCode, const void *dataPtr,
                    Size dataSize);
OSErr AEPutAttributePtr(AppleEvent *theAppleEvent, AEKeyword theAEKeyword, DescType typeCode, const void *dataPtr,
                        Size dataSize);
OSErr AEGetNthPtr(const AEDescList *theAEDescList, SInt32 index, DescType desiredType, AEKeyword *theAEKeyword,
                  DescType *typeCode, void *dataPtr, Size maximumSize, Size *actualSize);
OSErr AEGetParamPtr(const AERecord *theAERecord, AEKeyword theAEKeyword, DescType desiredType, DescType *typeCode,
                    void *dataPtr, Size maximumSize, Size *actualSize);
OSErr AEGetAttributePtr(const AppleEvent *theAppleEvent, AEKeyword theAEKeyword, DescType desiredType,
                        DescType *typeCode, void *dataPtr, Size maximumSize, Size *actualSize);
OSErr AESizeOfNthItem(const AEDescList *theAEDescList, SInt32 index, DescType *typeCode, Size *dataSize);
OSErr AESizeOfParam(const AERecord *theAERecord, AEKeyword theAEKeyword, DescType *typeCode, Size *dataSize);
OSErr AESizeOfAttribute(const AppleEvent *theAppleEvent, AEKeyword theAEKeyword, DescType *typeCode, Size *dataSize);

/* An empty descriptor (typeNull, no data). */
void AEInitializeDesc(AEDesc *desc);
/* The size of a descriptor's data, and up to max bytes of it into dst. */
Size AEGetDescDataSize(const AEDesc *desc);
OSErr AEGetDescData(const AEDesc *desc, void *dst, Size max);
/* Its data replaced with a copy of len bytes, its type with type. */
OSErr AEReplaceDescData(DescType type, const void *data, Size len, AEDesc *desc);

/* ---- The custom Standard File calls ----
 * CustomGetFile and CustomPutFile with a dialog of the program's own
 * (dlgID, a DLOG in its resources; 0 for the standard one), hooks and
 * a file filter, each given yourDataPtr as the program passed it (a host
 * pointer: the procedures here are Pascal's with it as a last argument,
 * as the classic ...YDProcPtr types).  The hook's item is sfHookFirstCall
 * (-1) first, then sfHookNullEvent (100) while the panel is up and the
 * items' numbers when one is clicked, and sfHookLastCall (-2) at the end;
 * what it returns is the item to act on (1 for Open or Save, 2 for
 * Cancel).  activeList and activateProc are taken but not used: the host's
 * panel does not move the focus between the program's items.  A procedure
 * not made by New...UPP of the SDK gives a zeroed reply. */
typedef Boolean (*FileFilterYDProcPtr)(CInfoPBRec *pb, void *yourDataPtr);
typedef struct OpaqueFileFilterYDUPP *FileFilterYDUPP;
FileFilterYDUPP NewFileFilterYDUPP(FileFilterYDProcPtr proc);
void DisposeFileFilterYDUPP(FileFilterYDUPP upp);
typedef SInt16 (*DlgHookYDProcPtr)(SInt16 item, DialogRef theDialog, void *yourDataPtr);
typedef struct OpaqueDlgHookYDUPP *DlgHookYDUPP;
DlgHookYDUPP NewDlgHookYDUPP(DlgHookYDProcPtr proc);
void DisposeDlgHookYDUPP(DlgHookYDUPP upp);
typedef Boolean (*ModalFilterYDProcPtr)(DialogRef theDialog, EventRecord *theEvent, SInt16 *itemHit,
                                        void *yourDataPtr);
typedef struct OpaqueModalFilterYDUPP *ModalFilterYDUPP;
ModalFilterYDUPP NewModalFilterYDUPP(ModalFilterYDProcPtr proc);
void DisposeModalFilterYDUPP(ModalFilterYDUPP upp);
typedef void (*ActivateYDProcPtr)(DialogRef theDialog, SInt16 itemNo, Boolean activating, void *yourDataPtr);
typedef struct OpaqueActivateYDUPP *ActivateYDUPP;
ActivateYDUPP NewActivateYDUPP(ActivateYDProcPtr proc);
void DisposeActivateYDUPP(ActivateYDUPP upp);
/* The item numbers to activate in order: a count, then the numbers. */
typedef SInt16 *ActivationOrderListPtr;
enum { sfHookFirstCall = -1, sfHookLastCall = -2, sfHookNullEvent = 100 };
void CustomGetFile(FileFilterYDUPP fileFilter, SInt16 numTypes, const OSType *typeList, StandardFileReply *reply,
                   SInt16 dlgID, Point where, DlgHookYDUPP dlgHook, ModalFilterYDUPP filterProc,
                   ActivationOrderListPtr activeList, ActivateYDUPP activateProc, void *yourDataPtr);
void CustomPutFile(ConstStr255Param prompt, ConstStr255Param defaultName, StandardFileReply *reply, SInt16 dlgID,
                   Point where, DlgHookYDUPP dlgHook, ModalFilterYDUPP filterProc,
                   ActivationOrderListPtr activeList, ActivateYDUPP activateProc, void *yourDataPtr);

/* ---- The List Manager ----
 * The calls are in BlueBoxSDK_gen.h (LGetCell here: its data comes back by
 * pointer).  A list is the Toolbox's; a cell's data is the program's
 * bytes, copied. */
typedef Point Cell;
typedef Cell *CellPtr;
enum { lDoVAutoscroll = 2, lDoHAutoscroll = 1, lOnlyOne = -128, lExtendDrag = 64, lNoDisjoint = 32,
       lNoExtend = 16, lNoRect = 8, lUseSense = 4, lNoNilHilite = 2 };
/* Up to *dataLen bytes of the cell's data; *dataLen becomes how many. */
void LGetCell(void *dataPtr, SInt16 *dataLen, Cell theCell, ListHandle lHandle);

/* ---- Definition procedures of the program's own ----
 * A native WDEF, CDEF, MDEF or LDEF: Register...Definition puts a
 * definition of that resource ID in the program's resource file, so the
 * managers find it where they find any (NewWindow's procID / 16, a
 * control's, a MENU's MDEF, LNew's proc) and call the procedure.  A
 * message's param, when it points at a record (wGrow's Rect,
 * kWindowMsgGetFeatures' UInt32, kWindowMsgGetRegion's GetWindowRegionRec,
 * thumbCntl's IndicatorDragConstraint, kControlMsgCalcBestRect's
 * ControlCalcSizeRec, kControlMsgGetData's ControlDataAccessRec ...),
 * points at a host copy, given back after; param is otherwise the value
 * the manager passed (a part code, a packed Point, a region: a reference,
 * cast it).  param is pointer-wide in both, so it can carry a host
 * pointer. */
typedef long (*WindowDefProcPtr)(SInt16 varCode, WindowRef window, SInt16 message, long param);
typedef struct OpaqueWindowDefUPP *WindowDefUPP;
WindowDefUPP NewWindowDefUPP(WindowDefProcPtr proc);
void DisposeWindowDefUPP(WindowDefUPP upp);
typedef long (*ControlDefProcPtr)(SInt16 varCode, ControlRef theControl, SInt16 message, long param);
typedef struct OpaqueControlDefUPP *ControlDefUPP;
ControlDefUPP NewControlDefUPP(ControlDefProcPtr proc);
void DisposeControlDefUPP(ControlDefUPP upp);
typedef void (*MenuDefProcPtr)(SInt16 message, MenuRef theMenu, Rect *menuRect, Point hitPt, SInt16 *whichItem);
typedef struct OpaqueMenuDefUPP *MenuDefUPP;
MenuDefUPP NewMenuDefUPP(MenuDefProcPtr proc);
void DisposeMenuDefUPP(MenuDefUPP upp);
typedef void (*ListDefProcPtr)(SInt16 lMessage, Boolean lSelect, Rect *lRect, Cell lCell, SInt16 lDataOffset,
                               SInt16 lDataLen, ListHandle lHandle);
typedef struct OpaqueListDefUPP *ListDefUPP;
ListDefUPP NewListDefUPP(ListDefProcPtr proc);
void DisposeListDefUPP(ListDefUPP upp);

enum { kWindowDefProcPtr = 0 };
typedef struct WindowDefSpec {
    UInt32 defType; /* kWindowDefProcPtr */
    union {
        WindowDefUPP defProc;
    } u;
} WindowDefSpec;
enum { kControlDefProcPtr = 0 };
typedef struct ControlDefSpec {
    UInt32 defType;
    union {
        ControlDefUPP defProc;
    } u;
} ControlDefSpec;
enum { kMenuDefProcPtr = 0 };
typedef struct MenuDefSpec {
    UInt32 defType;
    union {
        MenuDefUPP defProc;
    } u;
} MenuDefSpec;
enum { kListDefUserProcType = 0, kListDefProcPtr = 0, kListDefStandardTextType = 1, kListDefStandardIconType = 2 };
typedef struct ListDefSpec {
    UInt32 defType;
    union {
        ListDefUPP userProc;
    } u;
} ListDefSpec;

/* spec NULL: the definition removed. */
OSStatus RegisterWindowDefinition(SInt16 inResID, const WindowDefSpec *inDefSpec);
OSStatus RegisterControlDefinition(SInt16 inCDEFResID, const ControlDefSpec *inControlDef, void *inConversionProc);
OSStatus RegisterMenuDefinition(SInt16 inResID, const MenuDefSpec *inDefSpec);
OSStatus RegisterListDefinition(SInt16 inResID, const ListDefSpec *inDefSpec);
/* A menu drawn by the program's definition from now on. */
OSStatus SetMenuDefinition(MenuRef menu, const MenuDefSpec *defSpec);
/* LNew with a definition of the program's (or the standard text one). */
OSStatus CreateCustomList(const Rect *rView, const Rect *dataBounds, Point cellSize, const ListDefSpec *theSpec,
                          WindowRef theWindow, Boolean drawIt, Boolean hasGrow, Boolean scrollHoriz,
                          Boolean scrollVert, ListHandle *outList);

/* ---- Carbon's custom windows and controls ----
 * CreateCustomWindow and CreateCustomControl take the same native
 * definition procedures (ControlDefUPP, WindowDefUPP above) without a
 * resource: the spec's defType is kWindowDefProcPtr / kControlDefProcPtr.
 * A control's initData is a Collection (below) holding the control's
 * settings by the standard tags; its items' data are the Mac's bytes
 * (the numbers big-endian). */
typedef UInt32 WindowClass;
typedef UInt32 WindowAttributes;
enum {
    kAlertWindowClass = 1, kMovableAlertWindowClass = 2, kModalWindowClass = 3, kMovableModalWindowClass = 4,
    kFloatingWindowClass = 5, kDocumentWindowClass = 6, kUtilityWindowClass = 8, kHelpWindowClass = 10,
    kSheetWindowClass = 11, kToolbarWindowClass = 12, kPlainWindowClass = 13, kOverlayWindowClass = 14,
    kSheetAlertWindowClass = 15, kAltPlainWindowClass = 16, kAllWindowClasses = 0xFFFFFFFF,
};
enum {
    kWindowNoAttributes = 0, kWindowCloseBoxAttribute = 1 << 0, kWindowHorizontalZoomAttribute = 1 << 1,
    kWindowVerticalZoomAttribute = 1 << 2, kWindowFullZoomAttribute = 3 << 1, kWindowCollapseBoxAttribute = 1 << 3,
    kWindowResizableAttribute = 1 << 4, kWindowSideTitlebarAttribute = 1 << 5,
    kWindowStandardDocumentAttributes = 1 << 0 | 3 << 1 | 1 << 3 | 1 << 4,
    kWindowStandardFloatingAttributes = 1 << 0 | 1 << 3,
};
/* A window of a class, its content at contentBounds (global coordinates). */
OSStatus CreateNewWindow(WindowClass windowClass, WindowAttributes attributes, const Rect *contentBounds,
                         WindowRef *outWindow);
/* As CreateNewWindow, drawn by the program's definition procedure. */
OSStatus CreateCustomWindow(const WindowDefSpec *def, WindowClass windowClass, WindowAttributes attributes,
                            const Rect *contentBounds, WindowRef *outWindow);

/* The Collection Manager (a collection is the Toolbox's, behind a
 * reference; an item's data are copied). */
typedef struct OpaqueCollection *Collection;
enum {
    kControlCollectionTagValue = 'valu', kControlCollectionTagMinimum = 'min ', kControlCollectionTagMaximum = 'max ',
    kControlCollectionTagVisible = 'visi', kControlCollectionTagRefCon = 'refc', kControlCollectionTagTitle = 'titl',
    kControlCollectionTagIDSignature = 'idsi', kControlCollectionTagIDID = 'idid',
    kControlCollectionTagCommand = 'cmd ', kControlCollectionTagVarCode = 'varc',
};
enum { collectionItemLockedErr = -5750, collectionItemNotFoundErr = -5751, collectionIndexRangeErr = -5752, collectionVersionErr = -5753 }; /* MacErrors.h */
Collection NewCollection(void);
void DisposeCollection(Collection c);
Collection CloneCollection(Collection c);
SInt32 CountCollectionItems(Collection c);
OSErr AddCollectionItem(Collection c, OSType tag, SInt32 id, SInt32 itemSize, const void *itemData);
/* *itemSize is the room in itemData (when it is not NULL) and comes back
 * as the item's size. */
OSErr GetCollectionItem(Collection c, OSType tag, SInt32 id, SInt32 *itemSize, void *itemData);
OSErr RemoveCollectionItem(Collection c, OSType tag, SInt32 id);
OSErr GetCollectionItemInfo(Collection c, OSType tag, SInt32 id, SInt32 *index, SInt32 *itemSize,
                            SInt32 *attributes);
OSErr GetIndexedCollectionItem(Collection c, SInt32 index, SInt32 *itemSize, void *itemData);
OSErr GetIndexedCollectionItemInfo(Collection c, SInt32 index, OSType *tag, SInt32 *id, SInt32 *itemSize,
                                   SInt32 *attributes);
OSErr ReplaceIndexedCollectionItem(Collection c, SInt32 index, SInt32 itemSize, const void *itemData);
/* A control made with the program's definition, from the settings in a
 * Collection (NULL: none). */
OSStatus CreateCustomControl(WindowRef owningWindow, const Rect *contBounds, const ControlDefSpec *def,
                             Collection initData, ControlRef *outControl);

/* The messages */
enum { wDraw = 0, wHit = 1, wCalcRgns = 2, wNew = 3, wDispose = 4, wGrow = 5, wDrawGIcon = 6,
       kWindowMsgGetFeatures = 7, kWindowMsgGetRegion = 8, kWindowMsgDragHilite = 9, kWindowMsgModified = 10,
       kWindowMsgDrawInCurrentPort = 11, kWindowMsgSetupProxyDragImage = 12, kWindowMsgStateChanged = 13,
       kWindowMsgMeasureTitle = 14, kWindowMsgGetGrowImageRegion = 19 };
enum { wNoHit = 0, wInContent = 1, wInDrag = 2, wInGrow = 3, wInGoAway = 4, wInZoomIn = 5, wInZoomOut = 6,
       wInCollapseBox = 9, wInProxyIcon = 10 };
enum { kWindowStructureRgn = 32, kWindowContentRgn = 33, kWindowTitleBarRgn = 0, kWindowTitleTextRgn = 1,
       kWindowCloseBoxRgn = 2, kWindowZoomBoxRgn = 3, kWindowDragRgn = 5, kWindowGrowRgn = 6,
       kWindowCollapseBoxRgn = 7, kWindowTitleProxyIconRgn = 8, kWindowUpdateRgn = 34, kWindowOpaqueRgn = 35 };
enum { drawCntl = 0, testCntl = 1, calcCRgns = 2, initCntl = 3, dispCntl = 4, posCntl = 5, thumbCntl = 6,
       dragCntl = 7, autoTrack = 8, calcCntlRgn = 10, calcThumbRgn = 11, drawThumbOutline = 12,
       kControlMsgDrawGhost = 13, kControlMsgCalcBestRect = 14, kControlMsgHandleTracking = 15,
       kControlMsgFocus = 16, kControlMsgKeyDown = 17, kControlMsgIdle = 18, kControlMsgGetFeatures = 19,
       kControlMsgSetData = 20, kControlMsgGetData = 21, kControlMsgActivate = 22,
       kControlMsgSetUpBackground = 23, kControlMsgSubValueChanged = 25, kControlMsgCalcValueFromPos = 26,
       kControlMsgTestNewMsgSupport = 27, kControlMsgSubControlAdded = 28, kControlMsgSubControlRemoved = 29,
       kControlMsgApplyTextColor = 30, kControlMsgGetRegion = 31 };
enum { kControlSupportsNewMessages = 0x206F6B20 /* ' ok ' */ };
/* kControlMsgGetFeatures' answer, and kWindowMsgGetFeatures' */
enum { kControlSupportsEmbedding = 1 << 1, kControlSupportsFocus = 1 << 2, kControlWantsIdle = 1 << 3,
       kControlWantsActivate = 1 << 4, kControlHandlesTracking = 1 << 5, kControlSupportsDataAccess = 1 << 6,
       kControlHasSpecialBackground = 1 << 7, kControlGetsFocusOnClick = 1 << 8,
       kControlSupportsCalcBestRect = 1 << 9, kControlSupportsLiveFeedback = 1 << 10,
       kControlHasRadioBehavior = 1 << 11, kControlAutoToggles = 1 << 14, kControlSupportsGetRegion = 1 << 17 };
enum { kWindowCanGrow = 1 << 0, kWindowCanZoom = 1 << 1, kWindowCanCollapse = 1 << 2, kWindowIsModal = 1 << 3,
       kWindowCanGetWindowRegion = 1 << 4, kWindowIsAlert = 1 << 5, kWindowHasTitleBar = 1 << 6 };
enum { mDrawMsg = 0, mChooseMsg = 1, mSizeMsg = 2, mPopUpMsg = 3, mDrawItemMsg = 4, mCalcItemMsg = 5,
       mThemeSavvyMsg = 7, kThemeSavvyMenuResponse = 0x7473 };
enum { lInitMsg = 0, lDrawMsg = 1, lHiliteMsg = 2, lCloseMsg = 3 };
/* The records some messages point at (host copies) */
typedef UInt16 WindowRegionCode;
typedef struct GetWindowRegionRec {
    RgnHandle winRgn;
    WindowRegionCode regionCode;
} GetWindowRegionRec;
typedef GetWindowRegionRec *GetWindowRegionPtr;
typedef struct GetGrowImageRegionRec {
    Rect growRect;
    RgnHandle growImageRegion;
} GetGrowImageRegionRec;
typedef UInt16 DragConstraint;
enum { kNoConstraint = 0, kVerticalConstraint = 1, kHorizontalConstraint = 2 };
typedef struct IndicatorDragConstraint {
    Rect limitRect;
    Rect slopRect;
    DragConstraint axis;
} IndicatorDragConstraint;
typedef IndicatorDragConstraint *IndicatorDragConstraintPtr;
typedef struct ControlCalcSizeRec {
    SInt16 height;
    SInt16 width;
    SInt16 baseLine;
} ControlCalcSizeRec;
typedef UInt16 EventModifiers;
typedef struct ControlTrackingRec {
    Point startPt;
    EventModifiers modifiers;
    ControlActionUPP action;
} ControlTrackingRec;
typedef struct ControlKeyDownRec {
    EventModifiers modifiers;
    SInt16 keyCode;
    SInt16 charCode;
} ControlKeyDownRec;
typedef struct ControlDataAccessRec {
    ResType tag;
    ResType part;
    Size size;
    Ptr dataPtr; /* a host buffer for the call */
} ControlDataAccessRec;
typedef struct ControlBackgroundRec {
    SInt16 depth;
    Boolean colorDevice;
} ControlBackgroundRec;
typedef struct ControlApplyTextColorRec {
    SInt16 depth;
    Boolean colorDevice;
    Boolean active;
} ControlApplyTextColorRec;
typedef struct ControlGetRegionRec {
    RgnHandle region;
    SInt16 part;
} ControlGetRegionRec;

/* ---- The Scrap Manager ----
 * The desk scrap, bridged to the host's pasteboard as for any program.
 * Data is bytes, as a Mac keeps it ('TEXT' MacRoman, 'PICT' a picture's
 * bytes); a destination handle is the program's own.  TEFromScrap and
 * TEToScrap (BlueBoxSDK_gen.h) move TextEdit's scrap. */
enum { noScrapErr = -100, noTypeErr = -102, unimpErr = -4 };
typedef struct ScrapStuff {
    SInt32 scrapSize;
    TBHandle scrapHandle; /* the Toolbox's: TBHandleCopy reads it */
    SInt16 scrapCount;
    SInt16 scrapState;
    StringPtr scrapName;
} ScrapStuff;
typedef ScrapStuff *PScrapStuff;
typedef ScrapStuff *ScrapStuffPtr;
typedef FourCharCode ScrapFlavorType;
OSStatus LoadScrap(void);
OSStatus UnloadScrap(void);
OSStatus ZeroScrap(void);
/* The scrap's state, valid until the next call. */
ScrapStuffPtr InfoScrap(void);
OSStatus PutScrap(SInt32 sourceBufferByteCount, ScrapFlavorType flavorType, const void *sourceBuffer);
/* destination (NULL: only the length) is set to the entry's size and
 * given its data; the entry's length, or noTypeErr. */
long GetScrap(Handle destination, ScrapFlavorType flavorType, SInt32 *offset);

/* Carbon's Scrap Manager: the scrap between two clears behind a
 * ScrapRef; flavours with flags, promises kept by a native procedure. */
typedef struct OpaqueScrapRef *ScrapRef;
typedef UInt32 ScrapFlavorFlags;
#define kScrapRefNone ((ScrapRef)NULL)
enum { kScrapFlavorMaskNone = 0, kScrapFlavorMaskSenderOnly = 1, kScrapFlavorMaskTranslated = 2 };
enum { kScrapFlavorSizeUnknown = -1 };
enum { kScrapFlavorTypePicture = 'PICT', kScrapFlavorTypeText = 'TEXT', kScrapFlavorTypeTextStyle = 'styl',
       kScrapFlavorTypeMovie = 'moov', kScrapFlavorTypeSound = 'snd ', kScrapFlavorTypeUnicode = 'utxt',
       kScrapFlavorTypeUnicodeStyle = 'ustl' };
enum { internalScrapErr = -4988, duplicateScrapFlavorErr = -4989, badScrapRefErr = -4990,
       processStateIncorrectErr = -4991, scrapPromiseNotKeptErr = -4992, noScrapPromiseKeeperErr = -4993,
       nilScrapFlavorDataErr = -4994, scrapFlavorFlagsMismatchErr = -4995, scrapFlavorSizeMismatchErr = -4996,
       illegalScrapFlavorFlagsErr = -4997, illegalScrapFlavorTypeErr = -4998, illegalScrapFlavorSizeErr = -4999,
       scrapFlavorNotFoundErr = -102 };
typedef struct ScrapFlavorInfo {
    ScrapFlavorType flavorType;
    ScrapFlavorFlags flavorFlags;
} ScrapFlavorInfo;
typedef OSStatus (*ScrapPromiseKeeperProcPtr)(ScrapRef scrap, ScrapFlavorType flavorType, void *userData);
typedef struct OpaqueScrapPromiseKeeperUPP *ScrapPromiseKeeperUPP;
ScrapPromiseKeeperUPP NewScrapPromiseKeeperUPP(ScrapPromiseKeeperProcPtr proc);
void DisposeScrapPromiseKeeperUPP(ScrapPromiseKeeperUPP upp);
/* The keeper called as the Scrap Manager calls it (userData as given). */
OSStatus InvokeScrapPromiseKeeperUPP(ScrapRef scrap, ScrapFlavorType flavorType, void *userData,
                                     ScrapPromiseKeeperUPP userUPP);
OSStatus GetCurrentScrap(ScrapRef *scrap);
OSStatus ClearCurrentScrap(void);
OSStatus GetScrapFlavorFlags(ScrapRef scrap, ScrapFlavorType flavorType, ScrapFlavorFlags *flavorFlags);
OSStatus GetScrapFlavorSize(ScrapRef scrap, ScrapFlavorType flavorType, Size *byteCount);
/* At most *byteCount bytes into destination; *byteCount becomes the
 * flavour's size. */
OSStatus GetScrapFlavorData(ScrapRef scrap, ScrapFlavorType flavorType, Size *byteCount, void *destination);
/* flavorData NULL: a promise of flavorSize bytes (or
 * kScrapFlavorSizeUnknown), kept when someone asks for it. */
OSStatus PutScrapFlavor(ScrapRef scrap, ScrapFlavorType flavorType, ScrapFlavorFlags flavorFlags, Size flavorSize,
                        const void *flavorData);
OSStatus SetScrapPromiseKeeper(ScrapRef scrap, ScrapPromiseKeeperUPP upp, const void *userData);
OSStatus GetScrapFlavorCount(ScrapRef scrap, UInt32 *infoCount);
OSStatus GetScrapFlavorInfoList(ScrapRef scrap, UInt32 *infoCount, ScrapFlavorInfo info[]);
OSStatus CallInScrapPromises(void);

/* ---- Resources ---- */

/* A copy of the resource's data, as a native handle (dispose of it with
 * DisposeHandle or ReleaseResource); NULL if there is none (ResError
 * then noErr, as System 7.1 left it, unless the file could not be read). */
Handle GetResource(ResType type, SInt16 id);
Handle Get1Resource(ResType type, SInt16 id);
void ReleaseResource(Handle h);
OSErr ResError(void);

#include "BlueBoxSDK_OT.h"
#include "BlueBoxSDK_Sound.h"

#ifdef __cplusplus
}
#endif

#endif
