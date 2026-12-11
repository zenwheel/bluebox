// The screen saver on Linux desktops: what is shared by the shell's Screen
// Saver page, the idle daemon (`bluebox screensaver --daemon`, started at
// login by an XDG autostart entry the user asks for) and the xscreensaver
// hack (`bluebox screensaver --xscreensaver`).  Their settings (how long
// idle, which modules take turns, how often, in what order, sound) are
// kept in one small file in Blue Box's data folder, "Screen Saver.json",
// which the shell writes and the daemon and the hack read.
//
// The daemon's decisions are made here, apart from the desktop (the
// sources themselves are idlewatch.c's), so they can be tried with made-up
// sources (ShellTests' IdleSaverDecisions):
//   - a source that tells (GNOME's Mutter, Wayland's ext-idle-notify-v1)
//     says when the session has been idle for the delay, and when input
//     comes again; one that is read (X11's MIT-SCREEN-SAVER,
//     org.freedesktop.ScreenSaver) is asked for the idle time, as often as
//     it needs to be;
//   - the saver starts once for each time the session goes idle: if it
//     ends on its own (the module stopped), it doesn't come back until
//     there has been input and the session is idle again; at input it
//     closes itself, or is stopped a moment later if its window didn't
//     have the input;
//   - not while the desktop's lock or blank is up, and it goes when they
//     come up (the desktop's own lock always wins: nothing here inhibits
//     it); not while a program has inhibited idleness (a video playing),
//     which is asked again every half minute while the session stays idle.

import Foundation

/// The screen saver's settings, as the shell's page keeps them.
struct ScreenSaverPreferences: Codable, Equatable, Sendable {
    /// Minutes idle before the daemon starts the saver.
    var delay: Int?
    /// The modules that take turns (paths); nil: every one in the library
    /// and on Macintosh HD.
    var modules: [String]?
    /// Minutes each module runs before the next takes its turn.
    var every: Int?
    /// Modules in turn at random rather than in order.
    var random: Bool?
    /// Let the modules play their sounds.
    var sound: Bool?

    static let delayChoices = [1, 2, 3, 5, 10, 15, 20, 30, 45, 60]
    static let everyChoices = [1, 2, 5, 10, 30]

    var delayMinutes: Int { max(1, delay ?? 10) }
    var everyMinutes: Int { max(1, every ?? 5) }

    static func file(dataFolder: String) -> String { dataFolder + "/Screen Saver.json" }

    static func read(dataFolder: String) -> ScreenSaverPreferences? {
        guard let data = FileManager.default.contents(atPath: file(dataFolder: dataFolder)) else { return nil }
        return try? JSONDecoder().decode(ScreenSaverPreferences.self, from: data)
    }

    func write(dataFolder: String) throws {
        try FileManager.default.createDirectory(atPath: dataFolder, withIntermediateDirectories: true)
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try enc.encode(self).write(to: URL(fileURLWithPath: Self.file(dataFolder: dataFolder)), options: .atomic)
    }

    /// The modules to run: those chosen that are still there, else every
    /// one available.
    func turnModules(available: [String], exists: (String) -> Bool) -> [String] {
        let chosen = (modules ?? []).filter(exists)
        return chosen.isEmpty ? available : chosen
    }

    /// `bluebox screensaver`'s arguments for these modules, over the whole
    /// of every display (none: nil).
    func saverArguments(_ modules: [String], display: [String] = ["--fullscreen", "--all-displays"]) -> [String]? {
        guard !modules.isEmpty else { return nil }
        var args = ["screensaver"] + modules + display
        if sound == true { args.append("--sound") }
        if modules.count > 1 {
            args += ["--every", String(everyMinutes * 60)]
            if random == true { args.append("--random") }
        }
        return args
    }
}

