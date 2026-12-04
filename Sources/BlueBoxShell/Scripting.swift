// Blue Box.app's scripting: the shell's dictionary (scripts/BlueBox.sdef,
// named by the app's Info.plist) and Cocoa Scripting's objects and
// commands for it.  AppleScript sees the library's programs and their
// documents, the runs (running, suspended, hibernated) and the snapshots,
// with the Standard Suite's count, exists and properties, and can open,
// quit, suspend, resume and hibernate, get and set settings (named as
// `bluebox set` names them), import, install and export (as the command
// line does it), save a run's screen, and send a classic program a raw
// Apple event:
//
//     tell application "Blue Box"
//         open program "SimpleText"
//         get name of every run whose state is suspended
//         set settings of program "Lemmings" to {|depth|:"8"}
//         hibernate run "SimpleText"
//         send event "coregetd" to run "SimpleText" with data «class cwor» 1 of «class docu» 1
//     end tell
//
// What each does is the shell's own code (ShellModel, the run registry,
// Suspend, Hibernate, Settings, Ingest) or, for install and export, the
// command line itself in a process of its own; the objects here only name
// things and pass them on.  The actions go through a ScriptingBackend, the
// shell's (ShellScriptingBackend) or a test's.

#if canImport(AppKit)
import AppKit
import BlueBoxHost
import CCore
import ForkStore
import Toolbox

/// Why a script's command failed: an Apple Event Manager error number and
/// the words AppleScript shows.
struct ScriptFailure: Error {
    let number: Int
    let message: String
    init(_ number: Int, _ message: String) {
        self.number = number
        self.message = message
    }
    static func noSuch(_ what: String) -> ScriptFailure { ScriptFailure(-1728, what) } // errAENoSuchObject
    static func failed(_ why: String) -> ScriptFailure { ScriptFailure(-10000, why) } // errAEEventFailed
    static func wrong(_ why: String) -> ScriptFailure { ScriptFailure(-1703, why) } // errAEWrongDataType
}

typealias ScriptResult = Result<Any?, ScriptFailure>

/// What the scripting acts on and asks: the shell, or a test's stand-in.
@MainActor protocol ScriptingBackend: AnyObject {
    var libraryPath: String { get }
    var diskPath: String { get }
    /// The library's and Macintosh HD's programs, as the sidebar has them.
    var programs: [ShellApp] { get }
    /// The registry's entries.
    func runs() -> [RunningProgram]
    /// A run's signature, if it takes Apple events.
    func signature(of pid: Int32) -> UInt32?
    var frontmostPID: Int32 { get }
    func snapshots() -> [SnapshotInfo]
    func settings(for key: String) -> AppSettings?
    func setSettings(_ s: AppSettings?, for key: String)
    /// Open a program (launch it, or bring it forward).
    func open(program: String)
    /// Open documents in a program.
    func open(documents: [String], with program: String)
    /// Open files as the Open in Blue Box service does; those that are
    /// none of Blue Box's to open come back.
    func open(files: [String], using program: String?) -> [String]
    func importFiles(_ paths: [String], replacing: Bool, done: @escaping @MainActor (Result<[String], ScriptFailure>) -> Void)
    func suspend(pid: Int32, _ on: Bool)
    /// Hibernate (the snapshot's path), quit (nil) or a screenshot (the
    /// file's path), answered when the run has done it.
    func request(_ what: RunRequest.What, pid: Int32, path: String?, timeout: TimeInterval,
                 done: @escaping @MainActor (Result<String?, ScriptFailure>) -> Void)
    /// A hibernated program woken from its newest snapshot.
    func wake(program: String)
    func resume(snapshot: String, title: String)
    func deleteSnapshot(_ path: String) throws
    func quitAll(timeout: Int, done: @escaping @MainActor (Bool) -> Void)
    /// `bluebox <args>` in a process of its own: its status and output.
    func runCommandLine(_ args: [String], done: @escaping @MainActor (_ status: Int32, _ out: String, _ err: String) -> Void)
    /// A flattened event to a run, and its flattened reply.
    func send(_ flat: [UInt8], to target: machine_ae_process, wait: Bool, timeoutMs: Int32,
              done: @escaping @MainActor (_ reply: [UInt8]?, _ err: Int16) -> Void)
    func quitShell()
}

@MainActor enum ShellScripting {
    static var backend: ScriptingBackend?

    /// The application's class description, which every object's
    /// specifier starts from.
    nonisolated static var appDescription: NSScriptClassDescription? {
        NSScriptClassDescription(for: NSApplication.self)
    }
}

/// A value carried out of MainActor.assumeIsolated that is not Sendable
/// (Cocoa Scripting calls on the main thread, unmarked).
struct Unchecked<T>: @unchecked Sendable {
    let value: T
    init(_ value: T) { self.value = value }
}

// MARK: - Objects

/// A file's type and creator from its forks (sidecar or native).
private func typeAndCreator(_ path: String) -> (type: UInt32, creator: UInt32)? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    bb_hold_begin() // its tracked blocks, held from a restore on the machine's thread
    defer { bb_hold_end() }
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    return (mac_file_type(&mf), mac_file_creator(&mf))
}

/// What a file is, in words (as the System Folder's page says it).
private func kindName(_ path: String, type: UInt32, creator: UInt32) -> String {
    SystemItem(path: path, folder: "", type: fourCCString(type), creator: fourCCString(creator), architecture: "").kind
}

@MainActor @objc(BBScriptProgram) final class ScriptProgram: NSObject {
    let app: ShellApp
    init(_ app: ShellApp) { self.app = app }

