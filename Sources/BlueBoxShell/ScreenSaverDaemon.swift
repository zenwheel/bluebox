// The screen saver on Linux desktops (IdleSaver.swift has what is shared):
//
//   bluebox screensaver --daemon      waits for the session to be idle
//       (idlewatch.c's sources) and runs the Screen Saver page's modules
//       full screen on every display, a `bluebox screensaver` process of
//       its own, until input wakes them;
//   --install-autostart / --remove-autostart   the daemon started with
//       the session, or not (an XDG autostart entry, written only when
//       asked: here or by the shell's switch);
//   --stop-daemon, --status;
//   --xscreensaver                    the module drawn into xscreensaver's
//       window (x11hack.c), and --install-xscreensaver, the line for
//       ~/.xscreensaver.
//
// GNOME and KDE Plasma have no screen saver plugins of their own (only
// blanking and the lock), so the daemon is how the modules come up there;
// on X11 with xscreensaver, the hack is.

#if os(Linux)
import Foundation
import BlueBoxHost
import HostGTK
import Toolbox

/// The xscreensaver hack's run: each window pixel this many Mac pixels
/// apart (0: not a hack's run).
nonisolated(unsafe) var x11HackShrink = 0

/// The module's screen in xscreensaver's window until it is ended.
func runX11Hack() -> Never {
    machine_attach_host(true) // real time, as the macOS saver's: a module's animation at its own pace
    let status = x11hack_run(Int32(x11HackShrink))
    screensaverReport()
    exit(status)
}

let saverDesktopVerbs: Set<String> = ["--daemon", "--install-autostart", "--remove-autostart", "--stop-daemon", "--status",
                                      "--install-xscreensaver"]

/// Every module in the library and on Macintosh HD.
func allSaverModules() -> [String] {
    [defaultLibrary(), defaultDisk()].filter { FileManager.default.fileExists(atPath: $0) }.flatMap(resolveModules)
}

/// The daemon's lock file, its process ID in it: one daemon a session.
private func daemonLockPath() -> String { RunControl.directory() + "/screensaver-daemon.pid" }

/// The daemon running now (its process ID), if any.
func runningSaverDaemon() -> Int32? {
    let fd = open(daemonLockPath(), O_RDONLY)
    guard fd >= 0 else { return nil }
    defer { close(fd) }
    // Held: a daemon has it.
    guard flock(fd, LOCK_SH | LOCK_NB) != 0 else {
        flock(fd, LOCK_UN)
        return nil
    }
    let text = (try? String(contentsOfFile: daemonLockPath(), encoding: .utf8)) ?? ""
    return Int32(text.trimmingCharacters(in: .whitespacesAndNewlines))
}

/// Stop the daemon running now; whether one was.
@discardableResult
func stopSaverDaemon() -> Bool {
    guard let pid = runningSaverDaemon(), pid > 0 else { return false }
    kill(pid, SIGTERM)
    for _ in 0..<40 where runningSaverDaemon() != nil { usleep(50_000) }
    return true
}

/// Whether the autostart entry is ours (or none is there).
private func autostartIsOurs(_ path: String) -> Bool {
    guard let text = try? String(contentsOfFile: path, encoding: .utf8) else { return true }
    return text.contains("X-BlueBox-ScreenSaver=1")
}

/// The autostart entry written (the daemon with the session).
func installSaverAutostart(force: Bool = false) throws -> String {
    let path = saverAutostartPath()
    guard force || autostartIsOurs(path) else {
        throw DesktopInstallError.notOurs(path)
    }
    let me = Bundle.main.executableURL?.resolvingSymlinksInPath().path ?? CommandLine.arguments[0]
    try FileManager.default.createDirectory(atPath: (path as NSString).deletingLastPathComponent,
                                            withIntermediateDirectories: true)
    do {
        try saverAutostartEntry(blueBox: me).write(toFile: path, atomically: true, encoding: .utf8)
    } catch {
        throw DesktopInstallError.io(path, error)
    }
    return path
}

/// The autostart entry removed; whether it was there.
@discardableResult
func removeSaverAutostart() -> Bool {
    let path = saverAutostartPath()
    guard FileManager.default.fileExists(atPath: path), autostartIsOurs(path) else { return false }
    return (try? FileManager.default.removeItem(atPath: path)) != nil
}

