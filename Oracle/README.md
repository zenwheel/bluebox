# Oracle: real Mac OS under Basilisk II

Dev-only tooling for differential testing (PLAN.md §4). Nothing here is linked
into the product. Basilisk II and Retro68's compiler are GPL: their checkouts
and builds live **outside** this repo, in `../classic-oracle/` (next to the repo,
i.e. `~/Developer/classic-oracle/`). Apple ROMs and System software are never
copied into the repo; the oracle reads them from `~/Developer/emu/assets/`.

What is in the repo:

| Path | What |
|---|---|
| `Oracle/basilisk-trap-trace.patch` | opt-in A-line trap trace for Basilisk II (both UAE cores) |
| `Oracle/run-probe.sh` | boots System 7.1 with a probe in Startup Items, prints the probe's output |
| `Tests/Probes/` | Retro68 probe apps (`CMakeLists.txt`, `build.sh`, one folder per probe) |
| `Tests/Probes/MemRsrc/` | first probe: Memory Manager + Resource Manager |

Layout outside the repo (`~/Developer/classic-oracle/`):

| Path | What |
|---|---|
| `Retro68/` | Retro68 source (git, with submodules) |
| `Retro68-build/` | Retro68 build; toolchain in `Retro68-build/toolchain/` |
| `macemu/` | kanjitalk755/macemu checkout with the trace patch applied |
| `images/system71-base.img` | read-only, decompressed copy of `~/Developer/emu/assets/images/system71-base.img.gz` |
| `run/<Probe>/` | per-run work area: cloned disk image, prefs, XPRAM, emulator log, raw output |

## 1. Retro68 toolchain

```sh
brew install boost cmake gmp mpfr libmpc bison texinfo
mkdir -p ~/Developer/classic-oracle && cd ~/Developer/classic-oracle
git clone --depth 1 https://github.com/autc04/Retro68.git
(cd Retro68 && git submodule update --init --depth 1)
# your own copy of Apple's Universal Interfaces 3.x, never from this repo:
cp -R "<somewhere>/Interfaces&Libraries" Retro68/InterfacesAndLibraries/
mkdir Retro68-build && cd Retro68-build
PATH="/opt/homebrew/opt/bison/bin:/opt/homebrew/opt/texinfo/bin:$PATH" \
	bash ../Retro68/build-toolchain.bash > build.log 2>&1
```

68k, classic PowerPC (CFM) and Carbon are built, against Apple's Universal
Interfaces put in `Retro68/InterfacesAndLibraries/` (Apple's, so kept out of
this repo). Without them, add `--no-carbon`: the build then uses the
open-source Multiversal Interfaces, which lack Carbon. Samples land in
`Retro68-build/build-target/Samples/` (68k), `build-target-ppc/Samples/` and
`build-target-carbon/Samples/`. Both pan and mneme have this build.

## 2. Probe apps

```sh
Tests/Probes/build.sh            # RETRO68=<Retro68-build> to override
```

Builds every probe into `.cache/probes/<Probe>/` (not committed). The file to
copy to a Mac is `<Probe>.bin` (MacBinary, so the resource fork survives);
`<Probe>.dsk` is a floppy image with the app on it.

Probe conventions (see `MemRsrc/probe.c`):

- Uses only traps Classic implements or is about to (MemRsrc: Memory, Resource,
  Segment Loader, File Manager; no `InitGraf`).
- Collects one line per result in a buffer, with no addresses or other
  run-dependent values, and writes it at the end to `<Probe>.out` (TEXT/ttxt,
  CR line ends) in the folder that holds the app. The folder comes from
  `PBGetFCBInfo` on the app's own resource fork, not from the default volume.
- If a file called `AutoShutDown` is in the same folder, it calls
  `ShutDwnPower` when done. Basilisk II quits on shutdown, which ends the run.

## 3. Basilisk II with the trap trace