    @objc var name: String { app.name }
    @objc var uniqueID: String { app.path }
    @objc var path: String { app.path }
    @objc var fileURL: URL { URL(fileURLWithPath: app.path) }
    @objc var creator: String { fourCCString(app.creator) }
    @objc var fileType: String { fourCCString(typeAndCreator(app.path)?.type ?? fourCCValue("APPL")) }
    @objc var kind: String { kindName(app.path, type: fourCCValue(fileType), creator: app.creator) }
    @objc var architecture: String { app.architecture }
    @objc var place: String { app.place }
    @objc var folder: String { app.folder }
    /// Its registry entry, if it has one (a running one before a
    /// hibernated one).
    var entry: RunningProgram? {
        let me = RunningProgram.canonical(app.path)
        let mine = (ShellScripting.backend?.runs() ?? []).filter { $0.program == me }
        return mine.first { $0.state != .hibernated } ?? mine.first
    }
    @objc var scriptRun: ScriptRun? { entry.map(ScriptRun.init) }

    @objc var scriptSettings: Any {
        get {
            settingsDescriptor(ShellScripting.backend?.settings(for: settingsKey(app.path)))
        }
        set { changeSettings(key: settingsKey(app.path), with: newValue) }
    }

    /// The compatibility matrix's values for it that apply over its own
    /// settings and the defaults.
    @objc var knownSettings: Any {
        let own = ShellScripting.backend?.settings(for: settingsKey(app.path))
        let defaults = ShellScripting.backend?.settings(for: defaultSettingsKey)
        let matrix = matrixValues(rows: knownRows(application: app.path), own: own, defaults: defaults)
        return settingsDescriptor(pairs: matrix.values.sorted { $0.option < $1.option }.map { ($0.option, $0.value) })
    }

    /// The classic documents of its creator in its folder (a library
    /// entry's whole folder; the program's own on Macintosh HD).
    @objc var scriptDocuments: [ScriptDocument] {
        guard app.creator != 0, let backend = ShellScripting.backend else { return [] }
        let root = app.place == "Library" ? backend.libraryPath : backend.diskPath
        let top = app.place == "Library" ? app.folder.split(separator: "/").first.map(String.init) ?? "" : app.folder
        let folder = top.isEmpty ? (app.path as NSString).deletingLastPathComponent : root + "/" + top
        return scan(folder).filter { $0.creator == app.creator && !$0.isLaunchable }.map { ScriptDocument($0, of: self) }
    }

    /// A command of the dictionary's it was given to (its responds-to).
    @objc func handleScriptCommand(_ command: NSScriptCommand) -> Any? { (command as? ScriptCommand)?.performOnce() }

    nonisolated override var objectSpecifier: NSScriptObjectSpecifier? {
        guard let desc = ShellScripting.appDescription else { return nil }
        return NSUniqueIDSpecifier(containerClassDescription: desc, containerSpecifier: nil, key: "scriptPrograms",
                                   uniqueID: app.path)
    }
}

@MainActor @objc(BBScriptDocument) final class ScriptDocument: NSObject {
    let file: IngestedFile
    let program: ScriptProgram?
    init(_ file: IngestedFile, of program: ScriptProgram?) {
        self.file = file
        self.program = program
    }

    @objc var name: String { (file.path as NSString).lastPathComponent }
    @objc var uniqueID: String { file.path }
    @objc var path: String { file.path }
    @objc var fileURL: URL { URL(fileURLWithPath: file.path) }
    @objc var creator: String { fourCCString(file.creator) }
    @objc var fileType: String { fourCCString(file.type) }
    @objc var kind: String { kindName(file.path, type: file.type, creator: file.creator) }

    /// A command of the dictionary's it was given to (its responds-to).
    @objc func handleScriptCommand(_ command: NSScriptCommand) -> Any? { (command as? ScriptCommand)?.performOnce() }

    nonisolated override var objectSpecifier: NSScriptObjectSpecifier? {
        guard let program, let container = program.objectSpecifier,
              let desc = NSScriptClassDescription(for: ScriptProgram.self) else { return nil }
        return NSUniqueIDSpecifier(containerClassDescription: desc, containerSpecifier: container, key: "scriptDocuments",
                                   uniqueID: file.path)
    }
}

@MainActor @objc(BBScriptRun) final class ScriptRun: NSObject {
    let entry: RunningProgram
    init(_ entry: RunningProgram) { self.entry = entry }

    var running: Bool { entry.state != .hibernated }
    @objc var name: String { entry.title }
    @objc var uniqueID: Int { Int(entry.pid) }
    @objc var processID: Int { running ? Int(entry.pid) : 0 }
    @objc var creator: String {
        if running, let sig = ShellScripting.backend?.signature(of: entry.pid) {
            return fourCCString(sig)
        }
        return typeAndCreator(entry.program).map { fourCCString($0.creator) } ?? "????"
    }
    @objc var programPath: String { entry.program }
    @objc var program: ScriptProgram? {
        (ShellScripting.backend?.programs ?? [])
            .first { RunningProgram.canonical($0.path) == entry.program }.map(ScriptProgram.init)
    }
    /// An enumerator, as Cocoa Scripting takes one: its code.
    @objc var scriptState: NSNumber {
        NSNumber(value: fourCCValue(entry.state == .hibernated ? "BBsH" : entry.state == .suspended ? "BBsS" : "BBsR"))
    }
    @objc var isFrontmost: Bool {
        running && ShellScripting.backend?.frontmostPID == entry.pid
    }
    @objc var launchedBy: String { entry.launchedBy.rawValue }
    @objc var started: Date { entry.started }
    @objc var snapshotPath: String? { entry.state == .hibernated ? entry.snapshot : nil }

    /// Where its Apple events go.
    var target: machine_ae_process? {
        guard running, let sig = ShellScripting.backend?.signature(of: entry.pid) else {
            return nil
        }
        return machine_ae_process(pid: entry.pid, signature: sig)
    }

    /// A command of the dictionary's it was given to (its responds-to).
    @objc func handleScriptCommand(_ command: NSScriptCommand) -> Any? { (command as? ScriptCommand)?.performOnce() }

    nonisolated override var objectSpecifier: NSScriptObjectSpecifier? {
        guard let app = ShellScripting.appDescription else { return nil }
        return NSUniqueIDSpecifier(containerClassDescription: app, containerSpecifier: nil, key: "scriptRuns",
                                   uniqueID: NSNumber(value: entry.pid))
    }
}