func saverAutostartInstalled() -> Bool {
    let path = saverAutostartPath()
    return FileManager.default.fileExists(atPath: path) && autostartIsOurs(path)
}

/// What xscreensaver runs: the packages' link (named for the description
/// xscreensaver-settings finds, bluebox-afterdark.xml), else this bluebox.
func xscreensaverCommandLine() -> String {
    for dir in ["/usr/libexec/xscreensaver", "/usr/lib/xscreensaver"]
    where FileManager.default.isExecutableFile(atPath: dir + "/bluebox-afterdark") {
        return dir + "/bluebox-afterdark"
    }
    let me = Bundle.main.executableURL?.resolvingSymlinksInPath().path ?? "bluebox"
    return desktopExec([me]) + " screensaver --xscreensaver"
}

func saverDesktopCommand(_ verb: String, _ args: [String]) -> Never {
    switch verb {
    case "--install-autostart":
        do {
            let path = try installSaverAutostart(force: args.contains("--force"))
            print(path)
            print("  the daemon starts at the next login; to start it now: bluebox screensaver --daemon &")
        } catch {
            fail("\(error)")
        }
    case "--remove-autostart":
        let removed = removeSaverAutostart()
        let stopped = stopSaverDaemon()
        if !removed && !stopped { fail("no screen saver autostart entry at \(saverAutostartPath())") }
        if removed { print("removed \(saverAutostartPath())") }
        if stopped { print("stopped the running daemon") }
    case "--stop-daemon":
        guard stopSaverDaemon() else { fail("no screen saver daemon is running") }
        print("stopped")
    case "--status":
        saverStatus()
    case "--install-xscreensaver":
        let command = xscreensaverCommandLine()
        guard args.contains("--write") else {
            print("Add this line to the programs: list in ~/.xscreensaver (xscreensaver-settings writes the file;")
            print("the line goes after \"programs:\"), then choose Blue Box After Dark in xscreensaver-settings:\n")
            print(xscreensaverProgramLine(command: command))
            exit(0)
        }
        let env = ProcessInfo.processInfo.environment
        let home = env["HOME"].flatMap { $0.isEmpty ? nil : $0 } ?? FileManager.default.homeDirectoryForCurrentUser.path
        let file = home + "/.xscreensaver"
        guard let text = try? String(contentsOfFile: file, encoding: .utf8) else {
            fail("no \(file): run xscreensaver-settings once (it writes the file), then this again")
        }
        guard let changed = xscreensaverAddingHack(text, command: command) else {
            if text.contains("\"Blue Box After Dark\"") { print("\(file) lists Blue Box After Dark already"); exit(0) }
            fail("\(file) has no programs: list")
        }
        do {
            try changed.write(toFile: file, atomically: true, encoding: .utf8)
        } catch {
            fail("cannot write \(file): \(error)")
        }
        print("added Blue Box After Dark to \(file)'s programs; xscreensaver reads it again by itself")
    default:
        saverDaemon(args)
    }
    exit(0)
}

/// --status: the session's sources, the daemon, the autostart entry, the settings.
private func saverStatus() {
    let bits = idlewatch_available()
    let names = (0..<4).filter { bits & (1 << $0) != 0 }.map { String(cString: idlewatch_name(Int32($0))) }
    print("idle sources here: \(names.isEmpty ? "none" : names.joined(separator: ", "))")
    print("daemon: " + (runningSaverDaemon().map { "running (process \($0))" } ?? "not running"))
    print("autostart: " + (saverAutostartInstalled() ? saverAutostartPath() : "not set up"))
    let prefs = ScreenSaverPreferences.read(dataFolder: dataFolder()) ?? ScreenSaverPreferences()
    let modules = prefs.modules.map { "\($0.count) chosen" } ?? "all"
    print("after \(prefs.delayMinutes) minutes idle; modules: \(modules), a module every \(prefs.everyMinutes) minutes"
          + (prefs.random == true ? " at random" : " in order") + (prefs.sound == true ? ", with sound" : ""))
    print("lock or blank up now: \(idlewatch_locked() ? "yes" : "no"); idleness inhibited: \(idlewatch_inhibited() ? "yes" : "no")")
}

// MARK: - The daemon

private final class SaverDaemon: @unchecked Sendable {
    nonisolated(unsafe) static var shared: SaverDaemon?

