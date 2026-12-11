// The shell's programs: which are running, suspended or hibernated, from
// the registry of running programs (Running.swift) and the shell's own
// children.  The same on macOS and Linux: each shell asks it what to show.

import Foundation

/// The shell's programs: which are running (by application path, with
/// their process IDs), which of them are suspended, and which are
/// hibernated (saved to disk, no process).  The registry (ProgramRegistry)
/// is the truth for every program, the shell's own and those started from
/// a terminal or a bundle; the shell's own children count from their
/// launch, before they have entered themselves.
public struct ProgramStates: Equatable {
    public enum Action: Equatable {
        case launch, suspend, resume
        /// Hibernated: launching it offers its snapshots (ResumePolicy).
        case wake
        public var title: String {
            switch self {
            case .launch: return "Launch"
            case .suspend: return "Suspend"
            case .resume, .wake: return "Resume"
            }
        }
    }

    /// What opening a program does (double-clicking it, Launch, its context
    /// menu's Launch): start it (which resumes a hibernated one: the run
    /// decides, ResumePolicy), bring it to the front, or resume it.
    public enum Open: Equatable {
        case launch
        case activate(pid: Int32)
        case resume(pid: Int32)
    }

    /// The shell's children, by path.
    private var children: [String: Int32] = [:]
    /// The registry's programs, by path (the oldest of a path's).
    public private(set) var registered: [String: RunningProgram] = [:]
    /// What the programs have said since the registry was last read.
    private var noted: [Int32: Bool] = [:]
    /// The registry's hibernated programs, by path (the newest of a path's).
    public private(set) var hibernated: [String: RunningProgram] = [:]
    /// Each hibernated program's snapshots, newest first (opening it offers
    /// them all).
    public private(set) var snapshots: [String: [String]] = [:]

    public init() {}

    public var pids: [String: Int32] { children.merging(registered.mapValues(\.pid)) { _, entry in entry } }

    public func isRunning(_ path: String) -> Bool { pids[path] != nil }
    public func isSuspended(_ path: String) -> Bool {
        guard let pid = pids[path] else { return false }
        return noted[pid] ?? (registered[path]?.state == .suspended)
    }

    /// Hibernated and not running (a copy started with --new is running).
    public func isHibernated(_ path: String) -> Bool { !isRunning(path) && hibernated[path] != nil }

    /// What the button where Launch is does for this application.
    public func action(for path: String) -> Action {
        !isRunning(path) ? (isHibernated(path) ? .wake : .launch) : isSuspended(path) ? .resume : .suspend
    }

    public func open(_ path: String) -> Open {
        guard let pid = pids[path] else { return .launch }
        return isSuspended(path) ? .resume(pid: pid) : .activate(pid: pid)
    }

    /// The name to list a program by: what its entry calls it.
    public func title(_ path: String) -> String { registered[path]?.title ?? (path as NSString).lastPathComponent }

    public mutating func launched(_ path: String, pid: Int32) {
        if let old = children[path] { noted[old] = nil }
        children[path] = pid
        noted[pid] = nil
    }

    /// A child gone, however it went (quit, crashed, killed while
    /// suspended): its entry too, until the registry is read again.
    public mutating func ended(_ path: String) {
        guard let pid = children.removeValue(forKey: path) else { return }
        noted[pid] = nil
        if registered[path]?.pid == pid { registered[path] = nil }
    }

    /// The registry read again: its live programs (a hibernated one is not
    /// running), and its hibernated ones.
    public mutating func registry(_ entries: [RunningProgram]) {
        var byPath: [String: RunningProgram] = [:]
        for e in entries where e.state != .hibernated && byPath[e.program] == nil { byPath[e.program] = e }
        registered = byPath
        var sleeping: [String: RunningProgram] = [:]
        var all: [String: [RunningProgram]] = [:]
        for e in entries where e.state == .hibernated {
            all[e.program, default: []].append(e)
            if let other = sleeping[e.program], other.hibernatedDate >= e.hibernatedDate { continue }
            sleeping[e.program] = e
        }
        hibernated = sleeping
        snapshots = all.mapValues { list in
            list.sorted { $0.hibernatedDate > $1.hibernatedDate }.compactMap(\.snapshot)
        }
        noted = noted.filter { pid, _ in !entries.contains { $0.pid == pid } }
        let known = Set(pids.values)
        noted = noted.filter { known.contains($0.key) }
    }

    /// A program's word on itself; one the shell knows nothing of is ignored.
    public mutating func noted(pid: Int32, suspended on: Bool) {
        guard pids.values.contains(pid) else { return }
        noted[pid] = on
    }

    /// Running and not suspended, and suspended: each in name order.
    public var runningPaths: [String] { Self.byName(pids.keys.filter { !isSuspended($0) }) }
    public var suspendedPaths: [String] { Self.byName(pids.keys.filter { isSuspended($0) }) }
    /// Hibernated and not running, in name order.
    public var hibernatedPaths: [String] { Self.byName(hibernated.keys.filter { isHibernated($0) }) }

    static func byName(_ paths: [String]) -> [String] {
        paths.sorted {
            let a = ($0 as NSString).lastPathComponent, b = ($1 as NSString).lastPathComponent
            return a == b ? $0 < $1 : a.localizedStandardCompare(b) == .orderedAscending
        }
    }
}
