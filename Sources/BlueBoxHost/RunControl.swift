// What the shell asks of a running program on Linux: suspend or resume it,
// hibernate it, make a save point or go back to the latest, bring its
// windows to the front, open its debugger, quit
// it.  macOS's shell and runs tell each other with distributed
// notifications (Suspension.swift, RunRequest.swift); Linux has none, so
// each windowed run listens on a Unix socket of its own, named by its
// process ID in the user's runtime folder, and the shell connects, writes
// one line and reads one back.  What a program's state comes to (running,
// suspended, hibernated) is in the registry (Running.swift), which the
// shell watches; the answer only says whether the request was taken, or
// why not.
//
// A request is a word and, for front, the window system's activation
// token (xdg-activation's on Wayland, a startup ID on X11), so the run may
// take the focus the shell hands it:
//
//   suspend | resume | hibernate | savepoint | restore | quit | debugger
//     | front [TOKEN]
//
// and the answer "ok" or "error WHY".

import Foundation
#if canImport(Glibc)
import Glibc
#endif

public enum RunCommand: Equatable, Sendable {
    case suspend, resume, hibernate, quit, debugger
    case savepoint, restore
    case front(token: String?)

    /// The request's line (without its line end).
    public var line: String {
        switch self {
        case .suspend: return "suspend"
        case .resume: return "resume"
        case .hibernate: return "hibernate"
        case .savepoint: return "savepoint"
        case .restore: return "restore"
        case .quit: return "quit"
        case .debugger: return "debugger"
        case .front(let token):
            // A token is one word; anything else is not passed on.
            guard let token, !token.isEmpty, !token.contains(where: { $0.isWhitespace }) else { return "front" }
            return "front " + token
        }
    }

    public init?(line: String) {
        let words = line.trimmingCharacters(in: .whitespacesAndNewlines).split(separator: " ", maxSplits: 1)
        guard let verb = words.first else { return nil }
        let rest = words.count > 1 ? String(words[1]).trimmingCharacters(in: .whitespaces) : ""
        switch verb {
        case "suspend": self = .suspend
        case "resume": self = .resume
        case "hibernate": self = .hibernate
        case "savepoint": self = .savepoint
        case "restore": self = .restore
        case "quit": self = .quit
        case "debugger": self = .debugger
        case "front": self = .front(token: rest.isEmpty ? nil : rest)
        default: return nil
        }
        if verb != "front" && !rest.isEmpty { return nil }
    }
}

/// A run's answer: taken, or why not (it refused, or could not be reached).
public enum RunControlAnswer: Equatable, Sendable {
    case ok
    case refused(String)
    case unreachable(String)

    public var line: String {
        switch self {
        case .ok: return "ok"
        case .refused(let why), .unreachable(let why): return "error " + why.replacingOccurrences(of: "\n", with: " ")
        }
    }

    init(reply: String) {
        let s = reply.trimmingCharacters(in: .whitespacesAndNewlines)
        if s == "ok" {
            self = .ok
        } else if s.hasPrefix("error ") {
            self = .refused(String(s.dropFirst(6)))
        } else {
            self = .refused(s.isEmpty ? "no answer" : s)
        }
    }
}

public enum RunControl {
    /// The folder the runs' sockets are in: $XDG_RUNTIME_DIR/bluebox (the
    /// user's own, cleared at logout), else bluebox-UID in the temporary
    /// folder; made, the user's alone, when asked for.
    public static func directory(environment env: [String: String] = ProcessInfo.processInfo.environment) -> String {
        if let runtime = env["XDG_RUNTIME_DIR"], !runtime.isEmpty, FileManager.default.fileExists(atPath: runtime) {
            return runtime + "/bluebox"
        }
        let tmp = env["TMPDIR"].flatMap { $0.isEmpty ? nil : $0 } ?? "/tmp"
        return (tmp as NSString).appendingPathComponent("bluebox-\(getuid())")
    }

    /// A run's socket, by its process ID.
    public static func socketPath(pid: Int32, environment env: [String: String] = ProcessInfo.processInfo.environment) -> String {
        directory(environment: env) + "/run-\(pid).sock"
    }

    /// Ask the run whose process this is, and wait (up to timeout seconds)
    /// for its answer.  Off the main thread: hibernating answers once the
    /// snapshot is written, which takes a few seconds.
    public static func send(_ command: RunCommand, to pid: Int32, timeout: Double = 5,
                            environment env: [String: String] = ProcessInfo.processInfo.environment) -> RunControlAnswer {
        send(command, path: socketPath(pid: pid, environment: env), timeout: timeout)
    }

