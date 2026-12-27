// classic: the command line (blueboxMain, called by Sources/bluebox/main.swift).
//
//   bluebox run <app> [--census] [--max N] [--log traps,unimpl,seg,rsrc,mem,cpu]
//                     [--gestalt sel=value]...
//   bluebox import <macbinary-file> <dest-dir>
//   bluebox rsrc <file>
//   bluebox inspect <file> [--export DIR] [--type TYPE] [--id N]
//   bluebox exports <PowerPC library>... [--missing]

#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif
import CCore
import ClassicFiles
import Foundation
import ForkStore
import BlueBoxHost
import Toolbox
#if canImport(AppKit)
import AppKit
#endif
#if os(Linux)
import HostGTK
#endif

/// Write to standard error (fd 2; glibc's `stderr` global is not concurrency-safe).
func eprint(_ s: String) {
    var bytes = Array(s.utf8)
    _ = bytes.withUnsafeMutableBytes { write(2, $0.baseAddress, $0.count) }
}

func fail(_ message: String) -> Never {
    eprint("bluebox: \(message)\n")
    exit(1)
}

/// --appleshare: AppleShare volumes to mount.
nonisolated(unsafe) var appleShares: [String] = []
/// --file-answer's paths, taken in turn by open and save dialogs.
nonisolated(unsafe) var headlessFileAnswers: [String] = []

/// The machine's open and save dialogs answered from headlessFileAnswers,
/// one each, in turn; with none left they are cancelled.
func installFileAnswers() {
    machine_set_file_handler({ _, pathOut, pathSize, _ in
        guard let pathOut, !headlessFileAnswers.isEmpty else { return false }
        let answer = headlessFileAnswers.removeFirst()
        let bytes = Array(answer.utf8.prefix(pathSize - 1)) + [0]
        bytes.withUnsafeBufferPointer { pathOut.update(from: UnsafeRawPointer($0.baseAddress!).assumingMemoryBound(to: CChar.self), count: bytes.count) }
        eprint("bluebox: file dialog answered with \(answer)\n")
        return true
    }, nil)
}
/// --speech: system (NSSpeechSynthesizer; on Linux speech-dispatcher), avspeech
/// (AVSpeechSynthesizer), speechd (speech-dispatcher, Linux) or record:FILE.
nonisolated(unsafe) var speechBackend = "system"
#if os(Linux)
let hostSpeechBackends = ["system", "speechd"]

/// The machine's speech through speech-dispatcher, Linux's host speech (a
/// windowed run's by default, a headless one's when --speech asks).
/// Without it the run is silent: its utterances end at once, as headless.
func installSpeechd() {
    var why = [CChar](repeating: 0, count: 256)
    if !machine_set_speech_speechd(&why, why.count) {
        eprint("bluebox: no speech: \(why.withUnsafeBufferPointer { String(cString: $0.baseAddress!) })\n")
    }
}
#else
let hostSpeechBackends = ["system", "avspeech"]
#endif
nonisolated(unsafe) var speechGiven = false
/// --sound record:FILE: the host's sound and MIDI logged, played nowhere.
nonisolated(unsafe) var soundRecord: String?
/// The host's camera for QuickTime's video digitizers: asked for (--camera
/// or the camera setting) in a run with a window; the windowed hosts then
/// give the machine the camera (ClassicVideoInput).
nonisolated(unsafe) var cameraWanted = false
/// --sound offline: a headless run's sound and music through the host's
/// engines, rendered to nowhere (no output device).
nonisolated(unsafe) var soundOffline = false
/// --sound host: a headless run's sound played on the host's output, as a
/// windowed run's (PipeWire on Linux, with its default source as the
/// microphone; CoreAudio on macOS).
nonisolated(unsafe) var soundHost = false

/// Where the JIT keeps translations: the user's caches folder.
func defaultJITCache() -> String {
    let home = ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory()
    if let e = currentExport { return ExportBundle.cacheFolder(home: home, bundleIdentifier: e.bundleIdentifier) + "/JIT" }
    #if os(macOS)
    return home + "/Library/Caches/Blue Box/JIT"
    #else
    let base = ProcessInfo.processInfo.environment["XDG_CACHE_HOME"] ?? home + "/.cache"
    return base + "/bluebox/jit"
    #endif
}

/// Where the Translation Manager keeps the translators' lists between
/// runs: beside the JIT's translations.
func defaultTranslatorCache() -> String {
    (defaultJITCache() as NSString).deletingLastPathComponent + "/Translators"
}

/// The machines --machine knows, for its message.
func machineNames() -> String {
    var names: [String] = []
    var i: Int32 = 0
    while let m = hw_profile_at(i) { names.append(String(cString: m.pointee.name)); i += 1 }
    return names.joined(separator: ", ")
}

func usage() -> Never {
    eprint(usageText())
    exit(2)
}

/// The highlight colour setting: its colour, or with none (or host) in a
/// window, macOS's selection colour.  (On Linux a GTK window follows the
/// desktop's accent colour instead: followDesktopAccent, HostGTK.swift.)
func applyHighlight(_ setting: String?, interactive: Bool) {
    highlightFollowsHost = setting.flatMap(parseHighlight) == nil
    if let rgb = setting.flatMap(parseHighlight) {
        machine_set_hilite_color(rgb.0, rgb.1, rgb.2)
        return
    }
    #if canImport(AppKit)
    if interactive { MainActor.assumeIsolated { useHostSelectionColor() } }
    #endif
}

/// Whether the run's highlight colour is the host's (no colour set, or host).
nonisolated(unsafe) var highlightFollowsHost = true

/// The host's accent colour (each part 0 to 1) as the highlight colour and
/// the Appearance Manager's accent: the highlight a light tint of it, as
/// macOS makes its selection colour from its accent (the blue accent's
/// #B3D7FF is three tenths of it over white).
func hostAccentColors(_ r: Double, _ g: Double, _ b: Double) -> (hilite: (UInt16, UInt16, UInt16), accent: (UInt16, UInt16, UInt16)) {
    func word(_ v: Double) -> UInt16 { UInt16((max(0, min(1, v)) * 65535).rounded()) }
    func tint(_ v: Double) -> UInt16 { word(0.3 * v + 0.7) }
    return ((tint(r), tint(g), tint(b)), (word(r), word(g), word(b)))
}

/// The commands only macOS's bluebox has, and why (Linux refuses them).
let macOnlyCommands: [String: String] = [
    "sdef": "a macOS application bundle's scripting definition",
    "export": "a macOS application bundle that stands alone",
    "install-tools": "macOS's command line tools folder",
    "make-iconset": "a macOS icon set",
]

/// Whether this is Linux's build, whose help is its own.
#if os(Linux)
let linuxBuild = true
#else
let linuxBuild = false
#endif

