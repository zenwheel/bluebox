// A run's entry in the registry of running programs (ProgramRegistry), and
// bringing a program that is running already to the front: through AppKit
// on macOS, through the run's socket (RunControl) on Linux.

import Foundation
import BlueBoxHost
import Toolbox
#if canImport(AppKit)
import AppKit
#endif

/// The registry the shell and every run share.
/// An exported application enters itself in Blue Box's registry when Blue
/// Box's folder is there (so the shell lists it), and otherwise in its own.
func defaultRegistry() -> ProgramRegistry {
    let shared = sharedSupport()
    let there = FileManager.default.fileExists(atPath: shared)
    return ProgramRegistry(directory: (exportSupport() == nil || there ? shared : defaultSupport()) + "/Running")
}

/// Enter this run in the registry for its life.  If the program is running
/// already (and another copy was not asked for), that one is brought to
/// the front instead, resumed if it is suspended and given the documents,
/// and this run ends here.
func registerRun(app: String, documents: [String], newCopy: Bool) {
    guard Registration.current == nil else { return } // a run resuming its program's snapshot, entered already
    let registry = defaultRegistry()
    let env = ProcessInfo.processInfo.environment
    #if canImport(AppKit)
    let own = bundledRun() != nil
    // A bundle with its own Blue Box runs a copy of the program: it is the
    // library's program all the same.
    let program = RunningProgram.canonical(own ? Bundle.main.object(forInfoDictionaryKey: bundleAppKey) as? String ?? app : app)
    let (launcher, bundle) = RunningProgram.launcher(environment: env, ownBundle: own ? Bundle.main.bundleIdentifier : nil)
    let title = (own ? Bundle.main.object(forInfoDictionaryKey: "CFBundleName") as? String : nil)
        ?? (app as NSString).lastPathComponent
    #else
    let program = RunningProgram.canonical(app)
    let (launcher, bundle) = RunningProgram.launcher(environment: env, ownBundle: nil)
    let title = (app as NSString).lastPathComponent
    #endif
    unsetenv(RunningProgram.launchedByVariable) // not the programs this one starts
    let executable = Bundle.main.executableURL?.resolvingSymlinksInPath().path ?? CommandLine.arguments[0]
    let entry = RunningProgram(program: program, executable: executable, title: title, launchedBy: launcher, bundle: bundle)
    registry.exclusively {
        if !newCopy, let other = registry.entry(for: program), other.pid != getpid() {
            bringForward(other, documents: documents)
            print("bluebox: \(other.title) is running already (process \(other.pid))"
                  + (other.state == .suspended ? "; resumed" : "") + " (--new starts another)")
            exit(0)
        }
        do {
            Registration.current = try registry.register(entry)
        } catch {
            eprint("bluebox: cannot enter \(title) in \(registry.directory): \(error.localizedDescription)\n")
        }
    }
    atexit { Registration.current?.end() }
}

/// Another run of the program: resumed, handed the documents, and brought
/// to the front.
private func bringForward(_ other: RunningProgram, documents: [String]) {
    #if canImport(AppKit)
    if other.state == .suspended { SuspendNotice.ask(pid: other.pid, suspend: false) }
    _ = sendOpenDocuments(documents, to: other.pid)
    MainActor.assumeIsolated { bringToFront(pid: other.pid) }
    #else
    // The focus this run was given (by the shell or the desktop's
    // launcher) handed on.
    let env = ProcessInfo.processInfo.environment
    _ = handDocuments(documents, to: other.pid, resume: other.state == .suspended,
                      token: env["XDG_ACTIVATION_TOKEN"] ?? env["DESKTOP_STARTUP_ID"])
    #endif
}