@MainActor @objc(BBScriptSnapshot) final class ScriptSnapshot: NSObject {
    let info: SnapshotInfo
    init(_ info: SnapshotInfo) { self.info = info }

    @objc var name: String { info.title }
    @objc var uniqueID: String { info.path }
    @objc var path: String { info.path }
    @objc var fileURL: URL { URL(fileURLWithPath: info.path) }
    @objc var programPath: String? { info.record?.program }
    @objc var saved: Date { info.saved }
    @objc var isSavePoint: Bool { info.isSavePoint }
    @objc var isResumable: Bool { info.unresumable == nil }
    @objc var isOffered: Bool { info.entered }
    @objc var byteSize: Int { Int(info.bytes) }
    @objc var details: String { info.details }

    /// A command of the dictionary's it was given to (its responds-to).
    @objc func handleScriptCommand(_ command: NSScriptCommand) -> Any? { (command as? ScriptCommand)?.performOnce() }

    nonisolated override var objectSpecifier: NSScriptObjectSpecifier? {
        guard let app = ShellScripting.appDescription else { return nil }
        return NSUniqueIDSpecifier(containerClassDescription: app, containerSpecifier: nil, key: "scriptSnapshots",
                                   uniqueID: info.path)
    }
}

// MARK: - Settings as records

/// Settings as a record of user fields, each named and valued as `bluebox
/// set` takes it: {|depth|:"8", |cpu|:"68040"}.
private func settingsDescriptor(_ s: AppSettings?) -> NSAppleEventDescriptor {
    settingsDescriptor(pairs: settingPairs(s ?? AppSettings()))
}

private func settingsDescriptor(pairs: [(name: String, value: String)]) -> NSAppleEventDescriptor {
    let fields = NSAppleEventDescriptor.list()
    for (name, value) in pairs {
        fields.insert(NSAppleEventDescriptor(string: name), at: 0)
        fields.insert(NSAppleEventDescriptor(string: value), at: 0)
    }
    let record = NSAppleEventDescriptor.record()
    if fields.numberOfItems > 0 { record.setDescriptor(fields, forKeyword: fourCCValue("usrf")) }
    return record
}

/// A record's fields as names and values, whatever form it comes in (user
/// fields, or a dictionary Cocoa Scripting made of them).  Numbers and
/// booleans are said as `bluebox set` takes them.
private func fieldPairs(_ value: Any) -> [(String, String)]? {
    func text(_ v: Any) -> String? {
        switch v {
        case let b as Bool where (v as AnyObject) === kCFBooleanTrue || (v as AnyObject) === kCFBooleanFalse:
            return b ? "on" : "off"
        case let n as NSNumber: return n.stringValue
        case let s as String: return s
        case let d as NSAppleEventDescriptor:
            if d.descriptorType == typeTrue || d.descriptorType == typeFalse || d.descriptorType == typeBoolean {
                return d.booleanValue ? "on" : "off"
            }
            if [typeSInt32, typeSInt16, typeIEEE64BitFloatingPoint].contains(d.descriptorType) {
                let x = d.doubleValue
                return x == x.rounded() ? String(Int(x)) : String(x)
            }
            return d.stringValue
        default: return nil
        }
    }
    if let dict = value as? [String: Any] {
        var out: [(String, String)] = []
        for (k, v) in dict.sorted(by: { $0.key < $1.key }) {
            guard let t = text(v) else { return nil }
            out.append((k, t))
        }
        return out
    }
    guard let d = value as? NSAppleEventDescriptor, let r = d.coerce(toDescriptorType: typeAERecord) else { return nil }
    guard let fields = r.forKeyword(fourCCValue("usrf")) else { return [] }
    var out: [(String, String)] = []
    var i = 1
    while i < fields.numberOfItems {
        guard let k = fields.atIndex(i)?.stringValue, let v = fields.atIndex(i + 1), let t = text(v) else { return nil }
        out.append((k, t))
        i += 2
    }
    return out
}

/// A record's settings applied over those kept under `key`, as `bluebox
/// set` applies them (all or none: the first refused one is the
/// script's error).
@MainActor private func changeSettings(key: String, with value: Any) {
    guard let pairs = fieldPairs(value) else {
        return scriptError(.wrong("settings are a record of text: {|depth|:\"8\", |cpu|:\"68040\"}"))
    }
    MainActor.assumeIsolated {
        guard let backend = ShellScripting.backend else { return }
        var s = backend.settings(for: key) ?? AppSettings()
        do {
            for (name, value) in pairs { try applySetting(name, value, to: &s) }
        } catch let error as SettingError {
            return scriptError(.failed(error.message))
        } catch {
            return
        }
        backend.setSettings(s.isEmpty ? nil : s, for: key)
    }
}

/// The command being run fails so.
@MainActor private func scriptError(_ f: ScriptFailure) {
    guard let c = NSScriptCommand.current() else { return }
    c.scriptErrorNumber = f.number
    c.scriptErrorString = f.message
}

// MARK: - The application's elements

extension NSApplication {
    @objc var scriptVersion: String {
        Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "dev"
    }
    @objc var scriptLibraryPath: String { ShellScripting.backend?.libraryPath ?? "" }
    @objc var scriptDiskPath: String { ShellScripting.backend?.diskPath ?? "" }
    @objc var scriptDefaultSettings: Any {
        get { settingsDescriptor(ShellScripting.backend?.settings(for: defaultSettingsKey)) }
        set { changeSettings(key: defaultSettingsKey, with: newValue) }
    }
    @objc var scriptPrograms: [ScriptProgram] { (ShellScripting.backend?.programs ?? []).map(ScriptProgram.init) }
    @objc var scriptRuns: [ScriptRun] { (ShellScripting.backend?.runs() ?? []).map(ScriptRun.init) }
    @objc var scriptSnapshots: [ScriptSnapshot] { (ShellScripting.backend?.snapshots() ?? []).map(ScriptSnapshot.init) }

    /// Snapshots are made by hibernating, not by make (key-value coding
    /// takes removing only beside inserting).
    @objc(insertObject:inScriptSnapshotsAtIndex:) func insertInScriptSnapshots(_ object: Any, at index: Int) {
        scriptError(.failed("snapshots are made by hibernating a run, or with Make Save Point"))
    }