/// bluebox's help, this system's: Linux's (linux) leaves out the commands
/// and options built only on macOS (bundles, the shell and Browser, AirPrint,
/// bridged AppleTalk, AppleScript ...) and says what the others do there.
func usageText(linux: Bool = linuxBuild) -> String {
    /// macOS's lines, or Linux's (each ending in a newline; none for "").
    func os(_ mac: String, _ lin: String) -> String { linux ? lin : mac }
    let headless = os("""
              --headless run without a window (the default on Linux for now)

        """, """
              --headless run without a window (the default where there is no display)

        """)
    let newFresh = os("""
              --new      start another copy even if the program is running already
                         (otherwise that one comes to the front, resumed if suspended,
                         and is given the documents), or hibernated (its snapshot kept)
              --fresh    a hibernated program starts fresh, its snapshots kept (otherwise
                         an interactive run asks which snapshot to resume)

        """, "")
    let windows = os("""
              --background  run in the background: no Dock icon or menu bar; the
                         program's menus are in a menu bar status item (with Open at
                         Login and Quit), its windows and what an INIT or desk accessory
                         draws on the desktop float over the host's (the Talking Moose)
              --screen-window  show the whole classic screen in one window instead of
                         rootless windows (implied by --screen)
              --rootless  rootless windows even with --screen or a display setting of screen:
                         --screen 1024x768 --rootless gives the program a period screen, its
                         windows placed under the menu bar at their size, the whole screen,
                         when it takes it, scaled to fit the display (as the screen setting)
                         The host keeps a few keys from the program: Command-Option-Q
                         (Force Quit), Command-H and Command-Option-H (Hide, Hide Others,
                         unless the program has a Command-H item) and Control-Option-
                         Command-H (Hibernate: save it to disk and quit; opening it again
                         resumes it), in a window, in the whole screen and rootless

        """, """
              --screen-window  show the whole classic screen in one window instead of
                         rootless windows (implied by --screen; as a display setting of screen)
              --rootless  rootless windows (each of the program's windows a window of its
                         own, the default) even with --screen or a display setting of screen;
                         in a window Ctrl is Command (Ctrl-Q quits), Alt is Option and the
                         Super key Control

        """)
    let pacing = os("""
                         entries are always logged.  A program drawing frames faster than the
                         display's 60 a second waits for its next refresh, with a host or
                         --realtime (BLUEBOX_PACE=0 turns that off).  A window's run unseen
                         (minimized, hidden, covered) uses at most a tenth of the host, behind
                         another application's windows half (BLUEBOX_THROTTLE=0 turns that off)

        """, """
                         entries are always logged.  A program drawing frames faster than the
                         display's 60 a second waits for its next refresh, with a host or
                         --realtime (BLUEBOX_PACE=0 turns that off)

        """)
    let debuggerStop = os("""
                         stop opens Blue Box's MacsBug there (in a window: its console; headless:
                         the --debugger-script commands)

        """, """
                         stop opens Blue Box's MacsBug there (the --debugger-script commands)

        """)
    let lowmemExample = os("""
                         DoubleTime=20 (windowed runs take the first four from macOS)

        """, """
                         DoubleTime=20

        """)
    let screenSize = os("""
              --screen WxH  screen size (default 1024x768, or the display's, or the program's screen
                     setting; a game known to need a 13-inch monitor's 640x480 gets that, the
                     whole screen in a window)

        """, """
              --screen WxH  screen size (default 1024x768, or the program's screen setting; a
                     game known to need a 13-inch monitor's 640x480 gets that)

        """)
    let jit = os("""
              --jit      translate 68k and PowerPC code to host code (the default on arm64),
                         keeping translations in ~/Library/Caches/Blue Box/JIT between runs;

        """, """
              --jit      translate 68k and PowerPC code to host code (the default on arm64),
                         keeping translations in ~/.cache/bluebox/jit between runs;

        """)
    let camera = os("""
              --camera   QuickTime's sequence grabber may digitize the host's camera (a digitizer
                         called Camera, the default one, beside the test pattern); only with a
                         window, and macOS asks once whether Blue Box may use the camera

        """, "")
    let appletalk = os("""
              --appletalk A  AppleTalk on LocalTalk over UDP: local (the default; copies
                         on this host play each other), lan (the local network, other
                         emulators and routers that speak LToUDP), lan:IF (the local
                         network through interface IF, e.g. lan:en0), bridge:IF (EtherTalk
                         on wired interface IF, with real Macs, file servers and routers;
                         asks for an administrator password when AppleTalk opens),
                         router:HOST[:PORT] (LToUDP by unicast to a router's hub, port
                         1955 by default, where multicast doesn't pass: a Tailscale
                         tailnet, the internet; HOST a name or an IPv4 or IPv6 address)
                         or off.

        """, """
              --appletalk A  AppleTalk on LocalTalk over UDP: local (the default; copies
                         on this host play each other), lan (the local network, other
                         emulators and routers that speak LToUDP), lan:IF (the local
                         network through interface IF, e.g. lan:eth0),
                         router:HOST[:PORT] (LToUDP by unicast to a router's hub, port
                         1955 by default, where multicast doesn't pass: a Tailscale
                         tailnet, the internet; HOST a name or an IPv4 or IPv6 address)
                         or off.

        """)
    let serialDevice = os("""
                         /dev/cu.usbserial, file:PATH (what is sent is added to the

        """, """
                         /dev/ttyUSB0, file:PATH (what is sent is added to the

        """)
    let scale = os("""
              --scale S  host points per Mac pixel: 1, 1.5, 2 or 3 (default 1, or the app's or the
                         default setting), so classic interfaces are bigger on modern displays

        """, """
              --scale S  host pixels per Mac pixel: 1, 2 or 3 (default 1, or the app's or the
                         default setting), so classic interfaces are bigger on modern displays

        """)
    let speech = os("""
              --speech S  speech through system (NSSpeechSynthesizer, the default), avspeech
                         (AVSpeechSynthesizer, also used when the system one is missing)
                         or record:FILE (requests logged, callbacks at once, no sound); given
                         to a headless run, system and avspeech speak there too; on Linux,
                         system is speechd (speech-dispatcher, with whatever synthesizer it has)

        """, """
              --speech S  speech through system (speech-dispatcher, with whatever synthesizer
                         it has, the default; speechd is the same) or record:FILE (requests
                         logged, callbacks at once, no sound); given to a headless run, system
                         speaks there too

        """)
    let soundHost = os("""
                         --sound host: a headless run's played on the host's output as a windowed
                         run's, its clock following real time (on Linux through PipeWire, its
                         default source the microphone; silent when there is no PipeWire server)

        """, """
                         --sound host: a headless run's played on the host's output as a windowed
                         run's, its clock following real time (through PipeWire, its default
                         source the microphone; silent when there is no PipeWire server)

        """)
    let appearance = os("""
              --appearance A  native (macOS window frames, the default in rootless windows);
                         bw (the default otherwise); platinum (Mac OS 8's look, drawn

        """, """
              --appearance A  native (the desktop's window frames, the default in rootless
                         windows); bw (the default otherwise); platinum (Mac OS 8's look, drawn

        """)
    let keysWindow = os("""
                         after the restore step); in a
                         window, wait:N is N/1000 ms

        """, """
                         after the restore step)

        """)
    let hibernateAt = os("""
              --hibernate-at K  after K instructions, run on to the program's event loop, save
                         it (Application Support/Blue Box/Hibernated, or --hibernate-to FILE) and end;

        """, """
              --hibernate-at K  after K instructions, run on to the program's event loop, save
                         it (~/.local/share/bluebox/Hibernated, or --hibernate-to FILE) and end;

        """)
    let snapshotsDelete = os("""
              program keeps its newest 5, or its keep-snapshots setting), deleting
              them: to the Trash, or at once with --permanently, and the picture of

        """, """
              program keeps its newest 5, or its keep-snapshots setting), deleting
              them: to the desktop's Trash (~/.local/share/Trash, or the volume's own),
              or at once with --permanently, and the picture of

        """)
    let airprint = os("""
          bluebox airprint [info NAME | print NAME FILE.pdf]
              The AirPrint printers the Chooser finds on the local network by Bonjour
              (the first time, macOS asks for Local Network permission); info asks one
              what it can do (IPP Get-Printer-Attributes); print sends it a PDF over
              IPP, as the Chooser's AirPrint device does, without setting up a queue.
              BLUEBOX_AIRPRINT_FAKE=FILE.json stands a list of printers in for Bonjour.

        """, """
          bluebox airprint [info NAME | print NAME FILE.pdf]
              The AirPrint printers the Chooser finds on the local network by Bonjour
              (through Avahi: its daemon running and its Bonjour compatibility library,
              libdns_sd.so.1, installed); info asks one what it can do (IPP
              Get-Printer-Attributes); print sends it a PDF over IPP (raster pages for a
              printer that takes no PDF, drawn by poppler's pdftoppm), as the Chooser's
              AirPrint device does, without setting up a CUPS queue.
              BLUEBOX_AIRPRINT_FAKE=FILE.json stands a list of printers in for Bonjour.

        """)
    let sendScript = os("""
          bluebox send [--to PID|SIGNATURE] --script SOURCE
              Run an AppleScript on the host whose events go to the running classic
              application as its bundle passes them on, without installing it: `tell current
              application` is the program, and terms are written as raw codes, e.g.
              'tell current application to «event coregetd» «class cwor» 1 of «class docu» 1'.

        """, "")
    let install = os("""
          bluebox install <app-or-archive> [--app name] [--to folder] [--name N] [--force] [--background]
                    [--launch-for-terms] [--pretranslate] [--standalone [--bundle-id ID] [--as-image] [--sign identity]
                    [--notarize profile]]
              Make a macOS application bundle for a classic application (default folder
              ~/Applications/Blue Box) with its Finder icon; documents dropped on it open
              in the application; --name gives the bundle another name than the program's.
              --background: one that runs in the background (see
              run --background) and carries its own copy of Blue Box and of the program's
              folder, so it can be moved to /Applications and opened at login; for a desk
              accessory file such as the Talking Moose.  The bundle's scripting dictionary
              is made from the program's 'aete' (its empty standard suites filled in), or
              from what the running program answers to Get AETE when its 'scsz' asks for
              that (or with --launch-for-terms); every Apple Event it gets goes to the program.
              --pretranslate: the program's code translated ahead of its first run as well
              (bluebox pretranslate).
              --native PROGRAM [--resources F] [--signature CODE] [--no-register]: a bundle
              for a native SDK program (docs/SDK.md): documents dropped on it and every
              Apple Event it gets (AppleScript, osascript) go to the program's handlers;
              its dictionary is made from the 'aete' in F; --no-register leaves Launch
              Services to find it when it is first opened.
              --standalone: a bundle that stands alone, as bluebox export makes (below):
              Blue Box, the program with its folder and its settings inside, so it can
              be moved or copied to another Mac without Blue Box; what the program
              writes (its System Folder, preferences, documents, snapshots) goes to
              ~/Library/Application Support/<bundle id>.  Signed ad hoc unless --sign.
              --as-image: with it, the program's folder is one disk image (see export).

        """, """
          bluebox install <app-or-archive> [--app name] [--to folder] [--name N] [--force]
          bluebox install --remove <app-or-name> [--to folder]
              Make a desktop launcher for a classic application, in the XDG data folder
              ($XDG_DATA_HOME, default ~/.local/share, or --to folder):
              applications/local.bluebox.<name>.desktop running bluebox run with the
              program, its Finder icon as PNGs in icons/hicolor, and its document types
              as MIME types (mime/packages); --name gives the launcher another name than
              the program's, --app picks one when the archive holds several, --force
              replaces one made before.  --remove takes them away.
          bluebox install --shell [--remove] [--to folder] [--force]
              The shell's own launcher, "Blue Box" in the applications menu
              (applications/local.bluebox.Shell.desktop running this bluebox shell,
              with Blue Box's icon), for a build run from its source; the packages
              install their own.  --remove takes it away.

        """)
    let sdefExport = os("""
          bluebox sdef <app-or-archive> [--app name] [--launch]
              Print the scripting definition (sdef) bluebox install gives the program's bundle.
        \(exportUsage())

        """, "")
    let setCamera = os("""
                    [quicktime V|default] [camera on|off|default]

        """, """
                    [quicktime V|default]

        """)
    let setAppearance = os("""
                    [addressing 24|32|default] [timing fast|accurate|default] [scale 1|1.5|2|3|default]
                    [appearance native|bw|platinum|THEME|default] [highlight host|#RRGGBB|default]

        """, """
                    [addressing 24|32|default] [timing fast|accurate|default] [scale 1|2|3|default]
                    [appearance native|bw|platinum|THEME|default] [highlight host|#RRGGBB|default]

        """)
    let setAppleTalk = os("""
                    [appletalk local|lan|lan:IF|bridge:IF|router:HOST[:PORT]|off|default]

        """, """
                    [appletalk local|lan|lan:IF|router:HOST[:PORT]|off|default]

        """)
    let setPrinter = """
                    [printer panel|pdf|host:NAME|airprint:NAME|laserwriter:NAME@ZONE|imagewriter:PORT|lq-imagewriter:PORT|stylewriter:PORT|driver:FILE|default]

        """
    let setDebugger = os("""
                    [debugger menu|stop|off|default]

        """, "")
    let setBundles = os("""
              including installed bundles: e.g. bluebox set "Star Chaos" depth 8 for a

        """, """
              including installed launchers: e.g. bluebox set "Star Chaos" depth 8 for a

        """)
    let setScreen = os("""
              screen 1024x768 gives a program a period screen of that size rather than
              the display's: rootless, its windows are placed under the menu bar as
              usual; when it takes the whole screen, the screen is scaled up to fit the
              display, with black around it (on a large display a game redrawing the
              whole screen draws far faster).  A program that takes the whole screen
              for the first time gets screen 1024x768 with its display setting (from
              its next run), on a display larger than that, unless a screen is set;
              screen display keeps the display's size, default forgets it.
              debugger menu shows the Debug menu (MacsBug: Control-Option-Command-D
              breaks in) in the program's application menu even without the developer
              tools (with them it is there unless off); stop also opens it at the
              program's own Debugger and DebugStr calls.

        """, """
              screen 640x480 gives a program a period screen of that size rather than
              the default 1024x768.
              placed-windows screen shows a rootless program whose windows belong
              together at the places it gives them (several without title bars, as
              Brickles' field and score boxes) on the whole screen from the start on
              Wayland, where its windows can't be put there; rootless keeps it
              rootless; by default it goes there when the second such window shows.

        """)
    let shellBrowser = os("""
          bluebox shell
              Open the Blue Box shell: the library's applications to launch, with their
              settings and the defaults for every application; drop archives on its
              window (or its Dock icon) to import them.
          bluebox browser [folder]
              Open the Blue Box Browser on the folder (the library by default): a window like
              the macOS Finder's for the library, Macintosh HD and your own files, which keeps
              classic files' resource forks, Finder information, labels and comments as it
              copies, moves, renames and trashes them, opens classic programs and documents
              in Blue Box and host files with macOS, and drags files in and out.
          bluebox web [address]
              Open Get Software (also the shell's File menu, Command-Shift-O): a web browser
              window on the address, or a start page of classic software sites (Macintosh
              Garden, Macintosh Repository); Command-L goes to another address.  An archive or disk image you download there is
              imported into the library, as bluebox import would, and its programs can be
              opened from the window; other downloads can be saved to ~/Downloads.  It
              fetches only what you click; cookies (and so sign-ins) are kept for the
              next time, Blue Box's own, apart from Safari's.

        """, """
          bluebox shell
              Open the Blue Box shell (GTK 4; it needs a display): the library's and
              Macintosh HD's applications to launch, each in its own bluebox run, with
              their settings and the defaults for every application; drop archives or
              disk images on its window, or use Import (Ctrl+O), to import them.
          bluebox browser [folder]
              Open the Blue Box Browser on the folder (the library by default; a file:
              its folder, the file selected), in GTK 4: the library, Macintosh HD and
              your own files as icons, a list or columns, keeping classic files'
              resource forks, Finder information, labels and comments as it copies,
              moves, renames, aliases and trashes them; classic programs and documents
              open in Blue Box, other files with the desktop's application for them.
          bluebox web [address]
              Open Get Software (also the shell's menu, Ctrl+Shift+O), with WebKitGTK 6.0:
              a web browser window on the address, or a start page of classic software
              sites (Macintosh Garden, Macintosh Repository); Ctrl+L goes to another.  An archive or disk image you
              download there is imported into the library, as bluebox import would, and
              its programs can be opened from the window; other downloads can be saved
              to your Downloads folder.  It fetches only what you click; cookies (and so
              sign-ins) are kept for the next time in ~/.local/share/bluebox/Web.

        """)
    let completionsUsage = os("""
          bluebox completions bash|zsh|fish
              Print tab completion for the shell: the commands, their options and
              the options' values, set's settings, and the library's programs and
              themes by name, e.g. bluebox completions zsh > ~/.zfunc/_bluebox
              (Install Command Line Tools puts them where the shells look)
          bluebox install-tools [--remove] [--to folder]
              Install Command Line Tools (also in the shell's Blue Box menu): a link
              to Blue Box.app's bluebox in the first writable of /opt/homebrew/bin
              and /usr/local/bin, or ~/.local/bin or ~/bin when on the PATH (--to:
              that folder), else in /usr/local/bin made as an administrator (macOS
              asks for a password), and links to its tab completion where zsh, bash
              and fish look; it says what to add to a startup file, if anything.
              --remove takes away those links (only links into a Blue Box.app).

        """, """
          bluebox completions bash|zsh|fish
              Print tab completion for the shell: the commands, their options and
              the options' values, set's settings, and the library's programs and
              themes by name, e.g. bluebox completions zsh > ~/.zfunc/_bluebox
              (the packages put them where the shells look)

        """)
    // The help, with the parts above where macOS's and Linux's differ.
    return """
    usage:
      bluebox run <app-or-archive> [document...] [--app name] [--census] [--max N] [--log list] [--gestalt sel=value]...
          Run a classic application.  The argument may be an AppleDouble application
          (data file + ._ sidecar) or a .bin/.sit/.sea/.cpt/.hqx file, which is first
          added to the library; --app picks one when the archive holds several.
          An encrypted archive or image takes --password (and --brute-force, bounded
          by --brute-force-tries N), as bluebox import does.
    \(headless)\
          --walk-menus  a headless run chooses every menu item it can, dismissing the
                 dialogs they open, and says each step (for finding what breaks;
                 BLUEBOX_HEAPCHECK=n also checks the heaps after every nth call,
                 BLUEBOX_HEAPWATCH=1 stops the program's own stores into a heap's
                 headers and master pointers at the instruction, naming the block
                 it ran past the end of, BLUEBOX_CODECHECK=n its PowerPC code
                 for changes); it makes up no serial number or password: it
                 types the user's own from their serials file (BLUEBOX_SERIALS,
                 else ~/VAM/serials.tsv; a line a program: creator, versions,
                 file name, then label=text, as name=... serial=...), never
                 logging them, or presses a registration's Demo or Not Yet
          --walk-avoid S  a step the walk of a program with no menu bar is not to
                 take ("X,Y" a click there, "key NAME" a key): one that ended
                 the program at an earlier run (scripts/walk-corpus.sh)
          --realtime a headless run's clock follows real time, not the instructions
                     run (for networked programs talking to other copies)
    \(newFresh)\
          --resume [FILE.bbhib]  a headless run of a hibernated program resumes
                     its newest snapshot, or the one named
    \(windows)\
          --census   keep going past unimplemented traps and report every trap used
          --max N    stop after N instructions (default 50000000)
          --log      comma list of: traps, unimpl, seg, rsrc, mem, cpu, speech (the Speech
                     Manager's callbacks, timed), idle (a program waiting by spinning, found
                     and let the host sleep: with a host or --realtime; BLUEBOX_IDLE_SLEEP=0
                     turns that off, and BLUEBOX_IDLE_WHY=1 says each second why a busy
                     program's loop wasn't taken for a wait; and every five seconds how many
                     frames a program drew and how many the display showed), keys (each key
                     the host tells, and when the program sees it, by GetKeys, the KeyMap or
                     its event, in milliseconds of the host's clock); the debugger's
    \(pacing)\
          --debugger D  what Debugger, DebugStr and SysBreak do, Blue Box being a Mac with
                     MacsBug installed: log (the default: log the message, where from and how
                     often, and go on, as "g" in MacsBug), halt (stop the run there) or quiet
                     (only count them); BLUEBOX_DEBUGGER=halt or quiet does the same.  The run's
                     summary says how often it was entered ("debugger entered N times ...")
    \(debuggerStop)\
          --gdb PORT  a gdb-remote stub on 127.0.0.1:PORT: the headless run waits for lldb
                     ("gdb-remote PORT") to attach, then starts stopped for it; it sees the
                     program's processor (PowerPC, or 68k) with its registers and memory,
                     and its breakpoints and steps are MacsBug's
          --debugger-script F  MacsBug's commands from file F (one or more a line, separated
                     by ";"), run from the first instruction on: each stop runs the next ones
                     until one goes on (g, t, s ...); with none left the machine goes on.
                     What it prints goes to stdout.  --debug "cmds" gives them on the line,
                     e.g. --debug "atb GetResource;g;sc;hd rs;g".  "help" lists the commands
          --gestalt  override a Gestalt selector, e.g. sysv=0x0755
          --lowmem N=V  set a low-memory setting: DoubleTime, CaretTime, KeyThresh,
                     KeyRepThresh (ticks), SdVolume, MenuFlash, DlgFont, SysFontFam,
                     ApFontID, ScrDmpEnb or the SP parameter RAM copies, e.g.
    \(lowmemExample)\
          --fonts F  also open resource file F (AppleDouble) for fonts; repeatable
    \(screenSize)\
          --ppc      run a fat application's PowerPC code (the default; PowerPC-only ones
                     always run it)
          --68k      run a fat application's 68k code (as a cpu setting of 68020 or 68040 does)
          --power-mac  a 68k program runs on a Power Mac: Mixed Mode and the Code Fragment
                     Manager are there, and the PowerPC code of what it uses (components,
                     fat extensions such as MacLinkPlus 9's Easy Open translator) runs beside
                     its own; it sees what PowerPC programs see (Mac OS 9.2.2); the default
                     unless a 68k processor or a classic Mac is chosen. --no-power-mac a 68k Mac
    \(jit)\
                     --no-jit: interpret it.  Without either, BLUEBOX_JIT=1 or 0, else
                     the jit setting, else on
          --jit-cache D  keep them in folder D instead; --no-jit-cache: don't keep them
          --depth N  screen depth: 1, 2, 4, 8, 16 or 32 bits (default 32, or the app's setting; an
                     application can still switch depth itself with SetDepth).  Without --depth,
                     a game known to need another depth gets it (unless it has a depth setting),
                     and one whose alert asks for another is started again at that depth, which
                     replaces its setting
          --machine M  present a classic Mac: plus, se, classic (a 68000 with 24-bit addressing,
                     4 MB of RAM with the 512x342 one-bit screen near its top as theirs was, the 24-bit
                     I/O map: the VIA at $EFE1FE, the SCC, the IWM, the sound buffer; System 6.0.8) or
                     macii (a 68020 and 68881, 24-bit, 640x480 at 8 bits on a video card in slot 9, its
                     I/O at $F00000); quadra (a 68040, 32-bit) is the default.  --cpu, --fpu and
                     --addressing change the machine's own.  Programs that address the chips by number
                     run on them (the JIT translates their code as it does a quadra's)
          --floppy F the raw floppy disk image F (a sector dump, or Disk Copy 4.2) as the disk in the Sony
                     driver's drive 1: a key disk whose sectors a program's copy protection reads
          --screensaver M  blank the screen with After Dark module M (a file of type ADgm,
                     or an archive holding one) after --idle minutes without input
                     (default 5), as After Dark did, until a key, a click or the mouse
                     moving wakes it (that input is not passed on); the program's
                     screen comes back as it was.  Given again, or a folder of modules,
                     the modules take turns at random, a minute each (--every N seconds)
          --init F   run the INIT resources of file F (an INIT or extension) before the program starts, as the
                     Start Manager would; may be repeated
          --shared-heap  share the system heap with the other runs that share theirs: the program's
                     NewPtrSys blocks and Gestalt selectors pointing into them, seen by all
                     (as the shared-heap setting)
          --cpu M    processor: 68040 (the default, as a Quadra 800), 68030 (a Mac IIci),
                     68020 (a Mac II) or 68000 (a Mac SE: 24-bit addressing, odd-address
                     errors, no 68020 instructions); a fat application then runs its 68k code
          --powerpc P  the PowerPC processor: g4 (the default: an MPC7400 with AltiVec, the
                     vector unit) or g3 (an MPC750, without; programs then take their G3 paths)
          --grace-area N  bytes hidden after every heap block's data (0 to 128; default 16, or
                     what the program is known to need), so writing a little past a block
                     doesn't damage the next one's header
          --rave-engine E  QuickDraw 3D's RAVE engines: standard (the default: Blue Box's and
                     Apple's software engine) or ati (an ATI 3D Rage Pro engine as well, first,
                     for games that want ATI's: Bugdom and Nanosaur then have their fog and
                     larger 3D view, Tomb Raider I and II draw through RAVE, BS's Flying
                     Circus blends its trees and smoke; those get it unless the run or
                     their settings say otherwise)
    \(camera)\
          --fpu F    floating point: none, 68881, 68882 or 68040 (default: the machine's, else the
                     68040's own, a 68882 with a 68030, none with a 68020 or 68000)
          --timing T  fast (the default) or accurate: a compact Mac's speed, a 68000's clock
                     cycles counted at 7.8336 MHz and QuickDraw's drawing taking ROM
                     QuickDraw's time (and in a window no faster than that), whatever the 68k
                     processor (a later one keeps its instructions but takes a 68000's time),
                     for games that time themselves by it or wait for nothing (Down Hill
                     Racer, Glypha 3.0 and Pararena 1.x get it unless a timing is chosen);
                     fast runs a 68000 at this Mac's speed, still a 68000 (24-bit, odd-address
                     errors, no 68020 instructions).  PowerPC code has no cycle model:
                     accurate changes nothing for it
          --addressing B  24 or 32 (default: the machine's; else 24 for a 68k program whose SIZE
                     resource doesn't say it is 32-bit clean, as such a program had on a Mac in
                     24-bit mode; the address's top byte is then ignored)
    \(appletalk)\
                     With a router on the network (TashRouter, jrouter ...) its zones
                     and the networks beyond it are reached
          --appletalk-zone Z  the zone to be in on EtherTalk when the router has
                     several (the AppleTalk control panel's choice; default: the router's)
          --ltoudp G:P  LToUDP's multicast group and port (default 239.192.76.84:1954),
                     for a second LocalTalk network on one interface, such as a router's
                     other port
          --modem-port S, --printer-port S  what a serial port connects to: modem (a
                     Hayes modem, the modem port's default: ATDT host:port dials over
                     TCP), modem:PORT (one that also answers calls to PORT),
                     tcp:HOST:PORT, listen:PORT, pty, a device such as
    \(serialDevice)\
                     file: an ImageWriter's output), stylewriter[:MODEL] (a StyleWriter,
                     the II or MODEL 1, 1200, 1500, 2200, 2400 or 2500, printing what
                     it is sent as the Mac's pages are printed), or none (the printer
                     port's default)
    \(scale)\
          --screenshot P  write the screen to PNG file P when the run ends
          --redraw-check P  at the end of the run (--max), repaint everything at the
                     program's next call for an event, let it redraw (5 million
                     instructions) and compare, leaving out pixels that change on
                     their own (over 10 million before): the differences go to
                     PNG file P, with P-before.png and P-after.png (screens where
                     incremental drawing missed something); the run is 15 million
                     instructions longer
          --print-to F  print to PDF file F instead of the print panel (headless runs)
    \(speech)\
          --sound record:FILE  the sound and music the host would play written to FILE
                     a line each (machine time, channel, samples' hash), played nowhere;
                     --sound wav:FILE: the sampled sound mixed into a WAV file (44.1 kHz stereo,
                     from the machine's time 0) written at exit, played nowhere;
                     --sound offline: a headless run's through the host's engines, rendered
                     to nowhere without an output device, the seconds rendered said at the end;
    \(soundHost)\
          --appleshare S  mount an AppleShare volume (repeatable): tcp:[user[:pass]@]host/Volume
                     (AFP over TCP) or atalk:[user[:pass]@]Server:AFPServer[@zone]/Volume
                     (over AppleTalk, which --appletalk must turn on)
          --file-answer P  answer the next open or save dialog with host path P,
                     without a panel (headless runs; repeatable, in order)
    \(appearance)\
                     with no theme file: Mac OS 8's and 9's Finders' default); or a theme: a
                     Kaleidoscope scheme or Mac OS 8.5 theme file, an archive of
                     them (.sit etc., "archive.sit:Name" picks one), or the name
                     of an imported one (bluebox themes lists them); themes use a
                     32-bit screen
          --keys S   scripted input, comma separated: wait:N (instructions), at:N (the
                     steps after it from N instructions after the start), cmd-x,
                     text:abc, return, tab, menu:ID/item (e.g. menu:128/1),
                     keydown:K and keyup:K (K a character, space, return, tab,
                     escape, delete, an arrow: left, right, up, down, a keypad key:
                     kp0-kp9, kp., kp*, kp+, kp-, kp/, kp=, kpenter (enter), kpclear (clear), a
                     function key f1-f15, help, home, end, pageup, pagedown,
                     fwddelete; or shift,
                     option, control, command or capslock, held for what follows),
                     K alone (b, escape, f5 ...) pressed and let go, and
                     the mouse: click:x/y, down:x/y, move:x/y, up:x/y, drag:x1/y1/x2/y2;
                     the secondary button (a right-click, Control-click to the
                     program): rclick:x/y, rdown:x/y, rup:x/y;
                     the scroll wheel: wheel:x/y/n (n lines up, down when negative),
                     hwheel:x/y/n (n columns left);
                     pause:N suspends the program (as Suspend in its menu) for N ms
                     of real time; debug stops in MacsBug (the programmer's switch);
                     snap:F.png saves the screen (snap:wins:P, with --rootless: each
                     window as a rootless host shows it, P-0.png from the front); sync gives no input but
                     wakes a program sleeping until the next input there (wait:N,sync
                     lets a title timed by the clock go on while it sleeps); pace:N
                     puts a sync every N instructions into the waits after it
                     (pace:0 ends that); savepoint makes a save point at the next safe
                     point and goes on, restore goes back to the latest (the steps
                     after it then come as far after the savepoint step as they were
    \(keysWindow)\
          --date D   the machine's clock starts at D (YYYY-MM-DD, YYYY-MM-DDTHH:MM:SS
                     local time, or seconds since 1970), not the host's date: a run
                     that reads the date, or seeds its random numbers with it,
                     repeats exactly; resumed, its date goes on from where it stopped
    \(hibernateAt)\
                     --then N goes on N more instead of ending, --snapshot-end FILE saves the end
          --savepoint-check  a restore step (--keys) compares the machine put back with
                     its save point and says how many places differ (none but pointers to
                     the host's memory, which it leaves out)
    \(screensaverUsageText(linux: linux))
      bluebox resume <snapshot> [run options]
          Resume a hibernated program in this process, booted as the run that saved it
          (in any build whose saved state has the same shape: bluebox fingerprint)
      bluebox snapshots [list]
      bluebox snapshots delete <snapshot|program>... [--permanently]
      bluebox snapshots thumbnail <snapshot> <file.png>
          The hibernated snapshots kept (a resumed one stays until deleted; each
    \(snapshotsDelete)\
          the screen one was saved with
      bluebox hibernate-diff <snapshot> <snapshot> [N]
          Where two snapshots differ (up to N places)
      bluebox fingerprint [--manifest | --baseline | --check FILE | <snapshot>...]
          This build's state fingerprint (a snapshot resumes in any build with the
          same, or whose saved state differs only in ways it can carry across),
          the list of what it covers (as a baseline for a later build: --baseline),
          what would stop snapshots of a baseline's build resuming here (--check:
          nothing printed when they all resume; scripts/snapshot-check.sh), or
          whether each snapshot resumes here and if not, the first thing that differs
      bluebox chooser [run options]
          Open the Chooser on its own (it is also in every program's Apple menu):
          the AppleShare servers, LaserWriters and host printers to choose from,
          Save as PDF and its folder, the user name and AppleTalk on or off, kept
          as the default settings (printer, print-folder, user-name, appletalk).
    \(airprint)\
      bluebox ppd [file...]
          What PostScript Printer Description files say (LaserWriter 8's PPDs):
          the printer's names, paper sizes, resolutions and options; without a
          file, the generic one Blue Box uses for a printer that has none
      bluebox appletalk [--appletalk A] [--ltoudp G:P] [--appletalk-zone Z] [info] [zones]
                [lookup OBJECT:TYPE[@ZONE]]... [register OBJECT:TYPE] [--for SECONDS]
          AppleTalk on its own, no program running: this node's network and node,
          the router and this zone (info), the router's zones (zones), who answers
          an NBP lookup (= for any object or type), and a name of this node's for
          others to look up, answered for SECONDS (30).  Without actions, info and
          zones.  For checking a network and its router before running programs.
      bluebox send [--to PID|SIGNATURE] [--no-wait] odoc|pdoc FILE... | oapp | quit | dosc TEXT | CLASSID [TEXT]
          Send an Apple Event to a running classic application (the only one, or the
          one --to names by process ID or creator): open or print documents, open,
          quit, or Do Script with TEXT; or any class and ID (eight characters, e.g.
          miscdosc) with text as the direct object or none.  Prints the reply's result.
    \(sendScript)\
      bluebox quit-all
          Ask every running classic program (with this home folder) to quit, as the
          Finder's Shut Down did: each its Quit event or its own Quit command, so it
          still asks about unsaved changes; a Finder last.  Fails if one stays.
      bluebox import <file>... [--library dir] [--force] [--password P] [--brute-force]
          Add MacBinary (.bin), StuffIt (.sit/.sea), Compact Pro (.cpt), BinHex (.hqx),
          .zip or disk image (.img .dsk .dc42 .iso .toast .hfs .cdr .dmg .smi .dart:
          Disk Copy 4.2 and 6 (NDIF, every compression), UDIF of any compression,
          DART, raw HFS/HFS+/MFS) files to the library as AppleDouble.  Archives
          need unar (The Unarchiver); a disk image's files are copied out of it.
          --password P gives the password for an encrypted archive or ShrinkWrap
          image (at a terminal one is asked for; a blank line skips, extracting
          whatever is not encrypted).  --brute-force searches a forgotten password
          for the weak formats only (Compact Pro, classic StuffIt by a dictionary,
          a ShrinkWrap image by its 40-bit key on the GPU where there is one),
          bounded by --brute-force-tries N; StuffIt X (.sitx, AES) is refused.
    \(install)\
      bluebox pretranslate <app-or-archive> [run options]
          Translate the program's code into the JIT's cache ahead of its first run, as a
          run would (the same settings and run options: --68k, --cpu, --jit-cache ...):
          PowerPC fragments from their entry points, exports and transition vectors, 68k
          segments from their jump table entries, and code resources; then each block's
          branch targets.  The cache finds blocks by their code, wherever it loads.
    \(sdefExport)\
      bluebox set <app>|--default [depth 1|2|4|8|16|32|default]
                [cpu 68000|68020|68030|68040|ppc|default] [powerpc g3|g4|default]
                [rave-engine ati|standard|default] [system V|default] [carbonlib V|default]
    \(setCamera)\
                [grace-area N|default] [extensions "FILE,..."|none|default]
                [shared-heap on|off|default] [translate-documents on|off|default]
                [power-mac on|off|default] [native-dialogs on|off|default]
                [stdfile classic|native|auto|default]
                [folders "FOLDER,..."|none|default]\(linux ? "\n                [placed-windows screen|rootless|default]" : "")
                [fpu none|68881|68882|68040|default]
    \(setAppearance)\
                [keep-snapshots N|default] [keep-save-points N|default]
    \(setAppleTalk)\
                [appletalk-zone Z|default]
                [modem-port S|default] [printer-port S|default] [print-folder F|panel|default]
    \(setPrinter)\
                [print-driver own|blue-box|default] [user-name NAME|default]
                [appleshare S|none|default] [display rootless|whole|screen|default]
                [screen WxH|display|default] [jit on|off|default]
    \(setDebugger)\
                [real-name|email|organization|mail-account|smtp-host|news-host|
                 home-page|search-page TEXT|default]
                [http-proxy|ftp-proxy|gopher-proxy|socks HOST:PORT|none|default]
                [no-proxy DOMAIN,...|default] [passive-ftp on|off|default]
                [--library dir]
          Remember settings for an application (by file name), used by every run,
    \(setBundles)\
          game that wants 256 colours, cpu 68020 for one that misbehaves on a
          68040, cpu 68000 for one written for a Mac Plus or SE (with timing accurate
          if it times itself by the Plus's speed), or cpu 68040 for
          a fat application to run its 68k code.  powerpc g3 runs PowerPC code on a
          G3 (no AltiVec) rather than the default G4.  rave-engine ati gives
          QuickDraw 3D an ATI engine as well (Blue Box's, answering as ATI's 3D
          Rage Pro engine), for a game that wants ATI's (Bugdom, Nanosaur, Tomb
          Raider I and II and BS's Flying Circus have it unless set otherwise).
          system 8.6 (6.0 to 9.2.2, or 10.0 to 10.4.9 for a Carbon program made
          for Mac OS X alone)
          is the system version the program sees, for one that refuses Blue
          Box's (7.1 for 68k programs, 9.2.2 for PowerPC ones); carbonlib 1.4
          (1.0 to 1.6) the CarbonLib version, for a Carbon program that wants an
          older one than 1.6; quicktime 2.5 (1.0 to 4.1.2) the QuickTime version,
          for a program whose check refuses Blue Box's 4.1.2.  A program that
          refuses its version names the setting to try when it stops.
    \(setScreen)\
          display rootless keeps a program's windows rootless even when it wants
          the whole screen; whole opens it on the whole screen from the start (the
          Mac screen over the display, under the host's menu bar, as a program
          that went there by itself is remembered); screen shows the classic screen
          with its own menu bar in one window (as --screen-window).
          translate-documents off gives a program that opens any kind of document
          each one as it is rather than translated first by Easy Open's
          translators (DataViz FileView has it off unless set otherwise).
          power-mac off runs a 68k program on a 68k Mac (as --no-power-mac does;
          on, the default, a Power Mac).
          native-dialogs off keeps a program's modal dialogs that only say
          something (buttons, text, icons, a picture) as the program draws them;
          on, the default, they are the host's alerts, as alerts are.
          stdfile classic gives the program System 7's own Open and Save
          dialogs, drawn in the machine (its file list, folder pop-up, Desktop
          and New Folder, typing to choose a name); native, the host's panels
          always; auto, the default, the classic ones only for a program that
          reaches into the dialog (a dialog hook, a filter, a dialog of its own).
          folders ~/Documents/Mac grants the program's runs host folders (comma-
          separated), each a volume of its own on the classic desktop and in
          the Open and Save dialogs; elsewhere the host stays out of sight.
          extensions "Name" loads an extension's startup code (its INITs) at
          each launch (bluebox extensions lists them, bluebox extensions check
          tries one first).
          print-driver own prints through the chosen printer's driver file in the
          System Folder (a driver:FILE printer's, or Apple's StyleWriter for
          stylewriter:PORT) with its own code, its .XPrint driver and PDEFs, as
          the System's Printing Manager ran them; blue-box, the default, prints
          for it as Blue Box prints.
          --default sets them for every application without its own (bluebox set
          --default scale 2 doubles every classic window).  The Internet settings
          are Internet Config's preferences, which programs that use it read: bluebox
          set --default http-proxy proxy.example.com:8080 gives every one a web
          proxy; none turns one off for an application.  With no setting given,
          show them.\(linux ? "  Settings only a Mac's host has (camera, debugger, bridged\n          EtherTalk, AirPrint printers, its window frames) are refused here,\n          and ones a Mac's home stored are not used; highlight host is the desktop's\n          accent colour." : "")
      bluebox set --list
          This system's settings, one a line, with the values each takes.
      bluebox compat-matrix [--markdown] [app]
          Print the compatibility matrix: the programs Blue Box knows need another
          value of an option (a depth, a Mac Plus, accurate timing, a screen size ...),
          by creator and version, with the value and why; they get it unless their
          settings or the run choose one.  With an application, its rows.  --markdown
          prints docs/OPTIONS.md (regenerate it so after changing the tables in
          Sources/BlueBoxHost/Compatibility.swift).
      bluebox report <app> [<option> <value>] [--why TEXT] [--what TEXT] [--submit]
          Print a compatibility report on a program as JSON: its creator, type and
          version, the option and value it needs and why, Blue Box's version, the
          options it runs with (and where each comes from) and its last stop and
          hint, with the matrix row the report makes.  --submit opens a new issue on
          GitHub (\(compatReportRepository)) prefilled with it in your browser, for you
          to review and submit there; nothing is sent by Blue Box.  Only the program's
          identity, its machine options and what you write go in: no file paths, user
          or host names, or machine identifiers.
    \(shellBrowser)\
      bluebox apps [--library dir]
          List the applications in the library and those installed on the classic
          Mac's disk (\(defaultDisk())).  run and install take
          an application as listed ("Macintosh HD/Folder/App") or by its name.
      bluebox themes [--library dir]
          List the themes (Kaleidoscope schemes, Mac OS 8.5 theme files) in the library.
      bluebox themes --dump <theme> [--coords] | --render <theme> <out.png> [layo w h]
          Show a Mac OS 8.5 theme file's parts (layouts, frames, fills), or draw
          them off-screen into a PNG (or one part, w x h, in each state bit).
      bluebox rsrc <file>
          List the resources in a file (AppleDouble or MacBinary).
      bluebox movie-speed <movie>...
          Decode a QuickTime movie's pictures and sound with Blue Box's own
          decoders, back to back, and say how many times faster than real time
          that is (1x or better plays at full frame rate).
      bluebox exports <PowerPC library>... [--missing]
          Read a PowerPC library's exports (a stub library from Universal
          Interfaces, the library itself, or CFMDump's CFM Symbols.txt for
          every library a running Mac had) and say which Blue Box provides;
          --missing lists every one it lacks.
      bluebox inspect <file> [--export dir] [--type T] [--id N]
          List a file's resources (AppleDouble or MacBinary, or an application
          as bluebox apps lists it) with what they hold: strings, picture and
          icon sizes, sound formats, menus, dialogs ...  --export writes them
          to dir as host files: PICT and icons (ICON, ICN#, ics#, icl4/8, ics4/8,
          cicn) as PNG, snd as WAV, STR, STR#, TEXT and vers as UTF-8 text.
          --type and --id pick resources (snd for 'snd '); those picked that
          have no host format are written raw (.bin).
      bluebox fonts [import <disk image>...]
          List the fonts in Blue Box's Fonts folder (\(fontsFolder())), or
          copy the fonts of a System disk image's System Folder there (raw,
          DiskCopy or .dmg, or any of these gzipped): every run opens them,
          so the real classic fonts take the place of Blue Box's look-alikes.
          import also takes font files (suitcases, a System file, a folder of
          them, or an archive holding them).
      bluebox extensions [check <name or file>...]
          List the System Folder's Extensions: what each is (startup code, a
          shared library, a component, a driver ...) and whether its startup
          code loads at every launch (the defaults' extensions setting).  check
          runs an extension's startup code before a program that only quits,
          headless, and says whether it ran through and what traps it patched.
      bluebox startup [run|on|off]
          List the System Folder's Startup Items and what each opens (an alias
          as its original; a document with its application).  on: the shell
          opens them as it starts, when no classic program is running yet;
          off: it doesn't (the default).  run opens them now.
      bluebox locations [library|disk <folder> [--force]]
          Say where the library and the classic Mac's disk are kept, or move
          one into a folder (as <folder>/\(BlueBoxPreferences.libraryName) or
          <folder>/Macintosh HD, with the disk's catalog beside it).  Moving
          is refused while programs run, and while hibernated snapshots would
          be left behind unless --force; across volumes everything is copied
          and checked before the original goes.  Its old place in Blue Box's
          data folder becomes a link to the new one.
    \(completionsUsage)\

      The library defaults to \(defaultLibrary())
      (override with BLUEBOX_LIBRARY or --library).

    """
}

