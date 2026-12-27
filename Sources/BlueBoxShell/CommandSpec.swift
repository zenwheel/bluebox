// bluebox's commands, their options and what their arguments are, in one
// table per system: what `bluebox completions` makes the shells' tab
// completion from (Completions.swift), and what usageText's help must
// agree with (ShellTests' CommandSpecs checks that each names the same
// commands and options).

/// What an argument is, for completing it.
enum ArgKind: Equatable {
    case none                  // a flag: no argument
    case file                  // a host file
    case folder                // a host folder
    case program               // a classic program: a file, or one in the library by name
    case theme                 // a theme file, or one in the library by name
    case snapshot              // a hibernated snapshot (.bbhib)
    case words([String])       // one of these
    case text                  // anything (a name, a number, a script)
}

/// An option: its name and its argument's kind.
struct OptionSpec: Equatable {
    let name: String
    let arg: ArgKind
    init(_ name: String, _ arg: ArgKind = .none) {
        self.name = name
        self.arg = arg
    }
}

/// A command: its options, the words it takes first (snapshots' list,
/// delete ...), and what its operands are.
struct CommandSpec {
    let name: String
    let options: [OptionSpec]
    let words: [String]
    let operands: ArgKind
    init(_ name: String, options: [OptionSpec] = [], words: [String] = [], operands: ArgKind = .none) {
        self.name = name
        self.options = options
        self.words = words
        self.operands = operands
    }
}

/// The commands of this system's bluebox (linux: Linux's), as blueboxMain
/// dispatches them, less those not for people (bpf-helper, make-iconset,
/// complete-words).
func commandSpecs(linux: Bool = linuxBuild) -> [CommandSpec] {
    let run = runOptionSpecs(linux: linux)
    let library = OptionSpec("--library", .folder)
    var specs: [CommandSpec] = [
        CommandSpec("run", options: run, operands: .program),
        CommandSpec("pretranslate", options: run, operands: .program),
        CommandSpec("resume", options: run, operands: .snapshot),
        CommandSpec("screensaver", options: [
            OptionSpec("--window"), OptionSpec("--fullscreen"), OptionSpec("--headless"), OptionSpec("--seconds", .text),
            OptionSpec("--every", .text), OptionSpec("--random"), OptionSpec("--png-every", .text), OptionSpec("--sound"),
            OptionSpec("--control", .text), OptionSpec("--button", .text), OptionSpec("--backdrop", .file),
            OptionSpec("--frames-per-tick", .text), OptionSpec("--tick-budget", .text), OptionSpec("--settings", .folder),
            OptionSpec("--no-settings"), OptionSpec("--monitor", .text),
            OptionSpec("--depth", .words(["1", "2", "4", "8", "16", "32"])), OptionSpec("--screen", .text),
            OptionSpec("--log", .text),
        ] + (linux ? [
            // The desktop's screen saver (ScreenSaverDaemon.swift).
            OptionSpec("--all-displays"), OptionSpec("--daemon"), OptionSpec("--delay", .text),
            OptionSpec("--idle-source", .words(["auto", "gnome", "wayland", "x11", "freedesktop"])), OptionSpec("--verbose"),
            OptionSpec("--install-autostart"), OptionSpec("--remove-autostart"), OptionSpec("--stop-daemon"),
            OptionSpec("--status"), OptionSpec("--xscreensaver"), OptionSpec("--root"), OptionSpec("--window-id", .text),
            OptionSpec("--install-xscreensaver"), OptionSpec("--write"),
        ] : []), operands: .file),
        CommandSpec("snapshots", options: [OptionSpec("--permanently")], words: ["list", "delete", "thumbnail"],
                    operands: .snapshot),
        CommandSpec("hibernate-diff", operands: .snapshot),
        CommandSpec("fingerprint", options: [OptionSpec("--manifest"), OptionSpec("--baseline"), OptionSpec("--check", .file)],
                    operands: .snapshot),
        CommandSpec("chooser", options: run),
        CommandSpec("ppd", operands: .file),
        CommandSpec("appletalk", options: [
            OptionSpec("--appletalk", .words(appleTalkChoices(linux: linux))), OptionSpec("--ltoudp", .text),
            OptionSpec("--appletalk-zone", .text), OptionSpec("--for", .text),
        ], words: ["info", "zones", "lookup", "register"]),
        CommandSpec("send", options: [OptionSpec("--to", .text), OptionSpec("--no-wait")]
                        + (linux ? [] : [OptionSpec("--script", .text)]),
                    words: ["odoc", "pdoc", "oapp", "quit", "dosc"], operands: .file),
        CommandSpec("quit-all"),
        CommandSpec("import", options: [library, OptionSpec("--force"), OptionSpec("--password", .text),
                                        OptionSpec("--brute-force"), OptionSpec("--brute-force-tries", .text)],
                    operands: .file),
        linux
            ? CommandSpec("install", options: [
                OptionSpec("--app", .text), OptionSpec("--to", .folder), OptionSpec("--name", .text), OptionSpec("--force"),
                OptionSpec("--remove"), OptionSpec("--shell"),
            ], operands: .program)
            : CommandSpec("install", options: [
                OptionSpec("--app", .text), OptionSpec("--to", .folder), OptionSpec("--name", .text), OptionSpec("--force"),
                OptionSpec("--background"), OptionSpec("--launch-for-terms"), OptionSpec("--pretranslate"),
                OptionSpec("--standalone"), OptionSpec("--bundle-id", .text), OptionSpec("--as-image"),
                OptionSpec("--sign", .text), OptionSpec("--notarize", .text), OptionSpec("--native", .file),
                OptionSpec("--resources", .file), OptionSpec("--signature", .text), OptionSpec("--no-register"),
            ], operands: .program),
        CommandSpec("set", options: [library, OptionSpec("--list"), OptionSpec("--default")], operands: .program),
        CommandSpec("compat-matrix", options: [OptionSpec("--markdown")], operands: .program),
        CommandSpec("report", options: [OptionSpec("--why", .text), OptionSpec("--what", .text), OptionSpec("--submit")],
                    operands: .program),
        CommandSpec("apps", options: [library]),
        CommandSpec("themes", options: [library, OptionSpec("--dump", .theme), OptionSpec("--coords"),
                                        OptionSpec("--render", .theme)], operands: .file),
        CommandSpec("rsrc", operands: .file),
        CommandSpec("movie-speed", operands: .file),
        CommandSpec("exports", options: [OptionSpec("--missing")], operands: .file),
        CommandSpec("inspect", options: [OptionSpec("--export", .folder), OptionSpec("--type", .text), OptionSpec("--id", .text)],
                    operands: .program),
        CommandSpec("fonts", words: ["import"], operands: .file),
        CommandSpec("extensions", words: ["check"], operands: .file),
        CommandSpec("startup", words: ["run", "on", "off"]),
        CommandSpec("locations", options: [OptionSpec("--force")], words: ["library", "disk"], operands: .folder),
        CommandSpec("completions", words: ["bash", "zsh", "fish"]),
        CommandSpec("shell"),
        CommandSpec("browser", operands: .folder),
        CommandSpec("web", operands: .text),
        CommandSpec("airprint", words: ["info", "print"], operands: .file),
    ]
    if !linux {
        specs += [
            CommandSpec("sdef", options: [OptionSpec("--app", .text), OptionSpec("--launch")], operands: .program),
            CommandSpec("export", options: [
                OptionSpec("--app", .text), OptionSpec("--to", .folder), OptionSpec("--name", .text),
                OptionSpec("--bundle-id", .text), OptionSpec("--background"), OptionSpec("--as-image"),
                OptionSpec("--sign", .text), OptionSpec("--notarize", .text), OptionSpec("--force"),
            ], operands: .program),
            CommandSpec("install-tools", options: [OptionSpec("--remove"), OptionSpec("--to", .folder)]),
        ]
    }
    return specs
}