    /// delete snapshot …: to the Trash, as Hibernated Snapshots' Move to
    /// Trash.
    @objc(removeObjectFromScriptSnapshotsAtIndex:) func removeFromScriptSnapshots(at index: Int) {
        let all = scriptSnapshots
        guard all.indices.contains(index) else { return scriptError(.noSuch("there is no snapshot \(index + 1)")) }
        do {
            try ShellScripting.backend?.deleteSnapshot(all[index].path)
        } catch {
            scriptError(.failed("could not move \(all[index].path) to the Trash: \(error.localizedDescription)"))
        }
    }
}

// MARK: - Commands

/// A command of the dictionary's: what it was given, as objects, and a
/// result that may come later (the command suspended meanwhile).
@MainActor class ScriptCommand: NSScriptCommand {
    /// The direct parameter's objects (object specifiers evaluated, lists
    /// flattened).
    var givenObjects: [Any] {
        if receiversSpecifier != nil { return Self.objects(evaluatedReceivers) }
        return Self.objects(directParameter)
    }

    static func objects(_ value: Any?) -> [Any] {
        switch value {
        case nil: return []
        case let spec as NSScriptObjectSpecifier: return objects(spec.objectsByEvaluatingSpecifier)
        case let list as [Any]: return list.flatMap { objects($0) }
        case let d as NSAppleEventDescriptor where d.descriptorType == typeAEList:
            return (0..<d.numberOfItems).flatMap { objects(d.atIndex($0 + 1)) }
        case let d as NSAppleEventDescriptor:
            if let url = d.fileURLValue { return [url] }
            if let spec = NSScriptObjectSpecifier(descriptor: d) { return objects(spec) }
            return d.stringValue.map { [$0] } ?? []
        default: return [value!]
        }
    }

    /// An argument as given (object specifiers unevaluated: send event's
    /// data is the classic program's to evaluate).
    func argument(_ key: String) -> Any? { arguments?[key] }
    func flag(_ key: String) -> Bool { (argument(key) as? Bool) ?? (argument(key) as? NSNumber)?.boolValue ?? false }
    func seconds(_ key: String, default value: Int) -> Int { (argument(key) as? NSNumber)?.intValue ?? value }

    /// A file or folder given as a file, an alias or a POSIX path.
    static func path(_ value: Any?) -> String? {
        switch value {
        case let url as URL: return url.standardizedFileURL.path
        case let s as String: return URL(fileURLWithPath: (s as NSString).expandingTildeInPath).standardizedFileURL.path
        case let d as NSAppleEventDescriptor: return d.fileURLValue?.path ?? d.stringValue.flatMap { path($0) }
        default: return nil
        }
    }

    /// The runs given (programs given stand for their runs).
    func givenRuns(hibernatedToo: Bool = false) -> Result<[ScriptRun], ScriptFailure> {
        var out: [ScriptRun] = []
        for o in givenObjects {
            switch o {
            case let r as ScriptRun:
                guard hibernatedToo || r.running else { return .failure(.noSuch("\(r.name) is hibernated")) }
                out.append(r)
            case let p as ScriptProgram:
                guard let e = p.entry, hibernatedToo || e.state != .hibernated else {
                    return .failure(.noSuch("\(p.name) is not running"))
                }
                out.append(ScriptRun(e))
            default: return .failure(.wrong("expected a run or a program"))
            }
        }
        if out.isEmpty { return .failure(.noSuch("no run was given")) }
        return .success(out)
    }

    func fail(_ f: ScriptFailure) -> Any? {
        scriptErrorNumber = f.number
        scriptErrorString = f.message
        return nil
    }

    private final class Pending {
        var sync = true
        var result: ScriptResult?
    }

    /// A result that comes when `start`'s completion is called: at once,
    /// or later, the command suspended until then (the shell goes on
    /// meanwhile, and the script waits).
    func later(_ start: (@escaping @MainActor (ScriptResult) -> Void) -> Void) -> Any? {
        let pending = Pending()
        start { r in
            if pending.sync {
                pending.result = r
            } else {
                self.resumeExecution(withResult: self.value(r))
            }
        }
        pending.sync = false
        if let r = pending.result { return value(r) }
        suspendExecution()
        return nil
    }

    private func value(_ r: ScriptResult) -> Any? {
        switch r {
        case .success(let v): return v
        case .failure(let f): return fail(f)
        }
    }

    /// Given to several objects, the command runs once, for them all
    /// (givenObjects), and each gets its result.
    private var performed: Unchecked<Any?>?

    func performOnce() -> Any? {
        if let performed { return performed.value }
        let r = performDefaultImplementation()
        performed = Unchecked(r)
        return r
    }

    nonisolated final override func performDefaultImplementation() -> Any? {
        let me = Unchecked(self)
        return MainActor.assumeIsolated {
            guard let backend = ShellScripting.backend else { return Unchecked(me.value.fail(.failed("Blue Box is not ready"))) }
            return Unchecked(me.value.perform(backend))
        }.value
    }

    @MainActor func perform(_ backend: ScriptingBackend) -> Any? { nil }
}

