# The native SDK (M11)

New programs written against the classic Toolbox as native 64-bit host
code: a C header and library, `BlueBoxSDK`, that put the Toolbox Blue Box
already implements for 68k and PowerPC programs in front of host code, in
host byte order and with 64-bit pointers.  This note is the design; the
first slices of it are built (see "What the slices have"), and native
programs run headless or in windows ("Windowed runs"), print, take Apple
events, launch other programs, play sound, use the scrap and supply their
own definition procedures; Swift programs have an overlay ("The Swift
overlay").

## The shape of it

```
 native app (C, Swift)            BlueBoxSDK                       Toolbox core
 ─────────────────────            ──────────                       ────────────
 NewWindow(NULL, &r, "\pDoc", …) → sdk_gen.c shim: Rect and Str255  → tb_NewWindow(0, ga, gs, …)
                                   copied to the guest stack,          (the same C function the
                                   WindowRef ← guest address           68k and PPC glue call)
 NewPtr(5 GB)                    → sdk_memory.c: host malloc
 NewModalFilterUPP(myFilter)     → a 68k stub in the system heap →  ModalDialog calls it like any
                                   a native that converts and         68k filter (guest_call)
                                   calls myFilter
```

The native glue is the third face of the same core (PLAN.md 2.2): 68k glue
reads a trap's arguments off the 68k stack, PowerPC glue off r3–r10, the
native glue off the host's own C call.  All three end in the same `tb_*`
function, so a native program gets every fix the emulated ones get.

## Entering the Toolbox: one thread owns the machine

The Toolbox is a single machine with one guest arena, one 68k CPU state
and a lot of state that assumes one caller at a time.  A native program
calls it **on the thread that owns the machine**, directly, as an
ordinary C call: no message passing, no locks.  That thread is the one
`BBRun` calls the program's main on.

- Headless (`--headless`): `BBRun` boots the machine on the calling
  thread, launches a stub application (below) and calls the program's
  main there.  Scripted input and screenshots are the same `--keys`
  steps `bluebox run --headless` takes, due at the machine's instruction
  count; a native program runs no instructions of its own, so its clock
  is the one a waiting 68k program has: each call for an event that finds
  none moves it on (`machine_idle_for`), as far as the next scripted step
  when the program sleeps in `WaitNextEvent`.  So a native program's loop
  meets the script the same way a 68k program's does.
- Windowed (without `--headless`, for a program linking
  `BlueBoxSDKWindowed`): the shell's host (rootless windows, AppKit) owns
  the process's main thread and runs the machine on its emulator thread,
  as it does for a classic program; for a native program that thread
  calls the program's main instead of `machine_run`.  The program never
  runs on AppKit's thread, and the Event Manager's waits for host input
  (`host_attached`) inside `WaitNextEvent` are what they are for a classic
  program.  "Windowed runs" below has the details.

Calls from any other thread are a programming error (as Toolbox calls
from an interrupt were); the runtime notes the owning thread so a debug
check can say so.

## Callbacks into native code

Event filters, control action procedures and definition procedures
are called by the Toolbox the way it calls a 68k program's: a
guest address it calls with Pascal arguments on the 68k stack
(`guest_call`, `mm_call`).  The native side is reached through 68k code
of our own:

- `NewModalFilterUPP(proc)` takes a slot in a table of host function
  pointers and returns the address of that slot's stub, 10 bytes in the
  system heap: `MOVE.W #slot,D0; JMP native`.  `native` is a Blue Box
  native (`native_register`), one for each kind of procedure, generated
  from the procedure type's definition (`funptr` in the defs): it pops
  the Pascal arguments, converts them (a `DialogPtr` to a `DialogRef`, an
  `EventRecord *` to a host copy), calls the host function, copies back
  what it may have changed, and leaves the result where Pascal's caller
  looks.
- A slot's stub is never freed or rewritten: `Dispose…UPP` frees the
  slot, and a later `New…UPP` reuses it with the same code, so no
  translation the JIT made of it goes stale.
- The callback runs nested inside the Toolbox call that made it, exactly
  as on a Mac; it may call the Toolbox itself.  Usually that is the
  machine's thread; a host panel's question (an open panel asking a
  Navigation object filter about each file) comes on AppKit's thread while
  the machine's waits in the call, and the native lends that thread the
  machine for the callback (`sdk_callback_enter`).
- Values the Toolbox keeps for the program and gives back unread (an
  Apple event handler's refcon, Navigation's `callBackUD`) are
  pointer-wide `SRefCon`s: the Toolbox keeps a 32-bit token
  (`sdk_refcon_in`), the native gets the pointer back
  (`sdk_refcon_out`).  `refcons` in the yaml names them.

A file filter (`NewFileFilterUPP`, for `StandardGetFile`) is one of
these too: its native gets a copy of the parameter block, with the file's
name in a string of its own.

The hand-written parts add kinds of their own (`sdk_callback_kind_add`:
the Sound Manager's callbacks, the scrap's promise keeper, the print
dialog's init procedure, the definition procedures), with the same slots
and stubs.  Every slot can carry a context of the program's
(`BBSetCallbackContext`), current while its procedure is called
(`BBCallbackContext`): the Swift overlay's closures are kept there.  A
Carbon call that keeps a UPP (`SetScrapPromiseKeeper`) is given a routine
descriptor of the stub (`svc_upp_for_68k`), as Mixed Mode wants.

A definition procedure (`RegisterWindowDefinition` and its Control, Menu
and List counterparts) becomes a definition resource of its ID in the
program's resource file, whose code is `JMP` to the procedure's stub: the
managers find it where they find any definition and call it as 68k code.
Its native gives the program host copies of the records a message points
at (`wGrow`'s rectangle, `kWindowMsgGetFeatures`' long,
`kWindowMsgGetRegion`'s record, `thumbCntl`'s constraint,
`kControlMsgCalcBestRect`'s sizes, `kControlMsgGetData`'s data through a
host buffer, the MDEF's rectangle and item, the LDEF's rectangle and
cell) and copies them back; `param` is pointer-wide in
`WindowDefProcPtr` and `ControlDefProcPtr` so it can carry them.

Two kinds of callback need no stub, as the Toolbox never calls them as
code:

- An asynchronous parameter block call (`PBReadAsync`) completes before it
  returns, and then calls the block's `ioCompletion`, a host function
  taking the block (as a completion routine whose call finished at once
  was called before the call returned on a Mac).
- An Open Transport notifier is a host function too.  The providers a
  native program opens are opened as a 68k program's are, so Open
  Transport calls their notifiers as 68k code; each is given one native of
  the SDK's (`native OTNotifyProc`) with, as its context, the index of an
  entry holding the program's function and its own context pointer.  An
  asynchronous call's guest records (a `TBind`, an `InetHostInfo`) are
  kept until its completion comes to the notifier, then copied back into
  the program's record, which is the cookie the notifier gets.  The
  notifier runs where Open Transport delivers events: in `WaitNextEvent`,
  `OTIdle`, or a blocking call's wait (`kOTSyncIdleEvent`).

The same stubs make the procedure pointers the Toolbox keeps (a
control's action, `SetControlAction`) work, and they are what Mixed Mode
will see when native code is called from emulated code later (the
"native code inside the environment" idea below).

## Passing Toolbox data

The rule: **what the Toolbox owns stays in the guest arena behind an
opaque reference; what the program owns is host memory, copied at the
call.**

- **Opaque references.**  `WindowRef`, `DialogRef`, `GrafPtr`, `MenuRef`,
  `ControlRef`, `TEHandle`, `RgnHandle`, `PicHandle` and `TBHandle` (any
  other handle the Toolbox made: a dialog item's, `TEGetText`'s) are
  pointers to incomplete structs whose value is the object's 32-bit guest
  address.  A program never dereferences them; it uses accessors
  (`GetPortBounds`, `GetRegionBounds`, `TEGetSelStart` …), generated from
  the record layouts in the defs.  As in classic code (not Carbon) a
  window, a dialog and a port are the same reference, so `SetPort(window)`
  works unchanged.
- **Value records** (`Rect`, `Point`, `RGBColor`, `EventRecord`,
  `Pattern`, `PenState`, `FontInfo`) are host structs in host byte order,
  generated from the defs' layouts.  A shim copies a record argument
  into guest memory (big-endian, the 68k layout), makes the call, and
  copies it back when the parameter is not `const`.  `Point` by value is
  packed as the 68k passes it.
- **Strings** are Pascal strings in host memory (`ConstStr255Param`,
  `Str255`), copied in and, for a `Str255` result, back out.
- **Bulk data** (`TEInsert`'s text, `DrawText`'s) is passed by host
  pointer and copied for the call; the defs say which argument holds the
  length.  Data the Toolbox keeps (a resource, a `TEHandle`'s text) is
  read out with copying accessors (`TBHandleCopy`, `GetResource` below).
- **Out parameters** to scalars and references (`short *itemHit`,
  `WindowRef *`) are copied the same way.
- **Arrays of scalars** (`StandardGetFile`'s types) are host arrays,
  each element written in the guest's byte order; the defs name the count.
- **The File Manager's parameter blocks** (`ParamBlockRec`,
  `HParamBlockRec`, `CInfoPBRec`, `CMovePBRec`, `WDPBRec`, `FCBPBRec`) are
  host records with host pointers, laid out with two-byte alignment as
  Apple's headers laid them out on every processor, so the members of a
  union line up as they did on a Mac (`pb.dirInfo.ioDrDirID` is
  `pb.hFileInfo.ioDirID`) and classic code that mixes them works.  Each
  call converts the member it uses (a `CInfoPBRec` the one its folder flag
  says); the name is copied in and back; `ioMisc` is an integer, a name or
  an `FSSpec`'s address as the call says; `ioBuffer` goes through a guest
  buffer 64 KB at a time, so a read or write may be any size a long holds
  (the File Manager's high-level calls take longs, as classic code has
  them).
- **Open Transport's records** (`TNetbuf`, `TBind`, `TCall`, `TDiscon`,
  `TUnitData`, `TEndpointInfo`, `InetAddress`, `InetHostInfo`) are host
  records; a `TNetbuf`'s buffer is copied for the call.  An address in one
  is converted field by field when it is an `InetAddress` or a
  `DNSAddress` (what Blue Box's TCP/IP takes); options and user data are
  bytes, as they come.  `OTSnd` and `OTRcv` go through a guest buffer
  64 KB at a time; `OTSnd` gathers an `OTData` chain; the no-copy receive
  (`OTBuffer`) is not offered.
- **Kept native handles.**  A `THPrint` is the program's own handle
  (`NewHandleClear(sizeof(TPrint))`, host order).  Each Printing Manager
  call gets a guest copy made from it and copied back after the call
  (`native_handles` with `inout` in the yaml); `PrOpenDoc` keeps its copy
  as the document's record until `PrCloseDoc` (the driver reads the
  record then), and calls in between with the same handle get that copy,
  brought up to date first.  A record's pointer fields the guest never
  needs (a job's idle procedure and spool file name) are the program's,
  left out of the copy (`opaque_fields`).
- **Hand-written records.**  Records whose host form the generator cannot
  make (a union of structs, a pointer to an `EventRecord` inside) are
  declared in the yaml (`hand_records`: `NavCBRec`,
  `NavFileOrFolderInfo`) so arguments of their types marshal; their
  structs are `BlueBoxSDK.h`'s and their converters `sdk_nav.c`'s, on the
  guest layouts the generator writes (`sdk_layouts_gen.h`).
- **Widened values.**  Values the Toolbox stores for the program but
  never reads (a window's `refCon`) are 64 bits wide in the SDK: the low
  32 bits go to the record, the whole value to a host table keyed by the
  object, so a program can keep a pointer there as it always has.

Where the copies live: the shims push them on the guest's own 68k stack
(below `A7`, popped on return), so nested calls, callbacks and calls
made from callbacks need no bookkeeping; anything larger than 4 KB is a
guest `NewPtr` freed at the end of the call.  Nothing native is ever
handed to the Toolbox by address, so no pinning or shadow buffers are
needed and the host pointers can be anywhere in 64-bit space.

## Memory

- `NewPtr`, `NewHandle` and the rest of the Memory Manager's program
  calls are host `malloc`: a `Ptr` is a host pointer, a `Handle` a host
  pointer to a host master pointer (each master pointer is its own small
  record, so a handle never moves while its data does).  `Size` is 64
  bits, so a program can allocate more than 4 GB.  Locking and purging
  keep their meaning where they have one: a locked handle's data never
  moves (`SetHandleSize` fails with `memLockedErr` rather than move it),
  purgeable handles are never purged.  `MemError` answers for these
  calls.
- The Toolbox's own allocations (windows, regions, TextEdit records, its
  scratch) stay in the guest heaps, sized and grown as for any program.
- A native handle is never handed to a Toolbox call that keeps it.  The
  calls that take a program's handle and keep it (`TESetStyleHandle`,
  `PrintDefault`'s `THPrint`, a dialog's item list) need a guest copy
  kept in step; that is one of the next steps (see the end).

## Resources

The stub application's resource fork is the program's: resources the
program declares before it starts (`BBAddResource`) and the resource
fork of a file it names (`--resources FILE`) are put in it, so
`GetNewWindow`, `GetMenu`, `Alert`, `GetNewDialog` and the rest find
them as they would in a classic application.  `GetResource` and
`Get1Resource` return a native handle holding a copy of the data (as if
detached); `ReleaseResource` is `DisposeHandle` for those.

## How it is generated

`Generators/gen.py` reads `Generators/defs/sdk.yaml` after the
Multiversal and Blue Box definitions, and `Generators/sdk.py` writes:

- `Sources/BlueBoxSDK/include/BlueBoxSDK_gen.h`: the value records, the
  opaque references, the procedure pointer types with their
  `New…UPP`/`Dispose…UPP`, and the prototypes;
- `Sources/BlueBoxSDK/sdk_gen.c`: a shim for each function, the record
  converters, the callback natives and the accessors.

`sdk.yaml` names what is exposed (the defs already say every argument's
type and every record's layout); for each argument the generator picks
the marshalling from its type: a reference, a value record (const or
not), a Pascal string, a pointer to a scalar or reference, a callback, or
a buffer whose length argument the yaml names.  A function it cannot
marshal is an error, not a silent omission.  The shims call the `tb_*`
prototypes from `tb_protos_gen.h`, so a definition that disagrees with
the implementation fails to compile.

The generator also makes the parameter block calls (`pb_calls` in the
yaml: each as `<Name>Sync`, `<Name>Async` and the classic `<Name>(pb,
async)`) and the parameter block records and their unions (`pb_records`,
`pb_unions`).

Hand-written (`sdk_runtime.c`, `sdk_memory.c`, `sdk_toolbox.c`,
`sdk_files.c`, `sdk_ot.c`, `sdk_ae.c`, `sdk_print.c`, `sdk_nav.c`,
`sdk_process.c`, `sdk_sound.c`, `sdk_scrap.c`, `sdk_defs.c`): the runtime (boot, the stub application, the
script, `--file-answer`), the Memory Manager, resources, the widened
`refCon`s, string helpers, the File Manager's high-level calls (`FSOpen`,
`FSRead`, `HCreate` ..., written on the parameter block calls as the glue
68k programs linked was), Open Transport (its calls are functions on a
PowerPC register frame, `cfm_export_fn`, which `sdk_ot.c` calls with the
guest copies), and the few calls whose classic form has no native meaning (`InitGraf` and the other
`Init` calls are made by `BBRun`; the programs' calls are kept for source
compatibility and do nothing).

## Library and launch

- `Sources/BlueBoxSDK` is a C library target (`BlueBoxSDK` product, a
  static library that links the Toolbox core) with its public headers in
  `include/`: `BlueBoxSDK.h` (types, constants, runtime, memory) and the
  generated `BlueBoxSDK_gen.h`.  Swift imports it as a module.
- A native program is an ordinary executable with its own `main`, which
  hands its real main to `BBRun(argc, argv, appMain)`.  `BBRun` takes
  the runtime's options (as `bluebox run`'s): `--headless`, `--keys S`,
  `--screen WxH`, `--instructions N`, `--speech-record FILE`,
  `--resources FILE`, `--name NAME`, `--file-answer PATH` (the next open
  or save dialog's answer, without a panel), and passes the rest to
  `appMain`.
  It boots the machine with no guest program: a stub application (a
  `SIZE` and a `CODE` that is never run, plus the program's resources)
  is written to a temporary folder and launched, so the A5 world, the
  heap, the resource chain and the Process Manager are set up as for any
  program.  The Toolbox managers are initialised; then `appMain` runs.
  `ExitToShell`, or `appMain` returning, ends it; `BBQuitRequested()`
  says when the run is over (the instruction limit of a headless run).
  Each Toolbox call a native program makes moves the machine's clock on
  by a 68k call's time (20 µs), so its own polling loops (`StillDown`,
  `GetMouse`) see scripted input arrive and the run end.
- Native apps use the same install path as classic ones later (an `.app`
  bundle with the executable, a `.desktop` file on Linux).

## What the slices have

- QuickDraw basics (ports, rects, regions, lines and shapes, text,
  colours, patterns), the Window, Menu, Event, Dialog (alerts, simple
  dialogs, `ModalDialog` with a filter) and Control Managers
  (`TrackControl` with an action procedure), TextEdit, the Speech
  Manager's `SpeakString`, the Memory Manager on host memory, the app's
  own resources.
- Samples, built by SwiftPM: `SDKTextEdit` (C: a text editor with a
  menu bar, typing and clicking, Cut, Copy, Paste and Speak Selection)
  and `SDKSketch` (Swift: drawing with the mouse in colours).
  `scripts/sdk-samples.sh` runs both headless with a script and saves
  screenshots.
- Tests (`NativeSDKTests`, with the checks in C in
  `Tests/SDKTestSupport`, since the test target's Swift also sees Carbon's
  classic names): the shims' marshalling, callbacks, native memory beyond
  4 GB, resources, speech, and `BBRun` with a script.

The second slice (2026-11-27):

- The File Manager: the `FSSpec` calls (`FSMakeFSSpec`, `FSpCreate`,
  `FSpOpenDF`, `FSpOpenRF`, `FSpDelete`, `FSpRename`, `FSpGetFInfo`,
  `FSpSetFInfo`, `FSpDirCreate`, `FSpCatMove`, `FSpExchangeFiles`,
  `FSpOpenResFile`, `FSpCreateResFile`), `FindFolder`, the resource file
  calls (`CloseResFile`, `UseResFile`, `CurResFile`, `UpdateResFile`), the
  high-level calls (`FSOpen`, `OpenDF`, `OpenRF`, `HOpen`, `HOpenDF`,
  `HOpenRF`, `FSRead`, `FSWrite`, `FSClose`, `GetEOF`, `SetEOF`,
  `GetFPos`, `SetFPos`, `Allocate`, `AllocContig`, `GetVRefNum`, `Create`,
  `HCreate`, `FSDelete`, `HDelete`, `Rename`, `HRename`, `GetFInfo`,
  `SetFInfo`, `HGetFInfo`, `HSetFInfo`, `DirCreate`, `CatMove`, `GetVol`,
  `SetVol`, `HGetVol`, `HSetVol`, `FlushVol`, `GetVInfo`) and 42 parameter
  block calls in their three forms (`PBGetCatInfo`, `PBSetCatInfo`,
  `PBHGetFInfo`, `PBHOpenDF`, `PBRead`, `PBWrite`, `PBGetFCBInfo`,
  `PBMakeFSSpec`, `PBHGetVInfo`, `PBCatMove`, `PBOpenWD` ...).
- Standard File: `StandardPutFile`, `StandardGetFile` (with a native file
  filter and a host array of types), `SFPutFile`, `SFGetFile`; headless,
  `--file-answer` answers them.
- Open Transport's client calls: `InitOpenTransport`, configurations,
  `OTOpenEndpoint` and `OTAsyncOpenEndpoint`, `OTOpenInternetServices`
  and its asynchronous form, the modes, notifiers, `OTBind`, `OTUnbind`,
  `OTConnect`, `OTRcvConnect`, `OTListen`, `OTAccept`, `OTSnd`, `OTRcv`,
  `OTSndUData`, `OTRcvUData`, `OTLook`, `OTCountDataBytes`,
  `OTGetEndpointInfo`, `OTGetEndpointState`, `OTGetProtAddress`, the
  orderly and abortive disconnects, `OTCancelSynchronousCalls`, `OTIdle`;
  TCP/IP's `OTInetStringToAddress`, `OTInetAddressToName`,
  `OTInetSysInfo`, `OTInetMailExchange`, `OTInetHostToString`,
  `OTInetStringToHost`, `OTInitInetAddress`, `OTInitDNSAddress`; and the
  utilities on host memory and the host's clock.  Bind, accept and the
  name look-ups have asynchronous forms whose records come back with the
  completion.
- `SDKFetch` (C, chosen as the API is C's own: records with pointers in
  them, buffers, notifiers as functions; in Swift it would be mostly
  unsafe-pointer handling): an HTTP downloader in Fetch's manner.  A URL
  field (TextEdit), a Get button, a progress bar drawn in QuickDraw and a
  status line; the host looked up and the connection made with Open
  Transport's synchronous blocking calls (the notifier hears
  `kOTSyncIdleEvent` while they wait), the reply read without blocking on
  null events; Content-Length, chunked and to-the-end bodies; redirects
  within http; https refused with a message; the body saved through
  `StandardPutFile`, `FSpCreate`, `FSpOpenDF`, `FSWrite` and `SetEOF`.
  `scripts/sdk-samples.sh` runs it against a web server it starts on
  127.0.0.1 (`scripts/sdk-fetch-server.py`, Python's http.server with a
  redirect and a chunked path) and compares what it saved with what was
  served.
- Tests: the File Manager and Standard File (`fileManagerAndStandardFile`)
  and Open Transport against a server thread of the test's own
  (`openTransport`: names, bind, connect, send and receive to the orderly
  release, a notifier's events, a UDP datagram, asynchronous calls
  completing with the program's records).

The third slice (2026-11-27), besides windowed runs:

- The Apple Event Manager's descriptors, lists, records and events
  (`AECreateDesc`, `AEDisposeDesc`, `AEDuplicateDesc`, `AECoercePtr`,
  `AECoerceDesc`, `AECreateList`, `AECountItems`, `AEPutPtr`, `AEPutDesc`,
  `AEGetNthPtr`, `AEGetNthDesc`, `AESizeOfNthItem`, `AEDeleteItem`, the
  `Param` and `Attribute` calls, `AECreateAppleEvent`, and Carbon's
  `AEInitializeDesc`, `AEGetDescDataSize`, `AEGetDescData`,
  `AEReplaceDescData`).  An `AEDesc` is a host record whose `dataHandle`
  is the Toolbox's handle (a `TBHandle`); the data stays as a Mac keeps it,
  big-endian, so the Toolbox's descriptors and the program's are one, and
  the calls taking or giving data by pointer (`sdk_ae.c`) convert the
  types with numbers in them (the integers, floats, four-character codes,
  a process serial number, a `Point`, a `Rect`, an `FSSpec`, whose host
  record is larger and whose size is the host's).  Text and other bytes
  go as they are.  Sending events (`AESend`) and handlers are not in yet.
- Navigation Services on the host's panels: `NavGetFile`, `NavChooseFile`,
  `NavChooseFolder`, `NavChooseVolume`, `NavChooseObject`, `NavNewFolder`,
  `NavPutFile`, `NavDisposeReply`, `NavCompleteSave`, `NavTranslateFile`,
  `NavAskSaveChanges`, `NavCustomAskSaveChanges`, `NavAskDiscardChanges`,
  `NavGetDefaultDialogOptions` and the rest.  `NavDialogOptions` and
  `NavReplyRecord` are host records; the reply's selection is an
  `AEDescList` of `FSSpec`s; a type list is a native handle holding a
  `NavTypeList` in host order (`native_handles` in the yaml: a guest copy
  for the call).  The event, preview and object filter procedures are not
  taken yet (NULL); headless, `--file-answer` answers the panels as it
  does Standard File's.
- Generator: record fields holding a Toolbox reference, a native handle
  converted for a call, byte counts spelt `Size` (`sizes` in the yaml).
- Tests: `appleEventDescriptors` and `navigationServices` in
  `NativeSDKTests`.

The fourth slice (2026-11-27): native programs are whole applications.

- The Printing Manager: `PrOpen`, `PrClose`, `PrintDefault`,
  `PrValidate`, `PrStlDialog`, `PrJobDialog`, `PrJobMerge`, `PrOpenDoc`,
  `PrOpenPage`, `PrClosePage`, `PrCloseDoc`, `PrPicFile`, `PrError`,
  `PrSetError`, `PrGeneral` (its resolution, draft and orientation
  blocks), `PrCtlCall` and the driver calls; `TPrint` and its parts are
  host records.  The pages go where Blue Box's printing goes (the
  Chooser's printer, the host's panel, PDF files); headless,
  `--print-to FILE` writes PDF through the host's renderer (the shell's
  `ClassicPrint`, registered by `BlueBoxSDKWindowed`:
  `BBSetPrintToFileHost`) or PostScript for a `.ps` name.  The Carbon
  Printing Manager's session calls (`PMCreateSession`,
  `PMSessionDefaultPageFormat`, the dialogs, `PMSessionBeginDocument` to
  `PMSessionEndDocument`, `PMSessionGetGraphicsContext` with NULL for
  QuickDraw, the page and paper rectangles, resolution, scale,
  orientation, copies and page range, `PMSessionMakeOldPrintRecord`,
  `PMSessionConvertOldPrintRecord`) are `carbon_print.c`'s, called as
  Open Transport's are (`sdk_print.c`).  The classic dialogs' hooks
  (`PrJobInit`, `PrStlInit`, `PrDlgMain`) are not offered.
- Apple events: `AEInstallEventHandler`, `AERemoveEventHandler`,
  `AEGetEventHandler`, `AEProcessAppleEvent`, `AESend` (with
  `AEIdleUPP` and `AEFilterUPP` procedures), `AEGetTheCurrentEvent`,
  `AESetTheCurrentEvent`, `AESuspendTheCurrentEvent`,
  `AEResumeTheCurrentEvent`, the interaction level and `AEResetTimer`;
  handlers are native callbacks.  `BBRun` sends the first events as the
  Finder does (Open Documents for `--open FILE`, Print Documents for
  `--print FILE`, else Open Application) and listens for other runs'
  events (`bluebox send`, a classic program's `AESend`, by the signature
  `--signature CODE` gives the stub); `--realtime` puts a headless run on
  the wall's clock for that.  `AESend` reaches the program itself (a reply
  waited for is the handler's, at once), other runs by signature or
  process, and the host's Finder stand-in, as a classic program's does.
  Windowed, macOS's Apple events reach the program as a classic
  program's do (the shell's `HostAppleEvents`: open and print from the
  Finder, Quit from the Dock, every other event as it is), and `bluebox
  install --native PROGRAM` makes a bundle whose events (AppleScript,
  `osascript`) and dropped documents go to the program, with a scripting
  dictionary from the `aete` in its `--resources` file.