/// The daemon's decisions: what to do as the session's idleness, the
/// desktop's lock and the saver's process change.
struct IdleSaverDecider {
    enum Event: Equatable {
        case idled               // a source that tells: idle for the delay
        case resumed             // a source that tells: input after it
        case idleTime(Int)       // a source that is read: milliseconds idle now
        case locked(Bool)        // the desktop's lock or blank came up, or went
        case saverEnded          // the saver's process exited
        case check               // the time asked for came
        case graceOver           // the time after input given the saver to close itself
    }
    enum Action: Equatable {
        case arm(Int)            // tell me when idle this many milliseconds
        case startSaver
        case stopSaver
        case checkAfter(Int)     // .check (a read source: read it) in this many milliseconds
        case graceAfter(Int)     // .graceOver in this many milliseconds
    }
    enum State: Equatable {
        case waiting             // not idle long enough yet
        case saving              // the saver is up
        case held                // idle long enough, but locked or inhibited: asked again
        case spent               // idle long enough, the saver came and went: wait for input
    }

    /// How often a held saver asks again whether it may start, and how
    /// often a read source is read while the session is idle.
    static let holdRecheck = 30_000
    static let idlePoll = 1_000
    /// After input, how long the saver has to close itself before it is
    /// stopped (its window may not have had the input: on Wayland a window
    /// no one activated may not get the keyboard).
    static let grace = 1_500

    private(set) var delay: Int
    let tells: Bool
    private(set) var state = State.waiting
    private(set) var locked = false
    private(set) var saverRunning = false
    private var lastIdle: Int?
    private var heldSince = 0
    /// Whether a program has inhibited idleness now.
    var inhibited: () -> Bool = { false }

    init(delay: Int, tells: Bool, locked: Bool = false) {
        self.delay = max(1_000, delay)
        self.tells = tells
        self.locked = locked
    }

    /// The first actions: arm a source that tells, read one that is read.
    func start() -> [Action] { tells ? [.arm(delay)] : [.checkAfter(0)] }

    /// The delay changed (the shell's page): armed again, or read now.
    mutating func setDelay(_ ms: Int) -> [Action] {
        let ms = max(1_000, ms)
        guard ms != delay else { return [] }
        delay = ms
        return start()
    }

    mutating func handle(_ event: Event, now: Int) -> [Action] {
        switch event {
        case .idled:
            return state == .waiting ? begin(now: now) : []
        case .resumed:
            state = .waiting
            lastIdle = nil
            return saverRunning ? [.graceAfter(Self.grace)] : []
        case .graceOver:
            return saverRunning && state == .waiting ? [.stopSaver] : []
        case .idleTime(let t):
            // Input since the last look (the idle time went back), or not
            // idle long enough yet: waiting again (a saver that is up
            // closes itself on that input).
            var actions: [Action] = []
            if t < delay || (lastIdle.map { t < $0 } ?? false) {
                if state == .saving && saverRunning { actions.append(.graceAfter(Self.grace)) }
                state = .waiting
            }
            lastIdle = t
            if t >= delay && (state == .waiting || (state == .held && now - heldSince >= Self.holdRecheck)) {
                actions += begin(now: now)
            }
            let next = state == .waiting ? max(500, min(delay - t, 60_000)) : Self.idlePoll
            return actions + [.checkAfter(next)]
        case .locked(let on):
            // (Said once a path by KDE, /ScreenSaver and /org/freedesktop/ScreenSaver.)
            guard on != locked else { return [] }
            locked = on
            guard on else { return [] }
            var actions: [Action] = []
            if saverRunning { actions.append(.stopSaver) }
            if state == .saving || state == .held { state = .spent }
            return actions
        case .saverEnded:
            saverRunning = false
            if state == .saving { state = .spent }
            return []
        case .check:
            // (A read source reads instead: idleTime.)
            guard tells, state == .held else { return [] }
            return begin(now: now)
        }
    }

    /// Idle long enough: the saver, unless the lock is up or idleness is
    /// inhibited (then asked again later).
    private mutating func begin(now: Int) -> [Action] {
        if locked || inhibited() {
            state = .held
            heldSince = now
            return tells ? [.checkAfter(Self.holdRecheck)] : []
        }
        state = .saving
        if saverRunning { return [] }
        saverRunning = true
        return [.startSaver]
    }
}