func appleTalkChoices(linux: Bool) -> [String] {
    linux ? ["local", "lan", "lan:", "router:", "off"] : ["local", "lan", "lan:", "bridge:", "router:", "off"]
}

/// `bluebox run`'s options (pretranslate, resume and chooser take them too).
func runOptionSpecs(linux: Bool = linuxBuild) -> [OptionSpec] {
    let depths = ["1", "2", "4", "8", "16", "32"]
    var o: [OptionSpec] = [
        OptionSpec("--app", .text), OptionSpec("--headless"), OptionSpec("--walk-menus"), OptionSpec("--walk-avoid", .text),
        OptionSpec("--realtime"), OptionSpec("--resume", .snapshot), OptionSpec("--rootless"), OptionSpec("--census"),
        OptionSpec("--max", .text), OptionSpec("--log", .text),
        OptionSpec("--debugger", .words(["log", "halt", "quiet", "stop"])), OptionSpec("--gdb", .text),
        OptionSpec("--debugger-script", .file), OptionSpec("--debug", .text), OptionSpec("--gestalt", .text),
        OptionSpec("--lowmem", .text), OptionSpec("--fonts", .file), OptionSpec("--screen", .text),
        OptionSpec("--ppc"), OptionSpec("--68k"), OptionSpec("--power-mac"), OptionSpec("--no-power-mac"),
        OptionSpec("--jit"), OptionSpec("--no-jit"), OptionSpec("--jit-cache", .folder), OptionSpec("--no-jit-cache"),
        OptionSpec("--depth", .words(depths)),
        OptionSpec("--machine", .words(["plus", "se", "classic", "macii", "quadra"])),
        OptionSpec("--floppy", .file), OptionSpec("--screensaver", .file), OptionSpec("--every", .text),
        OptionSpec("--idle", .text), OptionSpec("--init", .file), OptionSpec("--shared-heap"),
        OptionSpec("--cpu", .words(["68000", "68020", "68030", "68040"])), OptionSpec("--powerpc", .words(["g3", "g4"])),
        OptionSpec("--grace-area", .text), OptionSpec("--rave-engine", .words(["standard", "ati"])),
        OptionSpec("--fpu", .words(["none", "68881", "68882", "68040"])), OptionSpec("--timing", .words(["fast", "accurate"])),
        OptionSpec("--addressing", .words(["24", "32"])),
        OptionSpec("--appletalk", .words(appleTalkChoices(linux: linux))), OptionSpec("--appletalk-zone", .text),
        OptionSpec("--ltoudp", .text), OptionSpec("--modem-port", .text), OptionSpec("--printer-port", .text),
        OptionSpec("--scale", .words(["1", "1.5", "2", "3"])), OptionSpec("--screenshot", .file),
        OptionSpec("--redraw-check", .file), OptionSpec("--print-to", .file),
        OptionSpec("--speech", .words(linux ? ["system", "speechd", "record:"] : ["system", "avspeech", "record:"])),
        OptionSpec("--sound", .words(["record:", "wav:", "offline", "host"])), OptionSpec("--appleshare", .text),
        OptionSpec("--file-answer", .file),
        OptionSpec("--appearance", .words(["native", "bw", "platinum"])),
        OptionSpec("--password", .text), OptionSpec("--brute-force"), OptionSpec("--brute-force-tries", .text),
        OptionSpec("--keys", .text), OptionSpec("--date", .text), OptionSpec("--hibernate-at", .text),
        OptionSpec("--hibernate-to", .file), OptionSpec("--then", .text), OptionSpec("--snapshot-end", .file),
        OptionSpec("--savepoint-check"),
    ]
    if !linux {
        o += [OptionSpec("--new"), OptionSpec("--fresh"), OptionSpec("--background"), OptionSpec("--screen-window"),
              OptionSpec("--camera")]
    }
    return o
}

