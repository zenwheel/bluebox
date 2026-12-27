# Blue Box

Blue Box runs classic Macintosh applications (System 6 to Mac OS 9.2) on
modern macOS. It doesn't emulate a whole Mac and needs no Apple ROM or System
file. Instead it reimplements the Mac Toolbox (QuickDraw, the Window, Menu,
Dialog, Resource, File and Sound Managers, and the rest) in C, and runs each
application's code on built-in 68k and PowerPC processors, translated to
the host's own code by a JIT (arm64 and x86-64). PowerPC programs see Mac OS
9.2.2, 68k programs System 7.1, and the compact Macs and the Mac II System
6.0.8. Each classic application runs as its own macOS application, with its
windows on the macOS desktop and its files kept as ordinary files with
AppleDouble sidecars (`._name`). A file without a sidecar has its type,
creator and resource fork read from the host's extended attributes, as a
Mac copies them: macOS's own, and on Linux the same names in the user
namespace (`user.com.apple.FinderInfo`), where `rsync -X` from a Mac puts
them.

It is a work in progress. [PLAN.md](PLAN.md) has the milestones and
[docs/COMPATIBILITY.md](docs/COMPATIBILITY.md) has the latest results from
running a corpus of applications; [what doesn't work yet](#what-doesnt-work-yet)
lists the gaps a user might run into. On Linux the core, headless runs
and a GTK 4 host (the screen in a window, or rootless) build and work;
the rest of Linux parity is M12.

## Contents

- [Getting started](#getting-started): [building](#building),
  [installing](#installing) (and [tab completion](#tab-completion)), [importing and running a program](#importing-and-running-a-program)
  (and [getting software from the web](#getting-software-from-the-web)),
  [the shell](#the-shell)
- [Running programs](#running-programs): [run options](#run-options),
  [settings for one program or all](#settings-for-one-program-or-all),
  [known programs and compatibility reports](#known-programs-options-and-compatibility-reports),
  [the screen and windows](#the-screen-and-windows),
  [keys the host keeps](#keys-the-host-keeps),
  [suspending, hibernating and save points](#suspending-hibernating-and-save-points),
  [older Macs: System 6, floppies and control panels](#older-macs-system-6-floppies-and-control-panels),
  [the versions a program sees](#the-versions-a-program-sees) (and
  [Carbon programs made for Mac OS X](#carbon-programs-made-for-mac-os-x)),
  [speed](#speed), [headless runs and scripted input](#headless-runs-and-scripted-input),
  [making a Mac application of a program](#making-a-mac-application-of-a-program)
- [The classic Mac](#the-classic-mac): [the Apple menu](#the-apple-menu),
  [Apple's Finder and programs side by side](#apples-finder-and-programs-side-by-side),
  [the Blue Box Browser](#the-blue-box-browser), [printing](#printing),
  [networks](#networks-appletalk-file-servers-serial-ports-and-the-internet),
  [Apple events and AppleScript](#apple-events-and-applescript),
  [QuickTime](#quicktime), [sound, speech and MIDI](#sound-speech-and-midi),
  [3D and games](#3d-and-games), [ColorSync](#colorsync),
  [shared libraries](#shared-libraries),
  [the Translation Manager](#opening-other-programs-documents-the-translation-manager)
- [Writing new programs: the native SDK](#writing-new-programs-the-native-sdk)
- [Looking inside a program](#looking-inside-a-program): [what a run does](#what-a-run-does),
  [MacsBug and lldb](#macsbug-and-lldb),
  [finding what damages a heap](#finding-what-damages-a-heap)
- [After Dark](#after-dark)
- [The Talking Moose](#the-talking-moose)
- [What doesn't work yet](#what-doesnt-work-yet)
- [For maintainers](#for-maintainers)
- [What's in the repository](#whats-in-the-repository)

## Getting started

### Building

You need:

- macOS 13 or later
- Xcode 16 or later (Swift 6 and the macOS SDK), or the matching Command Line Tools

Build:

```sh
swift build -c release
```

That builds everything, the SDK's samples too; `swift build -c release
--product bluebox` builds only the command-line tool. The program is
`.build/release/bluebox`. To run the tests:

```sh
swift test
```

Or with make: `make` builds `bluebox` and `build/Blue Box.app`, `make test`
runs the tests and `make clean` removes the build products and the app.

The generated sources (`*_gen.c`) are checked in;
`uv run --with pyyaml python Generators/gen.py` regenerates them from `Defs/`
and `Generators/defs/`.

#### On Linux

On Linux the core, the command line, headless runs and the GTK 4 host
build. The simplest way to build and test is in a
container, with Docker (`scripts/linux/Dockerfile`: Swift 6.4.2 on Ubuntu
24.04 with the packages `scripts/linux/deps.sh` lists: ICU, SQLite, zlib, Mesa, libjpeg, GTK 4, Xlib and Wayland's client library, PipeWire, and cairo and CUPS for printing); on a Mac with Docker Desktop this checks
the Linux build without touching the macOS one:

```sh
sh scripts/linux/linux.sh all           # the image, then build, build --build-tests and test
sh scripts/linux/linux.sh ci            # what GitHub's CI runs, in a clean swift:6.4.2-noble
sh scripts/linux/linux.sh build         # swift build -c release
sh scripts/linux/linux.sh test --filter MemoryTests
sh scripts/linux/linux.sh shell         # a shell in the container, the repository at /src
sh scripts/linux/linux.sh cups-test     # the printing tests, with a CUPS server whose queue writes a file
sh scripts/linux/linux.sh saver-test /scratch/modules   # the desktop screen saver on X11, xscreensaver and sway (your After Dark modules)
sh scripts/linux/linux.sh web-test wayland   # Get Software against a local server, on GNOME's mutter (x11: on Xvfb)
```

The repository is mounted read-only and the build is kept in a Docker
volume, never in `.build` (`BLUEBOX_LINUX_JOBS`, 4 by default, is how many
compile at once: Docker Desktop's 8 GB machine runs out of memory at 20).

GitHub Actions runs the same on every push and pull request
(`.github/workflows/linux.yml`), on x86_64 and arm64 runners, in
`swift:6.4.2-noble` with `deps.sh --ci`'s packages: the release build and
the tests' build, failing on any warning, `swift test`, and the state map's
check (`scripts/linux/ci.sh` has the steps; `linux.sh ci [STEP...]` runs
them here). x86_64 emulated by Rosetta on a Mac tests with Swift's crash
backtraces off, as a backtrace there can hold the run open for ever;
`SWIFT_BACKTRACE=enable=yes sh scripts/linux/linux.sh ci test` turns them
back on. Pushes to main, tags and runs started by hand also build the
Arch and Debian packages (`package.sh arch`, `deb`, `repo`, `test-arch`,
`test-deb`) and keep them as the run's artifacts. Tests that need the
corpus skip themselves without it.
On Linux the tests that need macOS frameworks are skipped; PLAN.md's M12
has what else fails there and why. Hibernating and save points work on
Linux as on macOS (the ELF binary's state sections, symbols and build ID
read in place of Mach-O's); a snapshot resumes in a Linux build, not a
macOS one, and the other way round. Linux has state maps of its own,
one per processor (`Sources/Toolbox/statemap_linux_aarch64_gen.c` and
`statemap_linux_x86_64_gen.c`: char's sign and pthread_mutex_t's size
differ between them): after changing saved state, make both again from
Linux debug builds, on the Mac (x86_64's emulated: put
`BLUEBOX_LINUX_PLATFORM=linux/amd64` before `linux.sh ci build-tests` and
`linux.sh state-map`):

```sh
sh scripts/linux/linux.sh build-tests && sh scripts/linux/linux.sh state-map   # or state-map --check
```

`run` runs the Linux
`bluebox` (with no arguments it lists the commands and options Linux has:
not `export`, `sdef`, bridged AppleTalk
or AppleScript, and `install` as the desktop launcher below) with no network, the folder it is started in mounted at
`/scratch` (also the program's HOME) and the corpus, if any, read-only at
`/corpus`:

```sh
cd ~/scratch && sh ~/bluebox/scripts/linux/linux.sh run run /scratch/TeachText --headless --keys "wait:40000000,snap:/scratch/t.png"
sh ~/bluebox/scripts/linux/linux.sh run run /scratch/TeachText --headless --hibernate-at 40000000   # its snapshot in /scratch/home/.local/share/bluebox/Hibernated
sh ~/bluebox/scripts/linux/linux.sh run run /scratch/TeachText --headless --resume
```

With a display (`DISPLAY` or `WAYLAND_DISPLAY`) `bluebox run` shows the
program in GTK 4 as on macOS: rootless by default, each of the program's
windows a window of the desktop's, under a menu bar of the program's
menus (dragging a window's title bar moves it on the desktop, with the
classic `bw` and `platinum` frames too, on Wayland as on X11), or the
classic screen in a window with `--screen-window` or `bluebox set <app>
display screen` (the Finder's default; `display rootless` keeps a program
rootless even when it wants the whole screen, and `display whole` opens it
on the whole screen from the start, as a game is remembered once it has
gone there). A
window wholly behind the program's others on the Mac's screen is not shown
until some of it is (StuntCopter's two blank dialogs behind its game
window). The desktop
places the windows where it likes, so each shows only its own pixels: a
dialog or About box over a window on the Mac's screen shows in its own
window alone, and the window behind shows its own content under it as
the program draws it there (Greg's Browser's browser window with its About
box up at launch), and what it showed before the dialog came. A modal
dialog, alert or floating window stays in front of the window behind it
on the Mac (on X11 and on Wayland, where the desktop orders the windows,
it is that window's dialog), so an About box shown at launch can't end up
hidden behind the program's window, and the window in front on the Mac
is brought to the front of the desktop. On Wayland a modal dialog or
alert is the window's modal dialog for the desktop too, so it has the
keys even when the window behind it shows after it (GNOME attaches it to
that window, centred on it, as it does its own dialogs).
Rootless,
document windows have the desktop's own frames (a GTK header bar with the
window's title, its close box as the close button and its zoom box as
maximize) and the program's push buttons, check boxes, radio buttons, scroll
bars, pop-up menus and text boxes are drawn in the desktop's GTK theme
(Adwaita's, say, in its light style), as on macOS, on the window's own
background (a grey dialog's or tab pane's grey shows round them); `--appearance bw` or
`platinum` (or `bluebox set <app> appearance bw`) keeps the classic frames
and controls instead. A window with a grow box is resized from the desktop
too (its edges, a tiling window manager, the keyboard): the program is asked to grow
it as its grow box would, within its own limits. The Mac screen covers the
first monitor's work area (its usable part, less panels and docks), as
macOS's covers its main screen's, so a program's windows open with that
monitor's geometry rather than a fixed size and stay off a second monitor.
On X11 the windows open where the program
puts them (the Mac screen centred on the first monitor) and a window moved
on the desktop, by its header bar, its own title bar or the window
manager, is moved as far for the program (as its own drag would), and one
the program moves or zooms moves on the desktop. A Wayland compositor never
tells a program where its windows are or where it moved them, so there the
program's windows keep their Mac places wherever you put them; for the same
behaviour as X11 under GNOME on Wayland, run it through XWayland:
`GDK_BACKEND=x11 bluebox run PROGRAM --rootless`. A menu the program changes while it is open
(an item's text, mark or key) shows the change at once, and a program with
no window left keeps its menu bar in a small window of its own. A program
that wants the whole screen (a game: it draws on the screen outside its
windows, hides the menu bar, changes the depth, or opens a window covering
the screen, as Pararena does) goes from rootless to the whole screen as on
macOS: the Mac screen in one window over the whole display, under a menu
bar of its menus, without the classic menu bar's strip, as large as fits
by whole pixels with black around it; that becomes its display setting
(`whole`) unless it has one, so its next run opens straight on the whole
screen, as you left it, with no rootless windows first. On Wayland, where a program's
windows can't be put where it places them, one whose windows belong
together (two or more without title bars at once, as Brickles' field and
score boxes) goes there too when the second shows; `bluebox set <app>
placed-windows screen` does so from the start (Brickles has it unless set
otherwise) and `placed-windows rootless` keeps it rootless. The keys:
Ctrl is Command (Ctrl-Q, Ctrl-C), Alt is Option and the Super key is
Control, so the host's keys below are Super+Alt+Ctrl+S, R and so on.
The pointer over the program's windows is the desktop's own arrow,
I-beam, crosshair or busy cursor when the program shows the classic one
(at the desktop's cursor size and theme, as every other window's), and the
program's own cursor image otherwise; it hides while you type when the
program asks (ObscureCursor) until the mouse moves. The scroll wheel and
a touchpad's two-finger scroll scroll the window under the pointer, both
ways, as on macOS: a notch is three lines, a click in the arrow of the
scroll bar there for each (BBEdit Lite's text, a list's scroll bar).
Copied text goes to the desktop's clipboard and back, the program's alerts
are GTK windows and its Open and Save dialogs the desktop's own file
chooser (its portal, as GNOME and KDE have; GTK's where there is none).
Open shows the documents of the types the program asks for, by their
extensions and kinds and, in the folder it starts in and on the program's
disks, by their names; "All Files" shows the rest, and a document the
program wouldn't take is refused with a word and the chooser shown again.
The desktop's chooser starts where the program last was, else in its own
folder (its disks can't be added to the sidebar). A dialog with the
program's own items (laid out under the chooser, as on macOS), or with its
own file filter, is GTK's chooser, which shows only the files the program
takes and has its disks among the places; so is every Open with
`GDK_DEBUG=no-portals`. Game controllers (Xbox, PlayStation, Switch and
other USB or Bluetooth pads and joysticks the kernel knows; up to four,
plugged in at any time) are InputSprocket's, read from
`/dev/input/event*`. As in a macOS window, the run keeps real time (60
ticks a second, a game timed by them at its own speed, and a program
waiting for an event lets the host sleep), where a headless run keeps
its instruction clock. `gui` runs it in the container on a display of its own (Xvfb with
openbox, or weston with `BLUEBOX_GUI=wayland`), for screenshots
(`BLUEBOX_X_SHOT`) or a script driving it with xdotool (`BLUEBOX_X_DRIVE`),
with the desktop portal's file chooser (GTK's) when `BLUEBOX_X_PORTAL=1`:

```sh
cd ~/scratch && BLUEBOX_X_SHOT=/scratch/w.png BLUEBOX_GTK_QUIT_AFTER=12 sh ~/bluebox/scripts/linux/linux.sh gui run /scratch/TeachText --rootless
```

`scripts/linux/input-test.sh` tries the mouse that way: the desktop's
cursors over a program's text and beside it, and the wheel scrolling it:

```sh
sh scripts/linux/input-test.sh ~/scratch/input "BBEdit Lite 3.0" "BBEdit Lite Quickstart"
```

The keyboard is read on a thread of the host's own (a Wayland keyboard on
an event queue of its own; on X11, XInput 2's raw keys), so the keys a
program polls (GetKeys, the KeyMap: Tristan's flippers, Space Junkie's
ship) are down at once and for as long as they are held, however long GTK
takes to draw a frame; GTK's key events, which wait for its main thread,
bring the characters. On a desktop drawn in software (a virtual machine
without 3D) a quick tap had come with its release and was missed, and a
key was a frame or more late. The keys are the program's only while the
keyboard is in one of its windows: while a menu of its menu bar is open, or
an alert or Standard File has the keyboard, it sees none down (as on macOS
while a menu is open), and a key typed into another program just clicked
is not counted. `BLUEBOX_RAW_KEYS=0` goes back to GTK's
events alone. `linux.sh keys-test` tries it under mutter (or Xvfb, `x11`)
with GTK's main thread kept busy for so many milliseconds a frame: sixty
taps, each to be seen within 40 ms and held as long as it was:

```sh
cd ~/scratch && sh ~/bluebox/scripts/linux/linux.sh keys-test "/scratch/TRISTAN™ DEMO" wayland 100
```

Sound on Linux goes through PipeWire: the Sound Manager's channels are
mixed by Blue Box and played as one stream to the default output, and the
Sound Input Manager (SimpleSound's Add…, `SndRecord`) records from the
default input. libpipewire is loaded when sound is first wanted, so
without it, or with no PipeWire server running, a run is simply silent and
has no microphone. Headless, `--sound host` turns it on. In the container,
`BLUEBOX_LINUX_SOUND=1` starts a PipeWire server with a null output and
input first (`scripts/linux/pipewire.sh`), so the sound tests that need one
run, and what a program plays can be recorded from the output's monitor:

```sh
BLUEBOX_LINUX_SOUND=1 sh scripts/linux/linux.sh test --filter PipeWireSound
BLUEBOX_LINUX_SOUND=1 sh scripts/linux/linux.sh run run /scratch/SimpleSound --headless --sound host
```

Built directly on a Linux machine it needs Swift 6 and the development
packages of ICU, SQLite, zlib, EGL and OpenGL, libjpeg, GTK 4, Xlib with
its screen saver extension, Wayland's client library, PipeWire, cairo and
CUPS, and WebKitGTK 6.0 for Get Software (`libicu-dev libsqlite3-dev zlib1g-dev libegl-dev libopengl-dev
libjpeg-turbo8-dev libgtk-4-dev libwebkitgtk-6.0-dev libx11-dev libxss-dev libwayland-dev
libpipewire-0.3-dev libcairo2-dev libcups2-dev` on Debian and Ubuntu, `webkitgtk-6.0` on Arch; PipeWire's headers are
looked for in `/usr/include/pipewire-0.3` and `/usr/include/spa-0.2`, and
without them Blue Box builds with no sound; printing also wants
`fonts-urw-base35` for the LaserWriter's fonts, and the AirPrint device
Avahi's `libavahi-compat-libdnssd1`); then `swift build -c release` as
above.

OpenGL, QuickDraw 3D and RAVE draw on Linux through the host's OpenGL,
offscreen through EGL with no display needed: a GPU's driver where there is
one, else Mesa's llvmpipe on the CPU (the container's, `libegl-mesa0
libgl1-mesa-dri`), so headless runs snap 3D games as on macOS.

The GTK host's screen is drawn by the GPU, as macOS's is by Metal: the
rows of the Mac screen that changed go up as they are (a byte a pixel at 8
bits), OpenGL shaders turn them into the display's colours, scale them and
cut out rootless windows, and GTK shows the result without copying it. On
a desktop whose OpenGL runs on the processor (Mesa's llvmpipe, a virtual
machine without a virtual GPU) the screen is converted on the processor
instead, and only the rows that changed are handed to GTK. A virtual
machine's virtual GPU (virgl, as UTM, QEMU and GNOME Boxes give) takes the
GPU's way. Until the screen shows something to tell by, each run checks
what GTK really shows of the GPU's picture against the processor's
conversion: if it comes out black, every refresh is waited for and checked
again, and if it is still black the run goes on with the processor's way,
saying so (`gtkhost: the screen on the CPU from now on: ...`), so a driver's
quirk never leaves black windows. A run says which way it took, the GL
driver and context, and what the check found with `BLUEBOX_DEBUG_HOST=1`:

    BLUEBOX_DEBUG_HOST=1 bluebox run Maelstrom 2>&1 | grep -E 'gtkhost|present:'

The shader that converts the screen comes in two forms that draw the same
pixels: one with only float arithmetic (the default, the least for a
virtual GPU's driver to translate) and one with integers. If the check
finds the GPU's own drawing black, the run tries the other form before
going to the processor. `BLUEBOX_PRESENT_GL_SHADER=int` starts with the
integer form. To see where a GPU goes wrong, `BLUEBOX_PRESENT_GL_PROBE=1`
runs a ladder of small drawings in GTK's GL context when the first window
opens (a clear, a constant colour, textures sampled, integer operations,
uniforms, then the screen shader in both forms at every depth, then the
3D path below), each read back and checked, one line each, ending with the
first step that failed:

    BLUEBOX_PRESENT_GL_PROBE=1 BLUEBOX_DEBUG_HOST=1 bluebox run Maelstrom 2>&1 | grep -E '^probe|gtkhost|present:'

On the GPU's way, a 3D program's frames (OpenGL, QuickDraw 3D, RAVE) in a
window on the screen go to GTK without being read back from the GPU: the
GPU copies each frame into a buffer that GTK's context draws over the
screen where the frame shows, cut by windows in front of it and anything
the program draws over it. This holds at every scale of the window (1.5x,
2x) and for an OpenGL full screen whose frame is scaled to fill the screen.
The frame is put into the Mac's memory only
when something wants it there (the program reading the screen or drawing
on it, a snapshot, or the program stopping drawing for half a second).
macOS does the same with Metal (see 3D and games below).
`BLUEBOX_PRESENT_GL_3D=0` reads every frame back as before. With
`BLUEBOX_DEBUG_HOST=1` a run says which it does
(`present: 3D frames shown from their own buffers ...`, `r3d_gl: 3D drawn
on the presenter's EGL display ...`):

    BLUEBOX_DEBUG_HOST=1 BLUEBOX_PRESENT_STATS=1 bluebox run Nanosaur 2>&1 | grep -E 'r3d_gl|present: 3D|3D [0-9]'

`BLUEBOX_PRESENT_GL=0` keeps the processor's way and `BLUEBOX_PRESENT_GL=1`
takes the GPU's even on llvmpipe. `BLUEBOX_PRESENT_STATS=1` prints, every
second, the frames drawn and the main thread's time per frame, and for 3D
frames how many were shown on the GPU or read back and the emulator
thread's time per frame.

QuickDraw's pixel loops and the processor's conversion of the screen use
the vector unit: NEON on arm64, and on x86-64 SSE2, SSSE3 or AVX2,
whichever the processor has (any x86-64 runs the same binary); a gamma
table, a fade or a screen saver's dimming costs no pass of its own.
`BLUEBOX_QD_SIMD=c` takes the plain C loops instead, to compare
(`sse2`, `ssse3`, `avx2` and `neon` pick one form; `avx512` picks the
AVX-512 VBMI form, which is never chosen on its own because it has not
yet been run on a processor that has it):

```sh
BLUEBOX_QD_SIMD=c bluebox run "SimTower Demo" --headless --max 1500000000
```

Programs speak through [speech-dispatcher](https://freebsd.github.io/speechd/)
when it is installed (`speech-dispatcher` and a synthesizer such as
`speech-dispatcher-espeak-ng` on Debian and Ubuntu); Blue Box opens its
library, libspeechd, at run time and links none of it. A headless run speaks
when asked, as on a Mac (`--speech speechd`); without speech-dispatcher a run
is silent and the program's speech ends at once. The image's speech-dispatcher
plays to ALSA's null device, so in the container nothing is heard but
SimpleText's Speak All gives its words back:

```sh
sh scripts/linux/linux.sh run run /scratch/SimpleText --headless --speech speechd --log speech \
    --keys "wait:30000000,text:Hello there,menu:134/5,wait:20000000"
```

These are optional and found at run time:

- **[The Unarchiver](https://theunarchiver.com)'s `unar`** (`brew install unar`; on Linux the `unar` package, Arch's `unarchiver`) imports StuffIt, Compact Pro, BinHex and other archives. MacBinary and disk images need nothing extra, but for two compressions of `.dmg` images on Linux: bzip2 (UDBZ) and LZMA (ULMO) images use the system's libbz2 and liblzma, which nearly every system has, and LZFSE (ULFO) images need liblzfse (Debian's and Ubuntu's `liblzfse1`, Arch's `lzfse`); macOS has all three.
- **[VLC](https://www.videolan.org/vlc/)** in `/Applications` plays the QuickTime movies Blue Box's own decoders don't (Indeo and the like); Cinepak, Animation, Graphics, Apple Video, Photo-JPEG, Motion JPEG A and B, Sorenson Video 1 and 3, and their sounds (QDesign Music 1 and 2 among them) need nothing extra.

#### Cleaning

```sh
swift package clean      # removes the build products in .build, keeping the package cache
swift package reset      # removes all of .build: the next build starts from nothing
rm -rf build             # removes build/Blue Box.app (scripts/make-app.sh makes it again)
```

A build that behaves oddly after switching branches or Xcode versions
usually needs only `swift package clean`; `swift package reset` is for when
that isn't enough.

### Installing

Put `bluebox` somewhere stable on your `PATH`. The application bundles it
makes refer to it by its path, so don't move it afterwards.

```sh
sudo install -m 755 .build/release/bluebox /usr/local/bin/bluebox
```

#### As a Mac application

```sh
sh scripts/make-app.sh          # makes build/Blue Box.app
```

`Blue Box.app` holds everything it needs:

- the program, with its fonts built in;
- The Unarchiver's `unar`, when it's installed here (Homebrew), so archives import without it;
- [Sparkle](https://sparkle-project.org), with which the shell checks for updates (Blue Box ▸ Check for Updates…);
- two Quick Look extensions, so the macOS Finder shows classic files (an
  AppleDouble pair, or MacBinary) with their own icons as thumbnails and
  previews their Finder information, text, pictures, sounds and resources;
- the "Open in Blue Box" service for the Finder's selection;
- its icon (drawn by `bluebox make-iconset`) and the licences.

Opening it shows the shell. Dropping archives or disk images on its icon
imports them. Copy it to `/Applications` before using `install`, because the
application bundles that `install` makes refer to it where it is. QuickTime
movies in the few codecs Blue Box lacks (Indeo and the like) still need
VLC.app installed.

The command-line tool is the app's own program. Blue Box ▸ Install Command
Line Tools… puts it on your `PATH` to use from Terminal (with no arguments
it opens the shell), as BBEdit's are installed: a link to it in the first
of `/opt/homebrew/bin` and `/usr/local/bin` you may write to (or
`~/.local/bin` or `~/bin`, when they are on your `PATH`); with none,
`/usr/local/bin`, made after macOS asks for an administrator's password.
It also links the app's [tab completion](#tab-completion) where zsh
(Homebrew's or `/usr/local`'s `share/zsh/site-functions`, else `~/.zfunc`),
bash (Homebrew's `etc/bash_completion.d`, else bash-completion's
`~/.local/share/bash-completion/completions`) and fish (Homebrew's
`vendor_completions.d`, else `~/.config/fish/completions`) look, and says
what, if anything, to add to your shell's startup file. Uninstall Command
Line Tools takes away those links again (only links into a Blue Box.app).
From Terminal it is:

```sh
"/Applications/Blue Box.app/Contents/MacOS/bluebox" install-tools      # --remove to take them away
```

#### As a Linux package

`scripts/linux/package.sh` builds an Arch Linux package (`.pkg.tar.zst`,
from `packaging/arch/PKGBUILD` with `makepkg`, as an AUR user builds it)
and Debian/Ubuntu packages (`.deb`, from `packaging/debian`), each in a
container (Docker), and a static apt repository of the `.deb`s; then it
installs each in a clean container, runs it there with no network and
removes it again. The Swift runtime is linked in, so the packages need no
Swift; they depend on GTK 4, Mesa (EGL and OpenGL), libjpeg-turbo, cairo,
fontconfig, libcups, ICU, SQLite, libcurl and zlib, and recommend (Arch:
optdepends) PipeWire for sound, speech-dispatcher with eSpeak NG for speech,
the URW fonts for printing, `unar` for archives and GStreamer's bad plugins
(`gstreamer1.0-plugins-bad`, Arch's `gst-plugins-bad`), whose
`fakevideosink` and WebVTT encoder WebKitGTK looks for at every page Get
Software loads (without them it only logs that they are missing); libvlc and CUPS's `lp`
are suggested. They install `bluebox`; the "Blue Box" launcher in the
applications menu, which opens [the shell](#the-shell)
(`local.bluebox.Shell.desktop`, running `bluebox shell`); a desktop
entry that opens classic programs, archives and disk images from the file
manager; MIME types for the classic files the desktop doesn't know; Blue
Box's icon (`bluebox.svg`, our own drawing of the parcel); tab completion
for bash, zsh and fish (made by the package's own `bluebox completions`,
where each distribution's shells look: bash-completion and zsh find it with
nothing added to their startup files); a man page (`man bluebox`); and the
licences.

```sh
sh scripts/linux/package.sh all              # everything below, into build/packages
sh scripts/linux/package.sh arch             # arch/aarch64/bluebox-0.2.r638.gdabe1f03-1-aarch64.pkg.tar.zst, aur/bluebox/{PKGBUILD,.SRCINFO}
sh scripts/linux/package.sh deb noble trixie # deb/noble/bluebox_0.2+git638.gdabe1f03-1~noble_arm64.deb, and trixie's
sh scripts/linux/package.sh repo             # apt/: pool/, dists/noble/..., signed with BLUEBOX_APT_KEY if given
BLUEBOX_PKG_PROGRAM=/corpus/... sh scripts/linux/package.sh test-deb noble   # install, run it, remove
```

The version comes from `git describe`; the platform is the Docker
machine's unless `BLUEBOX_PKG_ARCH` says `amd64` or `arm64`. On Arch,
with the PKGBUILD and the source tarball in a folder, `makepkg -si`
builds and installs it (Swift from AUR's `swift-bin`).

`make packages` does the usual build in one step: the source tarball, the
Arch package, `.deb`s for `SUITES` (default `noble resolute stonking trixie`) and the apt
repository, for both `arm64` and `amd64` (`ARCH=arm64` or `ARCH=amd64` for
one; the architecture that isn't the Docker machine's runs emulated and takes
several times as long).  The Arch package and the `.deb`s build `PARALLEL` at
a time (default 3, which takes about 3.5 GB of Docker's memory),
each with its own log in `build/packages/logs`:

```sh
make packages                                   # build/packages
BLUEBOX_APT_KEY=~/keys/bluebox-apt-key.asc make packages ARCH=arm64 SUITES=noble
```

##### Signing the apt repository and the Arch packages

apt checks a repository's `InRelease` against a key it was given. Without
`BLUEBOX_APT_KEY` the repository is unsigned and its sources files say
`Trusted: yes`, which is fine on your own machines and nowhere else. To sign
it, make a key once; with no GnuPG on the Mac, a container can make it
(the key has no passphrase, since the repository is signed unattended):

```sh
mkdir -p ~/keys && chmod 700 ~/keys
docker run --rm -v ~/keys:/out debian:trixie sh -c '
	apt-get update -qq && apt-get install -qq -y gnupg >/dev/null &&
	gpg --batch --passphrase "" --quick-gen-key "Blue Box archive signing key" ed25519 sign never &&
	gpg --armor --export-secret-keys >/out/bluebox-apt-key.asc &&
	gpg --fingerprint'
chmod 600 ~/keys/bluebox-apt-key.asc
```

(With GnuPG installed, `gpg --quick-gen-key` and `gpg --armor
--export-secret-keys KEY > bluebox-apt-key.asc` do the same.) Keep
`bluebox-apt-key.asc` secret and backed up, out of the repository; note the
fingerprint it printed. Then build with it:

```sh
BLUEBOX_APT_KEY=~/keys/bluebox-apt-key.asc make packages
```

`build/packages/apt` then has `dists/SUITE/InRelease` and `Release.gpg`,
the public key as `bluebox-archive-keyring.gpg`, and a
`bluebox-SUITE.sources` for each suite that says `Signed-By:` that keyring
and names `BLUEBOX_APT_URL` (default
`https://www.zenwheel.com/software/bluebox/apt`).

The same key signs the Arch packages. `pacman -U URL` always also fetches
`URL.sig`, so a built `.pkg.tar.zst` must have a detached signature beside
it or the install fails before it starts (with nothing published there the
web site answers that request with its 404 page, which pacman rejects as
"Exceeded the maximum allowed file size"). With `BLUEBOX_APT_KEY`, the Arch
build writes `arch/ARCH/bluebox-VERSION-1-ARCH.pkg.tar.zst.sig` beside each
package and the public key as `arch/bluebox-archive-keyring.gpg`; without
it the packages are left unsigned.

##### Publishing on the web site

The packages go beside the appcast, in the site's
`static/software/bluebox`: the source tarball there (the PKGBUILD's
`source=` downloads it from that folder), the repository in `apt/` and the
Arch packages, their `.sig` signatures and `bluebox-archive-keyring.gpg` in
`arch/`. `make publish-packages` copies them in, adding to `apt/pool` and
replacing the repository's indexes, and refuses an unsigned apt repository
or an Arch package with no `.sig` beside it (set `BLUEBOX_PUBLISH_UNSIGNED=1`
to publish unsigned anyway); then deploy the site as for a release:

```sh
BLUEBOX_APT_KEY=~/keys/bluebox-apt-key.asc make packages
make publish-packages            # SITE=... for a site checkout elsewhere
(cd ~/Developer/zenwheel-site && ./deploy.sh)
```

The Arch packages are over Cloudflare Pages' 25 MiB limit, so `deploy.sh`
puts them in R2 like the larger zips; the `.deb`s are under it. The `.sig`
signatures and `bluebox-archive-keyring.gpg` are tiny and served from Pages,
at the same `arch/` path pacman fetches the package from — make sure
`deploy.sh` uploads them too. Old `.deb`s stay in `apt/pool` (apt never asks
for them); delete them there when you like.

##### Installing from the repository

On the Debian or Ubuntu machine, fetch the public key and the sources file
for its release (`noble` for Ubuntu 24.04, `resolute` for Ubuntu 26.04, `stonking` for Ubuntu 26.10, `trixie` for Debian 13; each
release has its own build, so use only its own):

```sh
curl -fsSLO https://www.zenwheel.com/software/bluebox/apt/bluebox-archive-keyring.gpg
gpg --show-keys bluebox-archive-keyring.gpg     # the fingerprint should be the one noted above
sudo install -m 644 bluebox-archive-keyring.gpg /usr/share/keyrings/
sudo curl -fsSL -o /etc/apt/sources.list.d/bluebox.sources \
	https://www.zenwheel.com/software/bluebox/apt/bluebox-noble.sources
sudo apt update && sudo apt install bluebox
```

On Arch, either build it as the AUR does, from the published PKGBUILD:

```sh
mkdir bluebox && cd bluebox
curl -fsSLO https://www.zenwheel.com/software/bluebox/arch/PKGBUILD
makepkg -si
```

or install a built package (`x86_64` or `aarch64`). The published packages
are signed, and `pacman -U` of a URL also fetches the `.sig` beside it and
checks it, so trust Blue Box's key in pacman's keyring once first (without
it pacman rejects the package as "invalid or corrupted (PGP signature)"):

```sh
curl -fsSLO https://www.zenwheel.com/software/bluebox/arch/bluebox-archive-keyring.gpg
gpg --show-keys bluebox-archive-keyring.gpg     # the fingerprint should be the one noted above
sudo pacman-key --add bluebox-archive-keyring.gpg
sudo pacman-key --lsign-key FINGERPRINT         # the fingerprint from the line above
sudo pacman -U https://www.zenwheel.com/software/bluebox/arch/bluebox-VERSION-1-x86_64.pkg.tar.zst
```

To install without trusting the key (only from a source you trust), turn
signature checking off for the one command instead:

```sh
sudo pacman -U --config <(sed 's/^SigLevel.*/SigLevel = Never/' /etc/pacman.conf) \
	https://www.zenwheel.com/software/bluebox/arch/bluebox-VERSION-1-x86_64.pkg.tar.zst
```

`apt update` refuses the repository if its signature doesn't match the key
(`BADSIG`, then "is not signed"). Updates come with `apt upgrade` as usual;
removing it is `sudo apt purge bluebox` and deleting the two files.

#### Tab completion

`bluebox completions bash`, `zsh` or `fish` prints the shell's completion
for `bluebox`: the commands and their options, the options' values
(`--depth 8`, `--appearance platinum` ...), files and folders where they
take them, `bluebox set`'s settings and their values, and the library's
programs and themes by name (`bluebox run Sim<Tab>`). Each system's has
only what its `bluebox` has. To use one by hand:

```sh
bluebox completions zsh > ~/.zfunc/_bluebox    # with fpath=(~/.zfunc $fpath) before compinit in ~/.zshrc
bluebox completions bash > ~/.local/share/bash-completion/completions/bluebox
bluebox completions fish > ~/.config/fish/completions/bluebox.fish
```

The programs' names come from the library's sidecars and are kept in
Blue Box's caches folder until a folder in the library changes, so a
large library answers at once after the first time. The Linux packages
install all three; on macOS, Install Command Line Tools links Blue Box.app's.

### Importing and running a program

Classic software usually comes as an archive or a disk image. Import it into
the library (`~/Library/Application Support/Blue Box/Library`, or set
`BLUEBOX_LIBRARY` to use another folder):

```sh
bluebox import "SimpleText.sit"     # .sit .sea .cpt .hqx .bin .zip, disk images (.img .dsk .dc42 .iso .toast .hfs .cdr .dmg .smi), any of them .gz or .bz2
bluebox import --password hunter2 "Secret.sit"   # an encrypted archive or ShrinkWrap image
bluebox apps                        # list what's in the library
```

Disk images are read by Blue Box itself, on macOS and Linux alike: Disk
Copy 4.2 images, and Disk Copy 5's compressed ones (type `dCmp`); Disk
Copy 6 (NDIF) images and self-mounting `.smi` images, stored,
ADC-compressed, in the compressions of Apple's own installer disks
(PlainTalk's and the like) and of DART, or in ShrinkWrap 3's own (its
StuffIt V2 and LZS chunks); UDIF `.dmg` images, whether stored, zlib
(UDZO), bzip2 (UDBZ), LZFSE (ULFO), LZMA (ULMO) or ADC (UDCO), old ones
with their tables in a resource fork too; DART images (`.dart`, or type
`DMdf`), stored, fast or best; and raw volumes, bare, behind an Apple
partition map, a GUID partition table or an unknown header. Inside are
HFS, HFS+ and MFS volumes. A volume whose catalog has a damaged node still
gives the files its sound nodes list. An image in parts (a segmented
`.dmg`, `Name.dmg` with `Name.002.dmgpart` and on, or Disk Copy 6's
segments) is read whole from any of its parts, the others found beside it
by what they say of themselves; a part missing is named. A Lisa's disk
(the Office System's, the Pascal Workshop's) has its files copied out as
plain data, to read: only the first ten runs of a file's blocks are found
without the disk's tags, which images seldom keep, and a file cut short is
named. What is not read is said: a disk of another computer's (an MS-DOS or
Apple II disk) is named for what it is.

Encrypted archives and images are read with their password. `--password`
gives it on the command line; otherwise, at a terminal, Blue Box asks for it
(a blank line skips, extracting whatever is not encrypted). A headless run
with no password does not block: it extracts an archive's unencrypted members
with a note, and fails a wholly-encrypted image with a clear message.

```sh
bluebox import --password hunter2 "Protected.cpt"   # Compact Pro, StuffIt, or a ShrinkWrap .img
bluebox run --password hunter2 "Protected.sit"      # run imports first, so --password works here too
```

For your own archives whose password you have forgotten, `--brute-force`
searches for it — but only for the genuinely weak formats, and never on the
default path:

- **Compact Pro** (`.cpt`): a short dictionary-and-digits-and-letters search,
  verified in process against the archive's own CRC-32 — Blue Box reads the
  Compact Pro catalog itself, since no build of `unar` (or any other tool)
  opens Compact Pro's encryption, and `lsar` does not even flag it. A
  candidate is accepted only when the bytes it produces check out, so a wrong
  password is never reported as right.
- **classic StuffIt** (`.sit` through StuffIt 5): a short
  dictionary-and-digits-and-letters search, verified with `unar`.
- **ShrinkWrap** `.img`/`.smi` images ("RSA Crypt"): a direct search of the
  40-bit RC4 key, with a disk's own HFS structure as the known plaintext. The
  key is 40 bits whatever the password, so the search is 2^40 keys — it runs
  on the GPU where one is present (Metal on macOS, an OpenGL compute shader on
  Linux) and otherwise on every processor, shows its progress, and stops on
  Ctrl-C.

`--brute-force-tries N` bounds how many passwords (or, for an image, keys) it
tries. StuffIt X (`.sitx`) uses real AES: it is refused with a message rather
than searched, because a search there would be futile.

`bluebox apps` also looks inside any disk image left in the library as a
file (a raw floppy, a Disk Copy image) and lists it when it holds a
program, reading it the same way; `bluebox run` on that image then starts
the program on it, offering a choice when it holds several.

Then run an application by name or path:

```sh
bluebox run SimpleText
bluebox run "Prince of Persia" --depth 8
```

`run` also accepts an archive directly; it imports it first.

Blue Box comes with no Apple programs: SimpleText, the Finder and the like
are your own copies, imported like any other. SimpleText is in a Mac OS
CD's Utilities folder (Mac OS 8.1's has it, and many program CDs and
installer disks carry a copy), so importing the CD lists it (`bluebox apps
| grep SimpleText`, or SimpleText in the shell's search field).

#### Getting software from the web

Get Software (the shell's File menu, Command-Shift-O on macOS and
Ctrl+Shift+O in the GTK shell, its status item or tray menu, or
`bluebox web`) is a web browser window for classic software sites:
Macintosh Garden and Macintosh Repository are on its start page and in its
Sites menu. It is a plain browser that you drive: Blue Box fetches nothing
you didn't click (neither site has an API, and the Garden's robots.txt asks
that nothing crawl it). The bar at the top shows where you are, the page's
host alone ("macintoshgarden.org") with a lock for https (an open one for
plain http); hover over it for the whole address. It isn't a field to type
in: to go to another address press Command-L (Ctrl+L), which asks for one,
or give it to `bluebox web`. Back and Forward are Command-[ and Command-],
Command-Left and Command-Right, or Control-Left and Control-Right on macOS
(the Go menu), and Alt+Left and Alt+Right or Ctrl+Left and Ctrl+Right on
Linux; in a text field of the page those keys still move through the text.
Command-Shift-O (Ctrl+Shift+O) in a Get Software window opens another,
and in a Blue Box Browser window opens one too (on Linux also its menu's
Get Software…); held down, it opens one.

```sh
bluebox web                                   # the start page
bluebox web macintoshgarden.org/games/marathon
```

When a link you click downloads an archive or a disk image (StuffIt,
Compact Pro, BinHex, MacBinary, zip, Disk Copy, DART, HFS, CD, `.smi` and `.dmg` images,
gzipped or not), it is imported into the library as `bluebox import` would
import it, and a row under the page says what came of it, with buttons to
open its programs or show it in the Blue Box Browser, and an × to close it.
Anything else (a PDF manual, a Windows file) is offered to your Downloads
folder. A download a page starts on its own, without your click, is asked
about first. Whichever button you press in a row (Open, Show in Blue Box
Browser, Save to Downloads, Discard, Download, Ignore, Cancel), the row goes
once it is done, and the line under the page says what came of a save.
Sign-ins and other cookies are kept for the next time, Blue Box's own,
apart from your desktop browser's: in `Web/Cookies.json` in Blue Box's
folder on macOS (readable only by you), and in `~/.local/share/bluebox/Web`
(WebKitGTK's files, its cache in `~/.cache/bluebox/Web`) on Linux. A site
whose certificate isn't valid doesn't load, and the window says why.

A site that asks for a user name and password itself (a server's Basic or
Digest sign-in, as some sites protect their downloads) is asked about in a
sheet over the window (a small window on Linux) that names the site and
the area it gave ("Members"); on plain http it says the password goes as
typed. Tick Remember this password to keep it: on macOS in your Keychain,
as an internet password for that site; on Linux in the desktop's keyring
(GNOME Keyring or KWallet, by the Secret Service), where WebKitGTK keeps
it. The next time the site gets it without asking; if it's refused you're
asked again, and unticking the box there forgets it (on macOS).

A download that breaks off keeps its row, with Resume: when the server
takes ranges only the rest is fetched (macOS keeps WebKit's resume data;
on Linux Blue Box asks for the rest itself, with the page's cookies and
sign-in, and If-Range so a file that changed on the server comes whole),
otherwise it says Try Again and downloads it all again. Cancel keeps what
came, so it can be resumed later from the Downloads list. Closing the
window while something downloads stops it the same way: it is in the list
as interrupted, with what came, to resume from there later.

The Downloads button (the arrow in a circle at the right of the bar) shows
the downloads so far beside the page, newest first, from run to run: each
one's name, what came of it (imported as which library entry, saved where,
discarded, failed and why, cancelled, interrupted), its site, when and how big. Open
opens an imported entry's program (or shows the entry, if it has none) or
a saved file; Show in Blue Box Browser and Show in Finder (Show in Folder
on Linux) show them; Resume goes on with a broken or cancelled one; the ×
takes one off the list and Clear empties it. The list is `Web/History.json`
in Blue Box's folder, readable only by you; what is kept to resume a
download (`Web/Resume`, and its bytes so far in `Web/Downloads`) goes once
it is done with or taken off the list, and anything left a day.

Some servers send their certificate without the intermediate one that
signed it (Macintosh Garden's does). macOS and desktop browsers fetch the
missing one from the address the certificate names for it; on Linux,
where WebKitGTK doesn't, Get Software does the same: it fetches the
intermediate (from http or https, small, within seconds, at most two
levels up), checks the whole chain against the system's trusted
authorities for that site, and loads the page only if it verifies with no
error at all. The intermediates are kept in `~/.local/share/bluebox/Web/Intermediates`,
so it is fetched once. On Linux it needs WebKitGTK 6.0, which the packages
bring (and they recommend GStreamer's bad plugins, without which WebKitGTK
logs at every page that `fakevideosink` and a WebVTT encoder are missing).

A program that says it needs another screen depth ("requires that the
main monitor be set to 256 colors") is started again at that depth, which
becomes its setting: headless, and in a window on macOS and Linux alike.

Every file in the library keeps its type, creator and resource fork in its
`._` sidecar, a file with only a data fork too (macOS's `unar` would leave
its type as an extended attribute, Linux's would drop it), so a library
copied to Linux, or anywhere else, works there as it did.

An installer (Apple's Installer, Installer VISE, StuffIt InstallerMaker)
installs into Blue Box's Macintosh HD, `~/Library/Application
Support/Blue Box/Macintosh HD`, and is told it runs on a Power Mac, so a
fat installer installs the PowerPC build: `bluebox run "Clarisworks 5.0
Install"` installs ClarisWorks 5 and its translators, and `bluebox run
"WebBuddy 2.002 PPC"` DataViz's Web Buddy. A disk image whose partition
map has no driver descriptor block (some CD images) imports too.

A desk accessory file (a Font/DA Mover suitcase) runs too, in a small host
of Blue Box's own with the file's desk accessories in its Apple menu. One
that lives in the background can become a menu bar application with
`install --background`; [The Talking Moose](#the-talking-moose) below
shows how.

Themes (Kaleidoscope schemes and Mac OS 8.5 theme files) import the same
way and are listed by `bluebox themes`; see [the screen and
windows](#the-screen-and-windows). Blue Box draws text with its own fonts,
look-alikes of the classic ones; `bluebox fonts import` copies the real
ones from a System disk image of your own into Blue Box's Fonts folder,
and every run uses them from then on:

```sh
bluebox fonts                                   # the fonts every run has
bluebox fonts import "System 7.5.3 Disk.img"    # raw, Disk Copy or .dmg, gzipped too
bluebox fonts import "Mac OS 8.1.iso"           # a CD image of Mac OS 8 or 8.1
bluebox fonts import ~/Classic/Fonts            # a folder of suitcases and font files
bluebox fonts import "My System"                # a System file: its fonts as one suitcase
```

The shell's File > Import Fonts… takes the same: a folder, a suitcase, a
System file, a disk image or an archive.

Mac OS 8's Chicago and Charcoal are TrueType alone, their bitmaps (Chicago
12, Geneva 9 and 12, Monaco 9) in the System file: the import puts each
of those strikes into its family's suitcase, so Chicago 12 is Apple's
bitmap; other sizes, and Charcoal, are drawn from the outlines (without
their hinting instructions, so small sizes are a little softer than on a
Mac).

PostScript Type 1 fonts work as they did with Adobe Type Manager: put a
font's suitcase (its bitmap sizes) and its printer font files (type
'LWFN', named like `HelveBol`) in the Fonts folder, and every size the
suitcase has no bitmap of is drawn from the Type 1 outlines, fitted to
the pixels by the font's hints; the sizes it has bitmaps of stay
bitmaps. Multiple Master fonts draw their default instance, or the
instance a family's name gives (`AdobeSerMM_790 100`), and a family's
own names for the Mac's characters (Zapf Dingbats' and Symbol's) are
used. The same fonts print from their outlines and are sent to a
LaserWriter (see [printing](#printing)):

```sh
cp -c "Illustrator 5.5/Disk 7/Fonts/"*Times* "Illustrator 5.5/Disk 7/Fonts/"._*Times* \
   ~/Library/"Application Support"/"Blue Box"/"Macintosh HD"/"System Folder"/Fonts/
```

### The shell

The shell is a window listing the library's applications (and those on
the classic Mac's disk) with their settings; Blue Box.app opens it, and so
does:

```sh
bluebox shell
```

Its sidebar has Defaults (the settings every application gets), the System
Folder and every application; its search field finds applications by name
or folder, and a folder's context menu moves the whole folder to the Trash.
A program's page launches it (Bring to Front when it is running, Resume… or
Start Fresh when it is hibernated), edits its settings (the same ones as
`bluebox set`, saying which come from the [compatibility
matrix](#known-programs-options-and-compatibility-reports)), and has Show in
Finder, Show in Blue Box Browser, Report Compatibility…, Export as App… and
Delete…. Drop archives or disk images on the window or the Dock icon, or
use Import…, to import them. Hibernated Snapshots… lists the [snapshots and
save points](#suspending-hibernating-and-save-points) kept, to resume, show
or throw away. A status item in the menu bar lists the running, suspended,
hibernated and recent programs, and stays when the window is closed.

On Linux `bluebox shell` is the same window in GTK 4 (the packages' "Blue
Box" in the applications menu opens it; [`bluebox install
--shell`](#on-linux-a-desktop-launcher) adds it for a build from source).
Its sidebar has Defaults, the System Folder, Screen Saver, Hibernated
Snapshots and the applications of the library and of Macintosh HD with
their own icons, marked when they are running, suspended or hibernated,
and a search field (Ctrl+F). A program's page has Launch (its own `bluebox
run`, in windows of its own, while the shell stays up; Ctrl+Return, or
double-click it in the sidebar), which is Suspend or Resume while it runs
and Resume when it is hibernated; Bring to Front and Hibernate while it
runs; Start Fresh and its snapshots (each to resume or move to the Trash)
when it is hibernated; Report Compatibility…; Delete… (to the Trash); and
the same settings as on macOS, saved to the same `Settings.json`. A row's
menu (right-click) has the same and Break into MacsBug and Show in Files
(the file manager selects it if it answers
`org.freedesktop.FileManager1`, as Files, Dolphin, Nemo, Thunar and Caja
do; otherwise its folder opens); a folder's menu moves the whole folder to
the Trash. Drop archives or disk images on the window, or use Import…
(Ctrl+O), to import them; Import Fonts from Disk Image… in the menu takes
the fonts of a System disk image, as `bluebox fonts import` does. The
Hibernated Snapshots page lists every snapshot kept, with its picture, to
resume, show or move to the Trash. The Screen Saver page runs the [After
Dark modules](#after-dark) found in the library and on
Macintosh HD in a window or over the whole display, one or those ticked
taking turns; its switch "Run the screen saver when the session is idle"
makes them [the desktop's screen saver](#after-dark) (its step 7),
after the delay chosen there. The window follows the library, the System Folder and the running
programs as they change (Refresh, Ctrl+R, reads them again); Ctrl+Q quits.
When a program launched from it ends other than by quitting, the status
bar says why in words: its stop ("Finder stopped: LoadSeg: cannot load
CODE 3", also said in an alert) or the run's own last message, rather than
an exit status.

A program started from the shell, from its desktop launcher or with
`bluebox run` in a window enters itself in the same list of running
programs as on macOS, so the shell sees it, and opening it again brings it
to the front (with the desktop's activation token, on Wayland and X11)
rather than starting another copy. Its window has the keys the host keeps
with Super in place of Control: Super+Alt+Ctrl+H hibernates it,
Super+Alt+Ctrl+S makes a save point and Super+Alt+Ctrl+R goes back to the
latest (as macOS's Control-Option-Command-S and R, the running program's
Make Save Point and Restore Save Point; "Saved" or "Restored" shows over
the window for a moment), and Super+Alt+Ctrl+D breaks into MacsBug (the
MacsBug window of [MacsBug and
lldb](#macsbug-and-lldb), when the developer tools are installed or its
`debugger` setting asks for it). Suspended, it is greyed, with Resume and
Hibernate over it; the keyboard is theirs (Tab between them, Return or
Space presses the one chosen, Resume at first), Escape resumes, and the
program sees none of those keys.

The shell window keeps the save point keys too, for the running program
whose page it shows: Super+Alt+Ctrl+S makes a save point of it and
Super+Alt+Ctrl+R goes back to the latest, the same as pressing them in the
program's own window ("Saved" or "Restored" shows over that window). This
matches macOS, where the running program owns Make Save Point and Restore
Save Point; select a running program first, or the status bar says so.

The shell also puts Blue Box in the desktop's tray (a StatusNotifierItem):
its menu is the macOS status item's, the running, suspended, hibernated and
recent programs, Open Blue Box, Hibernated Snapshots…, Import… and Quit
Blue Box, and closing the window leaves the shell there. KDE Plasma, Xfce,
Cinnamon, MATE, LXQt and Budgie show it; GNOME shows it with the
AppIndicator extension. Where nothing shows tray icons (GNOME as it comes,
a bare window manager) it does no harm: closing the window quits the
shell, as before. `BLUEBOX_NO_TRAY=1` leaves it out. Not on Linux: the
Blue Box Browser (yet), Export as App… and AppleScript (macOS's alone).

### Control panels, Startup Items and extensions

What an installer puts in the classic Mac's System Folder can be used from
the shell and the command line. A control panel, a background application
or a desk accessory file runs on its own, in a run of its own, like an
application: the shell's System Folder page has a Launch button for each,
and the library lists those found elsewhere. Chosen in any program's Apple
menu (the System Folder has a Control Panels submenu there, as System 7.5
had), it opens in a run of its own too.

```sh
bluebox run "Default Folder"               # by name, or "System Folder/Control Panels/Default Folder"
bluebox startup                      # what the Startup Items folder opens
bluebox startup run                  # open them now, each in its own run
bluebox startup on                   # and whenever the shell starts
bluebox extensions                   # extensions and control panels with startup code
bluebox extensions check "Default Folder"   # run its INITs alone: what it patches
bluebox set --default extensions "Default Folder"   # load it in every run
```

Extensions are not loaded unless chosen, since one that goes wrong stops
every program it is loaded into: `bluebox extensions check` runs each
one's startup code alone in a small program and names the traps it
patched, or says how it stopped. The System Folder page has a switch for
each extension (loaded in every run), and a Startup Items switch; a
program's own Folders and extensions settings choose them for that program.

### Where the library and disk are kept

The library and the classic Mac's disk (Macintosh HD) are in Blue Box's
data folder (`~/Library/Application Support/Blue Box`, on Linux
`~/.local/share/bluebox`) unless moved. `bluebox locations` shows where
they are, and moves one into another folder, on another disk if need be:
it is renamed on the same disk, otherwise copied, compared and only then
removed, and its old place becomes a link to the new. The shell's
Defaults › Locations does the same with Move…. Nothing moves while a
program runs; hibernated snapshots remember the old place, so moving the
disk with some kept needs `--force` (they may not resume after).

```sh
bluebox locations
bluebox locations disk /Volumes/Big/Blue\ Box
bluebox locations library ~/Documents/Classic
```

Folders of the host's can be granted to programs as disks of their own,
named for the folder, beside Macintosh HD, for every program or one
(the shell's Folders and extensions settings):

```sh
bluebox set --default folders ~/Documents/Classic,~/Downloads
bluebox set "ClarisWorks 4.0" folders ~/Writing
bluebox set --default folders none
```

## Running programs

### Run options

Some useful options for `run`:

| Option | |
|---|---|
| `--depth 1\|2\|4\|8\|16\|32` | Screen depth. Older games often want 8. |
| `--scale 1\|1.5\|2\|3` | Make classic windows bigger on modern displays. |
| `--ppc` / `--68k` | Choose the code to run in a fat application: PowerPC by default, or 68k (as `bluebox set <app> cpu 68040` does for one application). PowerPC-only applications always run PowerPC code. |
| `--power-mac` | Run a 68k program on a Power Mac: Gestalt says PowerPC, Mixed Mode and the Code Fragment Manager are there, and the PowerPC code of what it uses (components such as MacLinkPlus 9's Easy Open translator, fat extensions, code fragments) runs beside its 68k code, both processors in one run, as on a Power Mac; it sees what PowerPC programs see (Mac OS 9.2.2). The default, unless a 68k processor or a classic Mac is chosen (`--cpu`, `--machine`, `--68k`, or a program known to want one); `--no-power-mac` or `bluebox set <app> power-mac off` runs it on a 68k Mac (a Quadra). A resumed run is the kind of Mac it was. |
| `--powerpc g4\|g3` | The PowerPC processor: a G4 by default, with AltiVec (the vector unit), whose instructions the JIT translates to the host's own vector instructions, so G4 code (G4TimeDemo, SoundJam MP, PlayerPRO G4) takes its fast paths at speed; or a G3, without, for a program whose G4 path goes wrong (`bluebox set <app> powerpc g3`). |
| `--cpu 68000\|68020\|68030\|68040` | The processor a 68k program runs on: a Quadra 800's 68040 by default; a 68030, 68020 or 68000 for programs written for those (the 68000 takes address errors and has no 68020 instructions; the 68020 and 68030 have their instruction caches, and an odd PC is an address error from the 68020 on, as on the chips; the 68020 alone has the module call, CALLM and RTM). `--fpu none\|68881\|68882\|68040` chooses the FPU. Every model runs translated by the JIT, as fast as the default: a 68000's address errors and a 68020's or 68030's cache behave as in the interpreter (code a program changes without flushing the cache runs as the cache held it). |
| `--addressing 24\|32` | 24-bit addressing ignores the top byte of every address, as a Mac without 32-bit mode did. A 68k program not marked 32-bit clean gets it by default. |
| `--machine plus\|se\|classic\|macii` | Present a classic Mac: its processor (a 68000, or the Mac II's 68020 and 68881), 24-bit addressing, its memory map (a compact Mac's 4 MB with the 512×342 screen near the top of RAM and its chips at `$EFE1FE` and the rest; the Mac II's 8 MB, ROM at `$800000` and chips at `$F00000`), ROM and System 6.0.8. `--cpu`, `--fpu` and `--addressing` change the machine's own. A named machine runs with the JIT too (a timer or chip the program reads sees the time it would interpreted), e.g. `bluebox run "Crystal Quest 2.2" --machine plus`. A program that reads the input hardware itself finds the Plus's keyboard on the VIA's shift register and its mouse's quadrature lines on the SCC and VIA, and the SE's, Classic's and Mac II's keyboard and mouse on the Apple Desktop Bus through the VIA's ADB transceiver; on a Mac II, a program that sets the screen's colours or depth on the video card's own registers (the Bt453 colour table and the TFB's mode register in slot 9) changes them as the card's driver would. |
| `--timing fast\|accurate` | How fast a 68k program runs. Fast, the default, runs it at this Mac's speed (a 68000 is still a 68000: 24-bit, address errors, no 68020 instructions). Accurate gives it a compact Mac's speed: a 68000's clock cycles counted at 7.8336 MHz, QuickDraw's drawing taking ROM QuickDraw's time, and in a window no faster than that, for games that time themselves by the Plus or wait for nothing between frames (Down Hill Racer, Glypha 3.0 and Pararena 1.x get it unless a timing is chosen). It works on any 68k processor: on the default 68040 the program keeps its instruction set and takes a 68000's time (Pararena 1.3 plays as a Plus did, about 27 frames a second; for another such game, `bluebox set "Game" timing accurate`). PowerPC code has no cycle model, so accurate changes nothing for it. An accurately timed program is interpreted (the JIT counts no cycles); it runs no faster than a Plus then anyway. |
| `--appearance native\|bw\|platinum\|THEME` | The look: macOS window frames, System 7's black and white, Mac OS 8's Platinum, or a theme ([the screen and windows](#the-screen-and-windows)). |
| `--headless --screenshot out.png` | Run without a window and save the screen at the end ([headless runs](#headless-runs-and-scripted-input)). |
| `--background` | No Dock icon or menu bar: the program's menus are in a status item, its windows float over the desktop. |

`bluebox --help` lists every option; most can be remembered for a program
as [settings](#settings-for-one-program-or-all). Some more of them:

| Option | |
|---|---|
| `--new` | Start another copy. Otherwise a program already running comes to the front (resumed if suspended) and is given the documents, and a hibernated one is resumed. |
| `--fresh` | A hibernated program starts afresh, its snapshots kept (otherwise the run asks which snapshot to resume). |
| `--init FILE` | Run an INIT or extension's INIT resources before the program starts, as the Start Manager did (repeatable). |
| `--fonts FILE` | Also open a font suitcase (AppleDouble) for its fonts (repeatable). |
| `--gestalt sel=value` | Answer a Gestalt selector with another value, e.g. `--gestalt sysv=0x0755`. |
| `--lowmem NAME=V` | Set a low-memory setting: `DoubleTime`, `CaretTime`, `KeyThresh`, `KeyRepThresh` (ticks; windowed runs take these four from macOS), `SdVolume`, `MenuFlash`, `DlgFont`, `SysFontFam`, `ApFontID`, `ScrDmpEnb` or the parameter RAM copies (`SPVolCtl`, `SPClikCaret`, `SPKbd`, `SPMisc2`, `SPFont`, `SPAlarm`). |
| `--date D` | Start the machine's clock at D (`YYYY-MM-DD`, `YYYY-MM-DDTHH:MM:SS` or seconds since 1970) instead of today, for a program that reads the date or seeds its random numbers with it. |
| `--speech system\|avspeech\|speechd` | Speak through NSSpeechSynthesizer (the default) or AVSpeechSynthesizer; on Linux, `system` and `speechd` are speech-dispatcher. |
| `--jit` / `--no-jit` | Translate the program's code to the host's (the default) or interpret it; see [speed](#speed). |

### Settings for one program or all

`bluebox set` remembers settings for one application (by file name), and
`bluebox set --default` for every application without its own; every run of
it uses them, installed bundles too, and the shell's settings window edits
the same ones. `bluebox set <app>` with no setting shows them, and a
setting's value `default` forgets it:

```sh
bluebox set "Star Chaos" depth 8           # a game that wants 256 colours
bluebox set --default scale 2              # every classic window twice the size
bluebox set "Star Chaos" depth default
bluebox set "Star Chaos"                   # show them
bluebox set --list                         # every setting and the values it takes
```

On Linux the settings only macOS's host can do are refused, saying why:
`camera`, `appletalk bridge:IF` and
`printer airprint:NAME`. `bluebox set
--list`, tab completion and the GTK shell's settings window list only
Linux's. One a macOS home stored (a shared home folder, a copied
`Settings.json`) is shown as not used and ignored, and `default` still
forgets it.

| Settings | What they are |
|---|---|
| `depth`, `scale`, `appearance`, `highlight`, `display`, `screen`, `native-dialogs`, `stdfile` | [The screen and windows](#the-screen-and-windows) |
| `cpu`, `powerpc`, `power-mac`, `fpu`, `addressing`, `timing`, `jit` | The processor ([run options](#run-options), [speed](#speed)) |
| `system`, `carbonlib`, `quicktime` | [The versions a program sees](#the-versions-a-program-sees) |
| `extensions`, `shared-heap` | [Programs side by side](#apples-finder-and-programs-side-by-side) |
| `grace-area` | [Finding what damages a heap](#finding-what-damages-a-heap) |
| `rave-engine`, `camera` | [3D and games](#3d-and-games), [video capture](#quicktime) |
| `speech-voices` | [Sound, speech and MIDI](#sound-speech-and-midi) |
| `appletalk`, `appletalk-zone`, `appleshare`, `modem-port`, `printer-port` | [Networks](#networks-appletalk-file-servers-serial-ports-and-the-internet) |
| `printer`, `print-driver`, `print-folder`, `user-name` | [Printing](#printing) and the Chooser |
| `real-name`, `email`, `organization`, `mail-account`, `smtp-host`, `news-host`, `home-page`, `search-page`, `http-proxy`, `ftp-proxy`, `gopher-proxy`, `socks`, `no-proxy`, `passive-ftp` | [Internet Config](#internet-config-name-servers-and-proxies) |
| `keep-snapshots`, `keep-save-points` | [Hibernating and save points](#suspending-hibernating-and-save-points) |
| `debugger` | [MacsBug](#macsbug-and-lldb) |

#### Known programs' options and compatibility reports

Some programs need a value of an option other than the default: a game that
refuses millions of colours, one written for a Mac Plus's screen or speed,
a fat application whose PowerPC code fails where its 68k code runs (it gets
a 68040, as `bluebox set <app> cpu 68040` gives).  Sierra's AGI games draw
into the screen themselves: King's Quest III, King's Quest II, Police Quest
and Space Quest II run in 16 colours with 32-bit addressing (they draw in
colour only on a screen in a card's slot space), the 1987 King's Quest,
Space Quest and Leisure Suit Larry in black and white on the Plus's screen;
`bluebox set "King's Quest III" depth 1` plays it in black and white.
Blue Box keeps a compatibility matrix of the ones it knows, by creator and
version (the `'vers' 1` resource's; "any" for every version), and they get
that value with no setting; their own setting or the run's option still wins.
`bluebox compat-matrix` prints it (`bluebox compat-matrix <app>` one
program's rows), and [docs/OPTIONS.md](docs/OPTIONS.md) is made from it.
`bluebox set <app>` and the shell's settings say when a value comes from the
matrix ("known for Prince of Persia").

A program the matrix doesn't know that stops for want of another value says
which when the run ends, on the terminal and in `~/Library/Logs/Blue Box/Blue
Box.log`, e.g. ``hint: it asked for depth 8 at 32; try `bluebox set "Spectre"
depth 8` `` (today the depth alerts; other detectors use the same helper).

To report what a program needs:

```sh
bluebox report "Some Game" depth 8 --why "says it needs 256 colours"  # prints the report
bluebox report "Some Game" depth 8 --why "..." --submit              # opens it as a GitHub issue
```

The report is JSON: the program's name, creator, type and version, the option,
value and reason, Blue Box's version, the machine options it runs with and
where each comes from, and its last stop and hint, with the matrix row it
makes. `--submit` opens a new issue on github.com/zenwheel/bluebox, prefilled
from the compat-report form, in your browser for you to review and submit;
Blue Box sends nothing itself. Only the program's identity, its machine
options and what you write go in: no file paths, user or host names, or
machine identifiers. The shell's Report Compatibility… button on a program's
page does the same (choose the option and value on the form).

### The screen and windows

A program's windows are rootless by default: each is a macOS window, and
the program's menu bar is the host's. A program that wants the whole screen
(a game that covers it with a window or draws outside its windows) goes
there: the Mac screen over the display under macOS's menu bar. That is
then remembered as its display setting, `whole`, and its next run opens
there from the start; `bluebox set <app> display whole` does the same for
any program, and `display rootless` keeps one rootless. `--screen-window`
(or `bluebox set <app> display screen`) shows the whole classic screen,
with its own menu bar, in one window instead, and `--screen WxH` sizes
that screen; a game known to need a 13-inch monitor's 640x480 gets that.

```sh
bluebox set "Pararena 1.3" display whole     # on the whole screen from the start
bluebox set "Pararena 1.3" display default   # rootless until it wants the whole screen
```

Before this, a program that went to the whole screen was remembered as
`display screen` (the screen in a window); a setting can't say whether it
was remembered or chosen, so it stays as it is: `bluebox set <app> display
whole` (or `default`, to have it remembered again) changes it. `--scale 1.5`, `2` or `3` (the `scale`
setting) makes classic windows bigger on modern displays, on Linux as on
macOS. 2 and 3 are whole pixels; at 1.5 (and on a desktop scaled by a
fraction, such as GNOME's 125%) the GPU draws each Mac pixel as a sharp
square at the display's own pixels, and without the GPU (below) the
nearest pixel is taken, so the squares alternate between one and two
display pixels.

```sh
bluebox run ~/Apps/TeachText --scale 1.5
bluebox set --default scale 1.5
```

Menus taller than the screen (a Font menu with a large Fonts folder) end at
the screen's bottom with an arrow there, and scroll while the mouse rests
on the arrow (or below it), as System 7's did; once scrolled, an arrow at
the top scrolls them back. Pop-up menus taller than the screen fill it,
the item they were opened at still under the mouse.

The look is the `appearance` setting, or `--appearance` for one run:
`native` (macOS window frames, the default rootless), `bw` (System 7's
black and white, the default for the whole screen), `platinum` (Mac OS 8's
look, drawn with no theme file; Mac OS 8's and 9's Finders get it), or a
theme: a Kaleidoscope scheme or Mac OS 8.5 theme file, an archive of them
(`"Themes.sit:Name"` picks one), or the name of one imported. Themes use a
32-bit screen. `highlight` is the highlight colour: `host` (the default:
macOS's selection colour; on Linux the desktop's accent colour, GNOME's
Appearance setting read through the settings portal, lightened as a
selection is, and followed as it changes; Mac OS's lavender where the
desktop has none) or `#RRGGBB`.

```sh
bluebox themes                                  # the themes imported
bluebox run SimpleText --appearance platinum
bluebox set SimpleText appearance "Hi-Tech"     # an imported theme, by name
bluebox set --default highlight "#CCCCFF"
bluebox themes --render "Hi-Tech" hitech.png    # a theme's parts, drawn off-screen
```

Rootless, the Mac screen is the size of the display. A game that redraws the
whole screen on a large display redraws millions of pixels a frame; `bluebox
set <app> screen 1024x768` gives it a period screen instead: its windows are
placed under the menu bar as usual, and when it takes the whole screen the
screen is scaled up to fill the display, with black around it (`--screen
1024x768 --rootless` does the same for one run). A program that takes the
whole screen for the first time gets `screen 1024x768` from its next run
(with `display whole`);
`screen display` keeps the display's size, `screen default` forgets it.

Rootless, a window dragged by its title bar (a program's or a desk
accessory's, such as the Calculator or Key Caps over a document) moves with
the pointer, also in a program that drags its windows itself to keep its
palettes in front (BBEdit Lite 4.6, PowerPlant's and the floating-window
libraries' programs), and the windows behind it show their own contents where it
was, during the drag and after the drop until their programs have drawn
them again. With the whole screen in a window the drag shows the Mac's gray
outline, and the screen changes at the drop only once what the move
uncovered is drawn. Nothing changes for the program: it sees the same
screen, update events and regions as before.

A program's alerts (`Alert`, `StopAlert`, `NoteAlert`, `CautionAlert`,
`StandardAlert`) are the host's own alerts, with ParamText's strings in
their text. So are its own modal dialogs that only say something, the
"Save changes?" and about boxes: a dialog `ModalDialog` runs (or a
movable modal one in the program's own `DialogSelect` loop) made of push
buttons, static text, icons and a picture, nothing else, shows as a host
alert, its icon and picture with it, and the button clicked is the item
`ModalDialog` returns. The program's own dialog box never shows: the
screen stays as it was under it, and the windows behind look as they did
before it came, whether or not the program draws them again. Its keys are the dialog's: Return presses the
default button only when the dialog takes Return, Escape and
Command-period the cancel button only when it has one, and a letter its
filter takes (`D` for Don't Save) presses that button. Anything the
host's alert would leave out keeps the dialog as the program draws it:
edit text, check boxes and other controls, user items (but a ring around a
button), text laid out side by side (a table of scores), a picture to
click, a dimmed button, a time-out, something the program drew in the
dialog, or a filter procedure that draws, ends the dialog by itself or
takes keys other than its buttons' (Blue Box tries the filter out first,
its drawing kept off the screen). A dialog the program reads or changes after the host
showed it (`GetDialogItem`, `SetDialogItemText`, `HideDialogItem` ...)
comes back as itself and stays a dialog, as does one the program keeps
coming straight back to. `bluebox set <app> native-dialogs off` keeps all
of a program's dialogs as it draws them (alerts stay the host's); headless
runs always do.

```sh
bluebox set "Some Program" native-dialogs off    # its own dialogs as it draws them
```

Open and Save dialogs are the host's panels for a program that only asks
for a file. A program that reaches into the dialog (a dialog hook, a
filter that sees its keys and clicks, its own items in `CustomGetFile`,
`CustomPutFile`, `SFPGetFile` or `SFPPutFile`) gets System 7's own
Standard File dialog instead, drawn in the machine by the Dialog
Manager: the file list with its icons and type-ahead, the folder pop-up,
Desktop, Eject and New Folder, the replace and new-folder dialogs, and
every pseudo-item a hook is given (first and last call, null events,
rebuilding the list, opening a folder, the selection changed ...).
`bluebox set <app> stdfile classic` gives a program the classic dialogs
always, `native` the host's always, `auto` (the default) as above.
Headless runs answer either with `--file-answer` and the walk's answers.
In the classic dialog, Eject (or Command-E) puts away the disk it is in, or
the volume selected on the Desktop, as the Finder's Eject does: it is
enabled for a mounted disk image, CD or floppy, and dimmed for the startup
disk and AppleShare volumes; the dialog then shows the startup disk. The
old forms' Drive button (and Command-Left and Right) goes round the
volumes in the order of their drives, back to the first after the last,
and is dimmed when there is only one volume. Balloon help's item (3) is
System 7's invisible help item; nothing of it is drawn, and balloons are
not shown.

```sh
bluebox set "Some Program" stdfile classic    # System 7's Open and Save dialogs in the machine
```

### Keys the host keeps

Command keys go to the program, as on a Mac, Command-Q too. The host keeps
a few, in a window, in the whole screen and rootless:

| Keys | |
|---|---|
| Command-Option-Q | Force Quit, for a program that ignores Command-Q. |
| Command-H, Command-Option-H | Hide and Hide Others, unless the program has a Command-H item of its own. |
| Control-Option-Command-H | Hibernate: save the program to disk and quit; opening it again resumes it where it was. It works when the program hides the menu bar or reads the keyboard itself (a game); when the program can't be saved, an alert says why. |
| Control-Option-Command-S | Make Save Point: save the program where it is and go on, as a game's quick save. Nothing quits or pauses for more than a moment; its sound plays on and its network connections stay open. "Saved" shows over its window. |
| Control-Option-Command-R | Restore Save Point: go back to the latest save point at once, in the same windows, without asking, as a game's quick load. Its sound and connections are those of the save point's moment (a connection is over, as after resuming), and the notifications it posted after the save point are taken back. "Restored" shows over its window. |
| Control-Option-Command-D | Break into MacsBug, when the Debug menu is there (see [MacsBug](#macsbug-and-lldb)). |

On Linux, where the Super key is Control, the save point keys are
Super+Alt+Ctrl+S and Super+Alt+Ctrl+R; "Saved" or "Restored" shows for a
moment over the program's front window.

### Suspending, hibernating and save points

Suspend, in a program's application menu (or a background program's status
item menu, or the shell), holds it still: no instruction runs, and its
clock, sound and voices stand still until Resume, so the program finds no
jump when it goes on. Meanwhile its windows are greyed, with Resume,
Hibernate and Hide over each.

Hibernate, beside it (Control-Option-Command-H), saves the program to a
snapshot in `~/Library/Application Support/Blue Box/Hibernated` and quits
it; opening the program again (from its bundle, the shell or `bluebox run`)
offers its snapshots, to resume it where it was (`--fresh` starts afresh,
keeping them). A program that can't be
saved (one with a network connection open, say) is told so in an alert and
goes on. A snapshot resumes in any build of Blue Box whose saved state
has the same shape (`bluebox fingerprint <snapshot>` says whether it does).

```sh
bluebox snapshots                              # the snapshots kept, with their paths
bluebox resume "SimpleText 2026-11-28 10.15.00.bbhib"
bluebox snapshots thumbnail "SimpleText 2026-11-28 10.15.00.bbhib" screen.png
bluebox snapshots delete SimpleText            # a program's, to the Trash (--permanently: at once)
bluebox run SimpleText --headless --hibernate-at 50000000   # save a headless run
bluebox run SimpleText --headless --resume     # and go on from it
```

Snapshots are named for the program and the time they were saved. On
Linux the Trash is the desktop's, as the freedesktop.org Trash
specification has it (`~/.local/share/Trash`, or `$XDG_DATA_HOME/Trash`; a
snapshot on another disk goes to that disk's own `.Trash-UID`), so the file
manager puts it back.

Make Save Point and Restore Save Point are also in the application menu
after Hibernate (not in a background program's status item menu). Opening a program offers its save points beside its
hibernated snapshots; it keeps its newest five of each, apart
(`bluebox set <app> keep-save-points N`, `keep-snapshots N`). A headless run
takes `savepoint` and `restore` in `--keys`, and `--savepoint-check` says
whether the machine put back is the one saved.

### Older Macs: System 6, floppies and control panels

`--machine plus`, `se`, `classic` or `macii` (see [run options](#run-options))
runs a program on a compact Mac or a Mac II with System 6.0.8, for programs
that address the screen, the sound buffer or the chips themselves, need
24-bit addressing or a 68000, or time themselves by the Plus (with
`--timing accurate`). Programs known to need one get it from the
[matrix](#known-programs-options-and-compatibility-reports).

A floppy disk's image (a 400K or 800K sector dump such as an MFS `.dsk`
from 1985, or a Disk Copy 4.2 image with its tags) is kept with the
volume it imports as, and a program run from it finds that disk in the
floppy drive and its volume on the internal drive (drive 1), as when the
Mac started from it, so a key-disk check that reads the disk's sectors and their
tags through the Sony driver, or the disk's GCR tracks through the floppy
chip (the IWM) at the drive's speed, passes as it did with the original
in the drive (`--floppy IMAGE` puts another image there). A program that
writes the disk through the IWM itself (its own disk routines, a copy
program) has the sectors it writes put into the image, as the Sony
driver's writes are (in memory, for the run):

```sh
bluebox run "Alternate Reality.image" --machine plus
bluebox run Baron.dsk --app Baron --machine plus
```

A copy that only kept the sectors can't pass a check that reads the
original's track layout itself (Alternate Reality's second one does).

A control panel file (a cdev, such as System 6.0.8's General, Mouse or
Sound) runs on its own in a window, as the Control Panel showed it: its
buttons, lists and sliders work. The Sound control panel lists the alert
sounds and the microphone; the sound chosen there is the alert sound,
the same one SimpleSound chooses:

```sh
bluebox run "System Folder/Sound" --machine plus
```

### The versions a program sees

PowerPC programs see Mac OS 9.2.2, CarbonLib 1.6 and QuickTime 4.1.2; 68k
programs see System 7.1. A program that refuses those can be told another
(and names the setting to try when it stops):

```sh
bluebox set "Some Program" system 8.6        # 6.0 to 9.2.2
bluebox set "Some Program" carbonlib 1.4     # 1.0 to 1.6
bluebox set "Beyond The Wall" quicktime 2.5  # 1.0 to 4.1.2
```

#### Carbon programs made for Mac OS X

Some Carbon programs of the time came in a copy for Mac OS 9 and one for
Mac OS X, and the Mac OS X one refuses anything older ("requires Mac OS X").
Many of them use only calls CarbonLib has, and run when told they are on
Mac OS X: `bluebox set <app> system 10.1` (10.0 to 10.4.9 can be said).
The matrix does it for those known to run (BBEdit Lite 6.1 for OS X,
GestLabXCapt, PcConverter X), and one that refuses names the setting when
it stops. Those that load Mac OS X's own frameworks (Mach-O code, through
the system's Frameworks folder) still can't run.

### Speed

The 68k and PowerPC code is translated to the host's own by a JIT (on
arm64, and on x86-64: Intel Macs and Linux), on by default (`--no-jit`, `BLUEBOX_JIT=0` or `bluebox set <app>
jit off` interprets it). Translations are kept in
`~/Library/Caches/Blue Box/JIT` between runs (`--jit-cache DIR` keeps them
elsewhere, `--no-jit-cache` not at all), and found by the code itself
wherever it loads. `bluebox pretranslate` translates a program ahead of its
first run, as `install --pretranslate` does:

```sh
bluebox pretranslate "Bugdom"
```

On x86-64 the translators' arm64 is turned into x86-64 as each block is
installed, AltiVec's vector instructions into SSE2, or SSSE3, SSE4.1, FMA3
and AVX2 where the processor has them, and the integer code takes BMI2's
shifts (which leave the flags alone), movbe for the guest's big-endian
loads and stores, and sahf where it has those; a block with something that
step doesn't know runs in the interpreter, as do blocks with fused
multiply-adds on a processor without FMA3 or with rounding on one without
SSE4.1 (a block whose vector instructions it can't take runs them in the
interpreter and the rest translated). `BLUEBOX_JIT_X64_DEBUG=1` prints why a block was
left to the interpreter, `BLUEBOX_JIT_X64_OFF=fma,sse4` acts as if the
processor lacked those (also `ssse3`, `avx2`, `bmi2`, `movbe`, `lahf`,
and `vec` for no vector lowering at all), and `BLUEBOX_JIT_X64_DUMP=FILE` writes each block's
arm64 and x86-64 (for `capstone`):

```sh
BLUEBOX_JIT_X64_OFF=ssse3,fma bluebox run "G4TimeDemo"   # SSE2 only
```

A program waiting for an event by spinning is noticed and lets the host
sleep, a program drawing faster than the display's 60 frames a second
waits for the next refresh (a key or a click ends the wait, moving the
mouse doesn't, so a game steered by the mouse such as Pararena keeps its
speed while it is played), and a run whose windows are unseen (minimized,
hidden, covered; on Linux minimized, or suspended by a Wayland compositor
such as GNOME's) uses at most a tenth of the host, behind another
application's windows half; its clock, sound and timers go on.

### Headless runs and scripted input

`--headless` runs a program without a window, on a clock of its own (ten
million instructions a second, so a run repeats exactly; `--realtime`
follows real time instead, for networked copies that must agree), and
`--screenshot out.png` saves the screen at the end. `--keys` scripts the
input, comma separated:

| Step | |
|---|---|
| `wait:N`, `at:N` | Wait N instructions; the steps after `at:N` start N instructions after the start. In a window, `wait:N` is N/1000 ms. |
| `text:abc`, `return`, `tab`, `cmd-x`, a key alone (`b`, `escape`, `f5`, `left`, `kp5` ...) | Type. |
| `keydown:K`, `keyup:K` | Press or let go of a key; `shift`, `option`, `control`, `command` or `capslock` held for what follows. |
| `menu:ID/item` | Choose a menu item, e.g. `menu:128/1`. |
| `click:x/y`, `down:x/y`, `move:x/y`, `up:x/y`, `drag:x1/y1/x2/y2`, `wheel:x/y/n`, `hwheel:x/y/n` | The mouse and the scroll wheel. |
| `rclick:x/y`, `rdown:x/y`, `rup:x/y` | The right (secondary) button: a Control-click, e.g. `rclick:978/110` for the Finder's contextual menu. |
| `snap:F.png` | Save the screen. |
| `snap:wins:P` | With `--rootless`: save each window as a rootless host shows it (its parts under windows in front as it drew them) to P-0.png (the front one), P-1.png ... |
| `sync`, `pace:N` | Wake a program sleeping until the next input; `pace:N` does so every N instructions in the waits after it. |
| `pause:N` | Suspend the program for N ms of real time. |
| `savepoint`, `restore` | Make a save point, go back to it. |
| `debug` | Break into MacsBug. |

`--file-answer PATH` answers the next open or save dialog with a host path
without showing a panel (repeatable, in order), `--print-to out.pdf` prints
to a file, and `--date` fixes the date. `--sound record:FILE` writes a line
to FILE for each sound the program plays (its time, channel and the
samples' hash) and `--speech record:FILE` one for each thing it asks to
say, with nothing heard; `--sound wav:FILE` mixes the sampled sound the
program plays (not its music) into a WAV file, 44.1 kHz stereo from the
start of the run, written as it ends, to listen to or compare; `--sound
offline` renders a headless run's sound through the host's engines with no
output device; `--sound host` plays it on the host's output as a windowed
run would, the run's clock then following real time (on Linux through
PipeWire, where the default input is the program's microphone too).

```sh
bluebox run SimpleText demo-normal.mov --headless --max 600000000 \
    --keys "wait:30000000,click:48/527" --sound wav:/tmp/demo.wav   # Play, 57 s of the movie's sound
bluebox run SimpleText --headless --keys "wait:20000000,text:Hello,cmd-s,wait:5000000,snap:hello.png" \
    --file-answer /tmp/Hello
```

### Making a Mac application of a program

To make a macOS application for a program in `~/Applications/Blue Box`, with its
Finder icon and with document drag and drop:

```sh
bluebox install SimpleText
```

The bundle `install` makes leans on Blue Box and the library staying where
they are. `install --standalone` (in `~/Applications/Blue Box`, or `--to`
a folder) and `export` (the same bundle, made in the current folder by
default) make one that stands alone: a Mac application that
runs the program on a Mac without Blue Box, to move, copy anywhere or give
away (when its licence lets you). Inside it are its own Blue Box (without
the updater), the program with both forks (as AppleDouble files) and the
folder it sits in (its data files, or a CD's contents), the fonts,
extensions and Apple menu items of Blue Box's System Folder, the program's
settings (less what belongs to you or this Mac: your name, Internet
identity, file servers) and theme, its icon, name and document types.
Nothing is ever written into it, so its signature stays valid: the first
time it opens, the program's folder is copied to
`~/Library/Application Support/<bundle id>`, and its System Folder,
preferences, saved documents, hibernated snapshots and settings changes
live there, kept across launches wherever the application is moved;
translations go to `~/Library/Caches/<bundle id>`. Its name is the one in
the Dock and the menu bar, documents dropped on it open in the program,
and `--pretranslate` translates its code ahead of the first launch. The
shell's Export as App… does the same:

```sh
bluebox install --standalone SimpleText
bluebox export SimpleText --to ~/Desktop
```

The program's folder is carried as AppleDouble files whose sidecars are
named `.ad_` so zipping keeps them. With `--as-image` (also a checkbox in
Export as App…) it is carried as one file instead, `Program.hfs`: an HFS
disk holding every fork and the Finder's information of every file, which a
zip, a file server or a copy to a non-Mac disk can't part from the file.
The first launch opens the disk and copies its files to Application
Support as above (the image is only read, so the signature stays valid):

```sh
bluebox export SimpleText --to ~/Desktop --as-image
```

HFS limits apply to an image: names of at most 31 characters (the export
says which one is longer) and 2 GB. A program that came from a disk image or CD
carries that disk's files, in either form.

It prints whether the bundle refers to anything outside itself (it
shouldn't: only macOS's own libraries; with `--as-image` it also checks
that the image is inside and opens). Playing QuickTime movies our
decoders don't handle still needs VLC on that Mac, as it does here.

Signing: a standalone bundle is signed ad hoc by default, which opens on
this Mac and, on another, once Gatekeeper's warning is answered (Control-click
→ Open, or System Settings → Privacy & Security → Open Anyway). To hand it to
others without the warning, sign it with a Developer ID Application
certificate from the Apple Developer Program and have Apple notarize it:

```sh
# once: keep your notary credentials in the keychain
xcrun notarytool store-credentials bluebox-notary --apple-id you@example.com --team-id TEAMID
# then: sign with the Developer ID, notarize and staple the ticket
bluebox install --standalone SimpleText --sign "Developer ID Application: Your Name (TEAMID)" \
    --notarize bluebox-notary
```

That needs Apple's Command Line Tools (`xcode-select --install`) for
notarytool and stapler; Blue Box never asks for them itself. The bundle
is signed from the inside out with the hardened runtime and Blue Box's
entitlements (the translators' JIT, the microphone and camera, Apple
events), checked with `codesign --verify --deep --strict`, zipped with
`ditto`, sent with `notarytool submit --wait` and stapled.

To check an exported application on a second Mac (one with no Blue Box and
no developer tools): zip it on this Mac with Finder's Compress (or
`ditto -c -k --keepParent "Name.app" Name.zip`), copy the zip over, double-click
it to unzip, drag the application to Applications or the Desktop and open it.
If it is ad hoc signed, Gatekeeper says it can't be checked: Control-click →
Open → Open (or System Settings → Privacy & Security → Open Anyway); a
notarized one opens without that. It should show its own icon and name in
the Dock and the menu bar, open a document dropped on its icon, and keep
what the program saves (preferences, saved files) across quitting and
opening again. Its files are in `~/Library/Application Support/<bundle id>`
(the id is printed by `bluebox export`); delete that folder to start fresh.

#### On Linux: a desktop launcher

On Linux `bluebox install` makes the program one of the desktop's
applications instead, in the XDG data folder (`$XDG_DATA_HOME`, by default
`~/.local/share`; `--to` another): a desktop entry
`applications/local.bluebox.<name>.desktop` that runs `bluebox run` with the
program (and the files opened with it), its Finder icon as PNGs in
`icons/hicolor` (16 and 32 pixels as drawn, 48 to 256 blown up by whole
pixels), and its document types as MIME types in `mime/packages`, each with
its document icon; then `update-desktop-database`, `update-mime-database`
and `gtk-update-icon-cache`, where the host has them. A classic document's
type is in its `._` sidecar, which the desktop doesn't read, so the
program's types are its own (`application/x-bluebox-<creator>-<type>`), and
the launcher also takes the host's types for the ones it has: a program
whose documents are `TEXT` is offered for text files. Its windows carry the
launcher's ID, so the dock shows them under its icon, whether it was opened
from the launcher or from the shell; a program with no launcher shows as
"Blue Box", with Blue Box's icon. `--name` and `--force`
work as on macOS; `--remove` takes it all away again:

```sh
bluebox install SimpleText              # ~/.local/share/applications/local.bluebox.simpletext.desktop
bluebox install --remove SimpleText
```

`bluebox install --shell` puts the shell itself in the applications menu,
for a Blue Box built from its source rather than installed as a package
(the packages have their own): the "Blue Box" entry
`applications/local.bluebox.Shell.desktop`, running this `bluebox shell`,
with Blue Box's icon in `icons/hicolor/scalable/apps`. `--remove` takes it
away again:

```sh
bluebox install --shell                 # ~/.local/share/applications/local.bluebox.Shell.desktop
bluebox install --shell --remove
```

## The classic Mac

### The Apple menu

Every program's Apple menu also has Blue Box's own versions of System
7.5's Apple menu items, written from scratch, which open in the program's
own window layer as desk accessories did: Alarm Clock, Calculator, the
Chooser, Jigsaw Puzzle (the world map, or the picture on the Clipboard),
Key Caps (the font and keyboard layout in use, with Option and the dead
keys), Note Pad (its Note menu has New Note, Command-N, for a blank note
after the one shown; Delete Note, which asks first; Go To Note… to jump to
a numbered note; and Preferences… for the font and size the notes are
shown in), Scrapbook, SimpleSound (the alert sound; Add… records
one when Blue Box has a microphone, and the recording goes into the
System file, so every program's sound lists offer it) and Stickies (its close box asks
whether to save a note's text as a file first; Option-click throws the
note away at once; its Note menu has Find… and Find Again, Command-F
and Command-G, which look through all the notes, and Import Text… and
Export Text…, which make a note from a text file and save the front
note as one). They are files in the
System Folder's Apple Menu Items, put there the first time a program's
Apple menu is made; throw one away and it stays away. What they keep goes
in the System Folder (Note Pad File, Scrapbook File, and System Additions:
what has been added to the System file) and its Preferences
folder (Stickies file, Alert Sounds, Alarm Clock Prefs). Note Pad File,
Scrapbook File and Stickies file are in System 7.5's own formats, so the
ones from an old Mac's System Folder open here (copy them into Blue Box's
System Folder and its Preferences), and Blue Box's open in a real System
7.5; the windows are drawn to look like 7.5's. The program's
Edit menu and Close work on the one in front; a program with no Edit
menu of its own (StuffIt Expander has only File) gets one while an Apple
menu item is in front, as System 7's DA Handler had, so Undo, Cut, Copy,
Paste, Clear and Select All work from it and with Command-Z, X, C, V and
A (Note Pad and Stickies undo the last change; Undo again redoes it). As with System 7.5's Apple
Menu Options, each item has its small icon beside it, and a folder in
Apple Menu Items is a submenu of what is in it (the Scripts submenu,
under [AppleScript](#applescript-inside-blue-box), is one); choosing an item there opens
it. The alarm set in the Alarm
Clock is the System's (parameter RAM's, which programs can set too): it
goes off in whatever program is running when its time comes, with the
alert sound and a notice, whether or not the Alarm Clock is open.

### Apple's Finder and programs side by side

Apple's own Finder runs from your own copy (System 7.1's, Mac OS 7.6's and
7.6.1's (Finder 7.5.6), or Mac OS 8.0's, 8.1's or 9.1's PowerPC one) as the
desktop of a whole-screen run. Mac OS 7.6.1's CD has a System Folder with
its Finder; on Mac OS 7.6's own disks the Finder is inside the Installer's
Tome, and its Disk Tools floppies' Finders (7.1.1 and 7.5.6) run, as does
System 7.5's Disk Tools Finder:

```sh
bluebox run "/path/to/System Folder/Finder"
```

The Disk Tools floppies' own Finders run too, such as the "Finder PPC" on
Mac OS 8.1's CD (Disk Tools Images, Disk Tools PPC), which loads and
decompresses its segments itself with the System's 'dcmp' 0:

```sh
bluebox import "Mac OS 8.1.iso"
bluebox run "$HOME/Library/Application Support/Blue Box/Library/Mac OS 8.1/Mac OS 8.1/Disk Tools Images/Disk Tools PPC/System Folder/Finder PPC"
```

It opens folders, copies, renames, trashes and launches programs as runs of
their own; in Mac OS 8's and 9's, icons dragged on the desktop move, and
dropped on the Trash or a disk they go there. Folder windows keep their places and views, and those open at
Shut Down open again next time (kept in Blue Box's catalog beside
Macintosh HD, as the Finder writes them). Special's Shut Down ends the
run quietly once the other programs have quit, and Restart starts the
Finder again as a new run, in every one of these Finders. A Finder's run puts a link to the
Finder in Blue Box's System Folder, and stand-ins for the extensions Mac OS
8's Finder checks for at Shut Down (Appearance Extension, Text Encoding
Converter) and the System file, which Blue Box has built in (the empty
`System` there stands for Blue Box's own; Mac OS 8 badges the System
Folder from it). A disk mounted while the Finder runs (a disk image a
program's driver serves, an AppleShare volume from the Chooser) shows on
its desktop at once, and the Finder is asked before a volume is ejected or
put away, so it can close what it has open there or say it is busy with
it. Get Info's Locked is the host
file's own lock (Locked in the macOS Finder too; on Linux, which has no
such flag, a bit in the file's `._` sidecar), the label names and
colours set in the Labels control panel are kept, and About This Macintosh
(About This Computer in Mac OS 8 and 9) shows the machine, the system's
version (the one Gestalt gives, Mac OS 9.2.2 with a PowerPC Finder), the largest
unused block, what the system uses and a bar for each other running
program, with the partition and memory in use it reports. Get Info on a
PowerPC program in Mac OS 8's and 9's Finders shows its memory sizes with
the note on how much less it would need with virtual memory on.
Icons' names and window headers are in Geneva 10, Mac OS 8's views font
(Preferences in the Finder's Edit menu changes it); a Finder Preferences
file an older Blue Box left with the system font in it is put back to
Geneva when the Finder starts. The System file's icons (disks, folders,
the System Folder and its special folders, the Trash, documents and
programs) are Blue Box's own designs, shaded in Mac OS 8's manner, with
the special folders' badges in both 8.1's and 9.1's Finders (and in any
program that asks Icon Services for a folder's icon): Apple Menu Items,
Control Panels, Extensions, Fonts, Preferences, Startup and Shutdown
Items, Help, Scripts, Scripting Additions, Contextual Menu Items, Control
Strip Modules, Application Support, Printer Descriptions, Launcher Items,
and the Extensions Manager's "(Disabled)" folders (greyed, struck through
in red); a disk or folder whose window is open shows as a dotted outline
of itself. A text file you drop into the Desktop Folder from the Mac is
placed by the Finder under the disk, as any new desktop item is, and
stays where you move it (its place is kept in Blue Box's catalog, as it
has no sidecar).
Control-click in Mac OS 8's and 9's Finders (and in programs that offer
them) brings up the contextual menu, and so does a right-click (a
two-finger click on a trackpad), which the program gets as a Control-click,
as Mac OS 8 got one from a two-button mouse's driver. The menu opens just
below and right of the pointer, as Mac OS 8's did. Hold the button and
let go on an item, or click and let go at once: the menu stays up, and the
next click chooses (outside the menu, or a key, cancels); held still and
let go of where it was pressed, it chooses nothing. The clicks that
work the menu go no further than the menu. It is kept on the screen, with the commands
of the Contextual Menu Items plug-ins (Blue Box has the SOM runtime they
are built on): put them (with any library that came beside them, such as
AbstractFilePlugin.lib) in the Contextual Menu Items folder of Blue Box's
System Folder,

```sh
cp -c "Touch" "._Touch" ~/Library/Application\ Support/Blue\ Box/Macintosh\ HD/System\ Folder/Contextual\ Menu\ Items/
```

and their items follow the program's own the next time a program is
started. Folders spring open under a drag held over them, a document
dropped on an application's icon opens in it (the application starts as a
run of its own with the document), Duplicate copies and leaves the original
selected (Mac OS 8's and 9's Finders do; System 7's selects the copy), and
Find (Command-F) opens Apple's Find File (Mac OS 8's and 8.1's) or
Sherlock (9's) when it is in the System Folder's Apple Menu Items, as it
is after a Mac OS install; without one, nothing opens, as on a Mac without
it. Find File runs as a program of its own beside the Finder, which it
finds as on one Mac (a Gestalt value one program registers is every
program's, as one Mac's Gestalt table was: the Finder's scripting
selectors among them), finds by name, kind, date and the rest, and
reveals what it found in the Finder. Mac OS 8.1's CD has both in its own
System Folder:

```sh
bluebox import "Mac OS 8.1.iso"
CD="$HOME/Library/Application Support/Blue Box/Library/Mac OS 8.1/Mac OS 8.1/System Folder"
cp -c "$CD/Apple Menu Items/Find File" "$CD/Apple Menu Items/._Find File" \
    "$HOME/Library/Application Support/Blue Box/Macintosh HD/System Folder/Apple Menu Items/"
bluebox run "$CD/Finder"
```

The Finder answers scripts
too (see [Apple events](#scripting-classic-programs-from-macos)), its
processes among them: the other programs running, each its own run (the
Finder leaves itself out, as it did), with their names, files, creators,
partitions and whether they are visible. Mac OS 8's Automated Tasks
script it as they did: Add Alias to Apple Menu (the Finder's selection, or
what is dropped on it) and Synchronize Folders (two folders dropped on it,
each given the other's files, the newer of two of a name, and the folders
inside); Start File Sharing, Stop File Sharing and Share a Folder say File
Sharing isn't there, as Blue Box has no file server of its own. A file or
folder put in the Desktop Folder (from the Mac, or by another program) is
on the desktop within a second, as the Finder looks at the folder's
modification date.

Every program, the Finder included, is its own Blue Box run, a host
process of its own; what classic programs did to each other goes through
the host. The Process Manager lists the other runs (GetNextProcess,
GetProcessInformation with who launched each), brings one forward through
the host (SetFrontProcess, with suspend and resume events as the host's
activation moves), and LaunchApplication starts a run with its whole
interface (launch-and-continue, launchDontSwitch, the launch parameters'
first Apple event). A run on the whole screen (the Finder's desktop) has
System 7's Application menu at the right of its menu bar. The clipboard
goes to the host whole when a program changes it (text, styled text as
RTF, pictures, and the program's own types, which another run takes back
as they were), styled text copied in a host program comes in styled, and
drags between runs carry every classic flavor. Files promised to a drop
rather than given (Mail's attachments, a picture from Photos or a web page)
are written into Macintosh HD's Dropped Items folder, made Blue Box's form
of a classic file, and dropped on the program as files. The Finder's Restart, Shut
Down and Quit All, and any program's restart or shut down (an
installer's), ask each other run to quit, the Finder last (each still
asks about unsaved changes, and a cancel stops it); `bluebox quit-all`
does the same from a terminal. After a restart the Finder that was
running (or the Finder that chose Restart) starts again as a new run,
with whatever an installer just put in the System Folder; with no Finder
running, the restart only ends the run, and the next program you open
starts with the new extensions. Programs talk over the PPC Toolbox between
runs too.

Per program: `bluebox set <app> extensions "Some INIT,Other INIT"` runs
those INITs (files, or names in the System Folder's Extensions folder) at
each of its launches, and `bluebox set <app> shared-heap on` shares its
system heap with the other runs that share theirs (blocks a program makes
and handles with NewPtrSys and NewHandleSys, and Gestalt selectors
pointing into them, are seen by its siblings, PowerPC and CFM-68K programs'
too, and code one changes there runs changed in the others). A desk accessory chosen from a program's Apple menu opens in
that program's run; opened from the Finder, it is a run of its own.

### The Blue Box Browser

A Finder of Blue Box's own: a window of Blue Box.app, in macOS's look, for
the library, Macintosh HD and your own files, which keeps classic files
whole (a file's resource fork, type, creator, label and comment go with it
through copies, moves, renames, aliases and the Trash). Open one with File ›
New Browser Window (Command-N, Command-T for a tab), from the Dock icon's
menu, the "Open in Blue Box" service in the Finder, or:

```sh
bluebox browser                     # the library
bluebox browser ~/Downloads
```

It works as the macOS Finder does:

- icons, a list or columns (Command-1, 2, 3); the column view ends with a
  preview of the file selected (its icon, kind, both forks' sizes, dates,
  type and creator);
- Return, or a click on the name of the item selected, renames it in place
  (the name before its extension selected; Escape leaves it as it was);
- the space bar (or File › Quick Look, Command-Y) shows the selection in
  Quick Look, a classic file macOS can't show in Blue Box's own preview
  (its icon, information, text, pictures, sounds and resources);
- Command-Delete moves to the Trash, and in the Trash it is Put Back,
  which returns an item to the folder it came from (made again if it is
  gone), as the Finder kept it;
- in the icon view, icons dragged somewhere stay there (a folder's place
  and a classic file's are kept in their Finder information, so the Finder
  in a run shows the same arrangement; your own files' places are the
  browser's); View › Clean Up puts them on the grid, Clean Up By Name back
  in name order;
- a drag held over a folder, in any view or in the sidebar, springs it
  open in the window, and the window springs back if the drag leaves it
  or ends without a drop (macOS's spring-loading setting and delay, in
  System Settings › Accessibility › Pointer Control, apply);
- classic programs and documents open in Blue Box runs, host files with
  macOS. Dragged out to the Finder, a classic file keeps its forks as the
  host's own (extended attributes); Save as MacBinary… is for where they
  don't survive (mail, the web). Dragged onto a running program's window,
  it is the file itself the program opens.

On Linux the browser is a GTK 4 window, opened from the shell's menu (New
Browser Window, Ctrl+N), a program's Show in Blue Box Browser button or
`bluebox browser [folder]`, with the same places, views, opening and file
operations and Get Info; tabs come from the window's menu (Ctrl+T); the
keys are the desktop's (Ctrl where macOS has Command; F2 renames in place;
Delete moves to the Trash, the
desktop's own freedesktop.org Trash, where a classic file's sidecar goes
with it and Put Back works). A classic file dragged out to the desktop's
file manager goes as one MacBinary file (`Name.bin`, its forks and Finder
information whole in it), not as a data file and a separate `._` resource
file, so the file manager keeps it intact and other tools read it back; a
host file or folder goes as itself. A drop back in a Blue Box Browser moves
the originals (Ctrl copies, Shift moves), as the Finder's does. A file
dragged onto a running program's window is opened by it, as on macOS.
Icons dragged in the icon view stay where they are put, kept in the same
Finder information as on macOS (so both systems, and the Finder in a run,
show the same arrangement), with View › Clean Up and Clean Up By Name; the
list's folders open in place with their triangles (Right and Left too); a
drag held over a folder springs it open, and the window springs back when
the drag leaves or ends elsewhere; the space bar (or Ctrl+Y, View ›
Preview) shows the selection in a preview window of Blue Box's own, made
from the same parts as macOS's page (information, text, pictures, sounds
and resources), the arrow keys moving it along. A document opened with a
program that is already running goes to that run, as on macOS, and the
run comes to the front. There is no thumbnailer for the desktop's file
manager on Linux.

### Printing

A program prints through the Chooser's choice, as on a Mac: to the macOS
print panel (the default), straight to a Mac printer, to an AirPrint
printer on the network, to a PDF file in the print folder, to a
LaserWriter on AppleTalk, or to an ImageWriter or StyleWriter on a serial
port.

The Chooser is in every program's Apple menu, and opens on its own with
`bluebox chooser`. What is chosen there (the printer, the PDF folder, the
user name and AppleTalk on or off) is kept as the default settings; the
same can be set per program or for all with `bluebox set`: `printer`
(`panel`, `pdf`, `host:NAME`, `airprint:NAME`, `laserwriter:NAME@ZONE`,
`imagewriter:PORT`, `lq-imagewriter:PORT`, `stylewriter:PORT` with PORT
`modem` or `printer`, or `driver:FILE`), `print-driver` (`own`: the
chosen driver file's own code prints, below), `print-folder` (where `pdf`
puts its files) and `user-name`. A headless run's `--print-to out.pdf` writes
what it prints to a file.

```sh
bluebox chooser
bluebox set --default print-folder ~/Documents/Printed printer pdf
bluebox set SimpleText printer "host:Hall Printer"
```

On Linux the pages become PDF through cairo (real text in the URW clones
of the LaserWriter's fonts, Nimbus Sans for Helvetica and so on, which
fontconfig finds), so `--print-to`, the Chooser's Save as PDF and the
print folder work there too. The Printer device lists CUPS's queues (those
set up and those CUPS finds on the network) and prints to them through
libcups. With no printer chosen in the Chooser, a windowed run's Print
shows GTK's print dialog: CUPS's queues and Print to File (PDF, PostScript
or SVG), with the pages to print, copies, collating, reverse order, pages
per sheet and scale all carried out, as macOS's print panel does them.
Page Setup is GTK's page setup dialog (the paper, a printer's own sizes,
the orientation), its choice kept for the next Print; new documents start
on the paper of the computer's locale (A4, or Letter in the US). The job
dialog's Save as PDF is GTK's save dialog. The AirPrint device finds
printers through Avahi (its daemon running, and its Bonjour compatibility
library: `libavahi-compat-libdnssd1` on Debian and Ubuntu, part of `avahi`
on Arch; `nss-mdns` lets their `.local` names be reached), and `bluebox
airprint` works there too, drawing raster pages for printers that take no
PDF with poppler's `pdftoppm`. What Linux lacks: colour management (cairo
has no ICC colour spaces, so a ColorSync printer profile's CMYK or grey
colours are turned into RGB, with no rendering intent).

```sh
bluebox set --default printer host:Office_Laser   # a CUPS queue, by its name
```

- **Printer** lists the printers set up on the Mac (System Settings >
  Printers & Scanners). Choose one and programs print to it without the
  print panel.
- **AirPrint** lists the AirPrint printers on your network that the Mac
  has *not* set up, found by Bonjour while the Chooser shows them.
  Choose one and programs print to it directly over IPP (as PDF, or as
  Apple or PWG raster for printers that don't take PDF); nothing is
  added to the Mac's printers. Setup… shows what the printer says about
  itself (model, state, papers, colour, two-sided) and sets two-sided
  and black-and-white printing for it. The first time the Chooser looks,
  macOS asks whether Blue Box may find devices on your local network:
  allow it, or the list stays empty (System Settings > Privacy & Security
  > Local Network turns it on later). The same from the command line:

      bluebox airprint                         # the printers found
      bluebox airprint info "Hall Printer"     # what one can do
      bluebox airprint print "Hall Printer" letter.pdf

- **LaserWriters** are set up as LaserWriter 8 did it: Create (or Setup…)
  in the Chooser asks the printer what it is and picks its PostScript
  Printer Description (PPD) from the Printer Descriptions folder, or you
  choose one, or the generic one. Page Setup and Print then offer that
  printer's paper sizes, trays (and Manual Feed) and options. Print's
  Cover Page adds a page saying who printed the document, from which
  program, when and where, before or after it; Destination: File saves
  the job instead, as a PostScript job, EPS (the first page) or PDF.
  The pop-up under the printer's name switches the Print dialog's panel,
  as in LaserWriter 8.6, and every panel's choices are carried out:
  - **General**: copies (Collated prints the whole document again for
    each copy), the pages, the paper source (all pages from one tray, or
    the first page from one and the rest from another) and the
    destination (File makes the Print button Save).
  - **Background Printing**: Foreground (no spool file) or Background,
    whatever the Chooser says, and the Print Time: Urgent (ahead of the
    others waiting), Normal, Print at a time and date, or Put Document on
    Hold (PrintMonitor's Resume prints it).
  - **Color Matching**: Black and White (every colour but white prints
    black, pictures dithered), Grayscale, Color/Grayscale (as drawn: in
    colour on a colour printer, as greys on another), ColorSync Color
    Matching or PostScript Color Matching (Level 2 printers). With
    ColorSync Color Matching and a **Printer Profile** chosen (the
    profiles in the System Folder's ColorSync Profiles), the colours and
    pictures are matched from the system profile to that profile with
    the Intent chosen (Auto selection: perceptual for pictures,
    saturation for graphics and text), and the printer is sent the
    profile's own device colours (CMYK for a CMYK profile); a PDF made
    of the job keeps them in that profile's colour space. With
    PostScript Color Matching the colours are sent in the system
    profile's CIE-based colour space, and a printer profile chosen
    becomes the colour rendering the printer uses, made from it.
  - **Cover Page**: none, before or after the document, from its own
    paper source.
  - **Font Settings**: fonts the printer hasn't (by its PPD) are sent
    with the job. A PostScript Type 1 font the Mac has for the style
    (its 'LWFN' printer font file in the Fonts folder, the System Folder
    or Extensions, found by the family's FOND as LaserWriter 8 found it)
    is sent as itself (a Multiple Master instance by its name with
    its design coordinates, `AdobeSerifMM_790_100`, which the font makes
    itself; re-encoded with the FOND's own names for the Mac's
    characters where it has them, as for Zapf Dingbats, the printer's own
    copy too); otherwise the font is made from the family's
    TrueType outline: as Type 42
    for a Level 2 printer, or drawn from the outlines (a Type 3 font)
    for a Level 1 printer or with Never generate Type 42 format; Always
    download needed fonts sends every font, TrueType preferred sends the
    Mac's TrueType even for a font the printer has, Annotate Font Keys
    notes each font in the PostScript. The pages printed by the Mac (the
    print panel, a PDF) draw text in a Type 1 font from that font's own
    outlines too, so a document set in, say, a shareware Type 1 font
    prints in it rather than in a Mac font standing in for it.
  - **Imaging Options**: the PPD's resolution and imaging choices
    (FinePrint, PhotoGrade, toner darkness).
  - **Job Logging**: on a PostScript error, nothing more, a summary on
    the screen, or a page printed saying the error, the offending
    command and the stack; Generate Job Copy keeps the job's PostScript
    and Generate Job Log a text log of it (document, program, user,
    printer, date, pages, fonts, result) in the folder chosen
    (Preferences:LaserWriter 8 Job Documentation unless changed).
  - **Layout**: 2, 4, 6, 9 or 16 pages on each sheet (across or down
    first, left to right or right to left; two or six a sheet are turned
    a quarter so they come out bigger) with a border round each if you
    choose one.
  - **Save as File**: PostScript Job, EPS Mac Standard Preview (a 72 dpi
    black-and-white 'PICT' preview in the file), EPS Mac Enhanced
    Preview (the page's own QuickDraw picture as the preview), EPS No
    Preview, or Acrobat PDF; Level 1 Compatible or Level 2 and 3; ASCII
    or Binary data; Font Inclusion None, All, All But Standard 13 or All
    But Fonts in PPD file.
  - **Printer Specific Options**: the PPD's other options.
  Save Settings keeps the panels' choices for later runs (in
  LaserWriter 8 Prefs). The dialog opens on the panel you last used.
  Page Setup has LaserWriter 8's **PostScript Options** panel too: Flip
  Horizontal, Flip Vertical, Invert Image, Substitute Fonts (New York,
  Geneva and Monaco print as Times, Helvetica and Courier; off, their own
  outlines are sent), Precision Bitmap Alignment (4% smaller, so 72 dpi
  bitmaps meet a 300 dpi printer's dots) and Unlimited Downloadable Fonts
  (the fonts sent with each page); Smooth Text and Smooth Graphics are
  kept but change nothing, since text prints from outlines. Colours a
  program draws in print as it asked for them (a colour printer gets the
  exact RGB, not the eight old QuickDraw colours). `bluebox ppd FILE`
  shows what a PPD holds.
- **Background Printing** (on or off in the Chooser) spools each job to
  PrintMonitor Documents and prints it while the program goes on, with
  PrintMonitor's notification when it's done. PrintMonitor in the Apple
  menu shows the documents waiting: Cancel Printing takes one out, Set
  Print Time… prints it at a time of day or postpones it, and its
  PrintMonitor menu's Stop Printing holds the whole queue (even into
  later runs) until Resume Printing.
- **Desktop printers**, as LaserWriter 8.6 had them: each LaserWriter
  set up in the Chooser gets a file on the desktop, named for it and
  shown with its PPD's own desktop printer icon (any Finder shows it,
  Apple's included); the default one, the Chooser's, is the outlined
  icon, and a printer that can't be reached (AppleTalk off) is dimmed.
  Open one (in the Finder, or `tell application "Finder" to open file
  "LaserWriter" of desktop`) and its queue opens, as Desktop
  PrintMonitor's window: the documents waiting for that printer, with
  Hold and Resume, Remove and Set Print Time…, and a Printing menu whose
  Set Default Printer makes it the Chooser's printer.
- **ImageWriters** print on the modem or printer port; give the port
  `file:PATH` to keep what is sent. The Chooser has the ImageWriter (II)
  and the LQ ImageWriter, and Page Setup and Print are their drivers':
  the paper (fanfold and computer paper too), Tall or Wide, Tall
  Adjusted (square dots: 72 an inch across instead of 80), 50 %
  Reduction (the LQ's 66 % and 33 %) and No Gaps Between Pages; Print's
  Quality is Best (the page drawn again at twice the dots each way, two
  passes of the head a line), Faster, or Draft (the text alone, in the
  printer's own font), with Hand Feed (Blue Box asks for each sheet) and
  the LQ's Head Scan. For example, to send an ImageWriter's output to a
  file you can look at:

      bluebox set SimpleText printer imagewriter:printer
      bluebox set SimpleText printer-port file:/tmp/imagewriter.out

  (`lq-imagewriter:printer` for the LQ.)

- **StyleWriter** in the Chooser gives programs the StyleWriter's own
  Page Setup (its papers, a scale) and Print dialogs (Best or Faster,
  Sheet Feeder or Manual). When its port connects to something, the pages
  go over it as a StyleWriter is sent them (the protocol Monroe Williams
  worked out for the lpstyl driver: 57600 baud, the printer asked for its
  model and its buffer, run-length coded blocks of rows at 360 dots an
  inch; Best draws the page at 360, Faster at 180), so a real StyleWriter
  on a USB serial adapter prints them; when it connects to nothing they
  are printed by the Mac through its print panel. A port can also *be* a
  StyleWriter: `stylewriter` (a StyleWriter II) or `stylewriter:MODEL`
  (`1`, `1200`, or the Color StyleWriters `1500`, `2200`, `2400`,
  `2500`) answers the driver, decodes the rows it is sent and prints the
  page as the Mac's other pages are printed (the print panel, or
  `--print-to`), which shows what a StyleWriter would have put on paper:

      bluebox set SimpleText printer stylewriter:printer
      bluebox set SimpleText printer-port stylewriter

  (`printer-port file:/tmp/stylewriter.out` keeps the bytes instead.)

- **The printer driver's own code**: with `print-driver own` (the
  shell's Printer driver setting), a printer whose driver file is in the
  System Folder or its Extensions is printed to by that driver itself,
  as the System's Printing Manager ran it, instead of by Blue Box: its
  `.XPrint` driver is `.Print`, its PDEFs do Page Setup, Print and the
  pages, and it talks to its printer over the serial port. That is a
  Chooser extension's printer (`driver:FILE`), or Apple's driver of a
  serial printer's name (the file "StyleWriter" for `stylewriter:PORT`,
  told the port as the Chooser told it). Programs see no QuickDraw GX
  then, so those that would print through GX use the Printing Manager.
  Apple's StyleWriter 7.2.3 (for the first StyleWriter: give the port
  `stylewriter:1`) and StyleWriter II (`driver:StyleWriter II`, the port
  `stylewriter`) print this way to the stand-in StyleWriter, with their
  own dialogs, from programs that print through the Printing Manager and
  from old ones with the PrLink glue (CinC):

      bluebox set SimpleText printer stylewriter:printer print-driver own
      bluebox set SimpleText printer-port stylewriter:1
      bluebox run SimpleText --headless --print-to out.pdf ...

  Copy the driver into the System Folder's Extensions first (Blue Box
  doesn't come with Apple's drivers). `blue-box`, the default, prints for
  every printer as before.

Programs from before the Printing Manager's trap (1984-86, Inside
Macintosh II's "PrLink" glue) print too: their glue opens the chosen
printer's driver file in the System Folder and calls its code
resources, and when no such file is there Blue Box gives them one of
its own whose code goes to the same Printing Manager. CinC's Print, for
example, prints its map through the Chooser's choice like any program's.

### Networks: AppleTalk, file servers, serial ports and the internet

These can also be set per application, or for every application, in the
shell's settings window or with `bluebox set` (`appletalk`, `modem-port`,
`printer-port`, `appleshare`).

| Option | |
|---|---|
| `--appletalk local` | AppleTalk between copies of Blue Box on this Mac (the default). |
| `--appletalk lan` or `lan:en0` | AppleTalk on the local network as LocalTalk over UDP, the way other emulators and LToUDP routers speak it. Works over Wi-Fi. |
| `--appletalk bridge:en5` | EtherTalk on a wired interface, with real Macs, netatalk servers and AppleTalk routers. It asks for an administrator password when AppleTalk opens. Wi-Fi isn't offered: AppleTalk doesn't get through it. A VM's network (UTM's `bridge100`) works. |
| `--appletalk router:HOST[:PORT]` | LocalTalk over UDP sent straight to an AppleTalk router's hub (TashRouter and the like), for reaching a network that isn't on this LAN. The router's zones appear in the Chooser. |
| `--appletalk off` | No AppleTalk. |
| `--appleshare tcp:host/Volume` | Mount a file server's volume as a disk while the program runs (AFP over TCP, e.g. netatalk or Mac OS 9 file sharing). |
| `--appleshare atalk:Server:AFPServer@*/Volume` | The same over AppleTalk (with `--appletalk` on). Put `user:password@` before the server to log in; without it you are a guest. Repeatable. |
| `--modem-port S`, `--printer-port S` | What a serial port connects to: `modem` (the modem port's default: a Hayes modem whose `ATDT host:port` dials over TCP), `modem:PORT` (one that also answers calls to PORT), `tcp:HOST:PORT`, `listen:PORT`, `pty`, a device such as `/dev/cu.usbserial`, `file:PATH` (what is sent is added to the file, such as an ImageWriter's output), `stylewriter[:MODEL]` (a StyleWriter that prints what it is sent, above), or `none` (the printer port's default). |
| `--realtime` | Headless runs follow real time, so networked copies agree on it. |

#### AppleTalk

Blue Box is a full AppleTalk node, so classic network games (Bolo,
Spectre, NetSprocket games), AppleShare file servers, LaserWriters and the
Chooser work as they did. It speaks AppleTalk in one of two ways:

- **LocalTalk over UDP (LToUDP):** LocalTalk's frames in UDP packets,
  multicast to 239.192.76.84 port 1954, the convention other emulators
  and AppleTalk routers use. `local` (the default) keeps them on this Mac,
  so copies of Blue Box find each other; `lan` (or `lan:en0` for one
  interface) puts them on the local network, Wi-Fi included, to meet other
  copies, emulators and routers that speak LToUDP there. `--ltoudp
  GROUP:PORT` picks another group and port, for a second LocalTalk network.
- **EtherTalk** (`bridge:en5`): real AppleTalk on a wired Ethernet, with
  real Macs, netatalk servers and AppleTalk routers. It needs an
  administrator password when AppleTalk opens, to send and receive raw
  frames. Wi-Fi doesn't carry EtherTalk, so only wired interfaces (and a
  VM's network, such as UTM's `bridge100`) are offered.

**Routers and zones.** With an AppleTalk router on the network
([TashRouter](https://github.com/lampmerchant/tashrouter), jrouter, a
real one), Blue Box learns the router and its network from RTMP and
reaches the networks beyond it: the Chooser lists the router's zones, NBP
lookups search other zones, and every protocol (ATP, ADSP, ASP, PAP, Open
Transport) talks across. On EtherTalk, `--appletalk-zone Z` chooses the
zone to be in when the router has several, as the AppleTalk control panel
did. Names a program registers answer lookups from other
zones in this network's zone by name, so a Mac in another zone sees them
there (on LocalTalk the zone is learnt from the router, or from the first
lookup it forwards; `bluebox appletalk info` shows it as `zone:`).

**Across the internet or a tailnet.** Multicast doesn't cross the internet
or most VPNs, so `router:HOST[:PORT]` sends LToUDP straight to a router's
hub instead, by unicast (port 1955 unless given), with keepalives every 20
seconds. Run TashRouter with a unicast LToUDP port on a machine everyone
can reach (a Tailscale tailnet works well) and point each copy of Blue Box
at it; they then meet as if on one LocalTalk network, and the router joins
them to its other networks:

```sh
bluebox run Bolo --appletalk router:atalk.example.ts.net
bluebox set --default appletalk router:atalk.example.ts.net   # for every program
```

**Checking a network.** `bluebox appletalk` joins AppleTalk with no
program running and shows this node, the router and the zones; `lookup
NAME:TYPE@ZONE` shows who answers a lookup (`=` for any), and `register`
puts up a name for another machine to find:

```sh
bluebox appletalk --appletalk lan info zones
bluebox appletalk --appletalk router:atalk.example.ts.net lookup =:LaserWriter@*
```

#### Internet Config: name, servers and proxies

Internet Config's preferences come from the Internet settings, set for
every application in the shell's Defaults (Internet and Proxies) or with
`bluebox set --default`, and per application over those. Programs that use
Internet Config (Internet Explorer, Netscape 4, Fetch, mail and news
readers) read them instead of asking; programs with settings of their own
keep using those.

```sh
bluebox set --default real-name "Pat Doe" email pat@example.com smtp-host smtp.example.com
bluebox set --default http-proxy proxy.example.com:8080 socks socks.example.com:1080 no-proxy "lan, example.com"
bluebox set "Some Program" http-proxy none      # no web proxy for this one
```

The settings are `real-name`, `email`, `organization`, `mail-account`
(user@host), `smtp-host`, `news-host`, `home-page`, `search-page`,
`http-proxy`, `ftp-proxy`, `gopher-proxy` and `socks` (host:port, or
`none`), `no-proxy` (domains, comma-separated) and `passive-ftp` (`on` or
`off`); `default` clears one. A URL a program opens through Internet
Config opens in the Mac's default browser.

MacTCP and Open Transport programs (Fetch, Eudora, IRC and Telnet
clients, web browsers) use the Mac's own network with no setup, over Wi-Fi
and VPNs too.

#### TCP/IP settings and Ethernet

Open Transport's TCP/IP configuration (the Network Setup library that
Mac OS 8.5 and 9 programs read and change it through) is the Mac's own:
programs asking for the TCP/IP settings see its address, subnet mask,
router, name servers, domain and search domains, and whether it came by
DHCP. These are only read: a program that sets them is told it worked and
the Mac's network is left alone. The rest of what programs keep there (the
modules to load below IP, AppleTalk's and Remote Access's settings, new
configurations and locations) is kept in Blue Box's System Folder, in
`Preferences/Blue Box Network Setup`, for the next program. Open Transport
1's own file, `Preferences/TCP/IP Preferences`, is kept beside it as Mac
OS 8.5 kept it, for programs that read or change that file instead.

Programs that ping and trace routes (IPNetMonitor's Ping and Trace Route,
WhatRoute) send ICMP through Open Transport's raw IP ("rawip") on the
Mac's own network, with no privileges asked for. Programs that show
TCP/IP's statistics (IPNetMonitor's TCP Info and Connection List) see
what Blue Box's TCP/IP has carried for the program: datagrams and
segments in and out, connections opened and reset, and the connections
open now.

The Ethernet port ("enet") works for programs that use it directly
(link-level frames through DLPI, Ethernet endpoints) without touching the
Mac's real network: it is a simulated Ethernet shared by the copies of
Blue Box running on this Mac, so frames one sends another receives, and
each copy answers pings and ARP for its address on it. Set
`BLUEBOX_ENET_PORT` to a number to give a group of copies an Ethernet of
their own. A loopback Ethernet, the device "loop", hears only itself:
every frame a stream sends on it comes back to the streams on it, the
sender's too, which is handy for trying out a program that speaks DLPI.
The loopback is a DLPI style-2 provider: it is attached to its point of
attachment (PPA 0) when opened, and a program can detach it
(DL_DETACH_REQ) and attach it again (DL_ATTACH_REQ) the style-2 way.

Programs that configure IP's interfaces (IPNetRouter's Interfaces and
Routes windows) work on the copy's own view of the network: an address,
mask or flags set on an interface, a second interface added on a port
("enet0:1"), routes and ARP entries are what that program and TCP/IP's
reports see from then on, and the copy answers pings and ARP for the new
addresses on the simulated Ethernet, but the Mac's own interfaces and
routing table are never changed. In IPNetRouter, select the port's row in
the Interfaces window, click the arrows to make a new interface name
("enet0:1", or any number the arrows give), type the address and mask and
click Add (1.5c9 and 1.5.4 both). Its ARP window shows each interface with
the station address the copy answers with on the simulated Ethernet. An
interface plumbed with no port row selected still takes a proper name
("loop0"), not an empty one.

With IP forwarding on (IPNetRouter turns it on), the copy routes
datagrams between its interfaces on the simulated Ethernet, and
IPNetRouter's IP Masquerading works there: check IP Masquerading on the
interface that faces the "outside" network and click Add, and another
copy of Blue Box (or anything on the same simulated Ethernet) on the
inside network that uses this copy as its router reaches stations on the
outside under the masquerading interface's address. The Mac's own
traffic still goes out its own way, untranslated.

A station inside (a program speaking IP through DLPI on the simulated
Ethernet or the loopback device "loop", or anything else on that
Ethernet) can also reach what only the Mac reaches: datagrams the copy
forwards towards the Mac's own interfaces (the Mac's network, its own
address, its 127.0.0.1) go out through the Mac's sockets, a UDP socket or
a TCP connection for each of the station's and an ICMP socket for pings,
and the answers come back to the station. They pass the modules below IP
both ways first, so with IP Masquerading checked on the Mac's interface
(enet0) IPNetRouter translates them and its Port Mapping window (Show
Perm. Only unchecked) lists each one: the station's address and port and
the masquerading address it went out under. TCP and UDP a station sends
to one of the copy's own addresses reach the Mac's services there (at
127.0.0.1 for an address only the copy has), so a server running beside
the router answers:

```sh
BLUEBOX_ENET_PORT=20777 bluebox run "IPNetRouter 1.5.4/IPNetRouter.PPC"
# Interfaces: select enet0, arrows to "enet0:1", 192.168.77.1 / 255.255.255.0, Add;
# select enet0 again, check IP Masquerading, Add. A station 192.168.77.50 on that
# Ethernet using 192.168.77.1 as its router now reaches the Mac's 127.0.0.1.
```

IPNetMonitor's Monitor window and IPNetRouter's statistics count what
passes through their `OTModl$Proxy` module, which they put below IP:
put `OTModl$Proxy` in Blue Box's Extensions folder
(`~/Library/Application Support/Blue Box/Macintosh HD/System
Folder/Extensions`), as their installers did, and the Monitor counts the
program's traffic on the Mac's network as it goes through, and the frames
on the simulated Ethernet. Choose the Ethernet port marked "built-in" in
the Monitor (the one TCP/IP runs on); traffic to the Mac itself
(127.0.0.1, its own address) is not counted, as it never reached a Mac's
Ethernet either:

```sh
cp "IPNetMonitor ƒ/OTModl\$Proxy" "IPNetMonitor ƒ/._OTModl\$Proxy" ~/Library/Application\ Support/Blue\ Box/Macintosh\ HD/System\ Folder/Extensions/
bluebox run "IPNetMonitor ƒ/IPNetMonitor.PPC"
```

#### Denying the network

A classic program's MacTCP, Open Transport, Comm Toolbox and AFP calls
reach real hosts through the Mac's own sockets, as above, and Blue Box has
no switch to turn that off: a headless run is not cut off from the internet.
When running a program you have not vetted — above all one found inside a
disk image, whose name the path-based tooling cannot see until the image is
opened — deny the network from outside the emulator instead. The Linux
package already runs each program in a container with no network; on a host,
`scripts/net-deny.sh` wraps a run so nothing it starts can reach off the
machine (a macOS sandbox that denies all network access, or a Linux network
namespace with no interfaces):

```sh
sh scripts/net-deny.sh bluebox run "Unknown Thing" --headless --census
```

To walk the applications inside a disk image this way, first produce a
network-safe list of them: `~/VAM/handover/netprogs/vet-image.sh` enumerates
an image's applications (`bluebox import` then `bluebox apps`) and drops any
whose name, folder or fork marks it a network program, using the same
heuristics and drop-list the path-based filter (`netprogs/netfilter.sh`)
uses. Run only the apps it keeps, each under `net-deny.sh`, because a
name-only verdict is a floor, not a guarantee.

### Apple events and AppleScript

#### Scripting classic programs from macOS

A running application takes Apple Events as it would from the Finder or
another program. Documents opened on its Dock icon or bundle arrive as
Open Documents; `bluebox send` sends one from the command line (to the only
application running, or the one `--to` names by process ID or creator):

```sh
bluebox send odoc letter.txt
bluebox send dosc "some script"     # Do Script, for applications that take scripts
bluebox send quit
```

Apple's Finder answers scripts about its own objects (Mac OS 8's and 9's
object model: disks, folders, files, the desktop, windows), in raw codes
from a terminal:

```sh
bluebox send --to MACS --script 'get «class pnam» of every «class cobj» of «class cdis» 1'
bluebox send --to MACS --script 'make new «class cfol» at «property desk» with properties {«class pnam»:"Made"}'
bluebox send --to MACS --script 'get «class pnam» of every «class prcs»'   # the other programs running
bluebox send --to MACS --script 'get properties of «class prcs» 1'         # one's name, file, partition ...
```

Their bundles are scriptable too. A program's bundle (`bluebox install`)
has the program's own scripting dictionary, made from the terms it carries
(its `aete`), with the standard suites it only names (text, documents,
windows and so on) filled in, so Script Editor shows it and AppleScript on
macOS can use the program's object model as on a classic Mac: get, set,
count, make, delete, whose filters, ranges and `every`:

```applescript
tell application "Scriptable Text Editor"
    get word 1 of document 1
    set word 2 of document 1 to "Café"
    count words of document 1
    get every word of document 1 whose it starts with "a"
    make new word at end of document 1 with data "cherry"
end tell
```

Every event goes to the program as it is, with text, numbers, files and
object specifiers converted, and its answer (or its error) comes back.
Programs that know no terms still take `open`, `print`, `quit` and
`do script`. `bluebox sdef` prints the dictionary a bundle gets. The first
time a script talks to a bundle, macOS asks whether the script's
application may control it (System Settings, Privacy & Security,
Automation). Running applications also reach each other's Apple Events.
Native programs written with the SDK take and send them the same way, and
`bluebox install --native` makes one's bundle scriptable (see
[Writing new programs](#writing-new-programs-the-native-sdk)).

Blue Box.app itself is scriptable too, with a dictionary of its own (Script
Editor's File › Open Dictionary… shows it). Its objects:

| Class | What it is | Properties |
|---|---|---|
| `program` | An application in the library or on Macintosh HD | `name`, `id` and `path` (its POSIX path), `file`, `creator type`, `file type`, `kind`, `architecture`, `place`, `folder`, `run`, `settings`, `known settings`; elements `document` |
| `document` | A classic document of its program's creator in the program's folder | `name`, `id`, `path`, `file`, `creator type`, `file type`, `kind` |
| `run` | A program running, suspended or hibernated | `name`, `id` and `process id`, `creator type`, `program`, `program path`, `state` (`running`, `suspended` or `hibernated`), `frontmost`, `launched by`, `started`, `snapshot path` |
| `snapshot` | A hibernated snapshot or save point (File › Hibernated Snapshots…) | `name`, `id`, `path`, `file`, `program path`, `saved`, `save point`, `resumable`, `offered`, `size`, `details` |

The application has `library` and `disk` (their folders' paths) and
`default settings`, and elements `program`, `run` and `snapshot`; `count`,
`exists`, `properties`, `every … whose …` and AppleScript's other reference
forms work on all of them. Its commands do what the shell and the command
line do:

| Command | |
|---|---|
| `open` | A program runs (or comes forward); a document opens in its program, or the one `using` names; a folder opens in a browser window; an archive or disk image is imported. Files dropped on the Dock icon are still imported. |
| `quit run …` | Asks the run to quit, as its own Quit does. Plain `quit` quits Blue Box. |
| `quit all` | Asks every run to quit, as `bluebox quit-all` does; true when they all did. |
| `suspend`, `resume` | As the shell's buttons. `resume` wakes a hibernated run from its newest snapshot, or resumes a `snapshot` in a run of its own. |
| `hibernate run …` | Saves it to a snapshot and ends its process; returns the snapshot's path. |
| `screenshot run … in FILE` | Writes its screen as a PNG. |
| `import FILES` | As `bluebox import` (`with replacing` is `--force`); returns the library entries made. |
| `install PROGRAM` | As `bluebox install`: `to FOLDER`, `named NAME`, `with standalone`, `with background`; returns the bundle's path. |
| `export PROGRAM` | As `bluebox export`, on the Desktop unless `to FOLDER` says where: `named`, `bundle identifier`, `signing identity`, `with background`; returns the bundle's path. |
| `send event "CLASSID" to RUN` | A raw Apple Event to a running classic program, as another program would send it (`with data`, `with parameters`, `without waiting for reply`, `giving up after`); returns the program's result, and its error is the script's. |

A program's `settings` (and the application's `default settings`) are a
record named and valued as `bluebox set` takes them. Setting it changes only
the settings given (`"default"` unsets one), and a value `bluebox set` would
refuse is the script's error. `known settings` are the compatibility
matrix's values for the program (docs/OPTIONS.md).

```applescript
tell application "Blue Box"
    open program "SimpleText"
    open document "Read Me" of program "SimpleText"
    open POSIX file "/Users/me/Downloads/Lemmings.sit"   -- imported
    get name of every run whose state is suspended
    get settings of program "Lemmings"                   -- {|depth|:"8", ...}
    set settings of program "Lemmings" to {|depth|:"8", |timing|:"accurate"}
    set snap to hibernate run "SimpleText"               -- the snapshot's path
    resume program "SimpleText"
    screenshot run "SimpleText" in POSIX file "/tmp/SimpleText.png"
    send event "coregetd" to run "SimpleText" with data «class cwor» 1 of «class docu» 1
    send event "aevtodoc" to run "SimpleText" with data {POSIX file "/tmp/Letter"}
    install program "SimpleText" with standalone
    quit run "SimpleText"
end tell
```

`send event` names the event by its class and ID, eight characters; its data
and `with parameters` (a record keyed by four-character codes,
`{|rtyp|:«class TEXT»}`) go to the program as written, so object specifiers
are in raw codes, as with `bluebox send --script`. From a terminal:

```sh
osascript -e 'tell application "Blue Box" to get name of every program'
osascript -e 'tell application "Blue Box" to get name of every run whose state is running'
osascript -e 'tell application "Blue Box" to get settings of program "Lemmings"'
osascript -e 'tell application "Blue Box" to hibernate run "SimpleText"'
osascript -e 'tell application "Blue Box" to send event "coregetd" to run "SimpleText" with data «class cwor» 1 of «class docu» 1'
```

As with a program's bundle, the first time a script (or Terminal, for
osascript) talks to Blue Box, macOS asks whether it may control it (System
Settings, Privacy & Security, Automation).

#### AppleScript inside Blue Box

Blue Box has its own AppleScript (1.1), nothing of the Mac's. Classic
programs script each other with it inside Blue Box; to script classic
programs from macOS instead, see [Apple Events](#apple-events-and-applescript) above.

**What runs.** Compiled scripts from AppleScript 1.0 to 1.4: applets and
droplets (run, open, idle and quit handlers, Stay Open, the startup
screen), Script Editor's files, and scripts a program runs through the
OSA (OSACompile, OSAExecute, OSADoScript, `run script`, `load script`,
`store script`). Applets keep their properties as AppleScript did: when an
applet quits, changed values are written back into it, so a game's scores
are there next time (run a copy if you want the original left as it was;
a locked applet isn't written). Quit runs the applet's quit handler;
Shift-Quit quits at once.

**Script Editor** (System 7 Pro's and later, from your own disks) compiles,
checks syntax, runs and opens scripts, and records: press Record, use a
recordable program running beside it (Scriptable Text Editor, say), and
the steps appear as AppleScript. Compiled scripts are shown as source
again from their compiled form, so even run-only scripts can be read.

**The language.** Handlers with positional and labelled parameters
(patterns too: `on drawLine({h1, v1}, {h2, v2})` takes the lists given
apart), script objects (properties, handlers, parents; one made in a
handler sees the handler's variables), `set {a, {b, c}} to x`, `tell`, `using
terms from`, `if`, `repeat` in all its forms, `try`/`on error`,
`considering` and `ignoring`, lists, records, coercions, `whose` filters,
ranges (`text from word 2 to character -3 of t`), `every`,
`before`/`after`, `application "Finder" of machine m`, and the object
specifier forms of AppleScript 1.x. A compiled script shown as source
compiles back to the same code: 1,873 of the 1,876 scripts in the corpus
do, to the byte.

`whose` filters and `before`/`after` are for applications' objects, as in
AppleScript 1.1: on the script's own lists, records and text they are
error -1728, with the message AppleScript gives, rather than an answer:

```applescript
every item of {1, 5, 3, 8} whose it > 2
-- error -1728: Can't get {1, 5, 3, 8} whose it > 2.
item after item 1 of {4, 5, 6}
-- error -1728: Can't get item after 4.
```

**The Standard Additions** are built in: display dialog, choose file,
choose folder, choose application, choose from list, beep, delay, say,
set volume, current date, time to GMT, random number, round, offset,
ASCII character, ASCII number, info for, list folder, path to, new file,
open for access, read, write, get eof, set eof, close access, the
clipboard, set the clipboard to, and scripting components. Dialogs show as
native alerts; files, the clipboard and speech are the classic Mac's.

**Talking to programs.** `tell application "X"` reaches X when it is
running in Blue Box (each program is its own run), with its dictionary
read from its `aete`; events go across runs and answers come back.
Recording works across runs too.

**The Finder.** `tell application "Finder"` reaches Apple's Finder
when one is running in Blue Box (it runs as its own program; Mac OS 8's
Automated Tasks work with it); otherwise
Blue Box answers the Finder's suite itself, on the classic Mac's disks:
items, files and folders of folders (by name, by number, every one, or
`whose`, or by an alias), the startup disk, desktop and trash, the
System Folder's special folders (`apple menu items folder`, `control
panels folder` and the rest), an item's name, kind,
size, dates, file type, creator type, label and container, and `make
new folder`, `make new alias file ... to`, `move`, `duplicate` (`replacing`
too), `delete` (to the Trash), `empty`, `open`, `reveal` and setting a
name; the selection is empty; the processes running (the other Blue Box
runs and the script's own), with their name, file, file type, creator
type, visible, frontmost, partition size and partition space used
(visible and frontmost can be set); and `properties` of an item or a
process, all of them as a record. Mac OS 8's Add Alias to Apple Menu and
Synchronize Folders work with it as with Apple's Finder. For example:

    tell application "Finder"
        set f to make new folder at desktop with properties {name:"Reports"}
        move every file of desktop whose name ends with ".txt" to f
        name of every file of f
        properties of process 1
    end tell

Apple's Finder 8.1 has no `properties`; asked for them (it answers {}),
a run of it is given the same record Blue Box's own suite gives.

**Third-party scripting additions** in the Scripting Additions folder
work as they did: their terms compile and their code runs when a script
uses their commands, inside a `tell` block too (the program told runs
the addition, as on a Mac), and their coercions are there for every
program; 68k code and PowerPC alike. Checked with Jon's Commands, ACME
Script Widgets, Akua Sweets, Satimage, Tanaka's osax, Text X, Regular
Expressions and RegEx Commands:

    set the clipboard to (change case of "hello" to upper)
    tokenize "a,b,c" with delimiters {","}
    REReplace "abcabc" pattern "b" with "X"
    basic info for (path to system folder)

**What it won't do.** A script stays inside the classic Mac: `do shell
script`, `open location` and `mount volume` are refused, and `tell
application` never reaches the Mac's own applications. Two things still
wait for a check by hand: Script Editor's Save and Save As in a window,
and scripts compiled here run by a real Mac's AppleScript (and the other
way round). Scripts Blue Box saves are in the form AppleScript 1.1 to 1.4
load (System 7.5 to Mac OS 9), but they keep no copy of their source's
structure, so to a real Mac's AppleScript they are run-only scripts: its
Script Editor won't open them for editing; run them with `run (load
script file "Disk:Folder:My Script")`.

**The Scripts menu.** As in System 7.5 to Mac OS 9, the Apple menu has a
Scripts submenu: the System Folder's Scripts folder (an alias of it is in
Apple Menu Items). Choose a script there and it runs in the program you
are using. Put compiled scripts (Script Editor's), script text files or
applets in the folder; a host text file ending in `.applescript` works
too. It is in the library's System Folder:

    ~/Library/Application Support/Blue Box/Macintosh HD/System Folder/Scripts

For example, save this as `Copy the Date.applescript` there, and choosing
it from the Apple menu's Scripts puts today's date on the Clipboard:

    set the clipboard to ((current date) as string)

Blue Box puts one script of its own there, Show the Date and Time. A
script that stops with an error says so in an alert.

### QuickTime

Programs see QuickTime 4.1.2 (`Gestalt('qtim')`), and Blue Box plays most
movies itself (VLC, above, for the few codecs it hasn't got, such as
Indeo). Sorenson Video 1 and 3 and QDesign Music 1 and 2, the codecs of
many late-1990s and early-2000s movies (Mac OS 9's help movies, Apple's
ads, game trailers), play with FFmpeg's decoders built in, compressed movie
headers included: open one in SimpleText or MoviePlayer and press Play.
Pictures compressed with them draw too (Sloppy Sokoban's Sorenson Video 3
"Controls" picture, say), and the Image Compression Manager decompresses
them for programs that call it themselves. Motion JPEG B movies play
and can be made (it is one of the Image Compression Manager's compressors,
beside None, Animation and Photo-JPEG). Beyond video,
sound, music, text and sprite tracks, a movie's tracks can feed each other
as QuickTime 3 and 4 had them: a tween track moving, clipping or fading
another track or a sprite (path, polygon and QuickDraw 3D tweens
included), and effects tracks (the cross fade, wipes, blur, fire, clouds,
HSL balance, the travelling matte and the rest) drawing from the tracks
they take as their sources. iBuild Lite's Fire and Clouds movies and
iShell's BarrelWalk.mov, for example:

```sh
bluebox run SimpleText "Fire"
bluebox movie-speed BarrelWalk.mov   # how fast our decoders play a movie
```

Flash tracks (QuickTime 4 and 5's, Flash 1 to 5 movies) play here as
QuickTime played them: their shapes, gradients, bitmaps, texts, buttons and
movie clips drawn into the track, their ActionScript run (Flash 4's
actions and Flash 5's objects and functions), their buttons answering the
mouse, and their stop, play and go-to-frame actions stopping, playing and
moving the movie. Their sounds play with the movie, at its volume: the
sounds frames start (uncompressed, ADPCM or MP3, with their loops, in and
out points and envelopes), streamed sound kept with the frames, buttons'
sounds, and Flash 5's Sound objects with their volume and pan.
iScreensaver Designer's sample movies, for example (demo-normal.mov has
no music: its one sound is a quiet chime struck twice, 12 seconds long,
that its Flash track starts at 17 seconds and again each time the movie
comes round to that page, about every 2 minutes 50):

```sh
bluebox run SimpleText "rings.mov"   # click its Stop button: the movie stops
```

Apple's MoviePlayer 2.5 (Mac OS 8.1's, in its CD's Installation Tome, with
sample movies in "CD Extras/MoviePlayer Extras") plays, edits and saves
movies: its controller has the speaker (press it for the volume slider
and move up into the slider to set the level, which stays until changed;
shift- or option-click to mute, and again for that level), play, the
time slider and the step
buttons, and the keys QuickTime gave it (space plays and pauses, the
left and right arrows step, option with them goes to the start or the
end, up and down change the volume); Edit's Copy and Paste move a
selection (Select All, Copy, New, Paste makes a new movie of it); Save
keeps the changes in the movie's own file, Save As makes a new one
(self-contained or not); Export's dialog has an "Export:" pop-up of
what the movie can be made into (a QuickTime movie, AIFF, Wave, a
picture, text, MIDI), and a file name ending in one's extension
(`.aif`, `.wav`, `.pct`, `.txt`, `.mid`) picks it:

```sh
bluebox run MoviePlayer "QT Clock - 30fps"
bluebox run MoviePlayer BACH1.MOV --headless --file-answer ~/Desktop/bach.mid \
    --keys "wait:60000000,return,wait:30000000,menu:129/8,wait:50000000"
```

Pop-up menus a program puts in its Standard File dialogs show beside the
host's panel too (in a window, Export's save panel has the "Export:"
pop-up below the file list; the kind chosen there is made, and left
alone, the name's extension picks it).

A movie track (QuickTime 5's movie in a movie) shows its child movie, a
file beside the parent named by a URL or an alias, looped or clipped as
the track says.

Wired movies run their actions as QuickTime 5 did: on sprites, text
tracks (and their hypertext links), Flash tracks, child movies (their
rate and time, another child loaded), QuickTime VR panoramas and objects,
music tracks' notes, the movie's lists (filled from XML), and strings. A
GoToURL goes to the program first; a movie beside this one then opens in
its place, and other URLs go to the Mac's handler for them (nothing is
fetched by Blue Box itself). An AppleScript a movie runs (DoScript) runs
if the program doesn't take it. A custom action handler a movie opens is
the component it names, and actions QuickTime didn't have go to the
program's own handler, which the controller helps run them. A program
that asks for the controller's custom button gets it at the right of the
bar.

The effects dialog (QuickTime's standard parameter dialog) lists the
effects with their parameters, each edited as the effect describes it,
and effects components of other makers with their own descriptions.
Effects files put in the Extensions folder of Blue Box's System Folder
(Buena Software's Effects Pack, say) are listed without the program
registering them, as QuickTime registered them at start-up.

Video capture programs (BTV, VideoIN, BigEye) digitize a test pattern:
colour bars and a running time code. `bluebox set <app> camera on` (or
`--camera` for one run) gives them the Mac's camera as well, as QuickTime's
default video digitizer; only in a window, and macOS asks once whether
Blue Box may use it. Headless runs never touch the camera.

### Sound, speech and MIDI

Sound plays through the Mac's output with nothing to set up. Programs that
speak (the Speech Manager, MacinTalk) are heard through macOS's voices
(`--speech avspeech` uses the newer speech engine); Blue Box's MacinTalk
needs no copy of Apple's and speaks with macOS's Fred (Kathy for a female
voice), which sounds like it. On Linux they speak through speech-dispatcher with
whatever synthesizer it has (eSpeak NG, Piper, RHVoice ...): the classic
voices become its voice types by gender and age (Junior a boy's, Ralph an
older man's, Victoria a woman's), Whisper and a few others the
synthesizer's own voices where it has them (eSpeak NG's whisper, croak and
Robosoft), and the `speech-voices` setting changes the choice, e.g.
`bluebox set "Some Program" speech-voices "Victoria=female2;Fred=English (America)+klatt"`
(a voice type, `+` and one of the synthesizer's variants, or one of its
voices by the name `spd-say -L` gives; the same pairs appear as the
settings page's Speech field). The `BLUEBOX_SPEECH_VOICES` environment
variable overrides the setting. MIDI Manager programs play through the Mac's
General MIDI synthesizer, or to and from CoreMIDI devices when there are
any. On Linux, QuickTime's music (music tracks, the Note Allocator, the
tune player, MIDI files) and the MIDI Manager's notes play on FluidSynth
with a General MIDI SoundFont, mixed into the PipeWire sound: install
`fluidsynth` and `fluid-soundfont-gm` (Arch: `fluidsynth` and
`soundfont-fluid`), or name another SoundFont with
`BLUEBOX_SOUNDFONT=~/sf2/GeneralUser.sf2 bluebox run ...` (Blue Box also
looks for `~/.local/share/soundfonts/default.sf2`); without them a run
says so once and has no music. The MIDI Manager's host ports are the ALSA
sequencer's: what programs send goes to every MIDI port that takes input
(a USB MIDI interface, a synthesizer program; not Midi Through), and every
port that plays comes in, as with CoreMIDI. A program that records sound (SimpleSound's Add…, a video capture
program, anything using the Sound Input Manager) uses the Mac's microphone;
macOS asks once whether Blue Box may use it.

### 3D and games

3D is drawn by the Mac's GPU through Metal: QuickDraw 3D, RAVE and OpenGL
(Apple's OpenGL 1.2 for Mac OS 9 and Conix's that X-Plane 4 carries, with
GLU) are Blue Box's own, so nothing needs macOS's deprecated OpenGL. A
frame drawn for a window on the screen stays on the GPU: the screen's
presenter draws it from the renderer's own copy over the Mac's screen,
at the window's scale (1.5x, 2x) and, for an OpenGL full screen that
keeps the screen's size, scaled to fill it, pixel for pixel as it shows
once the frame is in the Mac's memory. The frame goes into that memory
only when something wants it there (the program reading or drawing on
the screen, a snapshot, or the program stopping drawing for half a
second); a headless run, with no window to show it, reads each frame back
as before. `BLUEBOX_PRESENT_GL_3D=0` reads every frame back on macOS too,
and `BLUEBOX_DEBUG_HOST=1` says which a run does:

    BLUEBOX_DEBUG_HOST=1 BLUEBOX_PRESENT_STATS=1 bluebox run Nanosaur 2>&1 | grep -E 'present: 3D|3D [0-9]'

A
program's OpenGL errors can be watched with `BLUEBOX_GL_ERRORS=1 bluebox run
...`, which says each on stderr with the call it came from. OpenGL has its
accumulation buffer (for pixel formats that ask for one), colour index mode
(an 8-bit pixel format without AGL_RGBA, shown through the screen's colour
table, with partial index masks), OpenGL 1.2's imaging subset (colour
tables, convolution, the colour matrix, histogram and minmax) and the
logical operations (`glLogicOp`'s sixteen, on colours and on indexes; an
Apple silicon Mac's GPU reads the frame in its shaders, other GPUs a copy
of it, which `BLUEBOX_GL_NOFETCH=1 bluebox run ...` also takes on Apple
silicon, to compare). The texture environment covers GL 1.3's combiner
(`GL_TEXTURE_ENV_MODE` set to `GL_COMBINE`): the `COMBINE_RGB`/`COMBINE_ALPHA`
functions (replace, modulate, add, add-signed, interpolate, subtract and
the two dot3 forms), each argument's source (texture, constant, primary or
previous) and operand, and `RGB_SCALE`/`ALPHA_SCALE`, so a game's bump- or
light-mapping passes draw as they should rather than falling back to plain
modulation. A
hibernated or rewound program keeps all of it: its accumulation buffer and
imaging state come back with the rest of its OpenGL.

A game that goes full screen with OpenGL at a resolution of its own
(`aglSetFullScreen` with a width and height, as X-Plane 5 and TACS do) gets
the Mac's screen at that size, as a monitor of the time switched modes:
in a window, the window takes the new size; full screen, the smaller screen
is scaled up to fill the display. Your Mac's own display resolution is
never changed. The screen goes back to its size when the game leaves full
screen. A size smaller than a Mac screen (below 512×342), or a named Mac
with a built-in screen (`--machine plus`), keeps the screen as it is and
scales the game's frame to fill it instead. `bluebox run ... --log unimpl`
says which happened:

    aglSetFullScreen: the screen made 640x442 (was 1024x768)

Some 3D games (Bugdom, Nanosaur) look for ATI's 3D engine and, without
one, use a smaller view and no fog. `bluebox set Bugdom rave-engine ati`
gives such a game Blue Box's engine answering as ATI's (`--rave-engine
ati` for one run). It is off by default, since a game that finds it may
take a path that draws wrongly, but the games known to want it have it
already: Bugdom, Nanosaur, Tomb Raider I and II, and BS's Flying Circus
(whose trees and smoke are blended only on ATI's engine).

A 3D game runs at its own pace headless too: on a headless run's clock
(ten million instructions a second) a 3D frame costs the game nothing, so a
game timed by its frames drew thousands a second; now each drawable puts at
most one 3D frame on the screen a tick, sixty a second, as a swap waiting
for the display did. Weekend Warrior's intro and attract mode go by at
their real speed (`bluebox run "Weekend Warrior™ " --headless --keys
"wait:60000000,click:512/384,return,wait:100000000,snap:ww.png"` is in a
game), as with `--realtime`. `BLUEBOX_PACE=0` turns it off, with the
wall clock's frame pacing.

Games' 3D sound (SoundSprocket) is placed by Blue Box: a sound source to
the listener's left is heard on the left, quieter with distance and outside
its cone. There is nothing to set up: SoundSprocket's speaker dialog
accepts the host's own output as it is.

### ColorSync

Programs have ColorSync 2.6 (2.5 for 68k programs): ICC profiles (version 2
and version 4, including version 4's multi-process tables), colour worlds
that really convert colours by any of the four rendering intents (absolute
colorimetric keeps each profile's own white), and QuickDraw's drawing matched
when a program asks for it, pictures with embedded profiles included. Older
ColorSync 1.0 profiles open as themselves, their chromaticities, response,
name and custom data read as the 1.0 elements, and match as the profile they
amount to. The ColorSync Profiles
folder holds an sRGB system profile and a generic gray one, made by Blue
Box, and any `.icc` or `.icm` files you add. The image calls of ColorSync's
scripting library work on JPEG and TIFF files: the profile embedded in one
read, replaced or taken out, and an image matched, proofed or linked through
profiles into a new file with the destination's profile in it. The system
(display) profile a program or the ColorSync control panel chooses, and the
defaults it sets by colour space, by use and by display, are kept in a
`ColorSync Preferences` file in the System Folder's Preferences folder, so
they are still in force the next time you run.

### Shared libraries

A program's PowerPC shared libraries, and the libraries of the Apple Shared
Library Manager (ASLM: files holding `libr` or `Libr` resources, such as
IPNetRouter 68K's `OTModl$Proxy` or a FoxPro program's `FoxTools.mlb`),
are found in Blue Box's System Folder's Extensions folder, or beside the
program (its folder and the folders in it), where an archive usually keeps
what its installer would have put in Extensions, or in a folder a program
registers itself (MacLinkPlus's "DataViz" folder). Blue Box is its own
Shared Library Manager, for 68k and PowerPC programs alike: Apple's
"Shared Library Manager" extension isn't needed. A library is loaded into
the run that asks for it, and unloaded again when the last part of the
program that used it lets it go. Programs can make a library's objects by
their class ID (NewObject), ask which classes there are and cast objects
between them. The manager's own classes are Blue Box's too: its lists,
hash lists and their iterators, match and hash objects, semaphores,
operations, notifiers and schedulers (a task scheduler's operations run
at SystemTask time), laid out as Apple's so libraries built on them work.
ASLM's support libraries (TArray, TLinkedList, timers) are Apple's, not
Blue Box's: a program that needs them finds them when Apple's "Shared
Library Manager" and "Shared Library Manager PPC" files (with their
resource forks) are put in the Extensions folder, `~/Library/Application
Support/Blue Box/Macintosh HD/System Folder/Extensions`, or beside the
program. A library that asks for the application's own fragment from its
file (GetDiskFragment) gets the running application, as on a Mac, so
plug-ins that call back into their program find its state: RealPlayer
G2's installer opens its setup wizard full size and goes through its
pages. A plug-in that needs a library found nowhere is refused, as the
Code Fragment Manager refused it, and the program goes on without it
(QuarkXPress skips an XTension whose library is missing); the log names
the library (`cfm: ... not loaded: it needs library ...`). A program that
needs one itself still starts, and stops naming the library when it
first calls it.

Apple's own libraries are Blue Box's and need no copies: vecLib, for
instance (Mac OS 9's vDSP FFTs and filters, BLAS, vector maths and big
integers), runs its batches on the host's Accelerate on macOS. A program
that brings its own copy of such a library gets Blue Box's.

The Text Encoding Converter is Blue Box's too (the host converts most
encodings; ISO-2022, HZ and UTF-7 keep their shift state from one of a
program's calls to the next, and a program's own fallback handler is
called for characters an encoding lacks). Its plug-ins, files of type
`ecpg`, are used for the conversions and sniffers Blue Box hasn't got
when they are in the System Folder's Text Encodings folder, where Apple's
installers put them:

    cp -R "Text Encodings" ~/Library/Application\ Support/Blue\ Box/Macintosh\ HD/System\ Folder/

`--log seg` names each plug-in found and the conversions it adds.

### Opening other programs' documents: the Translation Manager

Blue Box has Macintosh Easy Open's Translation Manager. Translators
(Easy Open's translation extensions: 'thng' files of `xlat` components,
such as MacLinkPlus's or Apple's PC Clipboard Translators) are found in
the System Folder's Extensions folder and the folders in it, and in the
System Folder's own translator folders, and are used as Easy Open used
them, 68k or PowerPC:

- a program's Open dialog also lists the documents a translator makes
  into the kinds it opens, and opening one gives the program a translated
  copy, "Name (Converted)", beside the original (or in Temporary Items
  when that folder can't be written);
- a document given to a program that doesn't open its kind (`bluebox run
  SimpleText Letter.rtf`, or a drop) is translated first, whether the
  program takes Apple events or reads its documents at launch (its
  AppFiles, as older programs did);
- a document whose own application is missing is opened, translated, in
  one that is there;
- in Mac OS 8 and 9's Finders (run as the system's Finder), double-clicking
  a document whose application is missing offers the applications that
  open it, as it is or translated; an application is highlighted under a
  dragged document it opens only after translating; and a Document
  Converter file (an application of creator `tran`, as MacLinkPlus made
  them) translates the documents dropped on it beside them;
- a Document Converter run with documents converts them beside them, as
  Easy Open did, without running the converter itself:
  `bluebox run "to ClarisWks 4.0 document" SAMPLE.RTF` makes
  "SAMPLE.RTF (Converted)", a ClarisWorks 4 document. MacLinkPlus's own
  "Document Converter", which names no format, asks what to convert to,
  among every kind its translators make;
- pasting translates what is on the Clipboard into the kind the program
  asks for.

DataViz's MacLinkPlus 8.1 for Easy Open (on Mac OS 7.6.1's CD) works when
installed as its installer did: "MacLinkPlus for Easy Open" in the
Extensions folder and the "DataViz" folder of translator libraries in the
System Folder (Shared Library Manager libraries, which it registers
itself). It reads Word 4 to 6, ClarisWorks 1 to 4, WordPerfect, RTF and
many DOS and Windows formats, and names them in the choice dialog
("WordStar 3, 4 document"); it is older than ClarisWorks 5 and says it
can't read that format. The first translation shows its one-time "First
Use" screen (Continue Translation).

ClarisWorks 5.0's installer puts in "MacLinkPlus for ClarisWorks", an
Easy Open translator of MacLinkPlus 9.7, with its DataViz libraries in
the System Folder's "Claris" folder. It translates Word, WordPerfect and
MS Works documents into ClarisWorks 4 documents and ClarisWorks 4
documents into those, so ClarisWorks 5 opens a Word 6 document given to
it (`bluebox run ClarisWorks "Manual (Word 6)"`, choosing the way in the
dialog). It doesn't read ClarisWorks 5's own format either.

MacLinkPlus 9.0.2 and DataViz FileView come on Mac OS 8.1's CD (and
Mac OS 8's), in "Software Installers/MacLink Plus", an Apple Installer
script with six archives. Import your CD's image and run its Installer:

```sh
bluebox import "Mac OS 8.1.iso"
M="$HOME/Library/Application Support/Blue Box/Library/Mac OS 8.1/Mac OS 8.1/Full Install Pieces/Software Installers/MacLink Plus"
bluebox run "$M/Installer" "$M/MacLinkPlus Installer"
```

Easy Install (Install, then Restart, which ends the run and starts the
Finder again if one was running) puts the Power
Mac translators in the System Folder's "DataViz" folder, "MacLinkPlus for
Easy Open" in Extensions, MacLinkPlus Setup in Control Panels and the
programs in "MacLinkPlus 9.0" on Macintosh HD; Custom Install picks parts
(FileView alone, say). FileView shows any file as text, says what kind it
is, which program made it and whether MacLinkPlus translates it, gives
Translation Tips, and changes a file's type and creator (Edit menu):

```sh
bluebox run "$HOME/Library/Application Support/Blue Box/Macintosh HD/MacLinkPlus 9.0/DataViz FileView™" \
    "Copy Cat Docs (MS Word 5)" "Planet List" SAMPLE.RTF
```

Its first look at a document shows MacLinkPlus's one-time "First Use"
screen (Continue Translation); Next goes on to the next document.

MacLinkPlus's Easy Open translations into other programs work as
MacLinkPlus 8.1's do (above). Blue Box runs a 68k program on a Power Mac
(the `power-mac` setting, on by default), where the Power Mac install's
component runs its PowerPC half with the Power Mac translators, beside the
program's 68k code, as on a Power Mac. A run as a 68k Mac (a 68k processor
or a classic Mac chosen, or the setting off) takes the 68k half and needs
the 68k translators: choose Custom Install and "MacLinkPlus for 68k
Macintosh" for those:

```sh
bluebox set SimpleText power-mac off     # or bluebox run SimpleText "Planet List" --no-power-mac
```

A 68k Mac's run that finds such a component installed says so when it
ends (`try bluebox set SimpleText power-mac on`). FileView
opens any kind of document, and is given each as it is, never translated
first (its `translate-documents` setting is off; `bluebox set <app>
translate-documents off` does the same for another viewer that opens
anything).

When no one translator makes a document what is wanted, two do it one
after the other (Word 5 to text by one, text to another kind by the
next). When there is more than one way, a dialog asks which. Programs
that call the Translation Manager themselves get the translators' lists,
paths and translations.

Each translator's lists (the kinds it reads and makes) are kept between
runs in `~/Library/Caches/Blue Box/Translators` (`$XDG_CACHE_HOME/bluebox/
Translators` elsewhere), so a run asks only the translators that are new
or whose files changed. `BLUEBOX_TRANSLATOR_CACHE=0 bluebox run ...` asks
them all every time.

The host is a translator too: RTF, and (on macOS) Word 97 to 2004, Word
2007 and later and OpenDocument text become styled text, as SimpleText
keeps it; text becomes RTF; JPEG, PNG, GIF, TIFF, BMP, JPEG 2000 and
Photoshop pictures become PICT, and PICT becomes PNG, JPEG or TIFF. So
SimpleText opens a `.rtf`, `.docx` or `.png` file. `BLUEBOX_HOST_TRANSLATORS=0`
turns the host's translators off.

## Writing new programs: the native SDK

New programs can be written against the classic Toolbox as native 64-bit
code, in C or Swift, with no 68k or PowerPC compiler. `BlueBoxSDK` is a C
library (`#include <BlueBoxSDK.h>`, or `import BlueBoxSDK` in Swift) whose
calls go straight to the same Toolbox the emulated programs use, in the
host's byte order with 64-bit pointers. `NewPtr` and `NewHandle` take host
memory, so a program isn't held to 4 GB. A program hands its main to
`BBRun`, which starts the machine and calls it:

```c
#include <BlueBoxSDK.h>

static int app_main(int argc, char **argv) {
	Rect r = { 50, 30, 250, 330 };
	Str255 title;
	CopyCStringToPascal("Hello", title);
	WindowPtr w = NewWindow(NULL, &r, title, true, documentProc,
	    (WindowPtr)-1, true, 0);
	/* ...a WaitNextEvent loop drawing into w... */
	return 0;
}

int main(int argc, char **argv) { return BBRun(argc, argv, app_main); }
```

The SDK has QuickDraw's basics and the Window, Menu, Event, Dialog and
Control Managers, TextEdit, `SpeakString` and the Memory Manager; the File
Manager (the `FSSpec` calls, `FSRead`/`FSWrite` and the other high-level
calls, the parameter block calls such as `PBGetCatInfoSync`, `FindFolder`);
Standard File (`StandardPutFile`, `StandardGetFile`) and Navigation
Services (`NavGetFile`, `NavPutFile` ...) with the Apple Event Manager's
descriptors; and Open Transport's
client calls (endpoints, `OTConnect`, `OTSnd`, `OTRcv`, DNS through
`OTInetStringToAddress`, notifiers as ordinary functions, options with
`OTOptionManagement` in host order); the Sound Manager (`SndNewChannel`,
`SndDoCommand` with callbacks, `SndPlay` of a `'snd '` resource,
`SndPlayDoubleBuffer`, `SysBeep`, `SndAddModifier` with a native
modifier, the Sound Converter, MACE, `'snd '` and AIFF headers, sound
preferences, and recording with the Sound Input Manager); the Scrap Manager (`PutScrap`,
`GetScrap` and Carbon's `PutScrapFlavor` ...); the List Manager; and a
program's own definition procedures: `RegisterWindowDefinition` (and its
Control, Menu and List counterparts) makes a native function the WDEF,
CDEF, MDEF or LDEF of that resource ID, and `SetDialogItem` takes a
native user item. Carbon's way needs no resource: `CreateCustomWindow` and
`CreateCustomControl` take the native procedure in a spec (a control's
settings in a `Collection`, which the SDK has too):

```c
WindowDefSpec spec = { kWindowDefProcPtr, { NewWindowDefUPP(my_wdef) } };
CreateCustomWindow(&spec, kDocumentWindowClass, kWindowStandardDocumentAttributes, &bounds, &window);
```

Open Transport's `OTRcv` and `OTRcvUData` can hand back a chain of
`OTBuffer` (pass `kOTNetbufDataIsOTBufferStar` as the size and the address
of an `OTBuffer *`), read with `OTReadBuffer` and given back with
`OTReleaseBuffer`; `PBHGetVolParms` fills a `GetVolParmsInfoBuffer`; and
`CustomGetFile` and `CustomPutFile` take native hooks, filters and your own
data pointer (`NewDlgHookYDUPP`, `NewFileFilterYDUPP` ...). `OTAlloc` makes
a `TCall`, `TUnitData` or `TOptMgmt` with buffers sized for the endpoint,
and a print job's idle procedure (`NewPrIdleUPP` in `prJob.pIdleProc`) is
called after each page.

Sound can be converted in your own buffers (`SoundConverterOpen`,
`SoundConverterConvertBuffer`, or `SoundConverterFillBuffer` taking its
input from a native procedure) and recorded into them: the device is the
host's microphone in a windowed run (macOS asks you the first time) and
silence headless, and the interrupt and completion routines are plain
functions. `SndRecord` shows the Sound Manager's own Record/Stop/Save
dialog and gives back a `'snd '` handle.

```c
long ref;
static char buf[44100];
SPBOpenDevice(NULL, siWritePermission, &ref);
SPB spb = { .inRefNum = ref, .count = sizeof buf, .bufferLength = sizeof buf, .bufferPtr = buf };
SPBRecord(&spb, false);                     /* spb.count bytes of sound in buf */
SPBCloseDevice(ref);
```

That is about 800 calls, most of them generated by `Generators/sdk.py` from
`Generators/defs/sdk.yaml` (adding a call is usually one line there), with
Open Transport and the File Manager's high-level glue written by hand on top.

A program that links `BlueBoxSDKWindowed` as well runs in windows, as
`bluebox run` runs a classic program: rootless windows with the Mac menu
bar as the host's (`--screen WxH` gives the whole screen in a window
instead), the clipboard, sound, speech and file panels. Given
`--headless` it runs without a window on the instruction clock, with
`--keys` scripts and screenshots as `bluebox run --headless` takes them
(`--file-answer PATH` answers its open and save dialogs). It prints with
the Printing Manager (`PrOpenDoc`, `PrOpenPage` ... on a `THPrint` of its
own, `PrGeneral`) or the Carbon session calls (`PMSessionBeginDocument`
...), to wherever Blue Box's printing goes (see [Printing](#printing));
headless, `--print-to out.pdf` writes the pages to a file.

A native program takes and sends Apple events as a classic one does (see
[Apple Events](#apple-events-and-applescript)): it installs handlers with
`AEInstallEventHandler`, hands `kHighLevelEvent`s to `AEProcessAppleEvent`,
and gets the required events: Open Documents for `--open FILE` or a file
dropped on it, Print Documents for `--print FILE`, Open Application
otherwise, and Quit when it is asked to quit. `AESend` reaches the program
itself, other Blue Box runs by their signature (`--signature CODE` gives a
native program one) and `bluebox send`. `LaunchApplication` starts a
classic program with Blue Box and another native program as itself.

```c
static OSErr open_docs(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon) {
	/* AEGetParamDesc(evt, keyDirectObject, typeAEList, &list), then each FSSpec */
	return noErr;
}
AEInstallEventHandler(kCoreEventClass, kAEOpenDocuments, NewAEEventHandlerUPP(open_docs), NULL, false);
```

```sh
.build/release/SDKTextEdit --headless --realtime --signature BBte &
bluebox send --to BBte odoc notes.txt       # the editor opens it
bluebox install --native .build/release/SDKTextEdit --signature BBte
osascript -e 'tell application "SDKTextEdit" to open POSIX file "/tmp/notes.txt"'
```

`bluebox install --native` makes the program a macOS bundle (in
`~/Applications/Blue Box`, as for classic programs): documents dropped on
it open in it, and AppleScript and other macOS applications reach its
handlers; its scripting dictionary comes from the `aete` in its
`--resources` file, or is the Required Suite's. MacsBug's break (the
programmer's switch, `--debugger stop`) stops a native program at its next
Toolbox call, and `Debugger` and `DebugStr` stop there too.

From Swift, `import BlueBoxSDKSwift` (a library beside `BlueBoxSDK`) gives
the same C calls with Swift's conveniences next to them: `pascal("Title")`
for a Pascal string, `try check(FSpCreate(...))` turning an `OSErr` into a
thrown `MacOSError`, `Rect(left:top:width:height:)` and `r.contains(p)`, and
closures where the Toolbox wants a procedure. A definition procedure is a
value with a closure for each message (`WindowDefinition`,
`ControlDefinition`, `MenuDefinition`, `ListDefinition`); the Toolbox's
save-and-restore habits are scoped calls (`withPort`, `withPenState`,
`withForeColor`, `withLockedHandle`); `MenuChoice(MenuSelect(where))` splits
a choice, and an `EventRecord` has `character` and `commandDown`:

```swift
import BlueBoxSDKSwift

let filter = makeModalFilterUPP { dialog, event, item in
    if event?.pointee.what == Int16(keyDown) { item?.pointee = 1; return true }
    return false
}
SetWTitle(window, pascal("Sketch"))
try check(SndNewChannel(&channel, Int16(sampledSynth), 0, makeSndCallBackUPP { _, cmd in print("done") }))

var chips = MenuDefinition()                 // a Colour menu of colour chips
chips.size = { m in (width: 120, height: Int(CountMItems(m)) * 18) }
chips.draw = { m, r in /* each item's chip and name */ }
chips.itemAt = { _, r, p in Int16((Int(p.v) - Int(r.top)) / 18 + 1) }
chips.hilite = { m, r, item, on in /* the item drawn hilited or not */ }
try setMenuDefinition(colourMenu, chips)
```

(A Swift program that imports all of `Darwin` or `Foundation` sees macOS's
own `Rect` and `Point` beside the SDK's, and the overlay's conveniences
are on the SDK's: import only what it needs, `import func Darwin.exit`.)

Three samples are built with the package: `SDKTextEdit` (C, a text
editor that opens, prints, speaks a selection and takes the required Apple
events, with Undo and Redo through every state of the text kept in one
5 GB handle of host memory), `SDKSketch` (Swift on the overlay: drawing in
colours chosen from a palette of swatches drawn by its own CDEF or from a
Colour menu of chips drawn by its own MDEF, a note for each stroke, Undo,
Speak Drawing, printing with the Carbon session calls, and every stroke
kept in a history in one 5 GB handle; `--history-gb N` chooses either
program's history size) and `SDKFetch` (C, an
HTTP downloader in the manner of Fetch: Open Transport for DNS and TCP, a
progress bar, Standard File to save).

```sh
swift build -c release --product SDKTextEdit
.build/release/SDKTextEdit                  # in windows; File > Quit ends it
.build/release/SDKTextEdit --headless --print notes.txt --print-to notes.pdf
.build/release/SDKFetch http://example.com/ # a URL to start with (Command-G gets it)
sh scripts/sdk-samples.sh        # runs all three headless and saves screenshots;
                                 # SDKFetch against a web server on 127.0.0.1
```

[docs/SDK.md](docs/SDK.md) has the design: threads, callbacks, memory and
what each call converts.

## Looking inside a program

`bluebox inspect` lists a file's resources with what they hold: strings,
picture and icon sizes, sound formats, menus, dialogs and the `SIZE` flags.
With `--export` it saves them as files a modern Mac opens: pictures (drawn by
Blue Box's own QuickDraw) and icons as PNG, sounds as WAV, strings and text as
UTF-8.

```sh
bluebox inspect "SimpleText"
bluebox inspect "SimpleText" --export SimpleText-resources
bluebox inspect "SimpleText" --type snd --id 128 --export sounds
```

`--type` and `--id` choose resources; chosen ones with no modern format are
saved as they are (`.bin`). `bluebox rsrc FILE` lists the resources alone.

```sh
bluebox exports "OpenGLLibrary" --missing   # a PowerPC library's exports Blue Box lacks
bluebox sdef "Scriptable Text Editor"       # the scripting dictionary its bundle gets
bluebox movie-speed BarrelWalk.mov          # how fast Blue Box's decoders play a movie
```

`bluebox exports` reads a PowerPC library (a stub library from Universal
Interfaces, the library itself, or CFMDump's `CFM Symbols.txt`) and says
which of its exports Blue Box provides.

#### What a run does

`--log` names what to log, comma separated: `traps` (every Toolbox call),
`unimpl` (calls Blue Box lacks), `seg` (segment loads), `rsrc` (resources),
`mem` (the Memory Manager), `cpu`, `speech` (the Speech Manager's callbacks,
timed), `idle` (a program waiting by spinning, found, and every five
seconds how many frames it drew and the display showed) and `keys` (each
key the host tells, and when the program sees it by GetKeys, the KeyMap or
its event, in milliseconds of the host's monotonic clock). The log goes to
stderr; a windowed program's unexpected stop (said in an alert, as a Mac
said "… has unexpectedly quit"; on Linux GTK's, and the run then ends with
status 1) and the option hints are also kept in
`~/Library/Logs/Blue Box/Blue Box.log`. `--census` keeps going past calls
Blue Box lacks and lists every call the program made. A headless run
stops after 50 million instructions unless `--max N` says otherwise.

`--walk-menus` has a headless run choose every menu item it can, dismissing
the dialogs they open, and say each step, for finding what breaks. It makes
up no serial number: a registration's Demo or Not Yet button is pressed,
or the user's own serial is typed from a file they keep (`BLUEBOX_SERIALS`,
a line a program: creator, versions, file name, then `name=...`,
`serial=...`), never logged. `--redraw-check out.png` repaints everything at
the end of a run, lets the program redraw and saves where the two differ
(screens where its incremental drawing missed something):

```sh
bluebox run "Some Program" --headless --walk-menus --log unimpl
bluebox run "Some Program" --headless --census --log traps 2> traps.txt
bluebox run "Some Program" --headless --redraw-check redraw.png
```

`BLUEBOX_NATIVE_DIALOGS=headless` has a headless run take the dialogs a
window would show as host alerts (above, [the screen and
windows](#the-screen-and-windows)) the way it takes alerts, answered with
the default button, and log each ("dialog shown natively (ModalDialog):
[1 OK default] [2 Cancel cancel] ..." and the item chosen, or why one
stays a dialog): to see which of a program's dialogs a user gets as
alerts.

```sh
BLUEBOX_NATIVE_DIALOGS=headless bluebox run "Some Program" --headless --walk-menus
```

#### MacsBug and lldb

Blue Box is a Mac with MacsBug installed. By default a program's own
`Debugger`, `DebugStr` and `SysBreak` calls are logged (the message, where
from and how often) and the program goes on, as `g` in MacsBug would;
`--debugger halt` stops the run there, `--debugger quiet` only counts
them, and `--debugger stop` opens MacsBug there.

MacsBug itself is Blue Box's own, for 68k and PowerPC code: `g`, `gt`,
`t`, `s`, `mr`, `ss`, `es`; breakpoints with counts, conditions and
commands (`br`, `brc`, `brd`); trap breaks and trap logging (`atb`, `att`,
`athc`, `atr`, `atp`, `atc`, `atd`, `dx`); memory shown (`dm` with
templates, `db`, `dw`, `dl`, `dp`), set (`sm`, `sb`, `sw`, `sl`) and searched
(`f`); disassembly (`il`, `ip`, `id`); the registers (`rd`, `td`, `tf`, and
setting them); the stack crawl, across 68k and PowerPC code where Mixed
Mode switched (`sc`, `sc6`, `sc7`); the heaps (`hz`, `hx`, `hd`, `ht`,
`hc`); and `wh`, `how`, `ev` and `help`, with expressions over registers,
low memory and trap and routine names. A step over a trap shows
the call with its arguments and result.

In a window, a program's application menu has a Debug submenu (Break into
MacsBug, Show MacsBug, Stop at the Program's Debugger Calls) when the
developer tools are installed, or when its `debugger` setting is `menu`
(`stop` also stops at its own Debugger calls; `off` keeps the menu away).
Control-Option-Command-D is the programmer's switch. The MacsBug window has
the output, a command line with its history (Return alone repeats the last
command), the registers, and Go, Step, Step Into, Return and Break buttons.

Headless, MacsBug takes its commands from a file (`--debugger-script F`, one
or more a line separated by `;`) or the command line (`--debug "..."`), run
from the first instruction: each stop runs the next ones until one goes on,
and what MacsBug prints goes to stdout. The `--keys` step `debug` breaks in.

```sh
bluebox set "Some Program" debugger menu
bluebox run "Some Program" --headless --debug "atb GetResource;g;sc;g"
```

`--gdb PORT` gives lldb a gdb-remote stub on 127.0.0.1: the headless run
waits for lldb to attach, then starts stopped. lldb sees the program's
processor (PowerPC, or 68k) with its registers and memory, disassembles
PowerPC code, and its breakpoints and steps are MacsBug's:

```sh
bluebox run "Some Program" --headless --gdb 1234 &
lldb -o "gdb-remote 1234"
```

#### Finding what damages a heap

Programs that write past the end of a block destroy the header of the
block after it, and the crash comes later, somewhere else. Two debugging
options find the culprit:

- `BLUEBOX_HEAPCHECK=n` checks the heaps after every nth Toolbox call (1
  for every one) and stops the program with "heap damaged by X", the call
  after which the damage was found. With 1, it also checks on the way into
  each call, so damage the program's own code did between two calls is
  told from damage a call did. A handle the program points elsewhere on
  purpose is not damage: at another of its blocks, at a buffer on its
  stack, emptied, or still at a block it has since disposed of.
- `BLUEBOX_HEAPWATCH=1` stops the program at the very instruction that
  writes into a heap's structure: a block's header, a zone header's
  `bkLim` or `hFstFree`, or a master pointer (changing a master pointer's
  flags, as 24-bit programs do with `BSET #7`, is allowed). It watches the
  68k and PowerPC processors, interpreted or translated, and only the
  program's own stores: the Toolbox's writes are not watched. The log
  names the instruction, its address and routine (the `CODE` resource and
  offset, or the PowerPC fragment, and the MacsBug or traceback name), and
  the block it ran past the end of (pointer or handle, its size, the
  resource it holds) and by how much; stores into a block's unused tail
  are logged and allowed. A run watched this way is slower: up to twice
  as slow on busy PowerPC code, little on most programs.

  It watches the Toolbox's own writes too (but the Memory Manager's): a
  Toolbox call that writes past a block, or into a header, is named with
  the Blue Box routines that did it.

```sh
BLUEBOX_HEAPWATCH=1 bluebox run "Some Program" --headless --walk-menus --log mem
```

Every block a program makes also has a small grace area after it, which
it never sees (`GetPtrSize` and `GetHandleSize` say what it asked for): a
program that writes a few bytes past a block, as many did harmlessly on
a real Mac, leaves the next block's header whole. The log says when a
block was written past its end. A program that writes further than the
16 bytes given can have more (up to 128, or none with 0), and a heap
damaged after a block says which to try:

```sh
bluebox set "Firefall Demo" grace-area 32
```

## After Dark

After Dark's graphics modules (Flying Toasters, Fish!, the third-party ones
and After Dark 4's) run as the screen saver they were written for: in a
window, over the whole display, over a running program when you leave it
alone, or as a macOS screen saver. You don't need the After Dark control
panel itself, only its modules.

**1. Import the modules.** After Dark came on floppies or CDs, usually
archived. Import the archive or disk image, as with any program:

```sh
bluebox import "After Dark 2.0x.sit"
```

The modules are the files of type `ADgm` (After Dark 1 to 3 and most
third-party ones) or `A4gm` (After Dark 4). Keep each one in its folder as
it was installed: some read files beside them. After Dark 4's modules also
need the "After Dark 4.0 Shared" library, beside the module or in the
Extensions folder, as the installer put it. An archive holding a module
works too, without importing it.

**2. Run one.** Give its name (it is found in the library and on the Mac's
disk) or a path. Any key, click or mouse move ends it:

```sh
bluebox screensaver "Flying Toasters"                 # in a window
bluebox screensaver "Flying Toasters" --fullscreen    # over the whole display (on Linux, GTK's fullscreen window)
bluebox screensaver "Flying Toasters" --sound         # sound is off unless asked for
```

**3. Change its settings.** Each module has up to four controls (sliders,
pop-ups, check boxes) and sometimes setup buttons. `--control I=V` sets
control I (0 to 3 from the top) to V, and `--button B` presses a setup
button first, with `--file-answer PATH` for a file it asks for (PICS
Player's Choose File, Slide Show's folder). As After Dark kept them in the
module, the settings stay from one run to the next, in "After Dark
Settings" beside the library; the module file itself isn't changed.
`--backdrop IMAGE` gives modules that work on what's on the screen
(Puzzle, Spotlight) a picture to start from (any image macOS reads; on
Linux a PNG or JPEG).

```sh
bluebox screensaver Fish! --control 0=80
bluebox screensaver "PICS Player" --button 1000 --file-answer "Dancing Bears"   # press its first setup button, answer the file dialog
```

**4. Take turns.** Several modules, or a folder of them, take turns as
After Dark's Randomize had them, a minute each by default:

```sh
bluebox screensaver "After Dark Files" --every 120 --random
```

**5. Blank a running program.** `--screensaver` on `run` blanks the
screen after `--idle` minutes without input, as After Dark did; the waking
key or click isn't passed on, and the program's screen comes back as it was:

```sh
bluebox run SimpleText --screensaver "Flying Toasters" --idle 5
```

**6. Use it as your Mac's screen saver.** `scripts/build-saver.sh` builds
`Blue Box After Dark.saver` (for Apple silicon and Intel Macs), which runs
the modules imported into the library. Double-click it to install it,
choose it in System Settings > Screen Saver, and pick the module and its
settings with Options: its controls, its own setup buttons (run in a
sheet), and modules taking turns. One module covers all the displays.

**7. Use it as your Linux desktop's screen saver.**
GNOME and KDE Plasma have no screen savers of their own to add to (only
screen blanking and the lock), so Blue Box brings its own: a small daemon,
started with your session, that waits until you have been away for the
delay you choose and then runs the modules full screen on every display,
taking turns, until a key, a click or the mouse. Turn it on with the
switch on the shell's Screen Saver page (which also picks the delay, the
modules, how often they change, their order and sound), or from a terminal:

```sh
bluebox screensaver --install-autostart   # start it with each session (~/.config/autostart)
bluebox screensaver --daemon &            # and now
bluebox screensaver --status              # what this desktop offers, and what is set up
bluebox screensaver --remove-autostart    # no longer (and stop the one running)
```

It finds out how long you've been away from whatever the desktop offers:
GNOME's Mutter (on Wayland or X11), Wayland's ext-idle-notify (KDE Plasma
on Wayland, sway and the other wlroots desktops), X11's screen saver
extension on any X session, or `org.freedesktop.ScreenSaver`. A program
that keeps the screen on (a video playing) keeps the modules away too.
It never stops the desktop's own lock: set the lock's and the screen
blanking's delays longer than the screen saver's (GNOME: Settings › Power
› Screen Blank and Privacy › Screen Lock; Plasma: System Settings › Screen
Locking and Power Management). When the desktop blanks or locks, the
modules stop; after you unlock they come back the next time you're idle.

On an X11 session with xscreensaver, the modules can be one of its hacks
instead: `bluebox screensaver --xscreensaver` draws into the window
xscreensaver gives it. The packages install it as `bluebox-afterdark`
with its description for xscreensaver-settings; add it to your
`~/.xscreensaver` (the command prints the line, or `--write` adds it),
then choose Blue Box After Dark in xscreensaver-settings:

```sh
bluebox screensaver --install-xscreensaver           # print the line for ~/.xscreensaver
bluebox screensaver --install-xscreensaver --write   # or put it there
```

The line looks like this (the packages' path, or your bluebox's):

```
  "Blue Box After Dark"  /usr/libexec/xscreensaver/bluebox-afterdark --root \n\
```

With no modules named, the daemon and the hack use the Screen Saver
page's; `--all-displays` with `--fullscreen` covers every monitor from a
terminal too.

Also useful:

- **Depth:** the screen is 8 bits deep unless `--depth` says; a module
  that stops saying it needs another depth ("requires Millions of
  colours") runs again at that depth.
- **Several displays:** `--monitor WxH+X+Y`, given once for each display
  (the main one first), hands the module each display as one of After
  Dark's monitors. On Linux, with `--fullscreen`, each is shown on one of
  the desktop's monitors in turn (all of them on the first when there are
  fewer).
- **68k:** `--68k` runs a module as on a 68k Mac, After Dark 4's included
  (through After Dark 3's linker).
- **Headless:** `--seconds 10 --png-every 2 frames` draws off-screen and
  saves a PNG every 2 seconds.

`bluebox help` has the rest.

## The Talking Moose

Steve Halls's Talking Moose (1.21, 1988, and EDUCORP's New Talking Moose!)
is a desk accessory: a moose that pops up in the corner of the screen and
makes remarks when you leave the Mac alone, through MacinTalk. Blue Box runs
it with its own MacinTalk, which speaks through macOS's voices, so you don't
need Apple's.

**1. Import it.** Import the archive it came in (`bluebox import
"Talking Moose.sit"`). You need the Moose's file (a Font/DA Mover suitcase
such as `Moose1.21`), kept in its folder. Phrase files beside it, such as
Uli's Moose phrase files, add to what it says.

**2. Try it.** Run the file. It opens in a small host with the Moose in its
Apple menu, the way System 7 ran desk accessories:

```sh
bluebox run "Moose Folder/Moose1.21"
```

**3. Make it a menu bar application.** This is how it's meant to be used:
no Dock icon, its menu in the menu bar's status area, and the Moose
popping up over your desktop when you haven't typed or clicked for a
while. Your typing and clicking in other applications count as activity,
as they would have on a Mac (moving the pointer doesn't); with Quick stop
on, a key or click while it talks stops it.

```sh
bluebox install "Moose Folder/Moose1.21" --background --name "Talking Moose"
```

That makes `Talking Moose.app` in `~/Applications/Blue Box`, with its own
copy of Blue Box and of the Moose's folder, so you can move it to
`/Applications`. Its menu has Tell a Joke, Be Quiet, Moose Settings (the
Moose's own Talk Settings window), Open at Login, Suspend, Hibernate, and
Quit, when it says goodbye (no save points: a background program's menu
leaves them out). Its settings are kept in Blue Box's System Folder, in
Preferences:Talking Moose Prefs.

Its voice is macOS's Fred, the voice closest to MacinTalk's, with its
inflection, or in a monotone when Robotic is on (for a run, `--speech
avspeech` uses the newer speech engine). Without Fred it speaks with the
system voice. With `--machine plus`, `se` or `classic`, a copy of
Apple's MacinTalk in the Moose's folder is used instead, speaking through
the emulated Mac's own sound.

## What doesn't work yet

The things a user might expect that aren't there yet, one line each;
[PLAN.md](PLAN.md) has the details and what is next.

- **Linux:** the core, headless runs and the GTK 4 host (the screen in a
  window or rootless), with sampled sound and recording through PipeWire,
  speech through speech-dispatcher, printing to PDF, CUPS and AirPrint
  (GTK's print and page setup dialogs as the host's panels), OpenGL, QuickDraw 3D and RAVE through EGL, QuickTime's
  JPEG through libjpeg, music (QuickTime's General MIDI and the MIDI
  Manager) on FluidSynth and the ALSA sequencer, hibernation and save
  points, game controllers (evdev), `install` (a desktop launcher) and the
  shell (with hibernation, suspending, its MacsBug, the screen saver in a
  window and a tray icon; without export or scripting), the Blue Box
  Browser and the After Dark modules as the desktop's screen saver (an
  idle daemon for GNOME, Plasma and the rest, and an xscreensaver hack)
  (M12, M24). Snapshots
  don't cross between Linux and macOS. Quick Look previews and thumbnails,
  the `.saver` module and Sparkle updates are macOS-only by decision.
- **Intel Macs and x86-64 Linux:** the JIT's x86-64 back end has been run
  only emulated (Rosetta in Docker on Apple silicon), not yet on an Intel
  processor (M12), AltiVec's SSE forms included. The After Dark
  screen saver's Intel half is built but untried.
- **Mac OS X programs** that load Mac OS X's own frameworks (Mach-O code)
  don't run; Carbon programs that use only CarbonLib do (M20).
- **Hand checks still wanted** for the interactive parts of programs side by
  side (activation, the Application menu with a real Finder, drags between
  two runs' windows), for scripting bundles and Blue Box.app from macOS,
  for Script Editor's Save and Save As, and for scripts compiled here run by
  a real Mac's AppleScript (M14, M21).
- **QuickTime:** Sorenson Video 3 is checked against FFmpeg on one corpus
  picture and on synthetic streams (the corpus has no Sorenson Video 3
  movie), and with B-frames it shows each picture a frame late, as FFmpeg
  hands them out; Flash tracks' MP3 sounds need macOS's decoder (other hosts leave them
  silent), a Flash sound starts up to a sixth of a second after its frame
  shows, and Flash 6's Nellymoser sounds (which QuickTime never played) stay
  silent (M4, M20).
- **Printing:** Apple's own printer drivers' code runs only with
  `print-driver own`, and only Apple's StyleWriter 7.2.3 and StyleWriter
  II have been checked so (to the stand-in printer; the colour drivers,
  ImageWriter and LaserWriter drivers not; PrintMonitor's background
  printing through a driver isn't there); the Chooser's StyleWriter is
  otherwise Blue Box's, speaking lpstyl's reverse-engineered protocol,
  checked only against lpstyl's own coding, Apple's driver's bytes and
  Blue Box's stand-in printer, not a real StyleWriter; CID-keyed fonts
  aren't read (none are in the corpus), a Multiple Master font's
  instances are drawn only by name (no Font Creator to make them), and
  Type 1 widths are whole pixels (no fractional widths); Page Setup's
  Smooth Text and Smooth Graphics change nothing (M13).
- **Accurate timing** is a 68000's cycles for every 68k processor (a
  later processor's own instructions costed as the nearest 68000 one's, or
  by their bus cycles alone); PowerPC code has no cycle model (M22).
- **Open Transport:** link-level frames go only between copies of Blue
  Box on this Mac (a simulated Ethernet), never onto the real network, so
  IPNetRouter routes and masquerades between copies on that Ethernet and
  out through the Mac's sockets (TCP, UDP and pings), but not the copy's
  own programs' traffic (their endpoints are the Mac's sockets), nor in
  from the Mac's side (its Port Mapping's inbound entries); TCP/IP's
  settings are the Mac's and can't be changed from a program, and the
  interfaces, routes and ARP entries a program sets are that copy's own
  (PLAN.md's backlog).
- **OpenGL:** logic ops and partial index masks are drawn only on an Apple
  silicon Mac's GPU (an Intel Mac's draws the fragment as it is).

## For maintainers

### Releases

`scripts/release.sh` (or `make release`) builds `Blue Box.app` with a version
number, signs it with the Developer ID certificate and the hardened runtime
(`scripts/BlueBox.entitlements`) and zips it:

```sh
make release VERSION=1.2                                # build/BlueBox-1.2.zip, for testing
NOTARY_PROFILE=zenwheel-notary make release VERSION=1.2 # the release itself
```

With `NOTARY_PROFILE` (a `notarytool` keychain profile) set, it notarizes and
staples the app, zips it to `releases/BlueBox-1.2.zip`, and runs Sparkle's
`generate_appcast`, which signs the zip with the EdDSA key in the login
keychain, makes deltas from the older zips in `releases/` and rewrites
`releases/appcast.xml`. Then it tags the commit `v1.2` (annotated, not
pushed; a `v1.2` already on another commit stops it before it builds), so
`make packages` afterwards builds Linux packages numbered `1.2`. It
publishes nothing: push the tag, copy `releases/` to
`~/Developer/zenwheel-site/static/software/bluebox/` and run that site's
`deploy.sh`. The shell reads the appcast from
<https://www.zenwheel.com/software/bluebox/appcast.xml>. `releases/` is not
in git (it is backed up separately); keep the old zips there for the deltas.
`scripts/release.sh -h` says more.

### Compatibility reports

`sh scripts/compat-reports.sh` reads the open reports with
`gh`, groups them by creator, version, option and value, and prints each
group's count, issues, reasons and proposed row (read-only; `--from FILE`
reads saved `gh issue list --json number,title,body` output). An approved
row goes into its table in `Sources/BlueBoxHost/Compatibility.swift`; then
`.build/release/bluebox compat-matrix --markdown > docs/OPTIONS.md` (a test
fails while the doc is out of date).

## What's in the repository

| | |
|---|---|
| `Sources/Toolbox` | The Toolbox managers, trap dispatch, the Code Fragment Manager and Mixed Mode, MacsBug, the OpenGL and 3D renderers (C) |
| `Sources/CPU68K`, `Sources/CPUPPC` | The 68k and PowerPC interpreters and JITs |
| `Sources/CCore` | Guest memory, the machine's clock, logging and the JITs' shared code (C) |
| `Sources/ForkStore`, `Sources/ClassicFiles` | AppleDouble, MacBinary, resource forks, HFS and disk images; classic file operations for the host (Swift) |
| `Sources/BlueBoxHost`, `Sources/BlueBoxShell`, `Sources/bluebox` | The macOS host, the shell and every command (a library), and the command-line tool's one-line main (Swift) |
| `Sources/BlueBoxPreview`, `Sources/BlueBoxThumbnails` | The Quick Look extensions that show classic files in the macOS Finder |
| `Sources/BlueBoxSDK`, `Sources/BlueBoxSDKWindowed`, `Sources/BlueBoxSDKSwift`, `Samples/` | The native SDK, its windowed runs, its Swift overlay and its sample programs ([docs/SDK.md](docs/SDK.md)) |
| `Sources/BlueBoxSaver` | The After Dark screen saver for macOS (Swift; `scripts/build-saver.sh`) |
| `Sources/MACE`, `Sources/FFDecoders`, `Sources/GLUTess` | The MACE sound decoder and the Sorenson Video 1 and 3 and QDesign Music decoders (from FFmpeg), and GLU's polygon tessellator (SGI's libtess) |
| `Generators/` | Generates trap tables, glue and structure layouts from the API definitions in `Defs/` |
| `Tests/` | Unit tests, CPU test vectors, probe programs |

Apple software (ROMs, System files) and third-party applications are not part
of the repository. Put applications you want to try in `Software/`, which
git ignores.

## Licence

MIT, except `Sources/MACE` and `Sources/FFDecoders` (FFmpeg's MACE,
Sorenson Video 1 and 3 and QDesign Music decoders, with the parts of
FFmpeg's H.264 decoder Sorenson Video 3 uses: LGPL 2.1 or later),
`Sources/GLUTess` (SGI Free Software License B 2.0) and the fonts and
definitions listed in [LICENSE](LICENSE).