/// open: programs run (or come forward), documents open in their
/// programs (or the one `using` names), runs come forward, snapshots
/// resume, folders open in a browser window, and archives and disk
/// images are imported.
@objc(BBOpenCommand) final class OpenCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        let given = givenObjects, using = argument("Using")
        return later { Self.open(given, using: using, backend: backend, done: $0) }
    }

    @MainActor static func open(_ objects: [Any], using u: Any?, backend: ScriptingBackend,
                                done: @escaping @MainActor (ScriptResult) -> Void) {
        var using: String?
        if let u {
            switch Self.objects(u).first {
            case let p as ScriptProgram: using = p.path
            case let other: using = path(other)
            }
            guard using != nil else { return done(.failure(.wrong("using expects a program"))) }
        }
        var documents: [String] = [], files: [String] = []
        for o in objects {
            switch o {
            case let p as ScriptProgram: backend.open(program: p.path)
            case let d as ScriptDocument: documents.append(d.path)
            case let r as ScriptRun: backend.open(program: r.programPath)
            case let s as ScriptSnapshot: backend.resume(snapshot: s.path, title: s.name)
            default:
                guard let p = path(o) else { return done(.failure(.wrong("open expects files, programs or documents"))) }
                files.append(p)
            }
        }
        if !documents.isEmpty {
            if let using {
                backend.open(documents: documents, with: using)
            } else {
                files += documents
            }
        }
        let rest = files.isEmpty ? [] : backend.open(files: files, using: using)
        let importable = rest.filter { [.archive, .diskImage, .macBinary].contains(classify($0)) }
        if let other = rest.first(where: { !importable.contains($0) }) {
            return done(.failure(.failed("Blue Box has no program that opens \((other as NSString).lastPathComponent)")))
        }
        guard !importable.isEmpty else { return done(.success(nil)) }
        backend.importFiles(importable, replacing: false) { r in done(r.map { _ in nil }) }
    }
}

/// quit: with runs, each asked to quit as its own Quit asks; without,
/// Blue Box itself.
@objc(BBQuitCommand) final class QuitCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        let given = receiversSpecifier != nil || directParameter != nil ? givenObjects : []
        return Self.quit(given, backend: backend).map { fail($0) } ?? nil
    }

    @MainActor static func quit(_ objects: [Any], backend: ScriptingBackend) -> ScriptFailure? {
        let runs = objects.filter { !($0 is NSApplication) }
        if runs.isEmpty {
            backend.quitShell()
            return nil
        }
        for o in runs {
            switch o {
            case let r as ScriptRun:
                if r.running { backend.request(.quit, pid: r.entry.pid, path: nil, timeout: 0) { _ in } }
            case let p as ScriptProgram:
                guard let e = p.entry, e.state != .hibernated else { return .noSuch("\(p.name) is not running") }
                backend.request(.quit, pid: e.pid, path: nil, timeout: 0) { _ in }
            default: return .wrong("quit expects runs")
            }
        }
        return nil
    }
}

@objc(BBQuitAllCommand) final class QuitAllCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        let timeout = seconds("GivingUpAfter", default: 120)
        return later { done in backend.quitAll(timeout: timeout * 1000) { done(.success($0)) } }
    }
}

@objc(BBSuspendCommand) final class SuspendCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        switch givenRuns() {
        case .failure(let f): return fail(f)
        case .success(let runs):
            for r in runs where r.entry.state == .running { backend.suspend(pid: r.entry.pid, true) }
            return nil
        }
    }
}

/// resume: a suspended run goes on; a hibernated one (or program) wakes
/// from its newest snapshot; a snapshot resumes in a run of its own.
@objc(BBResumeCommand) final class ResumeCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        let given = givenObjects
        if given.isEmpty { return fail(.noSuch("nothing was given to resume")) }
        for o in given {
            if let s = o as? ScriptSnapshot {
                if let why = s.info.unresumable { return fail(.failed("\(s.name) cannot be resumed here: \(why)")) }
                backend.resume(snapshot: s.path, title: s.name)
                continue
            }
            let entry: RunningProgram
            switch o {
            case let r as ScriptRun: entry = r.entry
            case let p as ScriptProgram:
                guard let e = p.entry else { return fail(.noSuch("\(p.name) is neither suspended nor hibernated")) }
                entry = e
            default: return fail(.wrong("expected a run, a program or a snapshot"))
            }
            switch entry.state {
            case .suspended: backend.suspend(pid: entry.pid, false)
            case .hibernated: backend.wake(program: entry.program)
            case .running: break
            }
        }
        return nil
    }
}

@objc(BBHibernateCommand) final class HibernateCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        switch givenRuns() {
        case .failure(let f): return fail(f)
        case .success(let runs):
            guard runs.count == 1, let run = runs.first else { return fail(.wrong("hibernate one run at a time")) }
            let timeout = TimeInterval(seconds("GivingUpAfter", default: 60))
            return later { done in
                backend.request(.hibernate, pid: run.entry.pid, path: nil, timeout: timeout) { done($0.map { $0 }) }
            }
        }
    }
}

@objc(BBImportCommand) final class ImportCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        let paths = givenObjects.compactMap { Self.path($0) }
        guard !paths.isEmpty, paths.count == givenObjects.count else { return fail(.wrong("import expects files")) }
        let replacing = flag("Replacing")
        return later { done in
            backend.importFiles(paths, replacing: replacing) { done($0.map { $0 }) }
        }
    }
}

/// install and export: the command line's, in a process of its own (as
/// the shell's Export as App… runs it), with the options given.
class BundleCommand: ScriptCommand {
    var verb: String { "" }
    func options(_ backend: ScriptingBackend) -> [String] { [] }

    final override func perform(_ backend: ScriptingBackend) -> Any? {
        guard givenObjects.count == 1, let o = givenObjects.first else { return fail(.wrong("\(verb) one program at a time")) }
        guard let program = (o as? ScriptProgram)?.path ?? Self.path(o) else { return fail(.wrong("\(verb) expects a program")) }
        var args = [verb, program]
        if let to = argument("To") {
            guard let folder = Self.path(to) else { return fail(.wrong("to expects a folder")) }
            args += ["--to", folder]
        } else {
            args += options(backend)
        }
        if let name = argument("Named") as? String { args += ["--name", name] }
        if flag("Background") { args.append("--background") }
        if flag("Replacing") { args.append("--force") }
        args += extra()
        return later { done in
            backend.runCommandLine(args) { status, out, err in
                let lines = out.split(separator: "\n").map(String.init)
                if status == 0, let bundle = lines.first(where: { $0.hasSuffix(".app") }) {
                    done(.success(bundle))
                } else {
                    let why = err.split(separator: "\n").last.map { String($0) } ?? "bluebox \(self.verb) failed"
                    done(.failure(.failed(why.hasPrefix("bluebox: ") ? String(why.dropFirst(9)) : why)))
                }
            }
        }
    }