/// org.freedesktop.ScreenSaver's GetSessionIdleTime is seconds by its
/// draft and milliseconds from KDE's: which, told from how fast it grows
/// against the clock (until known, taken as milliseconds).
struct IdleUnits {
    private(set) var factor: Int?   // milliseconds per unit, once known
    private var first: (value: Int, at: Int)?

    /// A reading (taken at now, in ms) as milliseconds.
    mutating func milliseconds(_ value: Int, now: Int) -> Int {
        if let factor { return value * factor }
        if let f = first, value > f.value, now - f.at >= 2_000 {
            let grew = Double(value - f.value), elapsed = Double(now - f.at)
            factor = grew * 50 < elapsed ? 1_000 : 1
            return value * factor!
        }
        if first == nil || value <= first!.value { first = (value, now) }
        return value
    }
}

// MARK: - The autostart entry and xscreensaver's

/// The daemon's XDG autostart entry, its file's name.
let saverAutostartID = "local.bluebox.ScreenSaver"

/// The XDG config folder: $XDG_CONFIG_HOME when it is a full path, else
/// $HOME/.config.
func xdgConfigHome(_ env: [String: String] = ProcessInfo.processInfo.environment) -> String {
    if let d = env["XDG_CONFIG_HOME"], d.hasPrefix("/") { return d }
    let home = env["HOME"].flatMap { $0.isEmpty ? nil : $0 } ?? FileManager.default.homeDirectoryForCurrentUser.path
    return home + "/.config"
}

func saverAutostartPath(configHome: String = xdgConfigHome()) -> String {
    configHome + "/autostart/\(saverAutostartID).desktop"
}

/// The autostart entry: the daemon started with the session.
func saverAutostartEntry(blueBox: String) -> String {
    """
    [Desktop Entry]
    Type=Application
    Name=Blue Box Screen Saver
    Comment=After Dark's modules when the session is idle
    Exec=\(desktopExec([blueBox, "screensaver", "--daemon"]))
    Icon=\(shellAppID)
    Terminal=false
    NoDisplay=true
    X-GNOME-Autostart-enabled=true
    X-KDE-autostart-phase=2
    X-BlueBox-ScreenSaver=1

    """
}

/// The line xscreensaver's ~/.xscreensaver lists the hack with (in its
/// programs resource), running command.
func xscreensaverProgramLine(command: String) -> String {
    "  \"Blue Box After Dark\"  \(command) --root \\n\\"
}

/// ~/.xscreensaver's text with the hack in its programs list (first, so
/// it is easy to find in xscreensaver-settings), or nil when it has no
/// programs list or the hack is there already.
func xscreensaverAddingHack(_ text: String, command: String) -> String? {
    guard !text.contains("\"Blue Box After Dark\"") else { return nil }
    var lines = text.components(separatedBy: "\n")
    guard let i = lines.firstIndex(where: { $0.hasPrefix("programs:") }) else { return nil }
    let line = xscreensaverProgramLine(command: command)
    if lines[i].hasSuffix("\\") {
        lines.insert(line, at: i + 1)
    } else {
        // An empty list: the hack the only one, the list's last line.
        lines[i] = "programs:\t\\"
        lines.insert(String(line.dropLast()), at: i + 1)
    }
    return lines.joined(separator: "\n")
}

/// The hack's description for xscreensaver-settings
/// (/usr/share/xscreensaver/config/bluebox-afterdark.xml, which the
/// packages install with /usr/libexec/xscreensaver/bluebox-afterdark).
let xscreensaverConfigXML = """
<?xml version="1.0" encoding="ISO-8859-1"?>

<screensaver name="bluebox-afterdark" _label="Blue Box After Dark">

  <command arg="--root"/>

  <_description>
After Dark's graphics modules (Flying Toasters and the rest), run by Blue
Box as After Dark ran them on a classic Mac.  The modules, how often they
take turns, in what order and their sound are chosen on the Screen Saver
page of Blue Box's window (bluebox shell); each module's own settings are
kept as After Dark kept them.

Blue Box runs classic Mac programs; the modules are the user's own,
imported into its library.
  </_description>
</screensaver>

"""