/// A String from a NUL-terminated C buffer.
func str(_ buf: [CChar]) -> String {
    let bytes = buf.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }
    return String(decoding: bytes, as: UTF8.self)
}

func cString(_ tuple: UnsafeRawPointer, _ length: Int) -> String {
    let bytes = tuple.assumingMemoryBound(to: UInt8.self)
    var out = [UInt8]()
    for i in 0..<length where bytes[i] != 0 { out.append(bytes[i]) }
    return String(decoding: out, as: UTF8.self)
}

func fourCC(_ code: UInt32) -> String {
    var s = ""
    for shift in stride(from: 24, through: 0, by: -8) {
        let b = UInt8((code >> UInt32(shift)) & 0xFF)
        s.append(b >= 0x20 && b < 0x7F ? Character(UnicodeScalar(b)) : "?")
    }
    return s
}

func parseFourCC(_ s: String) -> UInt32? {
    let bytes = Array(s.utf8)
    guard bytes.count == 4 else { return nil }
    return bytes.reduce(0) { ($0 << 8) | UInt32($1) }
}

func parseNumber(_ s: String) -> UInt64? {
    if s.hasPrefix("0x") || s.hasPrefix("0X") { return UInt64(s.dropFirst(2), radix: 16) }
    return UInt64(s)
}

/// A date for --date: YYYY-MM-DD or YYYY-MM-DDTHH:MM:SS in local time, or
/// seconds since 1970.
func parseDate(_ s: String) -> Int64? {
    if let n = Int64(s) { return n }
    let f = DateFormatter()
    f.locale = Locale(identifier: "en_US_POSIX")
    for format in ["yyyy-MM-dd'T'HH:mm:ss", "yyyy-MM-dd"] {
        f.dateFormat = format
        if let d = f.date(from: s) { return Int64(d.timeIntervalSince1970) }
    }
    return nil
}

/// Read any supported file into a mac_file (MacBinary or AppleDouble).
func loadMacFile(_ path: String) -> mac_file {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    var buf: UnsafeMutablePointer<UInt8>?
    var len = 0
    if read_file(path, &buf, &len), let buf, macbinary_detect(buf, len) {
        defer { bb_free(buf) }
        if !macbinary_parse(buf, len, &mf, &err, err.count) {
            fail(str(err))
        }
        return mf
    }
    bb_free(buf)
    if !appledouble_read(path, &mf, &err, err.count) {
        fail(str(err))
    }
    return mf
}

/// A "menu:ID/item" script step.
func menuStep(_ step: String) -> (Int16, Int16)? {
    guard step.hasPrefix("menu:") else { return nil }
    let parts = step.dropFirst(5).split(separator: "/").compactMap { Int16($0) }
    return parts.count == 2 ? (parts[0], parts[1]) : nil
}

/// US key codes for scripted keys: characters, and named keys.
let scriptKeyCodes: [String: Int32] = {
    var codes: [String: Int32] = [:]
    let rows: [(String, [Int32])] = [
        ("asdfhgzxcv", [0, 1, 2, 3, 4, 5, 6, 7, 8, 9]),
        ("bqweryt123465=97-8", [11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28]),
        ("0]ou[ip", [29, 30, 31, 32, 33, 34, 35]),
        ("lj'k;\\,/nm.", [37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47]),
    ]
    for (chars, keys) in rows {
        for (c, k) in zip(chars, keys) { codes[String(c)] = k; codes[String(c).uppercased()] = k }
    }
    codes["`"] = 50
    for (name, k) in [("return", 36), ("tab", 48), ("space", 49), ("delete", 51), ("escape", 53),
                      ("left", 123), ("right", 124), ("down", 125), ("up", 126),
                      // The keypad (games steer with it) and the extended keyboard's.
                      ("kp.", 65), ("kp*", 67), ("kp+", 69), ("kpclear", 71), ("kp/", 75), ("kpenter", 76),
                      ("kp-", 78), ("kp=", 81), ("kp0", 82), ("kp1", 83), ("kp2", 84), ("kp3", 85), ("kp4", 86),
                      ("kp5", 87), ("kp6", 88), ("kp7", 89), ("kp8", 91), ("kp9", 92),
                      ("f1", 122), ("f2", 120), ("f3", 99), ("f4", 118), ("f5", 96), ("f6", 97), ("f7", 98),
                      ("f8", 100), ("f9", 101), ("f10", 109), ("f11", 103), ("f12", 111), ("f13", 105),
                      ("f14", 107), ("f15", 113), ("help", 114), ("home", 115), ("pageup", 116),
                      ("fwddelete", 117), ("end", 119), ("pagedown", 121)] as [(String, Int32)] {
        codes[name] = k
    }
    codes["enter"] = codes["kpenter"] // also spelt so
    codes["clear"] = codes["kpclear"]
    return codes
}()

/// The character a scripted key name types.
func scriptKeyChar(_ name: String) -> Int32 {
    if name.count == 1 { return Int32(name.utf8.first!) }
    if name.hasPrefix("kp"), name.count == 3 { return Int32(name.utf8.last!) } // kp5 types 5
    if name.hasPrefix("f"), Int(name.dropFirst()) != nil { return 0x10 } // a function key
    return ["return": 13, "tab": 9, "space": 32, "delete": 8, "escape": 27, "left": 28, "right": 29,
            "up": 30, "down": 31, "kpenter": 3, "enter": 3, "kpclear": 27, "clear": 27, "help": 5, "home": 1, "end": 4,
            "pageup": 11, "pagedown": 12, "fwddelete": 127][name] ?? 0
}

/// Scripted input: wait:N (instructions), at:N (from the start), cmd-x, text:..., return, tab, menu:ID/item,
/// keydown:K and keyup:K (K a character or return, tab, space, delete, escape,
/// left, right, up, down, a keypad key (kp0-kp9, kp., enter ...): held for
/// games that poll the keyboard; or shift,
/// option, control, command, capslock, held for the clicks and keys after them), and the mouse.  Each step is queued at an instruction count (the waits
/// add up; other steps are spaced a little apart) and applied by the
/// emulator when due, even while the application waits in the Toolbox.
func queueScript(_ script: [String], start: UInt64) {
    var at = start
    func add(_ kind: Int32, _ a: Int32, _ b: Int32, _ c: Int32 = 0, after gap: UInt64) {
        machine_script_add(at, kind, a, b, c)
        at += gap
    }
    var pace: UInt64 = 0
    // The modifiers held down (keydown:option ...): every key after them
    // has them, until they are let go.
    var held: Int32 = 0
    // A key pressed and let go: modifiers in the low half of b, those
    // still held after it in the high half.
    func tap(_ ch: Int32, _ mods: Int32, _ code: Int32) {
        add(0, ch, held << 16 | mods, code, after: 50_000)
    }
    for step in script {
        if step.hasPrefix("wait:"), let n = UInt64(step.dropFirst(5)) {
            // pace:P: the waits after it stop the clock every P instructions.
            if pace > 0 {
                var t = at + pace
                while t < at + n {
                    machine_script_add(t, 10, 0, 0, 0)
                    t += pace
                }
            }
            at += n
            continue
        }
        if step.hasPrefix("pace:"), let n = UInt64(step.dropFirst(5)) {
            pace = n
            continue
        }
        // at:N: what follows from N instructions after the start (a later
        // part of a run, lined up with another run's).
        if step.hasPrefix("at:"), let n = UInt64(step.dropFirst(3)) {
            at = start + n
            continue
        }
        if let (menu, item) = menuStep(step) {
            add(2, Int32(menu), Int32(item), after: 200_000)
            continue
        }
        if step.hasPrefix("snap:") {
            machine_script_add_snap(at, String(step.dropFirst(5)))
            continue
        }
        // debug: the programmer's switch, into MacsBug (--debugger-script's
        // commands, or the console's).
        if step == "debug" {
            add(12, 0, 0, after: 0)
            continue
        }
        // sync: no input, but a program sleeping in WaitNextEvent wakes
        // here rather than when the next input comes.
        if step == "sync" {
            add(10, 0, 0, after: 0)
            continue
        }
        // Mouse: down:x/y, move:x/y, up:x/y, click:x/y (press and release),
        // drag:x1/y1/x2/y2 (press, move and release), in global coordinates.
        if step.hasPrefix("drag:") {
            let v = step.dropFirst(5).split(separator: "/").compactMap { Int32($0) }
            guard v.count == 4 else { fail("drag takes x1/y1/x2/y2: \(step)") }
            add(1, v[0], v[1], 1, after: 0)
            add(1, v[2], v[3], -1, after: 0)
            add(1, v[2], v[3], 0, after: 400_000)
            continue
        }
        if let colon = step.firstIndex(of: ":"),
           ["down", "move", "up", "click", "rdown", "rup", "rclick"].contains(String(step[..<colon])) {
            let xy = step[step.index(after: colon)...].split(separator: "/").compactMap { Int32($0) }
            guard xy.count == 2 else { fail("mouse steps take x/y: \(step)") }
            // rdown, rup, rclick: the host's secondary button, a Control-click.
            let secondary = step.hasPrefix("r")
            let kind = String(step[(secondary ? step.index(after: step.startIndex) : step.startIndex)..<colon])
            // A click's release comes a little after its press (10 ms at
            // the headless clock's rate), as a hand's does: a program
            // polling Button between them sees the button down.
            let presses: [Int32] = kind == "click" ? [1, 0] : kind == "down" ? [1] : kind == "up" ? [0] : [-1]
            for b in presses { add(secondary ? 15 : 1, xy[0], xy[1], b, after: kind == "click" && b == 1 ? 100_000 : 0) }
            at += kind == "click" ? 100_000 : 200_000
            continue
        }
        // The scroll wheel: wheel:x/y/n, n lines up (down when negative);
        // hwheel:x/y/n, n columns left.
        if let colon = step.firstIndex(of: ":"), ["wheel", "hwheel"].contains(String(step[..<colon])) {
            let v = step[step.index(after: colon)...].split(separator: "/").compactMap { Int32($0) }
            guard v.count == 3 else { fail("wheel steps take x/y/n: \(step)") }
            add(step.hasPrefix("h") ? 8 : 7, v[0], v[1], v[2], after: 200_000)
            continue
        }
        // pause:N: the host's Suspend for N ms of real time, then Resume.
        if step.hasPrefix("pause:"), let ms = Int32(step.dropFirst(6)) {
            add(9, ms, 0, after: 200_000)
            continue
        }
        // savepoint and restore: the host's Make Save Point and Restore
        // Save Point, done at the next safe point.
        if step == "savepoint" || step == "restore" {
            add(11, step == "restore" ? Int32(MACHINE_SAVEPOINT_RESTORE) : Int32(MACHINE_SAVEPOINT_SAVE), 0, after: 200_000)
            continue
        }
        // suspend and resume: the program sent to the background and back.
        if step == "suspend" || step == "resume" {
            add(6, step == "resume" ? 1 : 0, 0, after: 200_000)
            continue
        }
        if let colon = step.firstIndex(of: ":"), ["keydown", "keyup"].contains(String(step[..<colon])) {
            let name = String(step[step.index(after: colon)...])
            // A modifier: no key event, only the modifiers of what follows.
            let modifiers: [String: (code: Int32, bit: Int32)] = ["shift": (56, 0x200), "option": (58, 0x800),
                                                                   "control": (59, 0x1000), "command": (55, 0x100),
                                                                   "capslock": (57, 0x400)]
            if let m = modifiers[name] {
                let down = step.hasPrefix("keydown")
                held = down ? held | m.bit : held & ~m.bit
                add(down ? 3 : 4, -1, held, m.code, after: 50_000)
                continue
            }
            guard let code = scriptKeyCodes[name] else { fail("unknown key: \(step)") }
            let ch = scriptKeyChar(name)
            add(step.hasPrefix("keydown") ? 3 : 4, ch, held, code, after: 50_000)
            continue
        }
        if step.isEmpty { continue }
        // A key named alone (b, escape, delete, kpenter, f5 ...): pressed
        // and let go, with the modifiers held.
        if let code = scriptKeyCodes[step], step != "return", step != "tab" {
            tap(scriptKeyChar(step), held, code)
            continue
        }
        var mods: Int32 = 0
        var chars: [UInt8] = []
        if step.hasPrefix("cmd-") {
            mods = 0x100
            chars = Array(step.dropFirst(4).utf8)
        } else if step.hasPrefix("text:") {
            chars = Array(step.dropFirst(5).utf8)
        } else if step == "return" {
            chars = [13]
        } else if step == "tab" {
            chars = [9]
        } else {
            fail("unknown --keys step: \(step) (a modifier is held with keydown:\(step), let go with keyup:\(step))")
        }
        for ch in chars {
            let key = typedKey(ch)
            tap(Int32(ch), mods | held | (key.shift ? 0x200 : 0), key.code)
        }
    }
}

/// The US key a typed character is on, and whether Shift is down for it.
func typedKey(_ ch: UInt8) -> (code: Int32, shift: Bool) {
    switch ch {
    case 13: return (36, false)
    case 9: return (48, false)
    case 32: return (49, false)
    default: break
    }
    let c = String(UnicodeScalar(ch))
    if let code = scriptKeyCodes[c] { return (code, c != c.lowercased()) }
    // The shifted symbols, on the keys of their unshifted ones.
    let shifted = Array("~!@#$%^&*()_+{}|:\"<>?".utf8), plain = Array("`1234567890-=[]\\;',./".utf8)
    if let i = shifted.firstIndex(of: ch) { return (scriptKeyCodes[String(UnicodeScalar(plain[i]))] ?? 0, true) }
    return (0, false)
}