- Navigation Services' procedures: `NavEventUPP`, `NavPreviewUPP` and
  `NavObjectFilterUPP` are native callbacks.  The panels are the host's,
  so the event procedure hears what can be told of them (`kNavCBStart`,
  `kNavCBAccept` or `kNavCBCancel` with the user's action in the
  `NavCBRec`, `kNavCBTerminate`), the object filter decides which files
  an open panel offers (with each file's `NavFileOrFolderInfo`, from the
  host), and a preview procedure is never called.  (This is
  `navigation.c`'s, so 68k and PowerPC programs' procedures are called
  the same way.)
- The Process Manager's `LaunchApplication`, `GetCurrentProcess`,
  `GetNextProcess`, `SameProcess`, `SetFrontProcess`, `WakeUpProcess`.
  A classic program is started with Blue Box's executable (`$BLUEBOX`,
  the `bluebox` beside the program, or the PATH's: `bluebox run APP
  DOC...`), a native program as itself (`PROG --open DOC...`), headless
  and windowed (the shell's launcher knows a native run's executable is
  not Blue Box); without `launchContinue` the caller quits, as on a Mac.
  `BBLaunchCommand` and `BBIsNativeProgram` say what it would run.
- MacsBug: the programmer's switch (the debugger window's, `debug` in a
  `--keys` script, `machine_debug_break`) stops a native program at the
  start of its next outermost Toolbox call, the one safe point it has
  (`machine_debug_native_point`: "User break in native code, at
  TickCount"); the registers shown are the 68k processor's, which native
  code does not use, so only the commands about the machine (memory,
  heaps, traps, `g`) mean anything there.  `Debugger` and `DebugStr` are
  the 68k traps' (`--debugger MODE`).
- Samples: `SDKTextEdit` opens text files (Navigation, with an event
  procedure and an object filter), has Page Setup and Print, and handles
  Open Application, Open and Print Documents (printing and quitting, as
  when the Finder prints) and Quit; `SDKSketch` prints its drawing with the
  Carbon session calls.  `scripts/sdk-samples.sh` prints with both to PDF.
- Generator: refcons, callback pointers (`AEGetEventHandler`'s), handles
  copied both ways, hand-written records, opaque fields, typedefs after a
  record, argument types that say more than the definitions
  (`arg_types`), converters exported to the hand-written files.
- Tests: `printingManager`, `navigationProcedures`,
  `debuggerBreakStopsNativeCode`, `applicationEventsAndPrinting` (a whole
  program by `BBRun`: Open and Print Documents to its handlers, a PDF
  printed, `AESend` to itself with the reply and a queued Quit, to an
  absent run, `LaunchApplication`'s path and command).

The fifth slice (2026-11-28): the rest of the planned surface.

- Open Transport's options: `OTOptionManagement` (asynchronous, its reply
  back with `T_OPTMGMTCOMPLETE`), `OTNextOption` and `OTFindOption` on the
  program's own buffer, `OTCreateOptions` and `OTCreateOptionString`.
  Options are host order on the program's side: each option's header and,
  for a value made of longs (as `ot_options.c`'s table says:
  `ot_option_value_is_longs`), each long; a value of bytes (`IP_TTL`) as it
  is.  A `TCall`'s and a `TUnitData`'s options are converted the same way.
- The Sound Manager (`sdk_sound.c`, `BlueBoxSDK_Sound.h`): channels,
  `SndDoCommand`, `SndDoImmediate`, `SndControl`, `SndPlay`,
  `SndPlayDoubleBuffer`, the file-play calls, `GetSoundHeaderOffset`,
  `SetupSndHeader`, the status calls, `SndGetInfo`/`SndSetInfo` and the
  output device's settings, the beep's state and volume.  A command's
  `param2` is pointer-wide; its pointers are host ones (a getter's result,
  a wave table, a sound header).  A sound header is either inside a
  `'snd '` resource's data (found through the native handle that holds it,
  `sdk_handle_holding`: the Mac's bytes) or one of the program's host
  records (`SoundHeader`, `ExtSoundHeader`, `CmpSoundHeader`; a record's
  16-bit samples in host order, a compressed header's as its format says).
  The samples are copied when the command is given; a queued buffer's copy
  is freed by a `callBackCmd` of the SDK's that follows it (the channel's
  `callBack` is always the SDK's, which passes the program's own
  `callBackCmd`s on).  Double buffers are host records mirrored in guest
  buffers that the native `doubleBack` refills from the program's.
  Channels' `userInfo` is pointer-wide.
- The Scrap Manager (`sdk_scrap.c`): `PutScrap`, `GetScrap` into a native
  handle, `InfoScrap`, `LoadScrap`, `UnloadScrap`, `ZeroScrap`, and Carbon's
  `ScrapRef` calls on `carbon_scrap.c` with a native promise keeper.
- The classic print dialogs' hooks: `PrJobInit`, `PrStlInit`, `PrDlgMain`
  with a native `PDlgInitUPP` (given the program's `THPrint`; the dialog's
  guest record is kept from the init to `PrDlgMain`'s end), the `TPrDlg`'s
  fields through accessors, `InvokePItemUPP`, `AppendDITL`, `CountDITL`,
  `ShortenDITL`.
- Definition procedures (`sdk_defs.c`, above), `SetMenuDefinition`,
  `CreateCustomList`; the List Manager (generated, `LGetCell` by hand, the
  `ListRec`'s accessors); a dialog's user item (`SetDialogItem` with a
  `UserItemUPP`); a window's own regions and a menu's size as accessors;
  `TestControl`, `GetBestControlRect`.
- The Swift overlay (below).
- The exit sample: `SDKSketch` keeps every stroke in a history in one
  handle of 5 GB (`--history-gb N`), its points from the bottom and each
  stroke's entry from the top down, so the last stroke's entry is past
  4 GB; Undo takes strokes back off it.  It also speaks a description of
  the drawing (Speak Drawing) and plays a note for each stroke, its
  callback a Swift closure.  A machine that cannot give 5 GB (`NewHandle`
  fails) gets a message and a 64 MB history; `scripts/sdk-samples.sh`
  counts that as a skip.
- Tests: `openTransportOptions`, `soundManager`, `scrapManager`,
  `printDialogHooks`, `definitionProcedures`, and `NativeSDKSwift`'s
  `valuesAndErrors` and `closuresAsProcedures`.

## The sixth slice: the small leftovers

- `PBHGetVolParms` (`buffer: volparms` in `sdk.yaml`'s `pb_calls`): the
  Toolbox's 20 bytes made into the program's `GetVolParmsInfoBuffer` (host
  record, two-byte packed like the Mac's, `vMLocalHand` a pointer, always
  NULL), as much as `ioReqCount` holds; the `bHas...` attribute bits are
  named.  Test `volumeParameters`.
- `SndAddModifier` with a native modifier (`NewSndModifierUPP`,
  `SndModifierProcPtr`: `Boolean (chan, SndCommand *cmd, ModifierStub *mod)`).
  The modifier gets `initCmd` with the init value, every command on its way
  to the synthesizer (it may change it, drop it with `nullCmd`, or answer
  true to be called with `requestNextCmd` and send another) and `freeCmd`
  with the channel.  `mod` is a host record per stub (made when the stub
  first runs, freed with the channel) for the modifier's `userInfo` and
  counters; its `nextStub` and `code` are the chain's.  A command's `param2`
  that points at something (a sound header, a wave table, a getter's
  result) is the Toolbox's guest address: pass it on, do not follow it.
  The SDK's own bookkeeping `callBackCmd`s never reach it.  With no
  modifier, `id` is a synthesizer's number, as Sound Manager 3 takes it.
  Test `soundModifiers`; the Swift overlay has `makeSndModifierUPP`.
- Open Transport's no-copy receive: `OTRcv` with `nbytes` of
  `kOTNetbufDataIsOTBufferStar` and `buf` the address of an `OTBuffer *`,
  and `OTRcvUData` with that as `udata.maxlen` and `udata.buf` likewise.
  The Toolbox's chain is copied into host `OTBuffer` records (one block
  each, the bytes after the record) and the guest's given back at once;
  `OTReleaseBuffer` frees the program's chain (records the program made
  itself are left alone), `OTBufferDataSize`, `OTInitBufferInfo` and
  `OTReadBuffer` (copy on from where an `OTBufferInfo` has got to; true
  when the chain is all read) work on it.  `T_NOCOPY` is not a name in
  Apple's headers: the constant is `kOTNetbufDataIsOTBufferStar`.  Test
  `openTransportNoCopy`.
- `CreateNewWindow`, `CreateCustomWindow` and `CreateCustomControl`
  (`sdk_defs.c`).  The Toolbox's calls take a UPP that is a routine
  descriptor; the SDK wraps the native procedure's stub in a 68k one
  (`uppControlDefProcInfo`, which the window definition shares) for the
  call and the manager copies it, so no definition resource is made.  The
  window class and attribute constants are in the header.  A control's
  `initData` is a `Collection`: the Collection Manager (`sdk_collect.c`:
  `NewCollection`, `DisposeCollection`, `CloneCollection`,
  `CountCollectionItems`, `AddCollectionItem`, `GetCollectionItem`,
  `GetCollectionItemInfo`, `RemoveCollectionItem`, the indexed calls) is
  the Toolbox's behind a reference, an item's data the program's bytes
  copied, so the numbers the control's standard tags
  (`kControlCollectionTagValue` ...) hold are big-endian as the Toolbox
  reads them.  `CloneCollection` is the Toolbox's, which shares the
  collection and counts owners.  Test `customWindowsAndControls`.
- `CustomGetFile` and `CustomPutFile` (`sdk_stdfile.c`) with native
  `FileFilterYDUPP`, `DlgHookYDUPP`, `ModalFilterYDUPP` and `ActivateYDUPP`
  (the `...YDProcPtr` types: the classic arguments and `yourDataPtr` last).
  `yourDataPtr` is pointer-wide: a token (`sdk_refcon_in`) in the Toolbox,
  the program's own pointer in every procedure.  The hook's items are
  `sfHookFirstCall`, `sfHookNullEvent`, the clicked items, `sfHookLastCall`;
  the filter gets a host `CInfoPBRec` with `ioNamePtr` set.  `activeList`
  and `activateProc` are accepted and, as in the Toolbox's Standard File
  (which has no focus order to keep), not used.  A UPP not made by the SDK
  gives a zeroed reply.  Tests `customStandardFile` (headless: the test's
  panel handler calls the filter, idle and item hooks as the host does) and
  the Swift overlay's closures for all four.

## The seventh slice: definition procedures in the samples, the overlay's idioms

(2026-11-30.)  The three items the fourth slice left and the fifth put in
(definition procedures, the overlay, more than 4 GB) are now used by the
samples as a program would use them, with what that showed was missing:

- A control's refCon is pointer-wide: `SetControlReference` and
  `GetControlReference` (and the classic `SetCRefCon`, `GetCRefCon`) keep the
  whole value in the table a window's refCon uses (`sdk_toolbox.c`), the
  record its low half, so a CDEF can find a host object of its own from the
  control.  NewControl's own `refCon` argument stays the record's 32 bits.
- Generated: `Draw1Control`, `UpdateControls`, `GetControlVariant`,
  `SetControlTitle`, `GetControlTitle`, `GetItemCmd`, `SetItemCmd`,
  `CalcMenuSize` (an MDEF's menu measured again), `IsMenuItemEnabled`.
- Menus are drawn in the Window Manager's colour port when the machine has
  Color QuickDraw (`menu.c`'s `with_wmgr_port`, as the Color Menu Manager
  does), with its colours black on white for each menu: before, an MDEF's
  `RGBForeColor` met the old port's eight colours (orange came out red).
  This is the Toolbox's, so classic programs' colour MDEFs gain it too.
- `SDKSketch`'s palette swatches are controls of its own CDEF (300, written
  in Swift with `ControlDefinition`: the colour, a ring round the chosen
  one, a grey outline while pressed; `FindControl` and `TrackControl` find
  and track them; each control's refCon is a retained Swift object, let go
  at `dispCntl`), and its Colour menu is drawn by its own MDEF (a chip and
  the name per item, the mark, the item under the mouse white on black).
  `scripts/sdk-samples.sh` chooses Purple from the palette and Orange from
  the menu with the mouse (the MDEF's `mDrawMsg` and `mChooseMsg`).
- `SDKTextEdit` has Undo and Redo through every state its text has had,
  kept in one handle of 5 GB (`--history-gb N`): the texts from the bottom,
  each state's entry from the top down, so the entries are past 4 GB; a
  run of typing is one state grown in place, a change after an Undo drops
  the states after it.  So both exit samples, the editor and the drawing
  program, allocate more than 4 GB and use it past 4 GB.
  `scripts/sdk-samples.sh` types, cuts, types, undoes twice and redoes, and
  checks the text and the entry's offset (a 5 GB refusal is a skip).
- The overlay's definitions by message and idioms (below).
- Tests: `definitionProcedures` (now also the refCon past 4 GB,
  `Draw1Control`, a variant, a title, `CalcMenuSize` reaching the MDEF,
  item command keys and `IsMenuItemEnabled`) and `NativeSDKSwift`'s
  `definitionsAndIdioms`.

Left: nothing from M11's list.  The Toolbox's `collectionItemNotFoundErr` and
`collectionIndexRangeErr` are -5752 and -5753; Apple's headers have -5751
and -5752, which would be worth checking against Inside Macintosh.

## The eighth slice: the four families against their headers

The four families M11's later status paragraphs named (option management,
sound, the Scrap Manager, the print dialogs' hooks) checked call by call
against Universal Interfaces 3.4 (`OpenTransport.h`, `Sound.h`, `Scrap.h`,
`Printing.h`), and what was missing added (2026-11-30):

- Open Transport: `OTAlloc`, `OTAllocInContext` and `OTFree` make host
  records (`TBind`, `TOptMgmt`, `TCall`, `TDiscon`, `TUnitData`, `TUDErr`,
  `TEndpointInfo` and the transaction records `TRequest`, `TReply`,
  `TUnitRequest`, `TUnitReply`, now in the header) with host buffers for
  the fields asked for (`T_ADDR`, `T_OPT`, `T_UDATA`, `T_ALL`), sized from
  the endpoint's `TEndpointInfo` as `opentransport.c` sizes a classic
  program's (an address 16 bytes, options and data 1 KB when there is no
  endpoint to ask; data 4 KB for a stream; 64 KB at most), `maxlen` set.
  `OTRcvUDErr` with a host `TUDErr` (Blue Box's UDP has no datagram errors
  to give: `kOTNoUDErrErr`), `OTSubtractTimeStamps` and
  `OTTimeStampInMicroseconds`.  Test `openTransportAlloc`.
- The Sound Manager (`sdk_sndconv.c`, `sdk_sndin.c`):
  - `InvokeSndCallBackUPP`, `InvokeSndDoubleBackUPP`,
    `InvokeFilePlayCompletionUPP` (the program's procedure, called
    directly).
  - `UnsignedFixedMulDiv`, `GetCompressionInfo` (a host
    `CompressionInfo`), `GetCompressionName`, `MACEVersion`, and MACE's
    `Comp3to1`, `Exp1to3`, `Comp6to1`, `Exp1to6` on host buffers with host
    `StateBlock`s (the other channels' bytes in the output kept).
  - `ParseSndHeader` (the `SoundComponentData`'s `buffer` pointing into the
    program's handle), `ParseAIFFHeader`, `SetupAIFFHeader`.
  - The Sound Converter: `SoundConverterOpen` to `SoundConverterClose`,
    `GetInfo`, `SetInfo` (the roll-off as the pointer; a `'wave'` atom's
    bytes), `GetBufferSizes`, `ConvertBuffer`, `EndConversion`, and
    `SoundConverterFillBuffer` with a native
    `SoundConverterFillBufferDataUPP`, whose host `SoundComponentData` and
    samples are copied for the converter each time it is called.  The
    converter is `sndconvert.c`'s: its PowerPC exports now call plain
    functions (`sndconv_open` ...) that the SDK calls too.  Samples are the
    format's bytes (`'twos'` big-endian, `'sowt'` little-endian).
  - `SoundManagerGetInfo` and `SoundManagerSetInfo` (no settings of the
    Sound Manager's own: `siUnknownInfoType`, as the Toolbox's).
  - `SetSoundPreference` and `GetSoundPreference`, new in the Toolbox too
    (`os9svc_sound.c`, for 68k and PowerPC programs as well): a sound
    component's settings kept as a resource of its type, named, in "Sound
    Preferences" in the Preferences folder.
  - The Sound Input Manager: `SPBVersion`, `SPBGetIndexedDevice` (the icon
    a native handle), `SPBOpenDevice`, `SPBCloseDevice`,
    `SPBSignInDevice`, `SPBSignOutDevice`, `SPBRecord` and
    `SPBRecordToFile` (synchronous and asynchronous), pause, resume, stop,
    `SPBGetRecordingStatus`, `SPBGetDeviceInfo` and `SPBSetDeviceInfo` by
    selector (lists as `SoundInfoList`s with native handles, as
    `SndGetInfo`'s), the millisecond and byte conversions, `SndRecord`
    (into a new native handle or the program's) and `SndRecordToFile`.
    The SPB is a host record (`bufferPtr` and `userLong` pointer-wide);
    its completion and interrupt routines are plain host functions
    (`New...UPP` is a cast, like Open Transport's notifiers).  A recording
    is made into a guest buffer of the SPB's; a native of ours as its
    interrupt routine copies each piece into the program's buffer as it
    comes (and calls the program's interrupt routine on it there, then
    copies back what it changed); the piece's length is what
    `sound_input_recorded()` says was added since the last.  An
    asynchronous recording's completion copies the SPB's results back and
    calls the program's.  The device is the host's microphone in a
    windowed run (macOS asks the user once); headless it records silence.
  - Tests `soundFormatsAndConverter`, `soundRecording` (headless: a
    recording with an interrupt routine, an asynchronous one, one into an
    AIFF file, `SndRecord`'s dialog driven by a filter).
- The Scrap Manager: `InvokeScrapPromiseKeeperUPP`.  Test
  `scrapPromiseKeeperInvoked`.
- The Printing Manager: `PrIdleUPP` (`NewPrIdleUPP`, `DisposePrIdleUPP`,
  `InvokePrIdleUPP`; `TPrJob`'s `pIdleProc` is one now).  `PrClosePage` is
  hand-written: after the page it calls the job's idle procedure, as a
  driver calls it while it spools, so a program can show progress or stop
  with `PrSetError(iPrAbort)`; anything in `pIdleProc` that is not one of
  the SDK's stubs (a host pointer the record kept) is not called.
  `InvokePDlgInitUPP`, and `PrLoadDriver`, `PrPurge`, `PrNoPurge`
  (generated).  Test `printIdleProcedure`.

Not in, and why:

- The sound component and audio component calls (`SoundComponent...`,
  `Audio...`, `OpenMixerSoundComponent`, `SoundParamUPP`): calls on a
  `ComponentInstance`, for writing or driving sound components; the SDK
  has no Component Manager yet, and Blue Box has no mixer or output
  component of its own to give.
- The low-level Sound Input driver calls (`SndInput...`), which are a
  sound input device driver's own interface, not a program's.
- Open Transport beyond option management: the mapper calls
  (`OTOpenMapper`, `OTRegisterName`, `OTLookupName`, `OTDeleteName`) and
  the transaction calls (`OTSndRequest` ... `OTCancelUReply`), which are
  AppleTalk's NBP and ATP; port and provider calls (`OTGetIndexedPort`,
  `OTFindPort`, `OTIoctl` ...); and the utilities a native program has
  from the host (lists, LIFOs, atomic operations, deferred and system
  tasks).

On macOS the basic types and `Point` and `Rect` are spelt exactly as the
host's `MacTypes.h` spells them, so a program (or Swift module) that also
sees the system's header has one definition of each.  A Swift program
that imports Carbon or AppKit sees Apple's deprecated `NewPtr`,
`EventRecord` and the rest under the same C names, and cannot use both;
Foundation alone is fine.

## The Swift overlay

`BlueBoxSDKSwift` (`Sources/BlueBoxSDKSwift`, a library product) re-exports
the C API unchanged and adds what makes it pleasant from Swift:

- Pascal strings: `pascal("Title")` (256 bytes, MacRoman, for a
  `ConstStr255Param` or a `StringPtr`), `str255(_:)` for a record's field,
  `withPascalString`, `String(pascal:)`; `fourCC("TEXT")` and
  `fourCCString`.
- Errors as throws: `try check(err)` for an `OSErr` or `OSStatus`
  (`MacOSError`, its `code` and a name for the common ones),
  `try checkMemory(NewHandle(n))` for the calls that answer through
  `MemError`.
- `Rect` and `Point`: `Rect(left:top:width:height:)`, `Rect(p1, p2)`,
  `width`, `height`, `isEmpty`, `center`, `contains`, `offsetBy`,
  `insetBy`, `union`, `intersection`, `==`; `Point(h:v:)`, `+`, `-`.
- Closures for procedures: `makeModalFilterUPP { dialog, event, item in
  ... }` and one for every procedure type the SDK takes (control actions,
  user items, print dialog items and inits, file filters, Apple event
  handlers, idle and filter procedures, Navigation's, the Sound Manager's,
  the scrap's promise keeper, the definition procedures).  Each kind has
  one C thunk; the closure is the slot's context.  `releaseClosure(of:)`
  lets it go before the UPP is disposed of as in C.
- Definition procedures by message (`Definitions.swift`):
  `WindowDefinition` (`new`, `dispose`, `calcRegions`, `draw`, `hit` with
  the point unpacked, `grow` with the rectangle, `drawGrowIcon`),
  `ControlDefinition` (`initialize`, `dispose`, `draw` with the part,
  `test`, `region`; without `test` a hit in the bounds is part 1, without
  `region` the region is the bounds), `MenuDefinition` (`size` set on the
  menu for you, `draw`, `itemAt` and `hilite`, from which `mChooseMsg` is
  done: a disabled item is not chosen, the old item unhilited and the new
  one hilited; `popUp`) and `ListDefinition` (`draw` given the cell's bytes,
  read with `LGetCell`; `hilite`, inverted without it), each with `other`
  for the messages it does not name.  `registerWindowDefinition(id:_:)`
  and its Control, Menu and List counterparts, `setMenuDefinition`,
  `makeCustomList`.
- Idioms (`Idioms.swift`): `withPort`, `withPenState` (the pen and both
  colours put back), `withForeColor`, `withLockedHandle` (the bytes as a
  buffer, the handle's state put back), `newHandle`, `handleBytes` (a native
  handle or a Toolbox one), `MenuChoice`, `menuItemText`, `addMenu`, and an
  `EventRecord`'s `character`, `keyCode`, `commandDown` ... and `window`.

It does not import Foundation: on macOS that would bring Carbon's
classic names in beside the SDK's.  A program should not import the whole
of `Darwin` either: its `MacTypes` has a `Rect` and a `Point` of its own,
which Swift takes as other types than the SDK's (the overlay's
conveniences are on the SDK's).  `SDKSketch` imports only `exit`
(`import func Darwin.exit`) and `DarwinBoolean`.  For the same reason its tests are
Swift in `Tests/SDKSwiftTestSupport` called as C functions from
`ToolboxTests`.

## Windowed runs

A native program runs in windows as a classic one does: the shell's host
(AppKit on the main thread, the machine on an emulator thread) runs it,
and the program's main runs where the machine's run would.

- **The shell is a library.**  `Sources/BlueBoxShell` is the whole of
  what was the `bluebox` executable (the commands, both hosts, the
  launcher, settings, the debugger, save points); `bluebox` itself is a
  one-line `main.swift` calling `blueboxMain()`, the one declaration used
  across the boundary (`package` access, so nothing became public API).
- **The emulator thread's body is a closure.**  The two hosts
  (`HostWindow.swift`'s screen in a window, `HostRootless.swift`'s
  rootless windows) take it as `body`, `runMachine` (the `machine_run`
  loop) by default.
- **The entry.**  `BBRun` without `--headless` writes the stub
  application as it does headless, and hands it to the windowed host
  registered with `BBSetWindowedHost`, with its own options as `bluebox
  run` takes them (`--keys`, `--screen WxH`, `--log`, `--speech-record F`
  as `--speech record:F`, `--file-answer`).  The shell's
  (`bb_shell_run_native`, `NativeRun.swift`) runs `bluebox run`'s
  `runCommand` on the stub (the settings, the screen covering the display,
  the native window frames, sound, speech, printing, the clipboard, file
  panels: all as for a classic program, rootless unless `--screen` asks
  for the screen in a window) with the program's main as the hosts'
  `body`.  It never returns: the process ends as a classic run's does.
- **`BlueBoxSDKWindowed`** (a product and a small C target) registers the
  shell's host before `main` (a constructor), so a program that links it
  runs windowed with no call of its own; `BBUseShellHost()` does the same
  by hand.  A program linking only `BlueBoxSDK` stays headless-only (and
  says so without `--headless`).  The samples link it.
- **On the emulator thread** the SDK starts a thread of its own with a
  main thread's stack (8 MB; the host's threads have half a megabyte),
  which attaches to the machine (`sdk_enter`'s owner, the screen's
  publishing thread), initialises the managers and calls main.  main
  returning, or `ExitToShell`, stops the machine as a classic program's
  quit does ("ExitToShell"), and the host's next tick ends the process.
- **Time is the host's.**  Headless, each call moves the instruction clock
  on by a 68k call's time; windowed, the clock is the wall's, and at the
  end of an outermost Toolbox call, once a millisecond at most, the SDK
  does what the end of an emulated program's slice does
  (`machine_native_slice`): the ticks brought up to date, the screen
  published to the host, a suspended machine's stop, the Time Manager's
  and the Event Manager's interrupt-time work.  So a loop of the program's
  own (drawing while `StillDown`) is shown as it draws, and Suspend
  (from the shell or the host's menu) parks the program at its next call.
- **What a native run does not do**: hibernate or make save points (its
  state is the host's own memory; the host says "this run cannot be
  hibernated"), re-execute itself in a bundle of the program's name (it
  is its own executable, named as the Dock shows it), enter the run
  registry, or relaunch itself at another depth.  MacsBug's break stops it
  at its next Toolbox call (above).

A cheaper route was considered and left: the native program built as a
plug-in bundle that `bluebox run --native` loads (`-bundle_loader`), so
the one Toolbox in the `bluebox` executable serves it.  SwiftPM does not
build such bundles, and a program would no longer be an ordinary
executable, which the install path (an `.app` with the program's own
executable) wants.

## Next

- A native program's first event other than Open Documents when another
  program launches it.
- More of the generated surface: every manager whose `tb_*` routines
  take only types the generator marshals is a list entry in `sdk.yaml`.
- **Native code inside the environment** (later): native code compiled for
  the host's architecture loaded *in* a Blue Box session beside 68k and
  PowerPC code, as a fragment architecture of its own next to `CODE` and
  `cfrg` (a `dlopen`ed library named by the application's resources).
  Its calls into the Toolbox are the SDK's; calls between it and
  emulated code go through the callback stubs above in one direction and
  Mixed Mode routine descriptors with a native ISA in the other.