    func extra() -> [String] { [] }
}

@objc(BBInstallCommand) final class InstallCommand: BundleCommand {
    override var verb: String { "install" }
    override func extra() -> [String] { flag("Standalone") ? ["--standalone"] : [] }
}

@objc(BBExportCommand) final class ExportCommand: BundleCommand {
    override var verb: String { "export" }
    /// Made on the Desktop unless told where (the command line's is the
    /// current folder, which an application has none of).
    override func options(_ backend: ScriptingBackend) -> [String] {
        ["--to", (NSHomeDirectory() as NSString).appendingPathComponent("Desktop")]
    }
    override func extra() -> [String] {
        var out: [String] = []
        if let id = argument("BundleID") as? String { out += ["--bundle-id", id] }
        if let sign = argument("Sign") as? String { out += ["--sign", sign] }
        return out
    }
}

@objc(BBScreenshotCommand) final class ScreenshotCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        guard let file = Self.path(argument("In")) else { return fail(.wrong("screenshot needs a file to write: in …")) }
        switch givenRuns() {
        case .failure(let f): return fail(f)
        case .success(let runs):
            guard runs.count == 1, let run = runs.first else { return fail(.wrong("one run at a time")) }
            return later { done in
                backend.request(.screenshot, pid: run.entry.pid, path: file, timeout: 10) { done($0.map { $0 }) }
            }
        }
    }
}

/// send event: a raw Apple event to a classic program, as `bluebox send
/// --script` sends one, and its reply's result.
@objc(BBSendEventCommand) final class SendEventCommand: ScriptCommand {
    override func perform(_ backend: ScriptingBackend) -> Any? {
        guard let code = directParameter as? String ?? (directParameter as? NSAppleEventDescriptor)?.stringValue,
              code.utf8.count == 8 else {
            return fail(.wrong("send event expects the event's class and ID as eight characters, such as \"coregetd\""))
        }
        // The target: a run, a program running, or a creator code.
        let to = argument("To")
        var target: machine_ae_process?
        var name = "it"
        switch Self.objects(to).first {
        case let r as ScriptRun:
            target = r.target
            name = r.name
        case let p as ScriptProgram:
            if let e = p.entry, e.state != .hibernated { target = ScriptRun(e).target }
            name = p.name
        case let s as String where s.utf8.count == 4:
            name = s
            let sig = fourCCValue(s)
            target = backend.runs().lazy.filter { $0.state != .hibernated }
                .compactMap { e in backend.signature(of: e.pid).flatMap { $0 == sig ? machine_ae_process(pid: e.pid, signature: $0) : nil } }
                .first
        default: return fail(.wrong("send event needs a run to send to: to run …"))
        }
        guard let target else { return fail(.noSuch("\(name) is not running, or takes no Apple events")) }

        let event = NSAppleEventDescriptor.appleEvent(
            withEventClass: fourCCValue(String(code.prefix(4))), eventID: fourCCValue(String(code.suffix(4))),
            targetDescriptor: nil, returnID: AEReturnID(kAutoGenerateReturnID), transactionID: AETransactionID(kAnyTransactionID))
        // The data as the script gave it, not as Cocoa Scripting read it.
        if let raw = appleEvent?.paramDescriptor(forKeyword: fourCCValue("BBdd")) {
            event.setParam(raw, forKeyword: keyDirectObject)
        }
        if let params = appleEvent?.paramDescriptor(forKeyword: fourCCValue("BBpm")) {
            guard let failure = Self.addParameters(params, to: event) else { return later { self.send(event, target, backend, $0) } }
            return fail(failure)
        }
        return later { send(event, target, backend, $0) }
    }

    private var waits: Bool { argument("WaitingForReply").map { ($0 as? NSNumber)?.boolValue ?? true } ?? true }

    @MainActor private func send(_ event: NSAppleEventDescriptor, _ target: machine_ae_process, _ backend: ScriptingBackend,
                                 _ done: @escaping @MainActor (ScriptResult) -> Void) {
        let wait = waits
        let ms = Int32(seconds("GivingUpAfter", default: 120) * 1000)
        let flat = ClassicAppleEvents.flatten(event: event, wantsReply: wait)
        backend.send(flat, to: target, wait: wait, timeoutMs: ms) { answer, err in
            let (reply, err) = exchange(event, wait: wait) { _ in (answer, err) }
            guard let reply else { return done(err == 0 ? .success(nil) : .failure(ScriptFailure(Int(err), "error \(err)"))) }
            if let n = reply.paramDescriptor(forKeyword: keyErrorNumber)?.int32Value, n != 0 {
                let text = reply.paramDescriptor(forKeyword: keyErrorString)?.stringValue ?? "error \(n)"
                return done(.failure(ScriptFailure(Int(n), text)))
            }
            done(.success(reply.paramDescriptor(forKeyword: keyDirectObject)))
        }
    }

    /// The event's other parameters, from a record keyed by four-character
    /// codes (as user fields, {|kocl|:…}, or by keyword, {«class kocl»:…});
    /// nil when they are all in, else why not.
    static func addParameters(_ params: NSAppleEventDescriptor, to event: NSAppleEventDescriptor) -> ScriptFailure? {
        guard let record = params.coerce(toDescriptorType: typeAERecord) else {
            return .wrong("with parameters expects a record: {|kocl|:«class cwor»}")
        }
        for i in 0..<record.numberOfItems {
            let key = record.keywordForDescriptor(at: i + 1)
            guard let value = record.atIndex(i + 1) else { continue }
            if key == fourCCValue("usrf") {
                var j = 1
                while j < value.numberOfItems {
                    guard let k = value.atIndex(j)?.stringValue, k.utf8.count == 4, let v = value.atIndex(j + 1) else {
                        return .wrong("a parameter's name is its four-character code: {|kocl|:…}")
                    }
                    event.setParam(v, forKeyword: fourCCValue(k))
                    j += 2
                }
            } else {
                event.setParam(value, forKeyword: key)
            }
        }
        return nil
    }
}