/// A headless run's MacsBug: the commands run from its first stop, at the
/// first instruction (and the program's own Debugger calls stop there too,
/// unless --debugger says otherwise); what it prints goes to stdout.
func startDebuggerScript(_ parts: [String], setMode: Bool) {
    if setMode { machine_set_debugger(Int32(DEBUGGER_STOP)) }
    machine_debug_attach({ _, event, text in
        guard event == Int32(MACHINE_DEBUG_OUTPUT), let text else { return }
        fputs(text, bb_stdout())
    }, nil, false)
    machine_debug_script(parts.joined(separator: "\n"))
    machine_debug_break()
}

/// --gdb PORT: the run waits for lldb ("gdb-remote PORT") to attach, and
/// starts stopped at its first instruction for it.
func startGDBStub(_ port: Int32) {
    print("gdb: waiting for a debugger on 127.0.0.1:\(port) (lldb: gdb-remote \(port))")
    fflush(bb_stdout())
    var err = [CChar](repeating: 0, count: 256)
    guard machine_gdb_listen(port, true, &err, err.count) else { fail("--gdb: \(str(err))") }
    print("gdb: attached")
}

/// A rootless program went to the whole screen because it wants it: that
/// becomes its display setting (display whole, unless it has one), so its
/// next run opens there from the start, as it was shown; `also` adds to the
/// settings and says what it added.  A snapshot made from now on records
/// it as shown whole (resumed so when nothing is set).
func rememberWholeScreen(for app: String, why: String,
                         also: (inout AppSettings, String) -> String = { _, _ in "" }) {
    if hibernateContext?.display == "rootless" { hibernateContext?.display = "whole" }
    var all = loadSettings(defaultLibrary())
    let key = settingsKey(app)
    guard var s = rememberingWholeScreen(all[key] ?? AppSettings()) else { return }
    let added = also(&s, key)
    all[key] = s
    saveSettings(all, library: defaultLibrary())
    eprint("bluebox: the whole screen for \(key): \(why) (now its display setting, whole: its next run opens there\(added))\n")
}

// MARK: - Commands

