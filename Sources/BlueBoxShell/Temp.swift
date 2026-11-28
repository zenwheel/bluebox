import Foundation

/// The host's temporary files and folders.  Everything made here is removed
/// when the process ends: at a normal exit, through `fail` (which calls
/// exit), or on SIGINT, SIGTERM or SIGHUP.  A caller may remove one sooner
/// with `release`.  (A crash or SIGKILL leaves them; nothing can help that.)
enum HostTemp {
    private static let lock = NSLock()
    nonisolated(unsafe) private static var paths: [String] = []
    nonisolated(unsafe) private static var armed = false

    /// A name for a temporary file or folder, to be removed at exit; nothing
    /// is made at it.  `name` says what it is for.
    static func path(_ name: String, in dir: String? = nil) -> String {
        let base = dir ?? NSTemporaryDirectory()
        let p = (base as NSString).appendingPathComponent("bluebox-\(name)-\(getpid())-\(UUID().uuidString.prefix(8))")
        adopt(p)
        return p
    }

    /// A new folder of its own (made now).
    static func folder(_ name: String) -> String {
        let p = path(name)
        try? FileManager.default.createDirectory(atPath: p, withIntermediateDirectories: true)
        return p
    }

    /// A path (or folder) made some other way, to be removed at exit.
    static func adopt(_ path: String) {
        lock.lock()
        paths.append(path)
        let first = !armed
        armed = true
        lock.unlock()
        if first { atexit { HostTemp.removeAll() } }
        exitOnSignals()
    }

    /// Removed now, and no longer kept.
    static func release(_ path: String) {
        lock.lock()
        paths.removeAll { $0 == path }
        lock.unlock()
        try? FileManager.default.removeItem(atPath: path)
    }

    static func removeAll() {
        // Not locked: a signal may arrive while the lock is held.
        for p in paths { try? FileManager.default.removeItem(atPath: p) }
        paths = []
    }
}

nonisolated(unsafe) private var signalsTaken = false
nonisolated(unsafe) private var signalSources: [DispatchSourceSignal] = []

/// SIGINT, SIGTERM and SIGHUP end the process through exit, so its atexit
/// work (temporary files, the run's socket and folder) is done.  exit is
/// not safe in a signal handler (it may stop in a lock the interrupted
/// thread holds), so the handler only starts the backstop, and the exit
/// is made on a queue of its own, which a dispatch source wakes for the
/// signal whatever the main and emulator threads are doing.  The backstop
/// (SIGALRM's default) ends the process if that exit hasn't in three
/// seconds.  The handler is a real one, not SIG_IGN, so a program the run
/// starts gets the signals' defaults back.
func exitOnSignals() {
    if signalsTaken { return }
    signalsTaken = true
    let queue = DispatchQueue(label: "bluebox.signals")
    for sig in [SIGINT, SIGTERM, SIGHUP] {
        signal(sig) { _ in alarm(3) } // (alarm is safe in a handler)
        let source = DispatchSource.makeSignalSource(signal: sig, queue: queue)
        source.setEventHandler { exit(128 + sig) }
        source.resume()
        signalSources.append(source)
    }
}
