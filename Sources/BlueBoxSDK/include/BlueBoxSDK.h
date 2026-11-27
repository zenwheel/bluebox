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
typedef unsigned char Boolean;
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
#endif

#include "BlueBoxSDK_gen.h"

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

#define HiWord(x) ((SInt16)(((UInt32)(x)) >> 16))
#define LoWord(x) ((SInt16)((UInt32)(x) & 0xFFFF))

/* ---- The runtime ---- */

/* The program's main, called on the machine's thread once it is running,
 * with the arguments the runtime did not take. */
typedef int (*BBMainProc)(int argc, char **argv);

/* Start a machine, run main on it, and end: returns main's result.  Takes
 * the runtime's own options out of argv (as `bluebox run` takes them):
 *   --headless             no window (the only mode for now)
 *   --keys S               scripted input, comma separated (wait:N, click:x/y,
 *                          drag:x1/y1/x2/y2, text:abc, cmd-x, menu:ID/item,
 *                          return, tab, a key's name, keydown:K, keyup:K,
 *                          snap:F.png ...: bluebox help run)
 *   --instructions N       the run's length in instructions (its clock)
 *   --screen WxH           the screen's size
 *   --speech-record FILE   speech logged to FILE ("-": stderr), not spoken
 *   --resources FILE       resources for the program (a file's resource fork:
 *                          AppleDouble, or a bare fork in the data)
 *   --name NAME            the program's name (by default argv[0]'s)
 *   --log L                Blue Box's log (traps, mem, rsrc ...)
 *   --file-answer P        answer the next open or save dialog (StandardGetFile,
 *                          StandardPutFile ...) with host path P, without a
 *                          panel (repeatable, taken in order)
 * An argument the runtime does not know is the program's. */
int BBRun(int argc, char **argv, BBMainProc main);

/* For a host that has booted a machine and launched a program itself
 * (Blue Box's tests): this thread owns it from now on, and the managers
 * are initialised as BBRun does; detached, no call may be made. */
void BBAttachToMachine(void);
void BBDetachFromMachine(void);

/* True once the run is over (the headless run's length is reached, or
 * ExitToShell called): the program's event loop should end. */
Boolean BBQuitRequested(void);

/* Ends the program here (main does not return). */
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
/* An update or activate event's window. */
WindowRef BBEventWindow(const EventRecord *event);

/* Mac OS 8.5's names for EnableItem, DisableItem and CheckItem. */
void EnableMenuItem(MenuRef menu, SInt16 item);
void DisableMenuItem(MenuRef menu, SInt16 item);
void CheckMenuItem(MenuRef menu, SInt16 item, Boolean checked);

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

/* ---- Resources ---- */

/* A copy of the resource's data, as a native handle (dispose of it with
 * DisposeHandle or ReleaseResource); NULL if there is none (ResError
 * then noErr, as System 7.1 left it, unless the file could not be read). */
Handle GetResource(ResType type, SInt16 id);
Handle Get1Resource(ResType type, SInt16 id);
void ReleaseResource(Handle h);
OSErr ResError(void);

#include "BlueBoxSDK_OT.h"

#ifdef __cplusplus
}
#endif

#endif