/// `resume`: a snapshot to put back (bluebox resume) in place of launching
/// the application, booted as its run was.
func runCommand(_ args: [String], resume: String? = nil) {
    var app: String?
    var hibernateAt: UInt64?
    var hibernateTo: String?
    var savePointCheck = false
    var thenRun: UInt64?
    var snapshotEnd: String?
    var documents: [String] = []
    var appName: String?
    var census = false
    var maxInstructions: UInt64 = 50_000_000
    var logMask: UInt32 = UInt32(LOG_UNIMPL | LOG_DEBUGGER)
    var gestalts: [(UInt32, UInt32)] = []
    var lowmems: [(String, UInt32)] = []
    var fontFiles: [String] = []
    var keyScript: [String] = []
    var debuggerScript: [String] = [] // --debugger-script, --debug: MacsBug's commands
    var debuggerGiven = false
    var gdbPort: Int32? // --gdb: a gdb-remote stub for lldb
    var headless = false
    var getTerminology: String?
    var background = false
    var walkMenus = false
    var newCopy = false
    var startFresh = false
    var resumeHibernated = false
    var resumeNamed: String? // --resume FILE
    var appArgument: String? // the application as given, before it is resolved
    var appIndex = 0 // where in args
    var screenWindow = false
    var screenGiven = false
    var screenSize: (Int32, Int32)? // --screen's
    var rootlessGiven = false // --rootless
    var appearanceSet = false // by --appearance or the settings
    var appletalkGiven = false
    var appletalkZoneGiven = false
    var portsGiven = Set<Int32>()
    var screenshot: String?
    var screenDepth: Int32?
    var preferPPC: Bool? /* nil: the application's setting */
    var powerMacOption: Bool? /* --power-mac, --no-power-mac; nil: the settings' */
    var useJIT: Bool? /* nil: BLUEBOX_JIT, else the settings, else jitByDefault */
    var jitCache: String? /* nil: the default folder, "": none */
    var pretranslate = false /* bluebox pretranslate: translate the program ahead of time, don't run it */
    var scaleOption: Double?
    var redrawCheck: String?
    var cpuModel: Int32?
    var powerPCModel: String?
    var raveEngineOption: String?
    var cameraOption = false
    var graceAreaOption: Int?
    var fpuModel: Int32?
    var addressingBits: Int32?
    var timingOption: String?
    var machineName: String?
    var initFiles: [String] = []
    var firstEventPath: String?
    var sharedHeapGiven = false
    var idleModules: [String] = []
    var idleEvery = 60.0
    var idleMinutes = 5.0
    var floppyImage: String?
    var printTo: String?
    var ingestOptions = IngestOptions()
    var appearance = Int32(MACHINE_APPEARANCE_BW)
    var appearanceGiven = false
    var themePath: String?
    var i = 0
    while i < args.count {
        let a = args[i]
        switch a {
        case "--census": census = true
        case "--headless": headless = true
        case "--password":
            i += 1
            guard i < args.count else { usage() }
            ingestOptions.password = args[i]
        case "--brute-force": ingestOptions.bruteForce = true
        case "--brute-force-tries":
            i += 1
            guard i < args.count, let n = Int(args[i]), n >= 0 else { fail("--brute-force-tries takes a count") }
            ingestOptions.bruteTries = n
        case "--get-terminology": // (bluebox install's) the program's answer to Get AETE, into a file
            i += 1
            guard i < args.count else { usage() }
            getTerminology = args[i]
        case "--hibernate-at", "--then":
            i += 1
            guard i < args.count, let n = parseNumber(args[i]) else { fail("\(a) takes an instruction count") }
            if a == "--then" { thenRun = n } else { hibernateAt = n }
        case "--hibernate-to", "--snapshot-end":
            i += 1
            guard i < args.count else { usage() }
            let p = URL(fileURLWithPath: args[i]).standardizedFileURL.path
            if a == "--snapshot-end" { snapshotEnd = p } else { hibernateTo = p }
        case "--background":
            if linuxBuild { fail("--background is macOS only (a program in the menu bar's status area, its windows over the desktop)") }
            background = true
        case "--savepoint-check": savePointCheck = true
        case "--realtime": machine_set_realtime(true)
        case "--date":
            i += 1
            guard i < args.count, let secs = parseDate(args[i]) else {
                fail("--date expects YYYY-MM-DD, YYYY-MM-DDTHH:MM:SS (local time) or seconds since 1970")
            }
            // A resumed run goes on from the date it stopped at, as its
            // first part's did from this one: the two then repeat exactly.
            if resume != nil { machine_set_resume_date_catch_up(false) } else { machine_set_date(secs) }
        case "--walk-menus":
            machine_set_menu_walk(true)
            walkMenus = true
        case "--new": newCopy = true
        case "--fresh": startFresh = true
        case "--resume":
            resumeHibernated = true
            if resumeTakesFile(args, at: i) {
                i += 1
                resumeNamed = URL(fileURLWithPath: args[i]).standardizedFileURL.path
            }
        case "--walk-avoid":
            i += 1
            guard i < args.count else { usage() }
            machine_walk_avoid(args[i])
        case "--screen-window": screenWindow = true
        case "--rootless": rootlessGiven = true
        case "--fonts":
            i += 1
            guard i < args.count else { usage() }
            fontFiles.append(args[i])
        case "--keys":
            i += 1
            guard i < args.count else { usage() }
            keyScript = args[i].split(separator: ",").map(String.init)
        case "--appearance":
            i += 1
            guard i < args.count else { usage() }
            appearanceGiven = true
            appearanceSet = true
            if let why = settingRefusal("appearance", args[i]) { fail("--" + why) }
            switch args[i] {
            case "bw", "classic": appearance = Int32(MACHINE_APPEARANCE_BW)
            case "native": appearance = Int32(MACHINE_APPEARANCE_NATIVE)
            case "platinum" where findTheme(args[i]) == nil: // Mac OS 8's own look, no theme file
                themePath = "platinum"
                appearance = Int32(MACHINE_APPEARANCE_THEME)
            default:
                guard let path = findTheme(args[i]) else {
                    fail("no theme \"\(args[i])\": give a scheme file, or import one and use its name (bluebox themes)")
                }
                themePath = path
                appearance = Int32(MACHINE_APPEARANCE_THEME)
            }
        case "--print-to":
            i += 1
            guard i < args.count else { usage() }
            printTo = args[i]
        case "--speech":
            i += 1
            guard i < args.count else { usage() }
            speechBackend = args[i]
            speechGiven = true
            if speechBackend.hasPrefix("record:") {
                guard machine_set_speech_record(String(speechBackend.dropFirst(7))) else {
                    fail("--speech: can't write \(speechBackend.dropFirst(7))")
                }
            } else if !hostSpeechBackends.contains(speechBackend) {
                fail("--speech expects \(hostSpeechBackends.joined(separator: ", ")) or record:FILE")
            }
        case "--sound":
            i += 1
            guard i < args.count else { usage() }
            if args[i] == "offline" {
                soundOffline = true
            } else if args[i] == "host" {
                soundHost = true
                machine_set_realtime(true) // its sound comes at the wall's pace, not ahead of it
            } else if args[i].hasPrefix("wav:") {
                soundRecord = String(args[i].dropFirst(4))
                guard machine_set_sound_wav(soundRecord!) else { fail("--sound: can't write \(soundRecord!)") }
            } else {
                guard args[i].hasPrefix("record:") else { fail("--sound expects record:FILE, wav:FILE, offline or host") }
                soundRecord = String(args[i].dropFirst(7))
                guard machine_set_sound_record(soundRecord!) else { fail("--sound: can't write \(soundRecord!)") }
            }
        case "--appleshare":
            i += 1
            guard i < args.count else { usage() }
            appleShares.append(args[i])
        case "--file-answer":
            i += 1
            guard i < args.count else { usage() }
            headlessFileAnswers.append(args[i])
        case "--redraw-check":
            i += 1
            guard i < args.count else { usage() }
            redrawCheck = args[i]
        case "--scale":
            i += 1
            guard i < args.count, let v = Double(args[i]), [1, 1.5, 2, 3].contains(v) else {
                fail("--scale expects 1, 1.5, 2 or 3")
            }
            if let why = settingRefusal("scale", args[i]) { fail("--" + why) }
            scaleOption = v
        case "--jit": useJIT = true
        case "--no-jit": useJIT = false
        case "--jit-cache":
            i += 1
            guard i < args.count else { usage() }
            jitCache = args[i]
        case "--no-jit-cache": jitCache = ""
        case "--pretranslate":
            pretranslate = true
            headless = true
        case "--ppc": preferPPC = true
        case "--68k": preferPPC = false
        case "--power-mac": powerMacOption = true
        case "--no-power-mac": powerMacOption = false
        case "--depth":
            i += 1
            guard i < args.count, let d = Int32(args[i]), [1, 2, 4, 8, 16, 32].contains(d) else {
                fail("--depth expects 1, 2, 4, 8, 16 or 32")
            }
            screenDepth = d
        case "--machine":
            i += 1
            guard i < args.count, hw_find_profile(args[i]) != nil else {
                fail("--machine expects " + machineNames())
            }
            machineName = args[i]
        case "--floppy":
            i += 1
            guard i < args.count else { usage() }
            floppyImage = args[i]
        case "--screensaver":
            i += 1
            guard i < args.count else { usage() }
            idleModules.append(args[i])
        case "--every":
            i += 1
            guard i < args.count, let n = Double(args[i]), n > 0 else { usage() }
            idleEvery = n
        case "--idle":
            i += 1
            guard i < args.count, let m = Double(args[i]), m > 0 else { usage() }
            idleMinutes = m
        case "--init":
            i += 1
            guard i < args.count else { usage() }
            initFiles.append(args[i])
        case "--shared-heap": sharedHeapGiven = true
        case "--first-event":
            // The event LaunchApplication's parameters held for this run
            // (flattened, in a file its launcher wrote): its first.
            i += 1
            guard i < args.count else { usage() }
            firstEventPath = args[i]
        case "--cpu":
            i += 1
            guard i < args.count, let m = Int32(args[i]), [68000, 68020, 68030, 68040].contains(m) else {
                fail("--cpu expects 68000, 68020, 68030 or 68040")
            }
            cpuModel = m
        case "--powerpc":
            i += 1
            guard i < args.count, ["g3", "g4"].contains(args[i]) else { fail("--powerpc expects g3 or g4") }
            powerPCModel = args[i]
        case "--grace-area":
            i += 1
            guard i < args.count, let n = Int(args[i]), (0...128).contains(n) else { fail("--grace-area expects 0 to 128 bytes") }
            graceAreaOption = n
        case "--camera":
            if let why = settingRefusal("camera", "on") { fail("--" + why) }
            cameraOption = true
        case "--rave-engine":
            i += 1
            guard i < args.count, ["ati", "standard"].contains(args[i]) else { fail("--rave-engine expects ati or standard") }
            raveEngineOption = args[i]
        case "--fpu":
            i += 1
            guard i < args.count, let f = parseFPU(args[i]) else { fail("--fpu expects none, 68881, 68882 or 68040") }
            fpuModel = Int32(f)
        case "--timing":
            i += 1
            guard i < args.count, ["fast", "accurate"].contains(args[i]) else { fail("--timing expects fast or accurate") }
            timingOption = args[i]
        case "--addressing":
            i += 1
            guard i < args.count, let b = Int32(args[i]), [24, 32].contains(b) else {
                fail("--addressing expects 24 or 32")
            }
            addressingBits = b
        case "--appletalk":
            i += 1
            if i < args.count, args[i].hasPrefix("bridge:"), isWireless(String(args[i].dropFirst(7))) {
                fail("--appletalk: \(args[i].dropFirst(7)) is Wi-Fi, which drops EtherTalk; bridge onto a wired interface")
            }
            if i < args.count, let why = settingRefusal("appletalk", args[i]) { fail("--" + why) }
            guard i < args.count, machine_set_appletalk(args[i]) else {
                fail("--appletalk expects local, lan, lan:IF (e.g. lan:\(linuxBuild ? "eth0" : "en0")), \(linuxBuild ? "" : "bridge:IF, ")"
                     + "router:HOST[:PORT] or off")
            }
            appletalkGiven = true
        case "--appletalk-zone":
            i += 1
            guard i < args.count else { fail("--appletalk-zone expects a zone's name") }
            machine_set_appletalk_zone(args[i])
            appletalkZoneGiven = true
        case "--ltoudp":
            i += 1
            guard i < args.count, machine_set_ltoudp(args[i]) else { fail("--ltoudp expects GROUP:PORT, GROUP or :PORT (an IPv4 multicast group)") }
        case "--modem-port", "--printer-port":
            let port: Int32 = args[i] == "--modem-port" ? 0 : 1
            i += 1
            portsGiven.insert(port)
            guard i < args.count, machine_set_serial(port, args[i]) else {
                fail("\(args[i - 1]) expects modem, modem:PORT, tcp:HOST:PORT, listen:PORT, pty, a device or none")
            }
        case "--screenshot":
            i += 1
            guard i < args.count else { usage() }
            screenshot = args[i]
        case "--screen":
            i += 1
            let parts = i < args.count ? args[i].split(separator: "x").compactMap { Int32($0) } : []
            guard parts.count == 2 else { fail("--screen expects WxH, e.g. 1024x768") }
            machine_set_screen(parts[0], parts[1])
            screenWindow = true
            screenGiven = true
            screenSize = (parts[0], parts[1])
        case "--app":
            i += 1
            guard i < args.count else { usage() }
            appName = args[i]
        case "--max":
            i += 1
            guard i < args.count, let n = parseNumber(args[i]) else { usage() }
            maxInstructions = n
        case "--log":
            i += 1
            guard i < args.count else { usage() }
            logMask = UInt32(LOG_DEBUGGER) // the debugger's entries are always shown (--debugger quiet: not)
            for item in args[i].split(separator: ",") {
                switch item {
                case "traps": logMask |= UInt32(LOG_TRAPS)
                case "unimpl": logMask |= UInt32(LOG_UNIMPL)
                case "seg": logMask |= UInt32(LOG_SEG)
                case "rsrc": logMask |= UInt32(LOG_RSRC)
                case "mem": logMask |= UInt32(LOG_MEM)
                case "cpu": logMask |= UInt32(LOG_CPU)
                case "speech": logMask |= UInt32(LOG_SPEECH)
                case "idle": logMask |= UInt32(LOG_IDLE)
                case "keys": logMask |= UInt32(LOG_KEYS)
                case "debugger": break
                default: fail("unknown log category \(item)")
                }
            }
        case "--debugger":
            i += 1
            guard i < args.count else { usage() }
            switch args[i] {
            case "log": machine_set_debugger(Int32(DEBUGGER_LOG))
            case "halt": machine_set_debugger(Int32(DEBUGGER_HALT))
            case "quiet": machine_set_debugger(Int32(DEBUGGER_QUIET))
            case "stop": machine_set_debugger(Int32(DEBUGGER_STOP))
            default: fail("--debugger expects log, halt, quiet or stop")
            }
            debuggerGiven = true
        case "--gdb":
            i += 1
            guard i < args.count, let port = Int32(args[i]), port > 0 else { fail("--gdb expects a port number") }
            gdbPort = port
        case "--debugger-script", "--debug":
            // A file of MacsBug commands, or (--debug) the commands themselves.
            i += 1
            guard i < args.count else { usage() }
            if args[i - 1] == "--debug" {
                debuggerScript.append(args[i])
            } else if let text = try? String(contentsOfFile: args[i], encoding: .utf8) {
                debuggerScript.append(text)
            } else {
                fail("could not read \(args[i])")
            }
        case "--gestalt":
            i += 1
            guard i < args.count else { usage() }
            let parts = args[i].split(separator: "=", maxSplits: 1).map(String.init)
            guard parts.count == 2, let sel = parseFourCC(parts[0]), let v = parseNumber(parts[1]) else {
                fail("--gestalt expects sel=value, e.g. sysv=0x0755")
            }
            gestalts.append((sel, UInt32(truncatingIfNeeded: v)))
        case "--lowmem":
            i += 1
            guard i < args.count else { usage() }
            let parts = args[i].split(separator: "=", maxSplits: 1).map(String.init)
            guard parts.count == 2, let v = parseNumber(parts[1]) else { fail("--lowmem expects name=value, e.g. DoubleTime=20") }
            lowmems.append((parts[0], UInt32(truncatingIfNeeded: v)))
        default:
            if a.hasPrefix("-psn_") { break } // LaunchServices process serial number
            if a.hasPrefix("-") { usage() }
            // Files by absolute path: a program finds what sits beside it
            // (Starry Night's "Sky Data", a HyperCard standalone's stack)
            // through paths made from its own, which a relative one broke.
            let path = FileManager.default.fileExists(atPath: a) ? URL(fileURLWithPath: a).standardizedFileURL.path : a
            if app == nil {
                app = path
                appArgument = a
                appIndex = i
            } else {
                documents.append(path)
            }
        }
        i += 1
    }
    guard var app else { usage() }
    ingestOptions.interactive = !headless && isatty(0) != 0
    app = resolveApplication(app, named: appName, options: ingestOptions)
    // A walk types the user's own serial into the program's registration,
    // from their serials file, and none of its own.
    if walkMenus { giveWalkSerials(app: app) }

    // The application's settings over the defaults; a program known to
    // refuse the default depth gets one it accepts.
    var saved = (settings(for: app) ?? AppSettings()).over(defaultSettings())
    if screenDepth == nil {
        if settings(for: app)?.depth == nil, let d = requiredDepth(application: app, over: saved.depth) {
            saved.depth = d
        }
        // Not given on the command line: if it says it needs another depth
        // (even one set for it, which it cannot run at), it runs again at
        // that one, kept as its setting.
        depthRelaunch = resume == nil ? (app, !census && screenshot == nil && printTo == nil) : nil
    }
    if resume != nil { depthRelaunch = nil } // a resumed program goes on at its own depth
    if isNativeRun { depthRelaunch = nil } // a native program draws at the depth it has
    #if canImport(AppKit)
    let interactive = !headless && !census && screenshot == nil && printTo == nil
    #else
    let interactive = false
    #endif
    // A native program's windowed run (runNativeProgram) has a window, or
    // runs headless by BBRun itself.
    if isNativeRun && !interactive { fail("a native program runs in windows on macOS only for now; --headless runs it without") }
    #if canImport(AppKit)
    if background && !interactive { background = false }
    // A native program is its own executable, named as the Dock shows it.
    if interactive && !background && !isNativeRun { reexecInNamedBundle(app: app, given: appArgument) }
    // Entered in the registry, unless it is running already: then that one
    // comes forward instead.  (A native program's stub is its run's own.)
    if !isNativeRun && runRegisters(headless: headless, census: census, walkMenus: walkMenus, screenshot: screenshot != nil,
                                    printToFile: printTo != nil) {
        registerRun(app: app, documents: documents, newCopy: newCopy || resume != nil)
    }
    #elseif os(Linux)
    // A run in GTK's windows is entered too, so the shell lists it, and
    // listens for the shell on its socket (GTKRunControl).
    let gtkWindowed = !isNativeRun && !headless && !census && screenshot == nil && printTo == nil && gtkDisplayNamed()
    if gtkWindowed && !screensaverRun && runRegisters(headless: headless, census: census, walkMenus: walkMenus, screenshot: false,
                                   printToFile: false) {
        registerRun(app: app, documents: documents, newCopy: newCopy || resume != nil)
    }
    #endif
    // A hibernated program resumes (or, --fresh, starts fresh): the shell's
    // double-click, the Dock, a bundle and a login item all come here.
    // (A native program's state is the host's own: it never hibernates.)
    if resume == nil && !isNativeRun {
        var extra = args
        extra.remove(at: appIndex)
        let fresh = startFresh || ProcessInfo.processInfo.environment[startFreshVariable] == "1"
        // A bundle launched again with its picker's choice (not passed on
        // to the runs it starts).
        let named = resumeNamed ?? ProcessInfo.processInfo.environment[resumeSnapshotVariable]
        unsetenv(resumeSnapshotVariable)
        #if os(Linux)
        // In GTK's windows, opening a hibernated program resumes its newest
        // snapshot (the shell asks which first and says --resume or --fresh).
        let windowedResumes = gtkWindowed
        #else
        let windowedResumes = false
        #endif
        resumeIfHibernated(app: app, program: Registration.current?.entry.program ?? RunningProgram.canonical(app),
                           extra: extra, resumes: interactive || windowedResumes || resumeHibernated || named != nil,
                           named: named,
                           fresh: fresh, newCopy: newCopy, interactive: interactive && named == nil)
    }
    // The program's period screen: --screen's size with --rootless, else its
    // screen setting's (none for "display", or with --screen alone, which
    // gives the screen in a window that size).
    let screenSetting = saved.screen.flatMap(ScreenSetting.init)
    if let v = saved.screen, screenSetting == nil {
        eprint("bluebox: screen \"\(v)\" (from the settings) is not WxH or display; the display's size\n")
    }
    if rootlessGiven { screenWindow = false }
    periodScreenSize = rootlessGiven ? screenSize : screenGiven ? nil : screenSetting?.size
    screenWindowPeriod = screenSize != nil || screenSetting?.size != nil
    // A game known to need a 13-inch monitor's screen gets it, unless a size is
    // given or set, it resumes on the one it hibernated with, or it is to stay rootless.
    let requiredSize = screenGiven || resumeRecord != nil || background || saved.display == "rootless"
        || screenSetting != nil || rootlessGiven ? nil : requiredScreen(application: app)
    #if canImport(AppKit)
    if interactive {
        let scale = scaleOption ?? saved.scale ?? 1
        MainActor.assumeIsolated { displayScale = CGFloat(scale) }
    }
    #endif
    // With none chosen, the one a known program gets (Mac OS 8's and 9's
    // Finders: Platinum).
    if !appearanceGiven, let a = saved.appearance ?? requiredAppearance(application: app) {
        switch a {
        case "bw", "classic":
            appearance = Int32(MACHINE_APPEARANCE_BW)
            appearanceSet = true
        case "native" where linuxBuild:
            break // macOS's window frames, stored by a macOS home: not Linux's
        case "native":
            appearance = Int32(MACHINE_APPEARANCE_NATIVE)
            appearanceSet = true
        case "platinum" where findTheme(a) == nil:
            themePath = "platinum"
            appearance = Int32(MACHINE_APPEARANCE_THEME)
            appearanceSet = true
        default:
            if let path = exportedTheme(a) ?? findTheme(a) {
                themePath = path
                appearance = Int32(MACHINE_APPEARANCE_THEME)
                appearanceSet = true
            } else {
                eprint("bluebox: no theme \"\(a)\" (from the settings); using the default appearance\n")
            }
        }
    }
    #if canImport(AppKit)
    if let r = resumeRecord, let sc = r.screen, sc.count == 2 {
        // Resumed: booted on the screen it hibernated with (the snapshot's
        // memory is laid out for it), then, once put back, made the size
        // this display and scale call for (resizeResumedScreen).  Shown as
        // the display setting says, or, with none, as it was.
        if interactive && !background && !rootlessGiven && r.display == "screen" && saved.display == nil { screenWindow = true }
        machine_set_screen(sc[0], sc[1])
    } else if let sz = requiredSize {
        machine_set_screen(sz.0, sz.1)
        // The screen in a window, or with display whole a period screen
        // on the whole screen, scaled to fit the display.
        if interactive && saved.display == "whole" && !screenWindow && !background {
            periodScreenSize = sz
        } else if interactive {
            screenWindow = true
        }
    } else if interactive && !screenWindow {
        // Rootless: the Mac screen covers the host display's visible area;
        // the whole screen in a window: the window's on that display.
        MainActor.assumeIsolated {
            let (w, h) = saved.display == "screen" && !background && !rootlessGiven ? screenWindowMacSize() : rootlessMacScreenSize()
            machine_set_screen(w, h)
        }
    } else if let p = periodScreenSize, !screenGiven {
        machine_set_screen(p.0, p.1) // headless, or --screen-window: the setting's size
    }
    #else
    if let sc = resumeRecord?.screen, sc.count == 2 {
        machine_set_screen(sc[0], sc[1])
    } else if let sz = requiredSize {
        machine_set_screen(sz.0, sz.1)
    } else if let p = periodScreenSize, !screenGiven {
        machine_set_screen(p.0, p.1)
    }
    #endif
    #if os(Linux)
    // Rootless on a display, with no size set above: the Mac screen covers
    // the first monitor's work area (as macOS's covers its main screen's
    // visible area), so the program's windows are placed with that monitor's
    // geometry rather than a fixed 1024x768 that ignores the display.
    let screenAlreadySet = (resumeRecord?.screen?.count == 2) || requiredSize != nil
        || (periodScreenSize != nil && !screenGiven)
    if !screenAlreadySet && gtkWindowed && !screenWindow && !background
        && saved.display != "screen" && saved.display != "whole" {
        let (w, h) = gtkRootlessMacScreenSize(scale: scaleOption ?? saved.scale ?? 1)
        machine_set_screen(w, h)
    }
    #endif
    machine_set_appearance(appearance)
    #if canImport(AppKit)
    // Headless, macOS's controls drawn as in a window (for tests and
    // pictures of what a window shows): BLUEBOX_NATIVE_CONTROLS=1.
    if !interactive && ProcessInfo.processInfo.environment["BLUEBOX_NATIVE_CONTROLS"] == "1" {
        MainActor.assumeIsolated { NativeControls.install() }
    }
    #elseif os(Linux)
    // The same with GTK's controls (gtkcontrols.c), on a display.
    if !interactive && ProcessInfo.processInfo.environment["BLUEBOX_NATIVE_CONTROLS"] == "1" {
        if !gtkcontrols_install(false) { eprint("bluebox: BLUEBOX_NATIVE_CONTROLS: no display for GTK\n") }
    }
    #endif
    // Network and serial ports from the settings, unless given here.
    if !appletalkGiven, let a = saved.appletalk, a.hasPrefix("bridge:"), isWireless(String(a.dropFirst(7))) {
        eprint("bluebox: appletalk \"\(a)\" (from the settings) is Wi-Fi, which drops EtherTalk; AppleTalk is on this Mac only\n")
    } else if !appletalkGiven, let a = saved.appletalk, settingRefusal("appletalk", a) == nil, !machine_set_appletalk(a) {
        eprint("bluebox: appletalk \"\(a)\" (from the settings) is not local, lan, lan:IF, bridge:IF, router:HOST[:PORT] or off\n")
    }
    if !appletalkZoneGiven, let z = saved.appletalkZone {
        machine_set_appletalk_zone(z)
    }
    for (port, spec) in [(Int32(0), saved.modemPort), (Int32(1), saved.printerPort)] where !portsGiven.contains(port) {
        if let spec, !machine_set_serial(port, spec) {
            eprint("bluebox: serial port \"\(spec)\" (from the settings) is not one Blue Box knows\n")
        }
    }
    applyHighlight(saved.highlight, interactive: interactive)
    if let themePath {
        var terr = [CChar](repeating: 0, count: 256)
        guard machine_load_theme(themePath, &terr, terr.count) else { fail(str(terr)) }
        if let sounds = themeSoundSet(for: themePath), !machine_load_theme_sounds(sounds, &terr, terr.count) {
            eprint("bluebox: \(str(terr)); the theme plays no sounds\n")
        }
    }
    // A classic Mac by name: its screen, processor and FPU, addressing, ROM
    // and chips (hardware programs address them by number); --depth, --cpu,
    // --fpu and --addressing still win.
    if machineName == nil && cpuModel == nil && saved.cpu == nil, let m = requiredMachine(application: app) {
        machineName = m
    }
    if let machineName { _ = hw_select_machine(machineName) }
    if let screenDepth {
        machine_set_screen_depth(screenDepth)
    } else if let d = saved.depth {
        machine_set_screen_depth(Int32(d))
    }
    if let d = resumeRecord?.depth { machine_set_screen_depth(d) } // the depth it was booted with
    // The processor: a fat application runs its PowerPC code unless a 68k
    // model is chosen (on the command line or in its settings), which runs
    // its 68k code on that model; a 68k application gets the default 68040,
    // a desk accessory known to need another (the Talking Moose) that one.
    let processor = cpuModel ?? saved.cpu.map(Int32.init) ?? requiredCPU(application: app).map(Int32.init)
    if let m = processor, m != Int32(powerPCSetting) { machine_set_cpu(m) }
    if let f = fpuModel ?? saved.fpu.map(Int32.init) { machine_set_fpu(f) }
    machine_set_powerpc((powerPCModel ?? saved.powerpc ?? powerPCDefault) == "g3" ? 3 : 4)
    // The RAVE engines: as chosen for the run or the program, else ATI's as
    // well for a game known to want it, else the defaults' (standard).
    let raveEngine = raveEngineOption ?? settings(for: app)?.raveEngine
        ?? requiredRAVEEngine(application: app) ?? saved.raveEngine
    machine_set_rave_engine(raveEngine == "ati" ? 1 : 0)
    // The camera: only when asked for, in a run with a window (never
    // headless or walking menus: the test pattern stands in there, the
    // same frames each run).
    cameraWanted = (cameraOption || saved.camera == true) && interactive
    machine_set_camera(cameraWanted)
    // Easy Open's translation of the documents it is given: as set, else
    // off for a viewer known to want them as they are, else on.
    if let on = saved.translateDocuments ?? requiredTranslateDocuments(application: app).map({ $0 == "on" }) {
        machine_set_translate_documents(on, true)
    } else {
        machine_set_translate_documents(true, false)
    }
    // A 68k program on a Power Mac: as asked, else as the run being resumed
    // was (older snapshots were 68k Macs'), else set, else off for a program
    // known to want a 68k Mac or given a 68k processor or a classic Mac by
    // name (or --68k), else on (Power Macs ran most of these programs in
    // their day).
    let sixtyEightKMac = machineName != nil || preferPPC == false
        || (processor.map { $0 != Int32(powerPCSetting) } ?? false)
    machine_set_power_mac(powerMacOption ?? resumeRecord.map { $0.powerMac ?? false } ?? saved.powerMac
        ?? requiredPowerMac(application: app).map { $0 == "on" } ?? !sixtyEightKMac)
    // A program's own dialogs that only say something: the host's alerts
    // unless set off.
    machine_set_native_dialogs(saved.nativeDialogs ?? true)
    // Standard File's dialogs: as set, else what the program is known to
    // want, else auto (the classic dialog for a program that reaches into it).
    let stdFile = saved.stdFile ?? requiredStdFile(application: app) ?? "auto"
    machine_set_stdfile_mode(stdFile == "classic" ? Int32(MACHINE_STDFILE_CLASSIC)
        : stdFile == "native" ? Int32(MACHINE_STDFILE_NATIVE) : Int32(MACHINE_STDFILE_AUTO))
    // Grace areas: as chosen, else what the program is known to need, else the default.
    if let g = graceAreaOption ?? saved.graceArea ?? requiredGraceArea(application: app) {
        machine_set_heap_grace(Int32(g), true)
    } else {
        machine_set_heap_grace(-1, false)
    }
    // Addressing: as chosen, else the named machine's, else what the
    // program's SIZE resource says (24-bit for a 68k program not marked
    // 32-bit clean).
    if let b = addressingBits ?? saved.addressing.map(Int32.init) {
        machine_set_addressing(b)
    } else if !hw_machine_chosen() {
        machine_set_addressing(requiredAddressing(application: app).map(Int32.init) ?? machine_app_addressing(app))
    }
    // Timing: as chosen for the run or the program, else accurate for a
    // program known to need it, else the defaults' (fast).
    let timing = timingOption ?? settings(for: app)?.timing
        ?? (requiresAccurateTiming(application: app) ? "accurate" : nil) ?? saved.timing
    machine_set_accurate_timing(timing == "accurate")
    machine_set_depth_alerts(depthRelaunch != nil)
    machine_set_prefer_ppc(preferPPC ?? (processor == nil || processor == Int32(powerPCSetting)))
    // The JIT: --jit or --no-jit for the run, else BLUEBOX_JIT (1 or 0),
    // else the jit setting, else the default.
    let envJIT = ProcessInfo.processInfo.environment["BLUEBOX_JIT"].map { $0 != "0" }
    if useJIT ?? envJIT ?? saved.jit ?? jitByDefault {
        let dir = jitCache ?? defaultJITCache()
        // Asked for, it must be there; by default, a host without one interprets.
        if !machine_set_jit(true, dir.isEmpty ? nil : dir) && useJIT == true { fail("--jit: no JIT on this host") }
    }
    // The translators' lists, kept between runs (BLUEBOX_TRANSLATOR_CACHE=0: not).
    machine_set_translator_cache(defaultTranslatorCache())
    // The classic voices' mapping to the speech-dispatcher backend's voices
    // (the speech-voices setting), set before the backend is installed so a
    // speaking channel takes it; BLUEBOX_SPEECH_VOICES overrides it (the
    // backend reads it at install, and leaves the map alone once it is set).
    if ProcessInfo.processInfo.environment["BLUEBOX_SPEECH_VOICES"] == nil, let v = saved.speechVoices, !v.isEmpty {
        machine_set_speech_voices(v)
    }
    #if canImport(AppKit)
    // The host's double-click and key-repeat times, in ticks (headless runs
    // keep the defaults, so they repeat exactly).
    if interactive {
        let ticks = { (s: TimeInterval) in Int32((s * 60).rounded()) }
        machine_set_input_timing(ticks(NSEvent.doubleClickInterval), 0, ticks(NSEvent.keyRepeatDelay),
                                 ticks(NSEvent.keyRepeatInterval))
    }
    #endif
    for (name, v) in lowmems where !machine_set_lowmem(name, v) {
        fail("--lowmem: \(name) is not a low-memory setting (DoubleTime, CaretTime, KeyThresh, KeyRepThresh, "
             + "SdVolume, MenuFlash, DlgFont, SysFontFam, ApFontID, ScrDmpEnb, SPVolCtl, SPClikCaret, SPKbd, "
             + "SPMisc2, SPFont, SPAlarm)")
    }
    // The Chooser's choices: the user name, the printer, the PDF folder.
    machine_set_user_name(saved.userName ?? hostFullUserName())
    if let f = saved.printFolder, !f.isEmpty { machine_set_print_folder(f) }
    // (A macOS home's AirPrint printer is not Linux's: the default there.)
    let printer = saved.printer.flatMap { settingRefusal("printer", $0) == nil ? $0 : nil }
        ?? ((saved.printFolder ?? "").isEmpty ? "panel" : "pdf")
    if !machine_set_printer(printer) {
        eprint("bluebox: printer \"\(printer)\" (from the settings) is not \(printerForms)\n")
    }
    machine_set_print_driver(saved.printDriver == "own")
    installChooserHost(app: app, keep: !census, network: interactive)
    machine_set_disk(defaultDisk()) // an exported application's own
    guard machine_boot(census) else { fail("could not set up guest memory") }
    machineBooted = true
    var bootWidth: Int32 = 0, bootHeight: Int32 = 0
    machine_screen_size(&bootWidth, &bootHeight)
    let bootDepth = Int32(machine_screen_depth_setting())
    machine_set_log(logMask)
    // The system, CarbonLib and QuickTime versions the program sees: its
    // settings, or what it is known to want (the compatibility matrix's
    // knownSystemVersions, knownCarbonLibVersions and knownQuickTimeVersions);
    // --gestalt wins.
    for (sel, text) in [(fourCCValue("sysv"), saved.system ?? requiredSystemVersion(application: app)),
                        (fourCCValue("cbon"), saved.carbonLib ?? requiredCarbonLibVersion(application: app))] {
        if let t = text, let v = gestaltVersion(t), !gestalts.contains(where: { $0.0 == sel }) { gestalt_override(sel, v) }
    }
    if let t = saved.quickTime ?? requiredQuickTimeVersion(application: app), let v = quickTimeVersionValue(t),
       !gestalts.contains(where: { $0.0 == fourCCValue("qtim") }) {
        gestalt_override(fourCCValue("qtim"), v)
    }
    for (sel, v) in gestalts { gestalt_override(sel, v) }
    // Internet Config's preferences: the Internet settings.
    for p in saved.internet?.preferences ?? [] {
        p.data.withUnsafeBufferPointer { machine_set_internet_pref(p.key, $0.baseAddress, Int32($0.count)) }
    }

    var err = [CChar](repeating: 0, count: 256)
    for f in fontFiles {
        guard machine_add_resource_file(f, &err, err.count) else { fail(str(err)) }
    }
    var launchDocs = documents.map { strdup($0) }
    launchDocs.withUnsafeMutableBufferPointer { buf in
        buf.baseAddress.map {
            $0.withMemoryRebound(to: UnsafePointer<CChar>?.self, capacity: buf.count) {
                machine_set_launch_documents($0, Int32(buf.count))
            }
        }
    }
    launchDocs.forEach { free($0) }
    // A floppy's volume with its image in the drive is on drive 1, as the
    // disk was in the internal drive.
    let floppyVolume = floppyImage == nil && floppyFor(app: app) != nil
    if let (root, name) = volumeRoot(containing: app) {
        if floppyVolume { machine_mount_floppy_folder(root, name) } else { machine_mount_folder(root, name) }
    }
    // The folders granted to it (the folders setting): each a volume.
    for folder in grantedVolumes(saved.folders ?? []) {
        if let missing = folder.missing {
            eprint("bluebox: the granted folder \(missing) (the folders setting) is not there; it runs without it\n")
        } else {
            machine_mount_folder(folder.path, folder.name)
        }
    }
    if appleShares.isEmpty, let s = saved.appleShare, !s.isEmpty { appleShares = [s] }
    if !appleShares.isEmpty { atexit { machine_close_appleshares() } }
    for spec in appleShares {
        var aerr = [CChar](repeating: 0, count: 256)
        guard machine_mount_appleshare(spec, &aerr, aerr.count) else { fail(str(aerr)) }
    }
    // A program from a floppy's image has that disk in the drive.
    if floppyImage == nil, let f = floppyFor(app: app) { floppyImage = f }
    if let floppyImage {
        var ferr = [CChar](repeating: 0, count: 256)
        guard machine_set_floppy(floppyImage, &ferr, ferr.count) else { fail(str(ferr)) }
    }
    let idleFiles = idleModules.flatMap(resolveModules)
    if let first = idleFiles.first {
        machine_screensaver_set_idle(first, idleMinutes)
        for m in idleFiles.dropFirst() { _ = machine_screensaver_add_module(m) }
        machine_screensaver_set_rotation(idleEvery, true)
        machine_screensaver_set_settings_dir(defaultScreensaverSettings())
    }
    // The program's extensions setting, when no --init names others: each
    // a file, or a name in the System Folder's Extensions folder (or its
    // Control Panels, whose startup code the Start Manager ran too).
    if initFiles.isEmpty, resume == nil, let names = saved.extensions {
        let system = String(cString: machine_system_folder()) as NSString
        for name in listItems(names) {
            let inFolder = startupFolders.map { (system.appendingPathComponent($0) as NSString).appendingPathComponent(name) }
                .first { FileManager.default.fileExists(atPath: $0) }
            if let inFolder, !name.contains("/") {
                initFiles.append(inFolder)
            } else if FileManager.default.fileExists(atPath: name) {
                initFiles.append(name)
            } else { // the program runs without it, as a Mac with the extension removed
                eprint("bluebox: the extension \(name) (the program's extensions setting) is not there; "
                       + "it runs without it\n")
            }
        }
    }
    for f in initFiles {
        guard machine_add_init(resolveFile(f, kinds: ["INIT", "appe", "ZSYS", "dfil"])) else { fail("too many --init files") }
    }
    if let resume {
        // The program as it hibernated, in place of a fresh launch.
        guard machine_hibernate_restore(resume, &err, err.count) else { fail("\(resume): \(str(err))") }
        machine_jit_resume(app)
        print("resumed: \(resume) at instruction \(machine_instruction_count())")
        if let r = resumeRecord, let sc = r.screen, sc.count == 2 {
            #if canImport(AppKit)
            // Shown whole (in a window) or rootless, the Mac screen this
            // display and scale call for.
            let whole = screenWindow || (!rootlessGiven && (saved.display == "screen"
                || (machine_is_finder() && saved.display != "rootless")))
            let display = interactive
                ? MainActor.assumeIsolated { whole && !background ? screenWindowMacSize() : rootlessMacScreenSize() } : nil
            #else
            let display: (Int32, Int32)? = nil
            #endif
            // Asked for on this run's command line, else what this display
            // and scale call for (a headless run keeps its screen).
            if let target = screenSize ?? display {
                resizeResumedScreen(title: r.title, from: (sc[0], sc[1]), to: target, storesWatched: r.screenStores == true)
            }
            #if canImport(AppKit)
            // A screen that could not change and is larger than this
            // display at this scale is shown in a window, at the scale, the
            // view panning over it.
            var w: Int32 = 0, h: Int32 = 0
            machine_screen_size(&w, &h)
            if let (dw, dh) = display, !background, !screenWindow, w > dw || h > dh {
                screenWindow = true
                eprint("bluebox: \(r.title) keeps a \(w)×\(h) screen, larger than this display's \(dw)×\(dh): "
                       + "shown in a window that follows the mouse\n")
            }
            #endif
            machine_screen_size(&bootWidth, &bootHeight) // what its next snapshot records
        }
        // The snapshot put back the look it had: the appearance and the
        // highlight colour its settings (or this command line) now choose
        // instead.  With no appearance set, it keeps its own.
        if appearanceSet {
            if let themePath {
                var terr = [CChar](repeating: 0, count: 256)
                if !machine_load_theme(themePath, &terr, terr.count) {
                    eprint("bluebox: \(str(terr)); it keeps the appearance it hibernated with\n")
                } else {
                    if let sounds = themeSoundSet(for: themePath) { _ = machine_load_theme_sounds(sounds, &terr, terr.count) }
                    machine_change_appearance(appearance)
                }
            } else {
                machine_change_appearance(appearance)
            }
        }
        applyHighlight(saved.highlight, interactive: interactive)
    } else {
        guard machine_launch(app, &err, err.count) else { fail(str(err)) }
        // Its system heap shared with the other runs that share theirs.
        if (sharedHeapGiven || saved.sharedHeap == true) && !machine_share_system_heap() {
            eprint("bluebox: the system heap cannot be shared (a 24-bit run, or no shared memory); it is the run's own\n")
        }
        if pretranslate {
            if jitCache == "" { fail("pretranslate: --no-jit-cache leaves nowhere to keep the translations") }
            var summary = [CChar](repeating: 0, count: 1024)
            let ok = machine_pretranslate(&summary, summary.count)
            print("pretranslated: \(str(summary))")
            exit(ok ? 0 : 1)
        }
    }
    // Other programs (other runs, bluebox send) can send it Apple Events.
    _ = machine_listen_for_apple_events()
    // As the Finder does: open the documents, or just open the application.
    // An interactive host waits, since the Finder may still hand it documents.
    // A resumed program is sent them as the Finder sends a running one its
    // documents.
    if !documents.isEmpty {
        var cpaths = documents.map { strdup($0) }
        cpaths.withUnsafeMutableBufferPointer { buf in
            buf.baseAddress!.withMemoryRebound(to: UnsafePointer<CChar>?.self, capacity: buf.count) {
                machine_open_documents($0, Int32(buf.count), false)
            }
        }
        cpaths.forEach { free($0) }
    }
    // Printed pages: to PDF files headless, through the host with someone there.
    if let printTo { installPrintToFile(printTo) } else if !interactive { installHeadlessPrinting() }
    // Headless with --rootless: the windows kept as a rootless host shows
    // them, each by itself (snap:wins:PREFIX writes them).
    if !interactive && rootlessGiven { machine_set_rootless_windows(true) }
    // The host's still images (ImageIO, or libjpeg on Linux): QuickTime's
    // Photo-JPEG and Motion JPEG.
    ClassicImages.install()
    // Open and save dialogs answered in turn, without a panel (headless;
    // a window's host puts its own panels in, HostWindow.swift or gtkhost.c).
    if !headlessFileAnswers.isEmpty { installFileAnswers() }
    #if canImport(AppKit)
    // The launcher's first event for it, in place of Open Application.
    // (the file goes whether or not it is used: a resumed run has its own)
    let firstEvent = firstEventPath.flatMap { FileManager.default.contents(atPath: $0) }
    if let firstEventPath { try? FileManager.default.removeItem(atPath: firstEventPath) }
    if resume == nil, let event = firstEvent {
        event.withUnsafeBytes { machine_send_flat_apple_event($0.bindMemory(to: UInt8.self).baseAddress, UInt32(event.count), nil, nil) }
        launchDocumentsSent = true
    }
    launchDocumentsSent = launchDocumentsSent || !documents.isEmpty || resume != nil
    if !interactive && !launchDocumentsSent { machine_send_open_application() }
    if let getTerminology { askForTerminology(into: getTerminology) }
    #else
    // The launcher's first event for it, in place of Open Application, as above.
    let firstEvent = firstEventPath.flatMap { FileManager.default.contents(atPath: $0) }
    if let firstEventPath { try? FileManager.default.removeItem(atPath: firstEventPath) }
    if resume == nil, let event = firstEvent {
        event.withUnsafeBytes { machine_send_flat_apple_event($0.bindMemory(to: UInt8.self).baseAddress, UInt32(event.count), nil, nil) }
    } else if documents.isEmpty && resume == nil {
        machine_send_open_application()
    }
    #endif

    #if canImport(AppKit)
    // The whole screen in one window, as the setting says, or when the
    // program turns out to want it: then that becomes its setting.
    // In the background the program stays rootless: its windows float over the host's.
    if background { screenWindow = false }
    if interactive && !background && !screenWindow && !rootlessGiven && saved.display == "screen" { screenWindow = true }
    // The Finder draws the desktop: the whole screen, unless its setting says otherwise.
    // Or rootless on the whole screen from the start (display whole, as a
    // program that went there by itself is remembered, or resumed so).
    let wholeStart = interactive && !background
        && displayStart(rootlessGiven: rootlessGiven, screenWindowGiven: screenWindow, display: saved.display,
                        finder: false, knownScreen: false, resumed: resumeRecord?.display) == .whole
    if interactive && !screenWindow && !wholeStart && !rootlessGiven && machine_is_finder() && saved.display != "rootless" {
        screenWindow = true
    }
    // Rootless, a program's windows have macOS's frames unless an appearance
    // is chosen: they look like the host's own.  On the whole screen the
    // Window Manager draws them.
    if interactive && !appearanceGiven && saved.appearance == nil && !screenWindow && !wholeStart && resume == nil {
        let depth = machine_screen_depth_setting() /* as chosen above */
        machine_set_appearance(Int32(MACHINE_APPEARANCE_NATIVE))
        machine_set_screen_depth(depth)
    }
    if screenWindow || wholeStart { machine_drop_native_frames() }
    let chosenFor = app
    let screenSet = saved.screen /* its own, the defaults' or an exported program's */
    MainActor.assumeIsolated {
        RootlessHost.switchesToScreen = saved.display != "rootless" && !background
        RootlessHost.startsWhole = wholeStart
        RootlessHost.screenModeChosen = { why in
            rememberWholeScreen(for: chosenFor, why: why) { s, key in
                // And a period screen from its next run, so it is not redrawing
                // a screen the display's size (ScreenSetting.toRemember).
                let display = MainActor.assumeIsolated { displayMacScreenSize() }
                guard let r = ScreenSetting.toRemember(set: s.screen ?? screenSet, runHasPeriodScreen: periodScreenSize != nil,
                                                       display: display) else { return "" }
                s.screen = r.text
                return " and screen \(r.text) from its next run; bluebox set \"\(key)\" screen display keeps the display's"
            }
        }
    }
    if interactive {
        runningApp = app
        // A bundle's own name for the program it carries (install --name).
        let bundleTitle = bundledRun() != nil || currentExport != nil
            ? Bundle.main.object(forInfoDictionaryKey: "CFBundleName") as? String : nil
        let title = bundleTitle ?? (app as NSString).lastPathComponent
        let script = keyScript
        let icons = finderBundle(applicationAt: app).appIcons
        if !isNativeRun { MainActor.assumeIsolated { SavePointer.installScripted() } }
        let debuggerSetting = saved.debugger
        MainActor.assumeIsolated {
            DebuggerConsole.shared.configure(title: title, setting: debuggerSetting, modeGiven: debuggerGiven)
        }
        if !debuggerScript.isEmpty { machine_debug_script(debuggerScript.joined(separator: "\n")) }
        // No context, no snapshot: a native program's run cannot hibernate
        // or make save points (its state is the host's own memory).
        if !isNativeRun {
            hibernateContext = HibernateContext(app: app, args: args, title: title, screen: [bootWidth, bootHeight],
                                                depth: bootDepth,
                                                display: background ? "background" : screenWindow ? "screen" : wholeStart ? "whole" : "rootless")
        }
        // The emulator thread's body: the machine's run, or a native program's main.
        let body = nativeRunBody ?? runMachine
        if screenWindow {
            // A resumed screen larger than the window: shown first around
            // the program's front window, then around its mouse.
            if resume != nil { MainActor.assumeIsolated { ScreenView.startAtFrontWindow = true } }
            MainActor.assumeIsolated { runHostWindow(title: title, icon: dockImage(icons), script: script, body: body) }
        } else {
            MainActor.assumeIsolated {
                runRootless(title: title, icon: dockImage(icons), script: script, background: background, body: body)
            }
        }
    }
    #endif

    // Headless, another application is not started: the launch is reported
    // (unless BLUEBOX_HEADLESS_LAUNCH=1: then it is a headless run of its
    // own, as tests of runs talking to each other want).
    machine_set_launch_handler({ pathPtr, docsPtr, ndocs, _ in
        guard let pathPtr else { return false }
        let docs = (0..<Int(ndocs)).compactMap { i in docsPtr?[i].map { String(cString: $0) } }
        print("launch: \(String(cString: pathPtr))" + docs.map { " \($0)" }.joined())
        guard ProcessInfo.processInfo.environment["BLUEBOX_HEADLESS_LAUNCH"] == "1" else { return true }
        return startHeadlessRun(String(cString: pathPtr), documents: docs)
    }, nil)
    // and a URL is not opened, only reported.
    machine_set_url_handler({ urlPtr, _ in
        guard let urlPtr else { return false }
        print("open URL: \(String(cString: urlPtr))")
        return true
    }, nil)

    // Headless, the host plays sound only when asked to: rendered to
    // nowhere, or on the host's output.
    if soundOffline {
        ClassicAudio.shared.install(offline: true)
        ClassicMusic.shared.install(offline: true)
    } else if soundHost {
        ClassicAudio.shared.install()
        ClassicMusic.shared.install()
        #if !canImport(AVFoundation)
        // The microphone too where asking for it prompts no one (on macOS
        // only a windowed run asks for it).
        ClassicSoundInput.shared.install()
        #endif
    }

    // Headless, the host speaks only when asked to (--speech system or
    // avspeech); the Speech Manager pumps the main thread for it.
    #if canImport(AppKit)
    if speechGiven && !speechBackend.hasPrefix("record:") {
        ClassicSpeech.shared.install(avspeech: speechBackend == "avspeech")
    }
    #elseif os(Linux)
    if speechGiven && !speechBackend.hasPrefix("record:") { installSpeechd() }
    #endif

    // Guest threads run on host threads of their own; host code they call
    // may wait for the main thread, which runs the machine here.
    #if os(macOS)
    machine_set_main_thread_pump { _ = CFRunLoopRunInMode(CFRunLoopMode.defaultMode, 0, true) }
    #endif

    // On Linux, with a display, the program in GTK windows (HostGTK.swift):
    // rootless, or the screen in a window, as on macOS (startsRootless).
    #if os(Linux)
    // The screen saver as an xscreensaver hack: Xlib into xscreensaver's window.
    if x11HackShrink > 0 && !headless { runX11Hack() }
    if !headless && !census && screenshot == nil && printTo == nil && gtkWindowAvailable() {
        // Rootless, a program's windows have the desktop's frames unless an
        // appearance is chosen (or a known program has one), as on macOS; on
        // the whole screen the Window Manager draws them. (--screen-window,
        // as the screen saver's run has it: the screen in a window.)
        // On the whole screen from the start (display whole, or resumed so),
        // rootless: as the run that went there showed it, no rootless
        // windows first.
        let start = displayStart(rootlessGiven: rootlessGiven, screenWindowGiven: screenWindow,
                                 display: saved.display, finder: machine_is_finder(),
                                 knownScreen: requiredSize != nil, resumed: resumeRecord?.display)
        let rootless = start != .screenWindow && !hostFullScreen
        let wholeStart = start == .whole && !hostFullScreen
        if rootless && !wholeStart && !appearanceSet && resume == nil {
            let depth = machine_screen_depth_setting()
            machine_set_appearance(Int32(MACHINE_APPEARANCE_NATIVE))
            machine_set_screen_depth(depth)
        }
        if !rootless || wholeStart { machine_drop_native_frames() }
        let title = URL(fileURLWithPath: app).lastPathComponent
        runningApp = app // for reportUnexpectedStop
        // Hibernate, save points and the debugger, as macOS's windowed runs have them.
        if !isNativeRun {
            hibernateContext = HibernateContext(app: app, args: args, title: title, screen: [bootWidth, bootHeight],
                                                depth: bootDepth, display: wholeStart ? "whole" : rootless ? "rootless" : "screen")
        }
        if debuggerScript.isEmpty { configureGTKDebugger(title: title, setting: saved.debugger, modeGiven: debuggerGiven) }
        // On Wayland, rootless: windows that belong together on the whole
        // screen (from the start, as set or known; never; or when two show).
        let placed = saved.placedWindows ?? requiredPlacedWindows(application: app)
        // Rootless, the whole screen when the program wants it, which then
        // becomes its display setting (whole); never with the setting rootless.
        let chosenFor = app
        gtkWholeScreenChosen = saved.display == nil ? { rememberWholeScreen(for: chosenFor, why: $0) } : nil
        runGTKHost(title: title, scale: scaleOption ?? saved.scale ?? 1, rootless: rootless, whole: wholeStart,
                   staysRootless: saved.display == "rootless",
                   together: placed == "screen" ? 1 : placed == "rootless" ? -1 : 0, script: keyScript)
    }
    #endif

    if hibernateContext == nil {
        hibernateContext = HibernateContext(app: app, args: args, title: (app as NSString).lastPathComponent,
                                            screen: [bootWidth, bootHeight], depth: bootDepth, display: "headless")
    }
    // The redraw check's steps (machine.h): the screen kept three times
    // 5 million instructions apart, everything repainted, and kept again.
    let checkLength: UInt64 = redrawCheck != nil ? 15_000_000 : 0
    let budget = maxInstructions + checkLength
    let start = machine_instruction_count()
    if redrawCheck != nil {
        let at = start + maxInstructions
        for (slot, after) in [(0, 0), (1, 5_000_000), (2, 10_000_000)] as [(Int32, UInt64)] {
            machine_script_add(at + after, 14, slot, 0, 0)
        }
        machine_script_add(at + 10_000_000, 13, 0, 0, 0)
        machine_script_add(at + 15_000_000, 14, 3, 0, 0)
    }
    machine_set_instruction_limit(start + budget)
    queueScript(keyScript, start: start)
    if !debuggerScript.isEmpty { startDebuggerScript(debuggerScript, setMode: !debuggerGiven) }
    if let gdbPort { startGDBStub(gdbPort) }
    if let hibernateAt { machine_hibernate_at(start + hibernateAt) }
    if !interactive {
        installHeadlessSavePoints()
        present_stats_headless() // BLUEBOX_PRESENT_STATS: the guest's frames, 60 looks a second
    }
    // With --then the walk starts once the run has hibernated, as a resumed
    // run's does: the two are then alike but for the process.
    if walkMenus && thenRun != nil { machine_set_menu_walk(false) }
    var status = machine_run(budget)
    while status == RUN_DRAINED {
        if let action = pendingSavePoint {
            // A scripted save point (or going back to one): the run goes on.
            pendingSavePoint = nil
            headlessSavePoint(action, app: app, runArgs: args, check: savePointCheck)
            machine_drain_end()
            let left = start + budget > machine_instruction_count() ? start + budget - machine_instruction_count() : 0
            status = machine_run(left)
            continue
        }
        // At a safe point: saved, then this run ends (or, with --then, goes
        // on N more instructions, the reference a resumed run is compared with).
        let saved = hibernateRun(app: app, runArgs: args, to: hibernateTo, startedAt: start)
        machine_drain_end()
        if saved != nil, let more = thenRun {
            // As a resumed run goes on: without this run's scripted input.
            machine_script_clear()
            if walkMenus { machine_set_menu_walk(true) }
            machine_set_instruction_limit(machine_instruction_count() + more)
            status = machine_run(more)
            thenRun = nil
        } else if saved != nil {
            exit(0)
        } else {
            let left = start + budget > machine_instruction_count() ? start + budget - machine_instruction_count() : 0
            status = machine_run(left)
        }
    }

    if hibernateAt != nil && machine_drain_state() == Int32(MACHINE_DRAIN_REFUSED) {
        print("hibernate refused: \(String(cString: machine_drain_reason()))")
    }
    let count = machine_instruction_count()
    relaunchAtWantedDepth()
    reportOptionHint(app: app)
    screensaverReport()
    if status == RUN_HALTED {
        machine_dump_68k_trace() // a stop the CPU made itself, with no exception handler
        print("stopped: \(String(cString: machine_halt_reason())) after \(count) instructions")
    } else {
        let waiting = machine_waiting_for_input() ? " waiting for input" : ""
        machine_dump_68k_trace() // where a program that never stops is going round
        print("instruction limit reached\(waiting) after \(count) instructions (pc \(String(machine_pc(), radix: 16, uppercase: true)))")
    }
    var debuggerLine = [CChar](repeating: 0, count: 512)
    machine_debugger_summary(&debuggerLine, debuggerLine.count)
    if debuggerLine[0] != 0 { print(str(debuggerLine)) }

    if let screenshot {
        if machine_screenshot(screenshot) { print("screenshot: \(screenshot)") } else { eprint("could not write \(screenshot)\n") }
    }
    if let redrawCheck {
        redrawCheckReport(redrawCheck)
    }

    var regs = [CChar](repeating: 0, count: 1024)
    machine_describe_cpu(&regs, regs.count)
    print(str(regs))
    if let snapshotEnd {
        // The state as the run left it, for bluebox hibernate-diff.
        var stats = hb_stats()
        var serr = [CChar](repeating: 0, count: 512)
        if hb_save_file(snapshotEnd, &stats, &serr, serr.count) {
            print("snapshot: \(snapshotEnd) (\(stats.file_bytes) bytes)")
        } else {
            eprint("bluebox: \(str(serr))\n")
        }
    }
    var jitLine = [CChar](repeating: 0, count: 1024)
    machine_jit_report(&jitLine, jitLine.count)
    if jitLine[0] != 0 { print(str(jitLine)) }
    if machine_vector_instructions() > 0 { print("altivec: \(machine_vector_instructions()) vector instructions") }

    var rows = [census_row](repeating: census_row(), count: 4096)
    let n = Int(machine_census(&rows, UInt32(rows.count)))
    if n > 0 {
        let seen = rows[0..<min(n, rows.count)]
        let done = seen.filter { $0.implemented }.count
        print("\ntraps used: \(seen.count) (\(done) implemented, \(seen.count - done) missing)")
        for r in seen.sorted(by: { ($0.implemented ? 1 : 0, $0.trap, $0.selector) < ($1.implemented ? 1 : 0, $1.trap, $1.selector) }) {
            let mark = r.implemented ? " " : "!"
            let sel = r.selector >= 0 ? " sel \(r.selector)" : ""
            let trap = String(r.trap, radix: 16, uppercase: true)
            print("  \(mark) \(trap)\(sel)  \(String(cString: r.name))  ×\(r.calls)")
        }
    }
    var missingNames: UnsafePointer<CChar>?
    let missingImports = machine_ppc_missing(&missingNames)
    if missingImports > 0, let missingNames {
        print("\nPowerPC imports missing: \(missingImports): \(String(cString: missingNames))")
    }
    if soundOffline {
        let reports = [ClassicAudio.shared.offlineReport(), ClassicMusic.shared.offlineReport()]
        for line in reports.compactMap({ $0 }) { print(line) }
    }
    exit(status == RUN_HALTED && String(cString: machine_halt_reason()).hasPrefix("ExitToShell") ? 0 : 1)
}

