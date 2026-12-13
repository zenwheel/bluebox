import Foundation
import Toolbox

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

/// Set once the run's machine is booted: a signal then holds it still
/// before the exit (exitForSignal).
nonisolated(unsafe) var machineBooted = false

/// SIGINT, SIGTERM and SIGHUP end the process through exit, so its atexit
/// work (temporary files, the run's socket and folder, a recording's WAV
/// file, the JIT's cache) is done.  Nothing but a note down a pipe and the
/// backstop happens in the handler (hostsignals.c), as nothing else is
/// safe there; the exit is made on the signals' own thread, whatever the
/// main and emulator threads are doing.  The backstop (SIGALRM's default)
/// ends the process if that exit hasn't in three seconds.
func exitOnSignals() {
    if signalsTaken { return }
    signalsTaken = true
    _ = hostsignals_install { sig in exitForSignal(sig) }
}

/// On the signals' thread: a run's machine held still at a safe point, as
/// Suspend holds it (for a second at most), so that the atexit work isn't
/// done under the emulator's feet; then the exit.
private func exitForSignal(_ sig: Int32) -> Never {
    if machineBooted && !machine_halted() {
        machine_pause()
        for _ in 0..<100 where !machine_pause_parked() && !machine_halted() { usleep(10_000) }
    }
    exit(128 + sig)
}