// MARK: - The shell's

/// A request of a run's waited for: its answer, the registry's word (a
/// hibernation), or the time running out, whichever comes first.
@MainActor private final class RequestWaiter {
    let path: String?
    let done: @MainActor (Result<String?, ScriptFailure>) -> Void
    var timer: Timer?
    private var observer: NSObjectProtocol?
    private var finished = false

    init(pid: Int32, token: String, path: String?, done: @escaping @MainActor (Result<String?, ScriptFailure>) -> Void) {
        self.path = path
        self.done = done
        observer = DistributedNotificationCenter.default().addObserver(forName: RunRequest.answer, object: String(pid),
                                                                       queue: .main) { [weak self] note in
            guard note.userInfo?["token"] as? String == token else { return }
            let ok = note.userInfo?["ok"] as? Bool ?? false
            let message = note.userInfo?["message"] as? String ?? ""
            MainActor.assumeIsolated {
                self?.finish(ok ? .success(self?.path) : .failure(.failed(message.isEmpty ? "it could not be done" : message)))
            }
        }
    }

    func finish(_ r: Result<String?, ScriptFailure>) {
        guard !finished else { return }
        finished = true
        timer?.invalidate()
        if let observer { DistributedNotificationCenter.default().removeObserver(observer) }
        done(r)
    }
}

/// The shell's scripting: its model, registry and windows.
@MainActor final class ShellScriptingBackend: ScriptingBackend {
    let model: ShellModel
    init(model: ShellModel) { self.model = model }

    var libraryPath: String { model.library }
    var diskPath: String { defaultDisk() }
    var programs: [ShellApp] {
        // The first reading of the library, if it is not in yet.
        if model.apps.isEmpty && model.loading { model.refresh() }
        return model.apps
    }
    func runs() -> [RunningProgram] { model.registry.entries() }

    func signature(of pid: Int32) -> UInt32? {
        var procs = [machine_ae_process](repeating: machine_ae_process(), count: 64)
        let n = Int(procs.withUnsafeMutableBufferPointer { machine_ae_processes($0.baseAddress, 64) })
        return procs.prefix(n).first { $0.pid == pid }?.signature
    }

    var frontmostPID: Int32 { NSWorkspace.shared.frontmostApplication?.processIdentifier ?? 0 }
    func snapshots() -> [SnapshotInfo] { HibernatedSnapshots.list(folders: hibernatedFolders(), registry: model.registry) }

    func settings(for key: String) -> AppSettings? { model.settings[key] }
    func setSettings(_ s: AppSettings?, for key: String) {
        model.settings[key] = s
        saveSettings(model.settings, library: model.library)
    }

    func open(program: String) { model.openProgram(path: program) }
    func open(documents: [String], with program: String) { model.openDocuments(documents, application: program) }
    func open(files: [String], using program: String?) -> [String] { model.openFiles(files, using: program) }

    func importFiles(_ paths: [String], replacing: Bool, done: @escaping @MainActor (Result<[String], ScriptFailure>) -> Void) {
        var entries: [String: String] = [:]
        var left = paths.count
        var failure: ScriptFailure?
        model.importFiles(paths.map { URL(fileURLWithPath: $0) }, force: replacing) { path, entry, error in
            if let entry { entries[path] = entry }
            if let error, failure == nil { failure = .failed("could not import \((path as NSString).lastPathComponent): \(error)") }
            left -= 1
            guard left == 0 else { return }
            if let failure { return done(.failure(failure)) }
            done(.success(paths.compactMap { entries[$0] }))
        }
    }

    func suspend(pid: Int32, _ on: Bool) { SuspendNotice.ask(pid: pid, suspend: on) }

    func request(_ what: RunRequest.What, pid: Int32, path: String?, timeout: TimeInterval,
                 done: @escaping @MainActor (Result<String?, ScriptFailure>) -> Void) {
        let token = what == .hibernate ? "hibernate" : UUID().uuidString
        guard what != .quit else {
            RunRequest.ask(pid: pid, .quit, token: token)
            return done(.success(nil))
        }
        let waiter = RequestWaiter(pid: pid, token: token, path: path, done: done)
        let program = runs().first { $0.pid == pid }?.program
        let started = Date()
        waiter.timer = Timer.scheduledTimer(withTimeInterval: 0.2, repeats: true) { _ in
            MainActor.assumeIsolated {
                // Hibernated: the registry says so, and the process ends.
                if what == .hibernate, let program {
                    let mine = self.model.registry.entries().filter { $0.program == program }
                    if let e = mine.first(where: { $0.state == .hibernated && $0.pid == pid }) {
                        return waiter.finish(.success(e.snapshot))
                    }
                    if !mine.contains(where: { $0.pid == pid }) && kill(pid, 0) != 0 {
                        return waiter.finish(.failure(.failed("it ended without hibernating")))
                    }
                }
                if Date().timeIntervalSince(started) > timeout {
                    waiter.finish(.failure(ScriptFailure(-1712, "it did not answer in \(Int(timeout)) seconds"))) // errAETimeout
                }
            }
        }
        RunRequest.ask(pid: pid, what, path: path, token: token)
    }

    func wake(program: String) {
        // The newest snapshot, without the picker; a bundle's run is woken
        // in its bundle (which offers its snapshots).
        let path = model.apps.first { RunningProgram.canonical($0.path) == program }?.path ?? program
        if model.hibernatedBundle(path) != nil { return model.openProgram(path: path) }
        guard let snapshot = model.snapshotFiles(path).first?.path
                ?? runs().first(where: { $0.program == program && $0.state == .hibernated })?.snapshot else {
            return model.openProgram(path: path)
        }
        model.launch(path: path, extra: ["--resume", snapshot])
    }

    func resume(snapshot: String, title: String) { model.resumeSnapshot(snapshot, title: title) }

    func deleteSnapshot(_ path: String) throws {
        _ = try HibernatedSnapshots.delete(path, registry: model.registry)
        model.readRegistry()
    }