    public static func send(_ command: RunCommand, path: String, timeout: Double = 5) -> RunControlAnswer {
        let fd = socket(AF_UNIX, sockStream, 0)
        guard fd >= 0 else { return .unreachable(String(cString: strerror(errno))) }
        defer { close(fd) }
        var tv = timeval()
        tv.tv_sec = .init(timeout)
        tv.tv_usec = .init((timeout - Double(Int(timeout))) * 1_000_000)
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
        guard var addr = unixAddress(path) else { return .unreachable("the socket's path is too long") }
        let connected = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
        }
        guard connected == 0 else { return .unreachable("it does not answer (\(String(cString: strerror(errno))))") }
        guard writeAll(fd, command.line + "\n") else { return .unreachable("the request could not be sent") }
        guard let reply = readLine(fd) else { return .unreachable("no answer in \(Int(timeout)) seconds") }
        return RunControlAnswer(reply: reply)
    }

    static func unixAddress(_ path: String) -> sockaddr_un? {
        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let bytes = Array(path.utf8)
        let room = MemoryLayout.size(ofValue: addr.sun_path)
        guard bytes.count < room else { return nil }
        withUnsafeMutableBytes(of: &addr.sun_path) { raw in
            raw.copyBytes(from: bytes)
            raw[bytes.count] = 0
        }
        return addr
    }

    static func writeAll(_ fd: Int32, _ s: String) -> Bool {
        let bytes = Array(s.utf8)
        var done = 0
        while done < bytes.count {
            let n = bytes[done...].withUnsafeBytes { write(fd, $0.baseAddress, $0.count) }
            if n < 0 && errno == EINTR { continue }
            guard n > 0 else { return false }
            done += n
        }
        return true
    }

    /// A line (up to 4 KB), without its end; nil if none came.
    static func readLine(_ fd: Int32) -> String? {
        var out: [UInt8] = []
        var byte: UInt8 = 0
        while out.count < 4096 {
            let n = read(fd, &byte, 1)
            if n < 0 && errno == EINTR { continue }
            if n <= 0 { break }
            if byte == 10 { return String(decoding: out, as: UTF8.self) }
            out.append(byte)
        }
        return out.isEmpty ? nil : String(decoding: out, as: UTF8.self)
    }

    #if canImport(Glibc)
    static let sockStream = Int32(SOCK_STREAM.rawValue)
    #else
    static let sockStream = SOCK_STREAM
    #endif
}

/// A run's side: the socket listened on from a thread of its own; each
/// request handed to `handler` with a function to answer it by (once,
/// from any thread; later for hibernating, when it is done).  Stopped (the
/// socket removed) by stop() or when the process exits.
public final class RunControlServer: @unchecked Sendable {
    public typealias Handler = @Sendable (RunCommand, _ answer: @escaping @Sendable (RunControlAnswer) -> Void) -> Void

    public let path: String
    private let fd: Int32
    private let handler: Handler
    private let lock = NSLock()
    private var stopped = false

    /// Listen at path (its folder made, the user's alone; a stale socket of
    /// a process gone replaced).
    public init(path: String, handler: @escaping Handler) throws {
        self.path = path
        self.handler = handler
        let dir = (path as NSString).deletingLastPathComponent
        try FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true,
                                                attributes: [.posixPermissions: 0o700])
        unlink(path)
        let s = socket(AF_UNIX, RunControl.sockStream, 0)
        guard s >= 0 else { throw RunControlError("socket: " + String(cString: strerror(errno))) }
        guard var addr = RunControl.unixAddress(path) else {
            close(s)
            throw RunControlError("the socket's path is too long: \(path)")
        }
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(s, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
        }
        guard bound == 0, listen(s, 8) == 0 else {
            let why = String(cString: strerror(errno))
            close(s)
            throw RunControlError("\(path): \(why)")
        }
        chmod(path, 0o600)
        fd = s
        let thread = Thread { [self] in acceptLoop() }
        thread.name = "bluebox run control"
        thread.start()
    }

    public func stop() {
        lock.lock()
        let was = stopped
        stopped = true
        lock.unlock()
        guard !was else { return }
        unlink(path)
        shutdown(fd, Int32(SHUT_RDWR))
        close(fd)
    }

    deinit { stop() }

    private var isStopped: Bool {
        lock.lock()
        defer { lock.unlock() }
        return stopped
    }

    private func acceptLoop() {
        while !isStopped {
            let c = accept(fd, nil, nil)
            if c < 0 {
                if errno == EINTR { continue }
                return
            }
            var tv = timeval(tv_sec: 5, tv_usec: 0)
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
            guard let line = RunControl.readLine(c), let command = RunCommand(line: line) else {
                _ = RunControl.writeAll(c, RunControlAnswer.refused("not a request").line + "\n")
                close(c)
                continue
            }
            let answered = Once()
            handler(command) { answer in
                guard answered.first() else { return }
                _ = RunControl.writeAll(c, answer.line + "\n")
                close(c)
            }
        }
    }
}

public struct RunControlError: Error, CustomStringConvertible {
    public let description: String
    init(_ s: String) { description = s }
}

/// True the first time only, from any thread.
private final class Once: @unchecked Sendable {
    private let lock = NSLock()
    private var done = false
    func first() -> Bool {
        lock.lock()
        defer { lock.unlock() }
        if done { return false }
        done = true
        return true
    }
}