```sh
brew install autoconf automake sdl2 gmp mpfr pkgconf
cd ~/Developer/classic-oracle
git clone --depth 1 https://github.com/kanjitalk755/macemu.git
cd macemu && git apply ~/Developer/classic/Oracle/basilisk-trap-trace.patch
cd BasiliskII/src/Unix
NO_CONFIGURE=1 ./autogen.sh
PKG_CONFIG_PATH=/opt/homebrew/lib/pkgconfig CFLAGS="-g -O2 -std=gnu11" \
	CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib \
	./configure --enable-sdl-video --enable-sdl-audio --disable-jit-compiler \
	--with-mon=no --with-bincue=no --with-vdeplug=no
make -j8
```

This is the Unix/SDL2 build (`BasiliskII/src/Unix/BasiliskII`), not the Xcode
project: the Xcode project wants SDL2.framework in `/Library/Frameworks` and
static GMP/MPFR in `/usr/local`, while this one uses Homebrew. On arm64 it
uses the `uae_cpu_2021` core with no JIT. `-std=gnu11` is needed because the
bundled slirp is K&R C, which current clang (C23 default) rejects.

### The trace

With `BASILISK_TRAP_LOG=/path/trace.log` set, every A-line opcode the 68k core
executes is written to that file (unset: nothing happens, no file). The hook
is at the top of the `0xAxxx` branch of `op_illg()` in
`uae_cpu_2021/newcpu.cpp` (and the same in the older `uae_cpu/newcpu.cpp`,
used on x86_64; that one is patched but has not been compiled here). At that
point the PC still addresses the trap word and no exception frame has been
pushed, so the registers and stack are exactly what the caller set up.

```
# seq pc trap d0 d1 a0 a1 a7 (a7)+0 +4 +8 +12
1 pc=01003e08 trap=a247 d0=0000a05d d1=00000000 a0=01003e84 a1=01085030 a7=0017fffc sp=010001d8 00000000 00000000 00000000
```

- One line per trap, numbered. `pc` and the registers are Mac addresses.
- `sp=` is the four longwords at (A7). For a Pascal-convention Toolbox trap
  called inline these are the arguments, last-pushed first, followed by the
  space for the result; OS traps take their arguments in D0/A0/A1.