    var decider: IdleSaverDecider
    var units = IdleUnits()
    let tells: Bool
    let source: Int32
    let verbose: Bool
    let delayGiven: Double?
    var saverPid = 0
    var prefs: ScreenSaverPreferences
    var prefsDate: Date?
    let start = DispatchTime.now().uptimeNanoseconds
    /// The pending check's token (older ones are let go).
    var checkToken = 0

    static let prefsToken = -1
    static let graceToken = -2

    init(source: Int32, delayGiven: Double?, verbose: Bool) {
        self.source = source
        self.tells = idlewatch_tells()
        self.verbose = verbose
        self.delayGiven = delayGiven
        prefs = ScreenSaverPreferences.read(dataFolder: dataFolder()) ?? ScreenSaverPreferences()
        prefsDate = Self.prefsModified()
        let delay = Int((((delayGiven ?? Double(prefs.delayMinutes))) * 60_000).rounded())
        decider = IdleSaverDecider(delay: delay, tells: tells, locked: idlewatch_locked())
        decider.inhibited = { idlewatch_inhibited() }
    }

    var delayMS: Int { Int(((delayGiven ?? Double(prefs.delayMinutes)) * 60_000).rounded()) }

    static func prefsModified() -> Date? {
        (try? FileManager.default.attributesOfItem(atPath: ScreenSaverPreferences.file(dataFolder: dataFolder())))?[.modificationDate]
            as? Date
    }

    func now() -> Int { Int((DispatchTime.now().uptimeNanoseconds - start) / 1_000_000) }

    func log(_ s: String) {
        guard verbose else { return }
        print(String(format: "[%7.1f] ", Double(now()) / 1000) + s)
        fflush(bb_stdout())
    }

    func perform(_ actions: [IdleSaverDecider.Action]) {
        for a in actions {
            switch a {
            case .arm(let ms):
                log("armed: idle \(ms) ms")
                if !idlewatch_arm(UInt32(clamping: ms)) { eprint("bluebox: the idle source would not take the delay\n") }
            case .checkAfter(var ms):
                // Until org.freedesktop.ScreenSaver's unit is known, often.
                if Int(source) == Int(IDLEWATCH_FREEDESKTOP) && units.factor == nil { ms = min(ms, 2_000) }
                checkToken += 1
                idlewatch_after(Int32(clamping: ms), checkToken)
            case .startSaver:
                startSaver()
            case .graceAfter(let ms):
                idlewatch_after(Int32(clamping: ms), Self.graceToken)
            case .stopSaver:
                if saverPid > 0 {
                    log("stopping the saver (process \(saverPid))")
                    idlewatch_stop(saverPid)
                }
            }
        }
    }

    func startSaver() {
        let modules = prefs.turnModules(available: allSaverModules(), exists: { FileManager.default.fileExists(atPath: $0) })
        guard let args = prefs.saverArguments(modules),
              let me = Bundle.main.executablePath else {
            log("idle, but no After Dark modules in the library or on Macintosh HD")
            perform(decider.handle(.saverEnded, now: now()))
            return
        }
        var argv: [UnsafeMutablePointer<CChar>?] = ([me] + args).map { strdup($0) } + [nil]
        defer { argv.forEach { free($0) } }
        let pid = argv.withUnsafeMutableBufferPointer { buf in
            buf.baseAddress!.withMemoryRebound(to: UnsafePointer<CChar>?.self, capacity: buf.count) { idlewatch_spawn($0) }
        }
        guard pid > 0 else {
            perform(decider.handle(.saverEnded, now: now()))
            return
        }
        saverPid = pid
        log("started the saver (process \(pid)): \(modules.count) module\(modules.count == 1 ? "" : "s")")
    }