/// `bluebox set`'s settings and the values each takes (empty: any text),
/// this system's.
func settingSpecs(linux: Bool = linuxBuild) -> [(name: String, values: [String])] {
    let onOff = ["on", "off", "default"]
    var s: [(String, [String])] = [
        ("depth", ["1", "2", "4", "8", "16", "32", "default"]),
        ("cpu", ["68000", "68020", "68030", "68040", "ppc", "default"]), ("powerpc", ["g3", "g4", "default"]),
        ("rave-engine", ["ati", "standard", "default"]), ("system", ["default"]), ("carbonlib", ["default"]),
        ("quicktime", ["default"]), ("grace-area", ["default"]), ("extensions", ["none", "default"]),
        ("shared-heap", onOff), ("translate-documents", onOff), ("power-mac", onOff), ("native-dialogs", onOff),
        ("stdfile", ["classic", "native", "auto", "default"]), ("folders", ["none", "default"]),
        ("fpu", ["none", "68881", "68882", "68040", "default"]), ("addressing", ["24", "32", "default"]),
        ("timing", ["fast", "accurate", "default"]),
        ("scale", ["1", "1.5", "2", "3", "default"]),
        ("appearance", ["native", "bw", "platinum", "default"]),
        ("highlight", ["host", "default"]),
        ("keep-snapshots", ["default"]), ("keep-save-points", ["default"]),
        ("appletalk", appleTalkChoices(linux: linux) + ["default"]), ("appletalk-zone", ["default"]),
        ("modem-port", ["default"]), ("printer-port", ["default"]), ("print-folder", ["panel", "default"]),
        ("printer", ["panel", "pdf", "host:", "airprint:", "laserwriter:", "imagewriter:", "lq-imagewriter:", "stylewriter:", "driver:", "default"]),
        ("print-driver", ["own", "blue-box", "default"]), ("user-name", ["default"]), ("appleshare", ["none", "default"]),
        ("display", ["rootless", "whole", "screen", "default"]), ("screen", ["display", "default"]), ("jit", onOff),
        ("debugger", ["menu", "stop", "off", "default"]),
        ("speech-voices", ["default"]),
    ]
    if !linux {
        s += [("camera", onOff)]
    } else {
        s += [("placed-windows", ["screen", "rootless", "default"])]
    }
    s += InternetSettings.fields.map { f in
        (f.name, f.name.hasSuffix("proxy") || f.name == "socks" ? ["none", "default"] : ["default"])
    }
    s += [("passive-ftp", onOff)]
    return s
}
