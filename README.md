# Blue Box

Blue Box runs classic Macintosh applications (System 7.1 to Mac OS 9.2) on
modern macOS. It doesn't emulate a whole Mac and needs no Apple ROM or System
file. Instead it reimplements the Mac Toolbox (QuickDraw, the Window, Menu,
Dialog, Resource, File and Sound Managers, and the rest) in C, and runs each
application's code on built-in 68k and PowerPC interpreters. Each classic
application runs as its own macOS application, with its windows on the macOS
desktop and its files kept as ordinary files with AppleDouble sidecars
(`._name`).

It is a work in progress. [PLAN.md](PLAN.md) has the milestones and
[docs/COMPATIBILITY.md](docs/COMPATIBILITY.md) has the latest results from
running a corpus of applications. Linux support is planned (M12) but not
there yet.

## Building

You need:

- macOS 13 or later
- Xcode 16 or later (Swift 6 and the macOS SDK), or the matching Command Line Tools

Build:

```sh
swift build -c release
```

The program is `.build/release/bluebox`. To run the tests:

```sh
swift test
```

Or with make: `make` builds `bluebox` and `build/Blue Box.app`, `make test`
runs the tests and `make clean` removes the build products and the app.

The generated sources (`*_gen.c`) are checked in;
`uv run --with pyyaml python Generators/gen.py` regenerates them from `Defs/`
and `Generators/defs/`.

### Cleaning

```sh
swift package clean      # removes the build products in .build, keeping the package cache
swift package reset      # removes all of .build: the next build starts from nothing
rm -rf build             # removes build/Blue Box.app (scripts/make-app.sh makes it again)
```

A build that behaves oddly after switching branches or Xcode versions
usually needs only `swift package clean`; `swift package reset` is for when
that isn't enough.

These are optional and found at run time:

- **[The Unarchiver](https://theunarchiver.com)'s `unar`** (`brew install unar`) imports StuffIt, Compact Pro and other archives. MacBinary, BinHex and disk images need nothing extra.
- **[VLC](https://www.videolan.org/vlc/)** in `/Applications` plays the QuickTime movies Blue Box's own decoders don't (Sorenson Video, QDesign Music and the like); Cinepak, Animation, Graphics, Apple Video, Photo-JPEG and their sounds need nothing extra.

## Installing

Put `bluebox` somewhere stable on your `PATH`. The application bundles it
makes refer to it by its path, so don't move it afterwards.

```sh
sudo install -m 755 .build/release/bluebox /usr/local/bin/bluebox
```

### As a Mac application

```sh
sh scripts/make-app.sh          # makes build/Blue Box.app
```

`Blue Box.app` holds everything it needs:

- the program, with its fonts built in;
- The Unarchiver's `unar`, when it's installed here (Homebrew), so archives import without it;
- [Sparkle](https://sparkle-project.org), with which the shell checks for updates (Blue Box ▸ Check for Updates…);
- its icon (drawn by `bluebox make-iconset`) and the licences.

Opening it shows the shell. Dropping archives or disk images on its icon
imports them. Copy it to `/Applications` before using `install`, because the
application bundles that `install` makes refer to it where it is. QuickTime
movies still need VLC.app installed.

The command-line tool is the app's own program. Link it onto your `PATH` to
use it from Terminal (with no arguments it opens the shell):

```sh
sudo ln -s "/Applications/Blue Box.app/Contents/MacOS/bluebox" /usr/local/bin/bluebox
```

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
`releases/appcast.xml`. It publishes nothing: copy `releases/` to
`~/Developer/zenwheel-site/static/software/bluebox/` and run that site's
`deploy.sh`. The shell reads the appcast from
<https://www.zenwheel.com/software/bluebox/appcast.xml>. `releases/` is not
in git (it is backed up separately); keep the old zips there for the deltas.
`scripts/release.sh -h` says more.

## Running classic applications

Classic software usually comes as an archive or a disk image. Import it into
the library (`~/Library/Application Support/Blue Box/Library`, or set
`BLUEBOX_LIBRARY` to use another folder):

```sh
bluebox import "SimpleText.sit"     # .sit .sea .cpt .hqx .bin .img .dsk .toast .iso ...
bluebox apps                        # list what's in the library
```

Then run an application by name or path:

```sh
bluebox run SimpleText
bluebox run "Prince of Persia" --depth 8
```

`run` also accepts an archive directly; it imports it first.

To make a macOS application for it in `~/Applications/Blue Box`, with its
Finder icon and with document drag and drop:

```sh
bluebox install SimpleText
```

A desk accessory file (a Font/DA Mover suitcase) runs too, in a small host
of Blue Box's own with the file's desk accessories in its Apple menu. One
that lives in the background, like the Talking Moose (1988), can become a
menu bar application: no Dock icon, its menu in a status item (Tell a
Joke, Be Quiet, Moose Settings, Open at Login, Quit), and the Moose popping
up over your desktop when you leave the Mac alone. `--background` makes a
bundle with its own copy of Blue Box and of the program's folder, which you
can move to `/Applications`:

```sh
bluebox install "Moose Folder/Moose1.21" --background --name "Talking Moose"
```

`export` goes further: a Mac application that runs the program on a Mac
without Blue Box, to copy anywhere or give away (when its licence lets
you). It carries its own Blue Box, the program's folder, the fonts and
extensions of Blue Box's System Folder, the program's settings and theme,
its icon and document types, signed ad hoc or with a Developer ID
(`--sign`), and notarized when asked (`--notarize` with a notarytool
keychain profile). What the program saves goes to
`~/Library/Application Support/<bundle id>`, never into the application.
The shell's Export as App… does the same:

```sh
bluebox export SimpleText --to ~/Desktop
```

The shell is a window listing the library's applications with their
settings. Its sidebar's search field finds applications by name or folder,
and a folder's context menu moves the whole folder to the Trash. You can drop
archives on it to import them:

```sh
bluebox shell
```

Some useful options for `run`:

| Option | |
|---|---|
| `--depth 1\|2\|4\|8\|16\|32` | Screen depth. Older games often want 8. |
| `--scale 1\|1.5\|2\|3` | Make classic windows bigger on modern displays. |
| `--ppc` / `--68k` | Choose the code to run in a fat application: PowerPC by default, or 68k (as `bluebox set <app> cpu 68040` does for one application). PowerPC-only applications always run PowerPC code. |
| `--cpu 68000\|68020\|68030\|68040` | The processor a 68k program runs on: a Quadra 800's 68040 by default; a 68030, 68020 or 68000 for programs written for those (the 68000 takes address errors and has no 68020 instructions; the 68020 and 68030 have their instruction caches). `--fpu none\|68881\|68882\|68040` chooses the FPU. |
| `--addressing 24\|32` | 24-bit addressing ignores the top byte of every address, as a Mac without 32-bit mode did. A 68k program not marked 32-bit clean gets it by default. |
| `--machine plus\|se\|classic\|macii` | Present a classic Mac: its processor (a 68000, or the Mac II's 68020 and 68881), 24-bit addressing, its memory map (a compact Mac's 4 MB with the 512×342 screen near the top of RAM and its chips at `$EFE1FE` and the rest; the Mac II's 8 MB, ROM at `$800000` and chips at `$F00000`), ROM and System 6.0.8. `--cpu`, `--fpu` and `--addressing` change the machine's own. |
| `--timing fast\|accurate` | How fast a 68000 runs. Fast, the default, runs it at this Mac's speed (it is still a 68000: 24-bit, address errors, no 68020 instructions). Accurate gives it a compact Mac's speed: its clock cycles counted at 7.8336 MHz, QuickDraw's drawing taking ROM QuickDraw's time, and in a window no faster than that, for games that time themselves by the Plus (Down Hill Racer and Glypha 3.0 get it unless a timing is chosen). Other processors have no cycle model yet, so accurate changes nothing for them. |
| `--appearance native` | Use macOS window frames. A Kaleidoscope scheme can be given instead. |
| `--headless --screenshot out.png` | Run without a window and save the screen at the end. |
| `--background` | No Dock icon or menu bar: the program's menus are in a status item, its windows float over the desktop. |

`bluebox set <app> depth 8` (or `cpu`, `fpu`, `addressing`, `timing`, `scale`)
remembers a setting for one application. `bluebox --help` lists everything.

Rootless, the Mac screen is the size of the display. A game that redraws the
whole screen on a large display redraws millions of pixels a frame; `bluebox
set <app> screen 1024x768` gives it a period screen instead: its windows are
placed under the menu bar as usual, and when it takes the whole screen the
screen is scaled up to fill the display, with black around it (`--screen
1024x768 --rootless` does the same for one run). A program that takes the
whole screen for the first time gets `screen 1024x768` from its next run;
`screen display` keeps the display's size, `screen default` forgets it.

Command keys go to the program, as on a Mac, Command-Q too. The host keeps
a few, in a window, in the whole screen and rootless:

| Keys | |
|---|---|
| Command-Option-Q | Force Quit, for a program that ignores Command-Q. |
| Command-H, Command-Option-H | Hide and Hide Others, unless the program has a Command-H item of its own. |
| Control-Option-Command-H | Hibernate: save the program to disk and quit; opening it again resumes it where it was. It works when the program hides the menu bar or reads the keyboard itself (a game); when the program can't be saved, an alert says why. |
| Control-Option-Command-S | Make Save Point: save the program where it is and go on, as a game's quick save. Nothing quits or pauses for more than a moment; its sound plays on and its network connections stay open. "Saved" shows over its window. |
| Control-Option-Command-R | Restore Save Point: go back to the latest save point at once, in the same windows, without asking, as a game's quick load. Its sound and connections are those of the save point's moment (a connection is over, as after resuming). "Restored" shows over its window. |

Make Save Point and Restore Save Point are also in the application menu
after Hibernate. Opening a program offers its save points beside its
hibernated snapshots; it keeps its newest five of each, apart
(`bluebox set <app> keep-save-points N`, `keep-snapshots N`). A headless run
takes `savepoint` and `restore` in `--keys`, and `--savepoint-check` says
whether the machine put back is the one saved.

### Apple Events

A running application takes Apple Events as it would from the Finder or
another program. Documents opened on its Dock icon or bundle arrive as
Open Documents; `bluebox send` sends one from the command line (to the only
application running, or the one `--to` names by process ID or creator):

```sh
bluebox send odoc letter.txt
bluebox send dosc "some script"     # Do Script, for applications that take scripts
bluebox send quit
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

### Networks, file servers and serial ports

These can also be set per application, or for every application, in the
shell's settings window or with `bluebox set` (`appletalk`, `modem-port`,
`printer-port`, `appleshare`).

| Option | |
|---|---|
| `--appletalk local` | AppleTalk between copies of Blue Box on this Mac (the default). |
| `--appletalk lan` or `lan:en0` | AppleTalk on the local network as LocalTalk over UDP, the way other emulators and LToUDP routers speak it. Works over Wi-Fi. |
| `--appletalk bridge:en5` | EtherTalk on a wired interface, with real Macs, netatalk servers and AppleTalk routers. It asks for an administrator password when AppleTalk opens. Wi-Fi isn't offered: AppleTalk doesn't get through it. A VM's network (UTM's `bridge100`) works. |
| `--appletalk off` | No AppleTalk. |
| `--appleshare tcp:host/Volume` | Mount a file server's volume as a disk while the program runs (AFP over TCP, e.g. netatalk or Mac OS 9 file sharing). |
| `--appleshare atalk:Server:AFPServer@*/Volume` | The same over AppleTalk (with `--appletalk` on). Put `user:password@` before the server to log in; without it you are a guest. Repeatable. |
| `--modem-port S`, `--printer-port S` | What a serial port connects to: `modem` (the modem port's default: a Hayes modem whose `ATDT host:port` dials over TCP), `modem:PORT` (one that also answers calls to PORT), `tcp:HOST:PORT`, `listen:PORT`, `pty`, a device such as `/dev/cu.usbserial`, or `none` (the printer port's default). |
| `--realtime` | Headless runs follow real time, so networked copies agree on it. |

### Internet Config: name, servers and proxies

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

MacTCP programs (Fetch, Eudora, IRC and Telnet clients) use the Mac's own
network with no setup, over Wi-Fi and VPNs too. MIDI Manager programs play
through the Mac's General MIDI synthesizer, or to and from CoreMIDI devices
when there are any.

### Looking inside a program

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
saved as they are (`.bin`).

## After Dark

After Dark's graphics modules (files of type `ADgm`: Flying Toasters, Fish!,
the third-party ones, and After Dark 4's `A4gm` modules with the After Dark
4.0 Shared library beside them or in the Extensions folder) run as the
screen saver they were written for:

```sh
bluebox screensaver "Flying Toasters"                  # in a window; any key, click or mouse move ends it
bluebox screensaver "Flying Toasters" --fullscreen
bluebox screensaver Fish! --seconds 10 --png-every 2 frames   # headless, a PNG every 2 seconds
bluebox screensaver "After Dark Files" --every 120 --random  # the modules of a folder, two minutes each
bluebox screensaver Clock --monitor 640x480+0+0 --monitor 512x384+640+0  # two displays
bluebox run SimpleText --screensaver "Flying Toasters" --idle 5  # blank after 5 idle minutes
```

`--control I=V` sets one of the module's four controls, `--button` presses a
setup button first (PICS Player's Choose File, with `--file-answer`), and
`--backdrop IMAGE` gives modules that work on the screen (Puzzle, Spotlight)
a picture to start from. As After Dark kept them in the module, the settings
(the controls given, what the module's setup chose) are kept from one run
to the next, in "After Dark Settings" beside the library; the module file
isn't changed. A module that asks for another depth ("requires Millions of
colours") runs again at that depth. `bluebox help` has the rest.

`scripts/build-saver.sh` builds `Blue Box After Dark.saver`, a macOS screen
saver (for Apple silicon and Intel Macs) that runs the modules imported into
the library. Double-click it to install it, choose it in System Settings >
Screen Saver, and pick the module and its settings with Options: its
controls, its own setup buttons (run in a sheet), and modules taking turns.
One module covers all the displays, each one of its monitors.

## What's in the repository

| | |
|---|---|
| `Sources/Toolbox` | The Toolbox managers, trap dispatch, the Code Fragment Manager and Mixed Mode (C) |
| `Sources/CPU68K`, `Sources/CPUPPC` | The 68k and PowerPC interpreters |
| `Sources/ForkStore` | AppleDouble, MacBinary, resource forks, disk images |
| `Sources/BlueBoxHost`, `Sources/bluebox` | The macOS host and the command-line tool (Swift) |
| `Sources/BlueBoxSaver` | The After Dark screen saver for macOS (Swift; `scripts/build-saver.sh`) |
| `Generators/` | Generates trap tables, glue and structure layouts from the API definitions in `Defs/` |
| `Tests/` | Unit tests, CPU test vectors, probe programs |

Apple software (ROMs, System files) and third-party applications are not part
of the repository. Put applications you want to try in `Software/`, which
git ignores.

## Licence

MIT, except `Sources/MACE` (LGPL 2.1 or later) and the fonts and definitions
listed in [LICENSE](LICENSE).