- The stack is only read when A7 lies inside Mac RAM.
- Everything is logged: ROM-internal traps, the Finder, INITs, and the app.
  Filter by `pc` range (the app's code is in the application heap) or by the
  period between the app's first and last traps.
- The file is buffered (1 MB) and flushed on exit; a `kill -9` loses the tail.
  A full System 7.1 boot to the Finder is roughly 200,000 lines (~25 MB).

To rebuild the patch from a modified checkout:
`git -C ~/Developer/classic-oracle/macemu diff -- BasiliskII/src/uae_cpu_2021/newcpu.cpp BasiliskII/src/uae_cpu/newcpu.cpp > Oracle/basilisk-trap-trace.patch`

## 4. Running a probe on the oracle

One-time: make the read-only base image (the original `.gz` is never touched):

```sh
mkdir -p ~/Developer/classic-oracle/images
gzip -dc ~/Developer/emu/assets/images/system71-base.img.gz \
	> ~/Developer/classic-oracle/images/system71-base.img
chmod a-w ~/Developer/classic-oracle/images/system71-base.img
```

Then:

```sh
Tests/Probes/build.sh
Oracle/run-probe.sh .cache/probes/MemRsrc/MemRsrc.bin              # prints output
ORACLE_TRACE=/tmp/memrsrc-trace.log Oracle/run-probe.sh .cache/probes/MemRsrc/MemRsrc.bin out.txt
```

What `run-probe.sh` does:

1. Clones the base image to `run/<Probe>/disk.img` (APFS clone, so instant).
2. With hfsutils: `hcopy -m` the MacBinary probe into
   `:System Folder:Startup Items:` and puts an empty `AutoShutDown` file next
   to it. (The image is a bare HFS volume, no partition map, so `hmount`
   works on it directly.)
3. Writes its own prefs file `run/<Probe>/prefs` and starts
   `BasiliskII --config run/<Probe>/prefs`. It never reads or writes
   `~/.basilisk_ii_prefs`. Settings: Quadra 900 ROM, model ID 5, 68040 + FPU,
   16 MB, 640x480x8 window, no sound/CD-ROM/serial, JIT off, extfs limited to
   `run/<Probe>/share`.
4. System 7.1 boots, the Finder launches the probe from Startup Items, the
   probe writes `<Probe>.out` and calls `ShutDwnPower`, and Basilisk II exits.
   If it is still running after `ORACLE_TIMEOUT` seconds (default 180) it is
   killed.
5. `hcopy -r` copies `<Probe>.out` back out and the CRs become LFs.

The emulator opens a window while it runs (SDL); it does not need input.

Basilisk's extfs (a host folder as a Mac volume) is not an option on 7.1:
it needs the File System Manager (7.5 and later), and Basilisk logs
"No FSM present, disabling ExtFS". `hcopy` into a cloned image works on any
version and leaves no state behind. The prefs still point extfs at an empty
`run/<Probe>/share` so a 7.5+ image never sees the whole host disk (the Unix
default is `/`).

## 5. BBProbe: the drawing / numeric / text oracle

`Tests/Probes/BBProbe/` (68k) and `Tests/Probes/PPC/PPCBBProbe/` (PowerPC,
CFM) build **one** probe from **one** source — `BBProbe/probe.c` + `probe.r`
— the way SFHooks/PPCSFHooks do. It is the oracle for the gated PLAN item
"what Blue Box draws of Apple's own": a battery of deterministic probes whose
log becomes a committed `expected-<env>.txt` baseline that a Swift test diffs
Blue Box against.

What it captures, each line `name value...`, CR-terminated, with **no**
addresses, handles, times or random values, so two runs on the same OS are
byte-identical:

- `== env` — a Gestalt header so every captured log self-identifies: machine
  type, system version, QuickDraw version/features, Font Manager, ColorSync,
  Script Manager, FPU, native CPU, A/UX and ROM version. No serial or other
  user-identifying value.
- `== draw` (the primary batch) — each case rendered into a **fixed-depth
  offscreen GWorld** (never the live screen, which is 1-bit on the SE/30 and
  8-bit+ on the G4), captured at depth 1 **and** depth 8. Each line gives a
  CRC-32 over the rows trimmed to `width*depth` bits (rowBytes padding
  excluded, so it is deterministic), a coarse 4×4 downsample `sig` (one byte
  per cell, so a diff localises where drawings differ) and a few sampled
  pixels. Cases: the 38 standard QuickDraw patterns + the five std patterns;
  composed primitives (Frame/Paint/RoundRect/Arc/Poly, pen sizes); lines under
  each PenMode; **fonts** — Chicago/Geneva/Monaco/New York/Times/Symbol at
  fixed sizes, each in plain/bold/italic/underline/outline/shadow/condense/
  extend, plus the full MacRoman 0x80–0xFF range per font (the missing-glyph
  oracle, e.g. Key Caps's F-key boxes); an embedded `ICON` and the system
  stop/note/caution icons; `DrawPicture` at 1×, 2× and 1.5× (the Scrapbook
  picture-scaling item). Controls (CDEF) and window frames (WDEF 0/1,
  dBox/plainDBox/altDBox, active and inactive) can only be had from the live
  screen, so they are drawn on screen and `CopyBits`-ed into a fixed-depth
  GWorld; those lines are tagged `screend<n>` with the live screen depth.
  Degrades to a depth-1 offscreen `BitMap` where Color QuickDraw is absent.
- `== text` — Script Manager: `UppercaseText`/`LowercaseText`/
  `StripDiacritics` over the MacRoman high range, `IUCompString`/`IUMagString`
  collation of accented strings (the HFS/Finder sort-order oracle),
  `TruncString`. The Text Encoding Converter is logged `skipped` because it is
  a CFM-only library with no 68k import stub in this Retro68 toolchain, so one
  shared 68k+PPC source cannot link it — it is covered by the PowerPC-only
  PPCTextColor probe (§6).
- `== color` — `Color2Index`/`Index2Color` against the default 8-bit CLUT and
  `SetCPixel`/`GetCPixel` round-trips in an 8-bit GWorld; the ColorSync
  version is pinned, but the CMM matching calls are a PowerPC CFM import that
  would stop the app loading where ColorSync is absent, so they are logged
  `skipped` — they are covered by the PowerPC-only PPCTextColor probe (§6).
- `== numeric` — SANE/IEEE: a fixed table of transcendental and edge-case
  results (sqrt, exp, log, sin, cos, pow, 1/3, inf, nan, smallest subnormal,
  int↔float) as exact IEEE **double bit patterns** (hex, big-endian hi word
  first), not decimals.
- `== traps` — a few pinned Gestalt selectors and error codes.

### Headless vs hand-run

Full Toolbox init (InitGraf … InitCursor); the probe draws.

- **Headless / automated** — if a file named `AutoShutDown` sits beside the
  app, every batch runs with no interaction, `BBProbe.out` is written beside
  the app, and `ShutDwnPower` ends the run. This is how `run-probe.sh` and the
  Blue Box test (`Tests/ToolboxTests/BBProbeTests.swift`) drive it.
- **By hand** — otherwise a small window shows each batch name as it runs (so
  a slow SE/30 shows progress); after `BBProbe.out` is written beside the app,
  `StandardPutFile` ("Save the BBProbe log:", default `BBProbe.out`) lets the
  log be saved onto any volume — a shared folder, a Zip, a floppy — then the
  program quits.

### Building

```sh
RETRO68=~/Developer/classic-oracle/Retro68-build Tests/Probes/build.sh       # 68k
RETRO68=~/Developer/classic-oracle/Retro68-build Tests/Probes/PPC/build.sh   # PowerPC
```

Output lands in `.cache/probes/BBProbe/BBProbe.bin` (MacBinary) and
`.cache/ppc-probes/PPCBBProbe/PPCBBProbe.bin`, each with its AppleDouble
`.ad` + `%….ad` pair.

### Capture → commit → diff workflow

1. Copy the right `.bin` to the machine (68k for the SE/30; PowerPC for the
   PowerBook G4, the 603e and SheepShaver). On SheepShaver and real hardware,
   double-click it, let it run (watch the window on a slow Mac), and save the
   log with the Save dialog onto a shared volume. The automated oracle path
   (`Oracle/run-probe.sh`) does the same headlessly by dropping `AutoShutDown`
   beside it.
2. Commit the captured log as `Tests/Probes/BBProbe/expected-<env>.txt`, e.g.
   `expected-sheepshaver-os9.txt`, `expected-real-se30-sys71.txt`,
   `expected-real-g4-os9.txt`.
3. `BBProbeTests.swift` already runs the probe headless under Blue Box and
   checks every batch is present; once a baseline is committed, its
   `diffExpected` helper and `TODO` make a line-for-line diff test a small
   addition. A diff turns "we don't know what a real Mac does here" into a
   concrete assertion.

Note: the `.bin` for a 68k capture is built by `Tests/Probes/build.sh`, which
also builds the older MemRsrc probe; MemRsrc includes `<Multiverse.h>`, which
is absent when the toolchain is built against Apple's Universal Interfaces (as
on this machine), so build just BBProbe with
`cmake --build .cache/probes --target BBProbe_APPL` there until MemRsrc is
reconciled with that toolchain.

## 6. PPCTextColor: the PowerPC-only Text Encoding Converter / ColorSync oracle

`Tests/Probes/PPC/PPCTextColor/` is a **PowerPC-only** companion to BBProbe. It
covers the two oracle batches BBProbe's single shared source has to log
`skipped`, because each is a CFM import library with no 68k stub in this Retro68
toolchain and linking it would stop the one BBProbe app loading where the
library is absent:

- `== tec` — the Text Encoding Converter (`TECCreateConverter` /
  `TECConvertText`, `TextEncodingConverter`): Mac Roman → Unicode (16-bit,
  big-endian), Unicode → Mac Roman, Mac Roman → ISO Latin-1, ISO Latin-1 →
  Unicode, and Mac Roman → Shift-JIS, each as byte-for-byte hex, with any
  fallback flagged.
- `== cmm` — ColorSync's colour-matching CMM (`CMGetColorSyncVersion`,
  `CMGetDefaultProfileBySpace`, `NCWNewColorWorld` / `CWMatchColors`,
  `ColorSyncLib`): a fixed set of RGB colours matched RGB → CMYK through the
  default profiles, and RGB → RGB through the system profile (the CMM's
  rounding on a round trip).