/// The documents given to a run as the Finder gave them to an application
/// already open (an Open Documents event); false if it isn't listening.
func sendOpenDocuments(_ documents: [String], to pid: Int32) -> Bool {
    guard !documents.isEmpty else { return true }
    var procs = [machine_ae_process](repeating: machine_ae_process(), count: 64)
    let n = Int(procs.withUnsafeMutableBufferPointer { machine_ae_processes($0.baseAddress, 64) })
    guard let target = procs.prefix(n).first(where: { $0.pid == pid }) else { return false }
    var result = [CChar](repeating: 0, count: 256)
    var errn: Int32 = 0
    let err = withCStringArray(documents) { paths in
        machine_ae_send_to(target.pid, target.signature, fourCCValue("aevt"), fourCCValue("odoc"), paths,
                           Int32(documents.count), nil, false, &result, result.count, &errn)
    }
    return err == 0
}

#if os(Linux)
/// A program's run on Linux given documents (resumed first if it is
/// suspended) and brought to the front with the activation token, through
/// its sockets: Apple events' and the run control's.  Off the main thread
/// (each may wait for the run).  Whether the documents were taken.
func handDocuments(_ documents: [String], to pid: Int32, resume: Bool, token: String?) -> Bool {
    if resume { _ = RunControl.send(.resume, to: pid) }
    let taken = sendOpenDocuments(documents, to: pid)
    _ = RunControl.send(.front(token: token), to: pid)
    return taken
}
#endif

#if canImport(AppKit)

/// The Process Manager's host side (machine_set_process_host): the
/// frontmost application as AppKit last said (the emulator thread asks, so
/// it is kept as it changes), and bringing forward or hiding another run's
/// process through AppKit, whose activation then gives the runs their
/// suspend and resume events.
nonisolated(unsafe) private var frontPID: Int32 = 0

func installProcessHost() {
    MainActor.assumeIsolated {
        frontPID = NSWorkspace.shared.frontmostApplication?.processIdentifier ?? getpid()
        NSWorkspace.shared.notificationCenter.addObserver(forName: NSWorkspace.didActivateApplicationNotification,
                                                          object: nil, queue: .main) { note in
            if let app = note.userInfo?[NSWorkspace.applicationUserInfoKey] as? NSRunningApplication {
                frontPID = app.processIdentifier
            }
        }
    }
    var host = machine_process_host()
    host.front = { _ in frontPID }
    host.activate = { pid, _ in
        guard NSRunningApplication(processIdentifier: pid) != nil else { return false }
        DispatchQueue.main.async {
            MainActor.assumeIsolated {
                if pid == getpid() { NSApp.activate(ignoringOtherApps: true) } else { bringToFront(pid: pid) }
            }
        }
        return true
    }
    host.hide = { pid, hide, _ in
        DispatchQueue.main.async {
            guard let app = NSRunningApplication(processIdentifier: pid) else { return }
            _ = hide ? app.hide() : app.unhide()
        }
    }
    host.hidden = { pid, _ in NSRunningApplication(processIdentifier: pid)?.isHidden ?? false }
    machine_set_process_host(&host)
}

/// Bring a program's process to the front.  The shell, when it is the
/// active application, yields to it; otherwise (the shell's status menu, a
/// run from a terminal, which is no application) Launch Services is also
/// asked to open its bundle, which brings the running one forward.
@MainActor func bringToFront(pid: Int32) {
    guard let app = NSRunningApplication(processIdentifier: pid) else { return }
    let me = NSApp as NSApplication?
    if let me, me.isActive, #available(macOS 14, *) { me.yieldActivation(to: app) }
    app.activate(options: [.activateAllWindows])
    // Not when it shares this process's bundle (the shell's own child):
    // that would bring this one up instead.
    guard me?.isActive != true, let url = app.bundleURL,
          url.standardizedFileURL != Bundle.main.bundleURL.standardizedFileURL else { return }
    let config = NSWorkspace.OpenConfiguration()
    config.activates = true
    let done = DispatchSemaphore(value: 0)
    NSWorkspace.shared.openApplication(at: url, configuration: config) { _, _ in done.signal() }
    if me == nil { _ = done.wait(timeout: .now() + 5) } // before this run ends
}
#endif