/// The folder that was the root of the disk an application came on, and the
/// disk's name: the import marks the folders it makes from disk images
/// (.classic-volume holds the name); a folder with a volume's Desktop
/// database is one too.  Programs from CDs look for their files at the
/// root of their own volume.
func volumeRoot(containing app: String) -> (String, String)? {
    let fm = FileManager.default
    var dir = (app as NSString).deletingLastPathComponent
    let library = defaultLibrary()
    while dir.count > 1 && dir != library {
        let marker = (dir as NSString).appendingPathComponent(".classic-volume")
        if let data = fm.contents(atPath: marker) {
            let name = String(decoding: data, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            return (dir, name.isEmpty ? (dir as NSString).lastPathComponent : name)
        }
        if ["Desktop DB", "Desktop DF"].contains(where: { fm.fileExists(atPath: (dir as NSString).appendingPathComponent($0)) }) {
            return (dir, (dir as NSString).lastPathComponent)
        }
        dir = (dir as NSString).deletingLastPathComponent
    }
    return nil
}

/// The application `run` started, when an alert asking for another depth
/// starts it again, and whether that depth is kept as its setting.
nonisolated(unsafe) var depthRelaunch: (app: String, save: Bool)?

/// After the machine stops: if the program asked for another screen depth
/// (machine_wanted_depth), keep that as its setting and start it again at
/// that depth, in this process.  Returns only if it didn't ask.
/// The application a windowed run is running, for reporting its stop.
nonisolated(unsafe) var runningApp = ""

/// A windowed run's program stopped: a quit (ExitToShell, main returning)
/// says nothing; anything else is said in an alert, as a Mac said "… has
/// unexpectedly quit", and written to ~/Library/Logs/Blue Box/Blue Box.log
/// with the application, so the reason outlives the window.  On Linux the
/// alert is GTK's, and the run then ends with status 1, so that the shell
/// (which shows a run's last line when it ends so) says why.  Whether the
/// stop was such a one.
@discardableResult
func reportUnexpectedStop() -> Bool {
    let reason = String(cString: machine_halt_reason())
    reportOptionHint(app: runningApp) // said even when it quit (a refused depth's alert, then Quit)
    guard !reason.hasPrefix("ExitToShell") else { return false }
    let name = (runningApp as NSString).lastPathComponent
    let log = runLogPath()
    appendRunLog(app: runningApp, "stopped: \(reason)")
    eprint("stopped: \(reason)\n")
    #if os(Linux)
    // Not over a test's run (which asks to quit or snaps by itself).
    let env = ProcessInfo.processInfo.environment
    if env["BLUEBOX_GTK_QUIT_AFTER"] == nil && env["BLUEBOX_GTK_SNAP"] == nil {
        gtkhost_stopped("\(name) has unexpectedly quit.", "\(reason)\n\nThis is noted in \(abbreviatingHome(log)).")
    }
    #endif
    #if canImport(AppKit)
    MainActor.assumeIsolated {
        let alert = NSAlert()
        alert.alertStyle = .critical
        alert.messageText = "\(name) has unexpectedly quit."
        alert.informativeText = "\(reason)\n\nThis is noted in ~/Library/Logs/Blue Box/Blue Box.log."
        alert.addButton(withTitle: "OK")
        alert.addButton(withTitle: "Show Log")
        NSApp.activate(ignoringOtherApps: true)
        if alert.runModal() == .alertSecondButtonReturn {
            NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: log)])
        }
    }
    #endif
    return true
}