Every call checks its status and logs `unavailable` / `err N` instead of faking
a result or crashing, so the probe runs to the end wherever the Text Encoding
Converter or ColorSync is older or absent (a 68k SE/30 has neither; it is a
PowerPC probe and is not run there). Headless (`AutoShutDown`) and hand-run
(progress window + `StandardPutFile` "Save the PPCTextColor log:", default
`PPCTextColor.out`) behave exactly as BBProbe's.

Build it with the PowerPC toolchain (it links `TextEncodingConverter` and
`ColorSyncLib`):

```sh
RETRO68=~/Developer/classic-oracle/Retro68-build Tests/Probes/PPC/build.sh
```

Output lands in `.cache/ppc-probes/PPCTextColor/PPCTextColor.bin` with its
AppleDouble `.ad` + `%….ad` pair. Capture → commit → diff is the same workflow
as BBProbe (§5): run it on the PowerBook G4, the 603e machine and SheepShaver,
and commit the log as `Tests/Probes/PPC/PPCTextColor/expected-<env>.txt`.

## Status

Working (2026-10-12):

- Retro68 68k + PPC toolchain builds with Homebrew deps; all 68k and PPC
  samples build as part of the toolchain build.
- `Tests/Probes/build.sh` builds the MemRsrc probe.
- Basilisk II (Unix/SDL2, arm64, no JIT) builds with the trace patch.
- `Oracle/run-probe.sh` is fully automatic: clone image, install probe, boot
  System 7.1, run, shut down, copy the output back. A run takes about 5 s
  of wall time. Two runs gave byte-identical output, which is committed as
  `Tests/Probes/MemRsrc/expected-system71.txt`.
- With `ORACLE_TRACE` set, that run's trace is ~420,000 traps (~54 MB) from
  boot to shutdown; the probe's own traps sit between its `_GetAppParms`
  (A9F5) and `_ShutDown` (A895, selector 1 at (A7)).

Not done yet:

- No diff tool or trace filter: comparing `expected-system71.txt` with
  Classic's run of the same probe, and cutting the trace down to the app's
  own traps, are still manual (`diff`, `grep`, `awk`).
- Only System 7.1 on a Quadra (68040). PLAN.md names 7.5.5 and 9.2.2 as the
  reference systems; those need their own images (and SheepShaver for PPC).
- The trace logs registers and four stack longwords at trap entry only: no
  results, no before/after memory, no trap names. The old `uae_cpu` core is
  patched but has not been compiled (it is only used on x86_64).
- Probes run with the Finder up, so the heap they see includes whatever the
  Finder's launch left behind; probes must keep avoiding addresses, free
  sizes and other run-dependent values in their output.
- A probe that crashes or hangs leaves the emulator up until
  `ORACLE_TIMEOUT` and then `run-probe.sh` kills it and reports no output.
- The emulator window appears on screen while a probe runs (no headless
  SDL driver was tried).