    func event(_ e: Int32, _ value: Int) {
        let t = now()
        switch Int(e) {
        case Int(IDLEWATCH_IDLED):
            log("idle")
            perform(decider.handle(.idled, now: t))
        case Int(IDLEWATCH_RESUMED):
            log("active")
            perform(decider.handle(.resumed, now: t))
        case Int(IDLEWATCH_LOCKED):
            log(value != 0 ? "the desktop locked or blanked" : "the desktop's lock or blank went")
            perform(decider.handle(.locked(value != 0), now: t))
        case Int(IDLEWATCH_CHILD):
            guard value == saverPid else { return }
            log("the saver ended")
            saverPid = 0
            perform(decider.handle(.saverEnded, now: t))
        case Int(IDLEWATCH_TIMER):
            if value == Self.prefsToken { return reloadPrefs() }
            if value == Self.graceToken { return perform(decider.handle(.graceOver, now: t)) }
            guard value == checkToken else { return }
            if tells {
                perform(decider.handle(.check, now: t))
            } else {
                let raw = idlewatch_idle()
                guard raw >= 0 else {
                    log("the idle time could not be read")
                    return perform([.checkAfter(5_000)])
                }
                let ms = Int(source) == Int(IDLEWATCH_FREEDESKTOP) ? units.milliseconds(raw, now: t) : raw
                let before = decider.state
                let actions = decider.handle(.idleTime(ms), now: t)
                if before != decider.state { log("idle \(ms) ms: \(decider.state)") }
                perform(actions)
            }
        case Int(IDLEWATCH_LOST):
            eprint("bluebox: the desktop session went away\n")
            finish(0)
        case Int(IDLEWATCH_SIGNAL):
            finish(0)
        default:
            break
        }
    }

    /// The Screen Saver page's settings changed: the delay taken again.
    func reloadPrefs() {
        idlewatch_after(10_000, Self.prefsToken)
        let date = Self.prefsModified()
        guard date != prefsDate else { return }
        prefsDate = date
        prefs = ScreenSaverPreferences.read(dataFolder: dataFolder()) ?? ScreenSaverPreferences()
        let actions = decider.setDelay(delayMS)
        if !actions.isEmpty { log("the delay is now \(delayMS) ms") }
        perform(actions)
    }

    func finish(_ status: Int32) -> Never {
        if saverPid > 0 { idlewatch_stop_now(saverPid) }
        idlewatch_quit()
        exit(status)
    }
}

private func saverDaemon(_ args: [String]) {
    var wanted = Int32(IDLEWATCH_AUTO)
    var delay: Double?
    var verbose = false
    var i = 0
    while i < args.count {
        switch args[i] {
        case "--daemon": break
        case "--verbose": verbose = true
        case "--idle-source":
            i += 1
            let names = ["auto", "gnome", "wayland", "x11", "freedesktop"]
            guard i < args.count, let n = names.firstIndex(of: args[i]) else {
                fail("--idle-source takes \(names.joined(separator: ", "))")
            }
            wanted = Int32(n) - 1
        case "--delay":
            i += 1
            guard i < args.count, let m = Double(args[i]), m > 0 else { fail("--delay takes a number of minutes") }
            delay = m
        default:
            fail("screensaver --daemon takes --delay, --idle-source and --verbose (\(args[i])?)")
        }
        i += 1
    }
    // One daemon a session.
    try? FileManager.default.createDirectory(atPath: RunControl.directory(), withIntermediateDirectories: true,
                                             attributes: [.posixPermissions: 0o700])
    let fd = open(daemonLockPath(), O_RDWR | O_CREAT, 0o600)
    guard fd >= 0 else { fail("cannot open \(daemonLockPath())") }
    guard flock(fd, LOCK_EX | LOCK_NB) == 0 else {
        fail("a screen saver daemon is running already" + (runningSaverDaemon().map { " (process \($0))" } ?? ""))
    }
    ftruncate(fd, 0)
    let pidText = "\(getpid())\n"
    _ = pidText.withCString { write(fd, $0, strlen($0)) }
    // (fd stays open, and locked, for the daemon's life.)

    var why = [CChar](repeating: 0, count: 1024)
    let source = idlewatch_open(wanted, { e, v in SaverDaemon.shared?.event(e, v) }, &why, why.count)
    guard source >= 0 else {
        fail("no way to tell when this session is idle: \(why.withUnsafeBufferPointer { String(cString: $0.baseAddress!) })")
    }
    let d = SaverDaemon(source: source, delayGiven: delay, verbose: verbose)
    SaverDaemon.shared = d
    print("screen saver daemon: idle time from \(String(cString: idlewatch_name(source))); the modules after "
          + String(format: "%g", Double(d.delayMS) / 60_000) + " minutes idle")
    fflush(bb_stdout())
    d.perform(d.decider.start())
    idlewatch_after(10_000, SaverDaemon.prefsToken)
    idlewatch_run()
    d.finish(0)
}
#endif