/// A run LaunchApplication starts from a headless run that asked for real
/// launches: headless too, on the real clock, its output its own.
func startHeadlessRun(_ path: String, documents: [String]) -> Bool {
    let (exe, given, classic) = launchCommand(path, documents: documents)
    var args = given + ["--headless", "--realtime"]
    #if canImport(AppKit)
    if classic, let first = firstEventFile() { args += ["--first-event", first] }
    #endif
    let p = Process()
    p.executableURL = exe
    p.arguments = args
    var env = ProcessInfo.processInfo.environment
    #if canImport(AppKit)
    env.merge(launchEnvironment()) { $1 }
    #else
    env["BLUEBOX_LAUNCHER"] = String(getpid())
    #endif
    p.environment = env
    do { try p.run() } catch {
        if let first = args.firstIndex(of: "--first-event") { try? FileManager.default.removeItem(atPath: args[first + 1]) }
        return false
    }
    machine_launched_process(p.processIdentifier)
    return true
}

#if os(Linux)
/// The window system's activation token the run was started with (an
/// xdg-activation token, an X11 startup ID), kept before GTK takes it out
/// of the environment, for a depth relaunch (relaunchAtWantedDepth).
nonisolated(unsafe) var startupActivation: (wayland: String?, x11: String?) = (nil, nil)
#endif

func relaunchAtWantedDepth() {
    let depth = Int(machine_wanted_depth())
    guard depth > 0, let (app, save) = depthRelaunch, let me = Bundle.main.executablePath else { return }
    let name = (app as NSString).lastPathComponent
    if save {
        var all = loadSettings(defaultLibrary())
        var s = all[settingsKey(app)] ?? AppSettings()
        s.depth = depth
        all[settingsKey(app)] = s
        saveSettings(all, library: defaultLibrary())
    }
    print("relaunch: \(name) asked for depth \(depth)"
          + (save ? " (now its setting)" : "; to keep it: \(optionCommand(app: app, option: "depth", value: String(depth)))"))
    fflush(bb_stdout())
    Registration.current?.end() // entered again by the run it becomes
    #if os(Linux)
    // The focus this run was started with, for the window of the run it
    // becomes (GTK took it out of the environment at its start).
    for (name, value) in [("XDG_ACTIVATION_TOKEN", startupActivation.wayland), ("DESKTOP_STARTUP_ID", startupActivation.x11)] {
        if let value { setenv(name, value, 1) }
    }
    #endif
    // --depth also keeps the second run from asking again.
    // (bluebox-afterdark, xscreensaver's link to bluebox, says what it is.)
    let hack = (CommandLine.arguments.first.map { ($0 as NSString).lastPathComponent } ?? "") == "bluebox-afterdark"
    let args = [me] + (hack ? ["screensaver", "--xscreensaver"] : []) + CommandLine.arguments.dropFirst() + ["--depth", String(depth)]
    var cargs = args.map { strdup($0) } + [nil]
    execv(me, &cargs)
    cargs.forEach { free($0) }
}

/// Turn a run argument into an AppleDouble application path, ingesting
/// MacBinary and archives into the library first.
/// What `bluebox apps` lists can be given back as it was printed
/// ("Macintosh HD/Folder/App", or a path inside the library), or just as an
/// application's name, when no such file exists here.
func findListedApplication(_ spec: String, library: String = defaultLibrary(), disk: String = defaultDisk()) -> String? {
    let fm = FileManager.default
    if fm.fileExists(atPath: spec) { return nil }
    if spec.hasPrefix("Macintosh HD/") {
        let p = disk + "/" + spec.dropFirst("Macintosh HD/".count)
        return fm.fileExists(atPath: p) ? p : nil
    }
    let inLibrary = library + "/" + spec
    if fm.fileExists(atPath: inLibrary) { return inLibrary }
    // a path on the disk, as in "System Folder/Control Panels/General"
    let onDisk = disk + "/" + spec
    if spec.contains("/"), fm.fileExists(atPath: onDisk) { return onDisk }
    if spec.contains("/") { return nil }
    // by name: an application, or a control panel, background application
    // or desk accessory file, which runs on its own as one does
    var found: [String] = []
    for root in [library, disk] where fm.fileExists(atPath: root) {
        found += scan(root, matching: { $0 == spec }).filter { $0.isLaunchable || $0.runsAlone }.map(\.path)
    }
    if found.count > 1 {
        eprint("several applications named \(spec):\n")
        for f in found { eprint("  \(f)\n") }
        exit(2)
    }
    return found.first
}

/// A file that is not an application (an INIT, a cdev) by path, ingesting
/// MacBinary and archives first; `kinds` are the types preferred.
func resolveFile(_ given: String, kinds: [String], options: IngestOptions = IngestOptions()) -> String {
    let path = findListedApplication(given) ?? given
    switch classify(path) {
    case .appleDouble: return path
    case .plain: fail("\(path) has no resource fork")
    case .macBinary, .archive, .diskImage: break
    }
    var options = options
    if options.password == nil { resolveTopLevelPassword(path, options: &options) }
    guard let entry = try? ingest(path, library: defaultLibrary(), options: options).entry else { fail("cannot read \(path)") }
    let files = scan(entry)
    let wanted = kinds.map(fourCCValue)
    if let f = files.first(where: { wanted.contains($0.type) }) ?? files.first { return f.path }
    fail("no file in \(entry)")
}

func resolveApplication(_ given: String, named: String?, options: IngestOptions = IngestOptions()) -> String {
    let path = findListedApplication(given) ?? given
    switch classify(path) {
    case .appleDouble:
        return path
    case .plain:
        fail("\(path) has no resource fork: expected an application, a disk image, or a .bin/.sit/.sea/.cpt/.hqx file")
    case .macBinary, .archive, .diskImage:
        break
    }
    var options = options
    if options.password == nil { resolveTopLevelPassword(path, options: &options) }
    // A self-extracting archive is a program too: what it holds is run
    // when it can be extracted, and the archive itself, which extracts as
    // it did on a Mac (asking for its password, say), when unar cannot
    // or it holds no program.
    let selfExtracting = summarise(path, sidecar: FileManager.default.fileExists(atPath: sidecarPath(path)))
        .flatMap { $0.isApplication && ($0.hasCODE || $0.hasCfrg) ? $0 : nil }
    let entry: String
    do {
        let result = try ingest(path, library: defaultLibrary(), options: options)
        entry = result.entry
        for n in result.notes { eprint("note: \(n)\n") }
    } catch {
        if selfExtracting != nil, named == nil, let e = error as? IngestError, case .unarFailed = e {
            eprint("note: \(error); running the archive's own extractor\n")
            return path
        }
        fail("\(error)")
    }
    let apps = scan(entry).filter { $0.isLaunchable }
    var candidates = apps.filter { $0.hasCODE || $0.hasCfrg } /* 68k, PowerPC or both */
    // Each one's path inside the archive: what the list below shows, and
    // what --app takes to tell apart applications of the same name.
    func inside(_ f: IngestedFile) -> String {
        f.path.hasPrefix(entry + "/") ? String(f.path.dropFirst(entry.count + 1)) : (f.path as NSString).lastPathComponent
    }
    if let named {
        candidates = matchApplications(candidates.map(inside), wanted: named).map { candidates[$0] }
    }
    if candidates.count == 1 { return candidates[0].path }
    // No program, but a cdev: the Control Panel's host shows it.
    if candidates.isEmpty, named == nil, let cdev = scan(entry).first(where: { $0.type == fourCCValue("cdev") }) {
        return cdev.path
    }
    if candidates.isEmpty, named == nil, selfExtracting != nil {
        eprint("note: no application in \(entry); running the archive's own extractor\n")
        return path
    }
    if candidates.isEmpty {
        fail(named == nil ? "no application found in \(entry)" : "no application matching \"\(named!)\" in \(entry)")
    }
    eprint("several applications in \(entry); choose one with --app:\n")
    for a in candidates { eprint("  \(inside(a))\n") }
    exit(2)
}

func printEntry(_ entry: String, filesOnly: Bool = false) {
    for f in scan(entry) {
        let rel = String(f.path.dropFirst(entry.count + 1))
        let kind = f.isApplication ? "app \(f.architecture)" : ""
        print("  \(fourCCString(f.type))/\(fourCCString(f.creator))  \(kind.padding(12)) \(rel)")
    }
}

func importCommand(_ args: [String]) {
    var files = [String]()
    var library = defaultLibrary()
    var force = false
    var options = IngestOptions(interactive: isatty(0) != 0)
    var i = 0
    while i < args.count {
        switch args[i] {
        case "--library":
            i += 1
            guard i < args.count else { usage() }
            library = args[i]
        case "--force": force = true
        case "--password":
            i += 1
            guard i < args.count else { usage() }
            options.password = args[i]
        case "--brute-force": options.bruteForce = true
        case "--brute-force-tries":
            i += 1
            guard i < args.count, let n = Int(args[i]), n >= 0 else { fail("--brute-force-tries takes a count") }
            options.bruteTries = n
        default:
            if args[i].hasPrefix("-") { usage() }
            files.append(args[i])
        }
        i += 1
    }
    guard !files.isEmpty else { usage() }
    var failed = false
    for file in files {
        do {
            var fileOptions = options
            if options.password == nil { resolveTopLevelPassword(file, options: &fileOptions) }
            let (entry, notes) = try ingest(file, library: library, force: force, options: fileOptions)
            print(entry)
            for n in notes { print("  note: \(n)") }
            printEntry(entry)
        } catch {
            eprint("bluebox: \(file): \(error)\n")
            failed = true
        }
    }
    exit(failed ? 1 : 0)
}

func appsCommand(_ args: [String]) {
    var library = defaultLibrary()
    if args.count == 2 && args[0] == "--library" {
        library = args[1]
    } else if !args.isEmpty {
        usage()
    }
    // The library, then what installers put on Macintosh HD.
    var any = false
    for (root, label) in [(library, ""), (defaultDisk(), "Macintosh HD/")] {
        guard FileManager.default.fileExists(atPath: root) else { continue }
        for a in scan(root).filter({ $0.isApplication }) {
            let rel = String(a.path.dropFirst(root.count + 1))
            if rel.hasPrefix("System Folder/") { continue }
            // Typed APPL but with no code to run: a custom icon's carrier
            // (Ben's Zip Icons), a file of CDEFs, a dummy target for events.
            if !a.hasCODE && !a.hasCfrg { continue }
            // A self-extracting archive that import expanded beside itself:
            // what it held is listed from there.
            var isDir: ObjCBool = false
            if FileManager.default.fileExists(atPath: a.path + " ƒ", isDirectory: &isDir), isDir.boolValue,
               classify(a.path) == .archive { continue }
            print("\(a.architecture.padding(8)) \(fourCCString(a.creator))  \(label)\(rel)")
            any = true
        }
        // Programs inside disk images that sit in the library as files (a
        // raw floppy or Disk Copy image: not a self-mounting one, which is
        // itself an application already listed above).  The image is read
        // with Blue Box's own image reading and listed when it holds a
        // program, so the walk runs it as one line: `bluebox run <image>`
        // mounts it and runs the application, or --app picks one of several.
        for rel in walkFiles(root) {
            let name = (rel as NSString).lastPathComponent
            if name.hasPrefix(".") { continue }
            if rel.hasPrefix("System Folder/") { continue }
            guard diskExtensions.contains((rel as NSString).pathExtension.lowercased()) else { continue }
            let path = root + "/" + rel
            guard classify(path) == .diskImage else { continue }
            // A self-mounting image is an application: already listed.
            if summarise(path, sidecar: FileManager.default.fileExists(atPath: sidecarPath(path)))?.isApplication == true {
                continue
            }
            guard let first = applicationsInImage(path).first(where: { $0.hasCODE || $0.hasCfrg }) else { continue }
            print("\(first.architecture.padding(8)) \(fourCCString(first.creator))  \(label)\(rel)")
            any = true
        }
    }
    if !any { print("no applications in \(library)") }
}

/// Kaleidoscope schemes ('Colr'/'Acid' files) and Mac OS 8.5 theme files
/// ('thme') in a library (those whose names `matching` accepts).
func themes(in library: String, matching: ((String) -> Bool)? = nil) -> [String] {
    scan(library, matching: matching).filter(\.isTheme).map(\.path)
}

/// A theme by path (a scheme file, or an archive or disk image holding
/// schemes, which is imported first; "archive.sit:Name" picks one of
/// several), or by name among the library's schemes.
func findTheme(_ spec: String) -> String? {
    let fm = FileManager.default
    var name = spec, pick: String?
    if !fm.fileExists(atPath: name), let colon = spec.lastIndex(of: ":"),
       fm.fileExists(atPath: String(spec[..<colon])) {
        name = String(spec[..<colon])
        pick = String(spec[spec.index(after: colon)...])
    }
    if fm.fileExists(atPath: name) || fm.fileExists(atPath: sidecarPath(name)) {
        switch classify(name) {
        case .archive, .macBinary, .diskImage:
            let entry: String
            do { entry = try ingest(name, library: defaultLibrary()).entry } catch { fail("\(error)") }
            let found = themes(in: entry)
            if let pick {
                return found.first { ($0 as NSString).lastPathComponent.caseInsensitiveCompare(pick) == .orderedSame }
            }
            if found.count == 1 { return found[0] }
            if found.isEmpty { fail("no Kaleidoscope schemes or theme files in \(name)") }
            eprint("several schemes in \(name); choose one with --appearance \"\(name):Name\" or by name:\n")
            for t in found { eprint("  \((t as NSString).lastPathComponent)\n") }
            exit(2)
        default:
            return name
        }
    }
    let all = themes(in: defaultLibrary(), matching: { $0.range(of: name, options: .caseInsensitive) != nil })
    return all.first { ($0 as NSString).lastPathComponent.caseInsensitiveCompare(name) == .orderedSame }
        ?? all.first { ($0 as NSString).lastPathComponent.range(of: name, options: .caseInsensitive) != nil }
}

/// A Mac OS 8.5 theme's sound set ('tsnd' file): the one its scene names,
/// beside the theme or in the library, or the only one beside it.
func themeSoundSet(for theme: String) -> String? {
    var buf = [CChar](repeating: 0, count: 256)
    let name = machine_theme_sound_set_name(&buf, buf.count) ? str(buf) : ""
    let dir = (theme as NSString).deletingLastPathComponent
    let near = scan(dir).filter { fourCCString($0.type) == "tsnd" }.map(\.path)
    let isNamed = { (file: String) in !name.isEmpty && file.caseInsensitiveCompare(name) == .orderedSame }
    let named = { (paths: [String]) in paths.first { isNamed(($0 as NSString).lastPathComponent) } }
    if let p = named(near) { return p }
    let library = defaultLibrary()
    if FileManager.default.fileExists(atPath: library),
       let p = named(scan(library, matching: isNamed).filter { fourCCString($0.type) == "tsnd" }.map(\.path)) {
        return p
    }
    return near.count == 1 ? near[0] : nil
}

func themesCommand(_ args: [String]) {
    if let first = args.first, first == "--dump" || first == "--render" {
        guard args.count >= 2, let path = findTheme(args[1]) else { fail("no theme \"\(args.count >= 2 ? args[1] : "")\"") }
        var err = [CChar](repeating: 0, count: 512)
        let ok: Bool
        if first == "--dump" {
            ok = machine_theme_dump(path, args.dropFirst(2).contains("--coords"), &err, err.count)
        } else {
            guard args.count == 3 || args.count == 6 else { usage() }
            let part = args.count == 6 ? args[3...5].compactMap { Int32($0) } : [0, 0, 0]
            guard part.count == 3 else { usage() }
            ok = machine_theme_render(path, args[2], part[0], part[1], part[2], &err, err.count)
        }
        if !ok { fail(str(err)) }
        return
    }
    var library = defaultLibrary()
    if args.count == 2 && args[0] == "--library" { library = args[1] } else if !args.isEmpty { usage() }
    let found = themes(in: library)
    if found.isEmpty { print("no themes in \(library); import a Kaleidoscope scheme or theme archive with bluebox import") }
    for t in found { print("\((t as NSString).lastPathComponent)  (\(String(t.dropFirst(library.count + 1))))") }
}

func rsrcCommand(_ args: [String]) {
    guard args.count == 1 else { usage() }
    var mf = loadMacFile(args[0])
    defer { mac_file_free(&mf) }
    var idx = rsrc_index()
    var err = [CChar](repeating: 0, count: 256)
    guard rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, &err, err.count) else { fail(str(err)) }
    defer { rsrc_index_free(&idx) }
    print("\(fourCC(mac_file_type(&mf)))/\(fourCC(mac_file_creator(&mf)))  data \(mf.data_len)  rsrc \(mf.rsrc_len)  \(idx.count) resources")
    for i in 0..<idx.count {
        var e = idx.entries[i]
        let data = rsrc_data(mf.rsrc, &idx, &e)
        let compressed = rsrc_is_compressed(data, Int(e.data_len))
        let size = compressed ? "\(e.data_len) → \(rsrc_decompressed_size(data, Int(e.data_len)))" : "\(e.data_len)"
        let name = cString(&e.name, 256)
        let attrs = String(e.attrs, radix: 16)
        print("  \(fourCC(e.type)) \(String(e.id).padding(6))  \(size.padding(14)) attrs \(attrs)\(name.isEmpty ? "" : "  \"\(name)\"")")
    }
}

/// bluebox exports: a PowerPC library's exports, from every PEF container in
/// its data fork, against what Blue Box provides (an Apple stub library or
/// the real one gives the list); --missing lists only those it lacks.
func exportsCommand(_ args: [String]) {
    var files: [String] = []
    var missingOnly = false
    for a in args {
        if a == "--missing" { missingOnly = true } else if a.hasPrefix("-") { usage() } else { files.append(a) }
    }
    guard !files.isEmpty else { usage() }
    for file in files {
        guard let data = FileManager.default.contents(atPath: file) else { fail("can't read \(file)") }
        let bytes = [UInt8](data)
        // A PEF library, or CFMDump's "CFM Symbols.txt" (library, index,
        // class, address, name: every library a running Mac had), by library.
        let sets: [(String, [(String, Bool)])]
        if bytes.starts(with: Array("Joy!peff".utf8)) || !file.hasSuffix(".txt") {
            sets = [((file as NSString).lastPathComponent, pefExports(bytes))]
        } else {
            sets = cfmDumpExports(String(decoding: bytes, as: UTF8.self))
        }
        for (library, exports) in sets {
            var missing: [String] = []
            for (name, isData) in exports where !machine_provides_export(name, isData) {
                missing.append(isData ? "\(name) (data)" : name)
            }
            print("\(library): \(exports.count) exports, \(exports.count - missing.count) provided, \(missing.count) missing")
            if missingOnly || (sets.count == 1 && exports.count < 2000) {
                for m in missing { print("  \(m)") }
            }
        }
    }
}

/// CFMDump's symbol list by library, in the order the libraries come, each
/// name once with whether it is data (classes data and TOC).
func cfmDumpExports(_ text: String) -> [(String, [(String, Bool)])] {
    var order: [String] = []
    var byLibrary: [String: [String: Bool]] = [:]
    for line in text.split(whereSeparator: { $0 == "\n" || $0 == "\r" }) {
        let f = line.split(separator: "\t", omittingEmptySubsequences: false)
        guard f.count >= 5 else { continue }
        let library = String(f[0]), cls = String(f[2]), name = String(f[4])
        if byLibrary[library] == nil {
            byLibrary[library] = [:]
            order.append(library)
        }
        byLibrary[library]![name] = cls == "data" || cls == "toc"
    }
    return order.map { lib in (lib, byLibrary[lib]!.sorted { $0.key < $1.key }.map { ($0.key, $0.value) }) }
}

