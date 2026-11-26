# The native SDK (M11)

New programs written against the classic Toolbox as native 64-bit host
code: a C header and library, `BlueBoxSDK`, that put the Toolbox Blue Box
already implements for 68k and PowerPC programs in front of host code, in
host byte order and with 64-bit pointers.  This note is the design; the
first slice of it is built (see "What the first slice has").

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

- Headless (this slice): `BBRun` boots the machine on the calling
  thread, launches a stub application (below) and calls the program's
  main there.  Scripted input and screenshots are the same `--keys`
  steps `bluebox run --headless` takes, due at the machine's instruction
  count; a native program runs no instructions of its own, so its clock
  is the one a waiting 68k program has: each call for an event that finds
  none moves it on (`machine_idle_for`), as far as the next scripted step
  when the program sleeps in `WaitNextEvent`.  So a native program's loop
  meets the script the same way a 68k program's does.
- Windowed (next): the shell's host (HostRootless, AppKit) owns the
  process's main thread and runs the machine on its emulator thread, as it
  does now for a classic program; for a native program that thread calls
  the program's main instead of `machine_run`.  The program never runs on
  AppKit's thread, and the host side needs nothing new: the Event
  Manager already sleeps for host input (`host_attached`) inside
  `WaitNextEvent`.  This needs the shell's host moved out of the `bluebox`
  executable into a library target both link.

Calls from any other thread are a programming error (as Toolbox calls
from an interrupt were); the runtime notes the owning thread so a debug
check can say so.

## Callbacks into native code

Event filters, control action procedures and (later) definition
procedures are called by the Toolbox the way it calls a 68k program's: a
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
- The callback runs nested inside the Toolbox call that made it, on the
  same thread, exactly as on a Mac; it may call the Toolbox itself.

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

Hand-written (`sdk_runtime.c`, `sdk_memory.c`, `sdk_extras.c`): the
runtime (boot, the stub application, the script), the Memory Manager,
resources, the widened `refCon`s, string helpers, and the few calls
whose classic form has no native meaning (`InitGraf` and the other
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
  `--resources FILE`, `--name NAME`, and passes the rest to `appMain`.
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

## What the first slice has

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

On macOS the basic types and `Point` and `Rect` are spelt exactly as the
host's `MacTypes.h` spells them, so a program (or Swift module) that also
sees the system's header has one definition of each.  A Swift program
that imports Carbon or AppKit sees Apple's deprecated `NewPtr`,
`EventRecord` and the rest under the same C names, and cannot use both;
Foundation alone is fine.

## Next

- Windowed native programs (the shell's host as a library, above).
- Printing (`THPrint` and the Printing Manager's calls; a native handle
  kept in step with a guest copy for calls that keep it), Standard File
  and Navigation Services, the File Manager on `FSSpec`s, the Scrap
  Manager's own calls, sound.
- More of the generated surface: every manager whose `tb_*` routines
  take only types the generator marshals is a list entry in `sdk.yaml`;
  definition procedures (`WDEF`, `CDEF`, `LDEF`, `MDEF`) and user items as
  callbacks.
- A Swift overlay (Pascal strings from `String`, `Rect` conveniences).
- The exit test: a text editor and a drawing app with the classic UI,
  speech and printing, allocating more than 4 GB, windowed.
- **Native code inside the environment** (later): native code compiled for
  the host's architecture loaded *in* a Blue Box session beside 68k and
  PowerPC code, as a fragment architecture of its own next to `CODE` and
  `cfrg` (a `dlopen`ed library named by the application's resources).
  Its calls into the Toolbox are the SDK's; calls between it and
  emulated code go through the callback stubs above in one direction and
  Mixed Mode routine descriptors with a native ISA in the other.
