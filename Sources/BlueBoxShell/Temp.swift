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

/// SIGINT, SIGTERM and SIGHUP end the process through exit, so its atexit
/// work (temporary files, the run's socket and folder) is done; a stuck
/// exit is cut short after a few seconds.
func exitOnSignals() {
    if signalsTaken { return }
    signalsTaken = true
    for sig in [SIGINT, SIGTERM, SIGHUP] {
        signal(sig) { s in
            alarm(3) // SIGALRM's default ends it if exit hangs
            exit(128 + s)
        }
    }
}