/// The exported names of every PEF container in d, sorted, with whether
/// each is data (classes 1 and 3: data and TOC) rather than code.
func pefExports(_ d: [UInt8]) -> [(String, Bool)] {
    func be32(_ o: Int) -> Int { Int(d[o]) << 24 | Int(d[o + 1]) << 16 | Int(d[o + 2]) << 8 | Int(d[o + 3]) }
    func be16(_ o: Int) -> Int { Int(d[o]) << 8 | Int(d[o + 1]) }
    var seen: [String: Bool] = [:]
    let magic: [UInt8] = Array("Joy!peff".utf8)
    var base = 0
    while base + 40 <= d.count {
        guard Array(d[base..<base + 8]) == magic else { base += 1; continue }
        defer { base += 8 }
        let nsec = be16(base + 32)
        var loader: Int?
        for i in 0..<nsec where base + 40 + (i + 1) * 28 <= d.count {
            let h = base + 40 + i * 28
            if d[h + 24] == 4 { loader = base + be32(h + 20) }
        }
        guard let l = loader, l + 56 <= d.count else { continue }
        let strings = be32(l + 40), hashOffset = be32(l + 44), power = be32(l + 48), count = be32(l + 52)
        let keys = l + hashOffset + 4 * (1 << power), syms = keys + 4 * count
        guard power < 24, syms + 10 * count <= d.count else { continue }
        for i in 0..<count {
            let length = be32(keys + 4 * i) >> 16
            let cn = be32(syms + 10 * i)
            let o = l + strings + (cn & 0xFFFFFF)
            guard o + length <= d.count else { continue }
            let name = String(decoding: d[o..<o + length], as: UTF8.self)
            let cls = (cn >> 24) & 0x0F
            seen[name] = cls == 1 || cls == 3
        }
    }
    return seen.sorted { $0.key < $1.key }.map { ($0.key, $0.value) }
}

/// bluebox inspect: the resources with what is in them, or exported as
/// host files (--export), all of them or those --type and --id choose.
func inspectCommand(_ args: [String]) {
    var file: String?, exportDir: String?, type: UInt32?, id: Int16?
    var i = 0
    while i < args.count {
        let a = args[i]
        let value: String? = i + 1 < args.count ? args[i + 1] : nil
        switch a {
        case "--export", "--type", "--id":
            guard let value else { usage() }
            i += 1
            if a == "--export" {
                exportDir = value
            } else if a == "--type" {
                // Short types ("snd", "STR") are padded with spaces.
                guard value.utf8.count <= 4, let t = parseFourCC(value.padding(4)) else {
                    fail("--type: \(value) is not a resource type")
                }
                type = t
            } else {
                guard let n = Int16(value) else { fail("--id: \(value) is not a resource ID") }
                id = n
            }
        default:
            if a.hasPrefix("--") || file != nil { usage() }
            file = a
        }
        i += 1
    }
    guard let file else { usage() }
    var mf = loadMacFile(findListedApplication(file) ?? file)
    defer { mac_file_free(&mf) }
    let all: [InspectedResource]
    do { all = try inspectResources(fork: mf.rsrc, length: mf.rsrc_len) } catch { fail("\(error)") }
    let chosen = all.filter { (type == nil || $0.type == type) && (id == nil || $0.id == id) }

    guard let exportDir else {
        print("\(fourCC(mac_file_type(&mf)))/\(fourCC(mac_file_creator(&mf)))  data \(mf.data_len)  rsrc \(mf.rsrc_len)  \(all.count) resources")
        for r in chosen {
            let size = r.compressed ? "\(r.storedSize) → \(r.data.count)" : "\(r.data.count)"
            let name = r.name.isEmpty ? "" : "  \"\(r.name)\""
            let summary = resourceSummary(r).map { "  \($0)" } ?? ""
            let line = "  \(r.typeText) \(String(r.id).padding(6))  \(size.padding(8))\(name)\(summary)"
            print(line.replacingOccurrences(of: " +$", with: "", options: .regularExpression))
        }
        return
    }
    do {
        try FileManager.default.createDirectory(atPath: exportDir, withIntermediateDirectories: true)
    } catch { fail("\(exportDir): \(error.localizedDescription)") }
    // Resources without a host format are written raw only when asked for.
    let exporter = ResourceExporter(directory: exportDir, resources: all)
    var written = 0, failed = false
    for r in chosen {
        do {
            if let name = try exporter.export(r, raw: type != nil || id != nil) {
                print(name)
                written += 1
            }
        } catch let e as InspectError where e.undecodable {
            eprint("bluebox: \(e), skipped\n")
        } catch {
            eprint("bluebox: \(error)\n")
            failed = true
        }
    }
    print("\(written) file\(written == 1 ? "" : "s") in \(exportDir)")
    exit(failed ? 1 : 0)
}

extension String {
    func padding(_ width: Int) -> String {
        count >= width ? self : self + String(repeating: " ", count: width - count)
    }
}

/// The redraw check: what was on the screen, against what the program
/// drew after everything was uncovered and updated again (the screens the
/// script kept, machine.h).  Programs that animate differ anyway; static
/// screens should not.
func redrawCheckReport(_ out: String) {
    var shots: [[UInt32]] = []
    var w: Int32 = 0, h: Int32 = 0
    for slot in 0..<Int32(4) {
        var p: UnsafePointer<UInt8>?
        var sw: Int32 = 0, sh: Int32 = 0
        guard machine_redraw_check_grab(slot, &p, &sw, &sh), let p else {
            print("redraw check: not made (the run ended first)")
            return
        }
        if slot == 0 { w = sw; h = sh }
        guard sw == w && sh == h else {
            print("redraw check: not made (the screen changed size)")
            return
        }
        let n = Int(w) * Int(h)
        shots.append(p.withMemoryRebound(to: UInt32.self, capacity: n) { Array(UnsafeBufferPointer(start: $0, count: n)) })
    }
    if !machine_redraw_check_repainted() {
        print("redraw check: not made (the program asked for no events)")
        return
    }
    let n = Int(w) * Int(h)
    let (s0, s1, before, after) = (shots[0], shots[1], shots[2], shots[3])
    // Pixels that change on their own (animation, a blinking caret) over two
    // intervals left alone are not counted.
    var moving = [Bool](repeating: false, count: n)
    var nmoving = 0
    for i in 0..<n where s0[i] != s1[i] || s1[i] != before[i] {
        moving[i] = true
        nmoving += 1
    }
    var differ = 0
    var minX = Int(w), minY = Int(h), maxX = -1, maxY = -1
    var diff = after
    for i in 0..<n {
        if before[i] != after[i] && !moving[i] {
            differ += 1
            let x = i % Int(w), y = i / Int(w)
            minX = min(minX, x); maxX = max(maxX, x); minY = min(minY, y); maxY = max(maxY, y)
            diff[i] = 0xFF0000FF // red (RGBA bytes, little-endian)
        } else {
            // Dimmed: the unchanged screen for context.
            let b = withUnsafeBytes(of: after[i]) { Array($0) }
            diff[i] = UInt32(b[0] / 3 + 170) | UInt32(b[1] / 3 + 170) << 8 | UInt32(b[2] / 3 + 170) << 16 | 0xFF00_0000
        }
    }
    let note = nmoving > 0 ? " (\(nmoving) changing on their own, not counted)" : ""
    if differ == 0 {
        print("redraw check: identical\(note)")
        return
    }
    print("redraw check: \(differ) pixels differ\(note) in \(minX),\(minY)-\(maxX + 1),\(maxY + 1); before and after in \(out)")
    diff.withUnsafeBytes { _ = machine_write_png(out, $0.baseAddress!.assumingMemoryBound(to: UInt8.self), w, h) }
    let base = (out as NSString).deletingPathExtension
    before.withUnsafeBytes { _ = machine_write_png(base + "-before.png", $0.baseAddress!.assumingMemoryBound(to: UInt8.self), w, h) }
    after.withUnsafeBytes { _ = machine_write_png(base + "-after.png", $0.baseAddress!.assumingMemoryBound(to: UInt8.self), w, h) }
}

// MARK: - send

/// bluebox send: an Apple Event to a running classic application, as
/// another program on the Mac would send it, and its result.
func sendCommand(_ args: [String]) {
    var to: String?
    var script: String?
    var wait = true
    var words: [String] = []
    var i = 0
    while i < args.count {
        switch args[i] {
        case "--to":
            i += 1
            guard i < args.count else { usage() }
            to = args[i]
        case "--no-wait": wait = false
        case "--script":
            i += 1
            guard i < args.count else { usage() }
            script = args[i]
        default: words.append(args[i])
        }
        i += 1
    }
    if let script {
        #if canImport(AppKit)
        let target = sendTarget(to)
        let (output, err) = runScript(script, to: target)
        if err != 0 { fail("error \(err)" + (output.isEmpty ? "" : ": \(output)")) }
        if !output.isEmpty { print(output) }
        return
        #else
        fail("--script needs macOS's AppleScript")
        #endif
    }
    guard let what = words.first else { usage() }
    let operands = Array(words.dropFirst())
    let event: (String, String)
    switch what {
    case "odoc", "pdoc", "oapp", "quit": event = ("aevt", what)
    case "dosc": event = ("misc", "dosc")
    default:
        guard what.utf8.count == 8 else { usage() }
        event = (String(what.prefix(4)), String(what.suffix(4)))
    }
    let files = what == "odoc" || what == "pdoc" ? operands.map { URL(fileURLWithPath: $0).standardizedFileURL.path } : []
    let text = files.isEmpty && !operands.isEmpty ? operands.joined(separator: " ") : nil
    if (what == "odoc" || what == "pdoc") && files.isEmpty { usage() }

    let target = sendTarget(to)
    var result = [CChar](repeating: 0, count: 65536)
    var errn: Int32 = 0
    let err = withCStringArray(files) { paths in
        machine_ae_send_to(target.pid, target.signature, fourCCValue(event.0), fourCCValue(event.1), paths,
                           Int32(files.count), text, wait, &result, result.count, &errn)
    }
    let output = str(result)
    if err != 0 || errn != 0 {
        fail("error \(err != 0 ? Int32(err) : errn)" + (output.isEmpty ? "" : ": \(output)"))
    }
    if !output.isEmpty { print(output) }
}

/// The run `bluebox send` talks to: the only one, or the one --to names
/// (by process ID or signature).
func sendTarget(_ to: String?) -> machine_ae_process {
    var procs = [machine_ae_process](repeating: machine_ae_process(), count: 64)
    let running = procs.withUnsafeMutableBufferPointer { Array($0.prefix(Int(machine_ae_processes($0.baseAddress, 64)))) }
    let targets = running.filter { p in
        guard let to else { return true }
        if let pid = Int32(to) { return p.pid == pid }
        return to.utf8.count == 4 && p.signature == fourCCValue(to)
    }
    guard targets.count == 1, let target = targets.first else {
        if targets.isEmpty { fail(to.map { "no application \($0) is running" } ?? "no classic application is running") }
        fail("several are running; pick one with --to: "
             + targets.map { "\($0.pid) (\(fourCC($0.signature)))" }.joined(separator: ", "))
    }
    return target
}

/// Swift strings as a const char *const * array for the length of body.
func withCStringArray<R>(_ strings: [String], _ body: (UnsafePointer<UnsafePointer<CChar>?>?) -> R) -> R {
    let copies = strings.map { strdup($0) }
    defer { copies.forEach { free($0) } }
    return copies.map { UnsafePointer($0) }.withUnsafeBufferPointer { body($0.baseAddress) }
}

/// bluebox movie-speed <movie>...: how many times faster than the movie
/// plays our decoders decode it (1x or better is full frame rate).
func movieSpeedCommand(_ args: [String]) {
    guard !args.isEmpty else { usage() }
    var slow = false
    for path in args {
        var r = machine_movie_speed_result()
        var err = [CChar](repeating: 0, count: 256)
        let name = (path as NSString).lastPathComponent
        guard machine_movie_speed(path, &r, &err, err.count) else {
            print("\(name): \(str(err))")
            continue
        }
        let seconds = Double(r.length_ms) / 1000
        let speed = r.decode_ms > 0 ? seconds * 1000 / r.decode_ms : .infinity
        let fps = seconds > 0 ? Double(r.frames) / seconds : 0
        let what = [r.video ? "\(r.width)x\(r.height), \(r.frames) frames (\(String(format: "%.1f", fps)) a second)" : nil,
                    r.sound ? "sound" : nil].compactMap { $0 }.joined(separator: ", ")
        print("\(name): \(String(format: "%.1f", seconds)) s, \(what): decoded in \(String(format: "%.0f", r.decode_ms)) ms, "
              + "\(String(format: "%.1f", speed))x real time")
        if speed < 1 { slow = true }
    }
    exit(slow ? 1 : 0)
}

/// bluebox ppd [file...]: what each PostScript Printer Description says
/// (the generic one without a file).
func ppdCommand(_ args: [String]) {
    var bad = false
    var out = [CChar](repeating: 0, count: 1 << 16)
    for path in args.isEmpty ? [""] : args {
        if machine_ppd_describe(path, &out, out.count) {
            print(String(decoding: out.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self), terminator: "")
        } else {
            FileHandle.standardError.write("\(path): not a PPD\n".data(using: .utf8)!)
            bad = true
        }
    }
    exit(bad ? 1 : 0)
}

/// `bluebox airprint`: what the Chooser's AirPrint device sees, for
/// checking a printer by hand.
func airprintCommand(_ args: [String]) {
    guard let d = AirPrint.systemDiscovery(network: true) else {
        fail(linuxBuild ? "Bonjour is not available here: AirPrint printers are found through Avahi's Bonjour "
             + "compatibility library, libdns_sd.so.1 (Debian and Ubuntu: libavahi-compat-libdnssd1), not installed"
             : "Bonjour is not available here")
    }
    AirPrint.discovery = d
    if !d.isFake { AirPrint.configured = { configuredBonjourPrinters(lpstatV: lpstatDevices()) } }
    func find(_ name: String) -> NetworkPrinter {
        guard let p = AirPrint.printer(named: name) else { fail("no AirPrint printer \"\(name)\" was found") }
        return p
    }
    switch args.first {
    case nil:
        _ = d.printers()
        if !d.isFake { Thread.sleep(forTimeInterval: 4) } // a few seconds for Bonjour's answers
        let list = AirPrint.listed()
        if list.isEmpty {
            print("No AirPrint printers were found (those set up on this \(linuxBuild ? "computer, CUPS's queues," : "Mac") "
                  + "are the Chooser's Printer device's).")
        }
        for p in list {
            print("\(p.name)\n    \(p.uri)\n    \(p.make)\(p.location.isEmpty ? "" : ", " + p.location)"
                  + "\(p.color ? ", colour" : "")\(p.duplex ? ", two-sided" : "")")
        }
    case "info" where args.count == 2:
        let p = find(args[1])
        do {
            let c = try IPPClient(uri: p.uri).printerAttributes()
            print("\(p.name): \(c.makeAndModel)\nstate: \(c.state)\nformats: \(c.formats.joined(separator: ", "))")
            print("papers: \(c.media.joined(separator: ", "))\ndefault paper: \(c.mediaDefault)")
            print("sides: \(c.sides.joined(separator: ", "))\ncolour: \(c.color ? "yes" : "no")")
        } catch { fail("\(p.name): \(error)") }
    case "print" where args.count == 3:
        let p = find(args[1])
        guard let pdf = FileManager.default.contents(atPath: args[2]) else { fail("could not read \(args[2])") }
        let size = Raster.pageSize(pdf: pdf) ?? CGSize(width: 612, height: 792)
        do {
            let id = try AirPrint.print(pdf: pdf, to: p, title: (args[2] as NSString).lastPathComponent, copies: 1,
                                        options: "", paper: size)
            print("sent to \(p.name) (job \(id))")
        } catch { fail("\(p.name): \(error)") }
    default: usage()
    }
    exit(0)
}

// MARK: - Main

/// The command line (the `bluebox` executable's main: Sources/bluebox).
package func blueboxMain() -> Never {
    if currentExport == nil { migrateDataFolder() }
    // Launch Services once added a process serial number argument.
    exitOnSignals() // a signal ends the run through exit: its temporary files and sockets go
    #if os(Linux)
    let env = ProcessInfo.processInfo.environment
    startupActivation = (env["XDG_ACTIVATION_TOKEN"], env["DESKTOP_STARTUP_ID"])
    #endif
    let argv = Array(CommandLine.arguments.dropFirst()).filter { !$0.hasPrefix("-psn_") }
    // An exported application opened (bluebox export): the program it carries.
    runExported(argv)
    #if canImport(AppKit)
    // Blue Box.app opened from the Finder or the Dock: the shell.
    if argv.isEmpty && Bundle.main.bundleIdentifier == shellBundleIdentifier { shellCommand([]) }
    // A bundle carrying its own copy of Blue Box (bluebox install --background)
    // opened: the program it was made for, as it was made to run it.
    if argv.isEmpty, let (app, options) = bundledRun() { runCommand([app] + options) }
    #endif
    #if os(Linux)
    // bluebox-afterdark (a link to bluebox, which the packages put in
    // xscreensaver's folder of hacks): the xscreensaver hack.
    if (CommandLine.arguments.first.map { ($0 as NSString).lastPathComponent } ?? "") == "bluebox-afterdark" {
        screensaverCommand(["--xscreensaver"] + argv)
    }
    #endif
    guard let command = argv.first else { usage() }
    let rest = Array(argv.dropFirst())
    // bluebox COMMAND --help: the help (screensaver has its own), rather
    // than --help taken for a file or a program's name.
    if ["--help", "-h"].contains(rest.first ?? ""), command != "screensaver" {
        print(usageText())
        exit(0)
    }
    switch command {
    case "run": runCommand(rest)
    case "pretranslate":
        // bluebox pretranslate APP [run options]: APP's code translated into
        // the JIT's cache ahead of its first run (as run would translate it).
        guard !rest.isEmpty else { usage() }
        runCommand(rest + ["--pretranslate"])
    case "resume": resumeCommand(rest)
    case "snapshots": snapshotsCommand(rest)
    case "hibernate-diff": hibernateDiffCommand(rest)
    case "fingerprint": fingerprintCommand(rest)
    case "screensaver": screensaverCommand(rest)
    case "import": importCommand(rest)
    case "send": sendCommand(rest)
    case "quit-all":
        // bluebox quit-all: every run (with this home folder) asked to quit,
        // as the Finder's Quit All, Restart and Shut Down ask, the Finder last.
        guard rest.isEmpty else { usage() }
        let gone = machine_quit_other_runs(120_000)
        if !gone { eprint("bluebox: a program is still running (its user cancelled)\n") }
        exit(gone ? 0 : 1)
    case "apps": appsCommand(rest)
    #if canImport(AppKit)
    case "shell": shellCommand(rest)
    case "browser":
        // bluebox browser [folder]: the shell's application with a Blue Box
        // Browser window on the folder (the library by default).
        guard rest.count <= 1, !(rest.first?.hasPrefix("-") ?? false) else { usage() }
        shellCommand([], browser: rest.first.map { URL(fileURLWithPath: $0).standardizedFileURL.path } ?? defaultLibrary())
    case "web":
        // bluebox web [address]: a Get Software window (WebWindow.swift).
        shellCommand([], web: webCommandAddress(rest))
    #elseif os(Linux)
    case "shell": shellCommand(rest) // the GTK shell (ShellGTK.swift)
    case "browser": browserCommand(rest) // the GTK browser (BrowserGTK.swift)
    case "web": webCommand(webCommandAddress(rest)) // Get Software in GTK (WebGTK.swift)
    #endif
    case "set": setCommand(rest)
    case "compat-matrix": compatMatrixCommand(rest)
    case "report": reportCommand(rest)
    case "chooser": chooserCommand(rest)
    case "appletalk": appletalkCommand(rest)
    case "airprint": airprintCommand(rest)
    case "ppd": ppdCommand(rest)
    case "rsrc": rsrcCommand(rest)
    case "inspect": inspectCommand(rest)
    case "exports": exportsCommand(rest)
    case "themes": themesCommand(rest)
    case "fonts": fontsCommand(rest)
    case "extensions": extensionsCommand(rest)
    case "startup": startupCommand(rest)
    case "locations": locationsCommand(rest)
    case "movie-speed": movieSpeedCommand(rest)
    case "completions": completionsCommand(rest)
    case "complete-words": completeWordsCommand(rest) /* the completion scripts': not for people */
    case "bpf-helper": /* run as root by bridged AppleTalk: not for people */
        guard rest.count == 2 else { usage() }
        exit(machine_bpf_helper(rest[0], rest[1]))
    #if canImport(AppKit)
    case "install": installCommand(rest)
    case "sdef": sdefCommand(rest)
    case "export": exportCommand(rest)
    case "make-iconset": makeIconsetCommand(rest)
    case "install-tools": installToolsCommand(rest)
    #else
    case "install": installCommand(rest) // a desktop launcher (DesktopInstall.swift)
    case "sdef", "export", "install-tools", "make-iconset":
        fail("\(command) is macOS only (\(macOnlyCommands[command]!)); bluebox help says what this system has")
    #endif
    default: usage()
    }
    exit(0)
}

#if canImport(AppKit)
/// bluebox install's question to a program whose 'scsz' says its terms
/// come from it running: Get AETE ('ascr'/'gdte', in English), its reply
/// written to `path` (flattened) and the run ended.  A program with no
/// handler for it ends with its run, and the file is not written.
func askForTerminology(into path: String) {
    let event = NSAppleEventDescriptor.appleEvent(withEventClass: fourCCValue("ascr"), eventID: fourCCValue("gdte"),
                                                  targetDescriptor: nil, returnID: -1, transactionID: 0)
    event.setParam(NSAppleEventDescriptor(int32: 0), forKeyword: fourCCValue("----"))
    let flat = ClassicAppleEvents.flatten(event: event, wantsReply: true)
    let ctx = UnsafeMutableRawPointer(strdup(path))
    flat.withUnsafeBufferPointer {
        machine_send_flat_apple_event($0.baseAddress, UInt32($0.count), { ctx, data, len, err in
            let path = String(cString: ctx!.assumingMemoryBound(to: CChar.self))
            if let data, err == 0 {
                try? Data(bytes: data, count: Int(len)).write(to: URL(fileURLWithPath: path))
                exit(0)
            }
            eprint("bluebox: the program gave no terminology (error \(err))\n")
            exit(1)
        }, ctx)
    }
}
#endif