    func quitAll(timeout: Int, done: @escaping @MainActor (Bool) -> Void) {
        DispatchQueue.global(qos: .userInitiated).async {
            let gone = machine_quit_other_runs(Int32(timeout))
            DispatchQueue.main.async { done(gone) }
        }
    }

    func runCommandLine(_ args: [String], done: @escaping @MainActor (Int32, String, String) -> Void) {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = args
        let out = Pipe(), err = Pipe()
        p.standardOutput = out
        p.standardError = err
        do { try p.run() } catch { return done(-1, "", "bluebox: \(error.localizedDescription)") }
        DispatchQueue.global(qos: .userInitiated).async {
            let o = String(decoding: out.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
            let e = String(decoding: err.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
            p.waitUntilExit()
            let status = p.terminationStatus
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    self.model.refresh()
                    done(status, o, e)
                }
            }
        }
    }

    func send(_ flat: [UInt8], to target: machine_ae_process, wait: Bool, timeoutMs: Int32,
              done: @escaping @MainActor ([UInt8]?, Int16) -> Void) {
        DispatchQueue.global(qos: .userInitiated).async {
            let (reply, err) = machineSend(target, flat: flat, wait: wait, timeoutMs: timeoutMs)
            DispatchQueue.main.async { done(reply, err) }
        }
    }

    func quitShell() { NSApp.terminate(nil) }
}

extension ShellModel {
    /// Files opened in Blue Box (the Open in Blue Box service, a script's
    /// open): a classic program runs, a document opens in its program (or
    /// the one given), a folder opens in a browser window.  The rest come
    /// back, for the caller to show or import.
    func openFiles(_ paths: [String], using program: String? = nil) -> [String] {
        BrowserWindowController.model = self
        var rest: [String] = []
        var documents: [String: [String]] = [:]
        for path in paths {
            guard let item = BrowserListing.item(path) else {
                rest.append(path)
                continue
            }
            if item.isFolder {
                BrowserWindowController.open(at: item.path)
            } else if item.isApplication && program == nil {
                openProgram(path: item.path)
            } else if let app = program ?? (item.isClassic && item.creator != 0
                        ? BrowserCore.shared.applications.applications(creator: item.creator).first : nil) {
                documents[app, default: []].append(item.path)
            } else {
                rest.append(item.path)
            }
        }
        for (app, docs) in documents.sorted(by: { $0.key < $1.key }) { openDocuments(docs, application: app) }
        return rest
    }
}

// MARK: - Open and Quit

/// Open Documents and Quit, which NSApplication would take itself: a
/// script's open goes to OpenCommand (programs run, documents open in
/// theirs), while files dropped on the Dock icon or opened from the Finder
/// are imported, as always; Quit naming runs quits those.  Installed as
/// the shell finishes launching (before the event it was launched with).
@MainActor private final class PendingReply {
    var sync = true
    var early: ScriptResult?
    var suspension: NSAppleEventManager.SuspensionID?
}

@MainActor final class ShellAppleEvents: NSObject {
    static let shared = ShellAppleEvents()
    /// Files dropped or opened from these are imported.
    static let droppers: Set<String> = ["com.apple.dock", "com.apple.finder"]
    /// What a drop does (the shell: import into the library).
    var dropped: (([URL]) -> Void)?

    func install() {
        let m = NSAppleEventManager.shared()
        m.setEventHandler(self, andSelector: #selector(handleOpen(_:withReplyEvent:)),
                          forEventClass: AEEventClass(kCoreEventClass), andEventID: AEEventID(kAEOpenDocuments))
        m.setEventHandler(self, andSelector: #selector(handleQuit(_:withReplyEvent:)),
                          forEventClass: AEEventClass(kCoreEventClass), andEventID: AEEventID(kAEQuitApplication))
    }

    static func isDrop(_ event: NSAppleEventDescriptor) -> Bool {
        guard let pid = event.attributeDescriptor(forKeyword: keySenderPIDAttr)?.int32Value, pid > 0, pid != getpid(),
              let id = NSRunningApplication(processIdentifier: pid)?.bundleIdentifier else { return false }
        return droppers.contains(id)
    }

    private static func failure(_ f: ScriptFailure, in reply: NSAppleEventDescriptor) {
        reply.setParam(NSAppleEventDescriptor(int32: Int32(f.number)), forKeyword: keyErrorNumber)
        reply.setParam(NSAppleEventDescriptor(string: f.message), forKeyword: keyErrorString)
    }

    @objc func handleOpen(_ event: NSAppleEventDescriptor, withReplyEvent reply: NSAppleEventDescriptor) {
        let direct = event.paramDescriptor(forKeyword: keyDirectObject)
        let objects = ScriptCommand.objects(direct)
        if Self.isDrop(event), let dropped {
            return dropped(objects.compactMap { $0 as? URL })
        }
        guard let backend = ShellScripting.backend else { return Self.failure(.failed("Blue Box is not ready"), in: reply) }
        let using = event.paramDescriptor(forKeyword: fourCCValue("usin"))
        let pending = PendingReply()
        OpenCommand.open(objects, using: using, backend: backend) { r in
            guard !pending.sync else { pending.early = r; return }
            guard let suspension = pending.suspension else { return }
            let m = NSAppleEventManager.shared()
            if case .failure(let f) = r { Self.failure(f, in: m.replyAppleEvent(forSuspensionID: suspension)) }
            m.resume(withSuspensionID: suspension)
        }
        pending.sync = false
        if let early = pending.early {
            if case .failure(let f) = early { Self.failure(f, in: reply) }
            return
        }
        pending.suspension = NSAppleEventManager.shared().suspendCurrentAppleEvent()
    }

    @objc func handleQuit(_ event: NSAppleEventDescriptor, withReplyEvent reply: NSAppleEventDescriptor) {
        guard let backend = ShellScripting.backend else { return NSApp.terminate(nil) }
        let objects = ScriptCommand.objects(event.paramDescriptor(forKeyword: keyDirectObject))
        if let f = QuitCommand.quit(objects, backend: backend) { Self.failure(f, in: reply) }
    }
}
#endif
