// Compatibility reports and the compatibility matrix on the command line:
// bluebox compat-matrix prints the matrix (docs/OPTIONS.md is made from
// it); bluebox report prints what a person found a program needs, as JSON
// and as the matrix row it makes, and with --submit opens a prefilled
// GitHub issue for them to review and submit.

import Foundation
import BlueBoxHost
import Toolbox
#if canImport(AppKit)
import AppKit
#endif

/// bluebox compat-matrix [--markdown] [app]
func compatMatrixCommand(_ args: [String]) {
    var markdown = false
    var app: String?
    for a in args {
        if a == "--markdown" { markdown = true } else if !a.hasPrefix("-"), app == nil { app = a } else { usage() }
    }
    if let app {
        guard let file = applicationFile(app), let p = ProgramIdentity(path: file) else { fail("no application \(app)") }
        let rows = knownRows(for: p)
        print("\(p.name): '\(p.creatorText)' '\(p.typeText)' version \(p.versionText ?? "none")")
        print(rows.isEmpty ? "  not in the compatibility matrix" : compatibilityText(rows), terminator: "")
        return
    }
    print(markdown ? compatibilityMarkdown() : compatibilityText(), terminator: "")
}

/// The run log windowed runs write their stops to (and every run its
/// option hints): ~/Library/Logs/Blue Box/Blue Box.log.
func runLogPath() -> String {
    // HOME first, as the library is found (a run with a scratch HOME logs there).
    let home = ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory()
    return (home as NSString).appendingPathComponent("Library/Logs/Blue Box/Blue Box.log")
}

/// A line in the run log, with the time and the application.
func appendRunLog(app: String, _ text: String) {
    let log = runLogPath()
    try? FileManager.default.createDirectory(atPath: (log as NSString).deletingLastPathComponent,
                                             withIntermediateDirectories: true)
    let line = "\(ISO8601DateFormatter().string(from: Date())) \(app): \(text)\n"
    if let h = FileHandle(forWritingAtPath: log) {
        h.seekToEndOfFile()
        h.write(Data(line.utf8))
        h.closeFile()
    } else {
        _ = FileManager.default.createFile(atPath: log, contents: Data(line.utf8))
    }
}

/// The program's last stop and hint in the run log: only what follows
/// "stopped: " and "hint: " (the log's lines start with the path, which a
/// report leaves out).
func lastStopAndHint(file: String) -> (stop: String?, hint: String?) {
    guard let text = try? String(contentsOfFile: runLogPath(), encoding: .utf8) else { return (nil, nil) }
    var stop: String?, hint: String?
    let name = (file as NSString).lastPathComponent
    for line in text.split(separator: "\n") {
        for (mark, isStop) in [(": stopped: ", true), (": hint: ", false)] {
            guard let r = line.range(of: mark) else { continue }
            // "<time> <path>: stopped: ...": the path's last part is the program's file.
            let head = line[..<r.lowerBound]
            guard let space = head.firstIndex(of: " "),
                  (String(head[head.index(after: space)...]) as NSString).lastPathComponent == name else { continue }
            if isStop { stop = String(line[r.upperBound...]) } else { hint = String(line[r.upperBound...]) }
        }
    }
    return (stop, hint)
}

/// The options a run of the program gets and where each comes from (its
/// settings, the defaults, the matrix, or built in).  Only the machine's:
/// nothing personal (no names, servers, printers or folders).
func reportOptions(file: String) -> [CompatReport.Option] {
    let all = loadSettings(defaultLibrary())
    let own = all[settingsKey(file)], defaults = all[defaultSettingsKey]
    let matrix = matrixValues(rows: knownRows(application: file), own: own, defaults: defaults)
    func option(_ name: String, _ path: KeyPath<AppSettings, String?>, builtIn: String) -> CompatReport.Option {
        if let v = own?[keyPath: path] { return .init(name: name, value: v, from: "setting") }
        if let r = matrix[name] { return .init(name: name, value: r.value, from: "matrix") }
        if let v = defaults?[keyPath: path] { return .init(name: name, value: v, from: "defaults") }
        return .init(name: name, value: builtIn, from: "built-in")
    }
    let views: [(String, KeyPath<AppSettings, String?>, String)] = [
        ("depth", \.depthText, "32"), ("cpu", \.cpuText, "default"), ("powerpc", \.powerpc, powerPCDefault),
        ("fpu", \.fpuText, "default"), ("addressing", \.addressingText, "default"), ("timing", \.timing, "fast"),
        ("screen", \.screen, "display"), ("display", \.display, "default"), ("rave-engine", \.raveEngine, "standard"),
        ("jit", \.jitText, jitByDefault ? "on" : "off"),
    ]
    var out = views.map { option($0.0, $0.1, builtIn: $0.2) }
    if let m = matrix["machine"] { out.insert(.init(name: "machine", value: m.value, from: "matrix"), at: 2) }
    return out
}

extension AppSettings {
    var depthText: String? { depth.map(String.init) }
    var cpuText: String? { cpu.map { $0 == powerPCSetting ? "ppc" : String($0) } }
    var fpuText: String? { fpu.map { $0 == 0 ? "none" : String($0) } }
    var addressingText: String? { addressing.map(String.init) }
    var jitText: String? { jit.map { $0 ? "on" : "off" } }
}

/// Blue Box's version, as its bundle says ("dev" for a build without one).
func blueBoxVersion() -> String {
    Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "dev"
}

/// A report on the program at `file`, of the option and value it needs.
func makeReport(file: String, option: String?, value: String?, why: String?) -> CompatReport? {
    guard let p = ProgramIdentity(path: file) else { return nil }
    let (stop, hint) = lastStopAndHint(file: file)
    let name = (file as NSString).lastPathComponent
    return CompatReport(program: p, name: name, option: option, value: value, reason: why,
                        blueBoxVersion: blueBoxVersion(), options: reportOptions(file: file), lastStop: stop, hint: hint)
}

/// bluebox report <app> [<option> <value>] [--why TEXT] [--what TEXT] [--submit]
func reportCommand(_ args: [String]) {
    // --row: the matrix row of a report given as JSON on stdin (for
    // scripts/compat-reports.sh, after the issue's fields are merged in).
    if args == ["--row"] {
        let data = FileHandle.standardInput.readDataToEndOfFile()
        guard let report = try? JSONDecoder().decode(CompatReport.self, from: data) else { fail("report --row: not a report") }
        guard let row = compatRowSource(report: report) else { fail("report --row: no option and value, or no creator") }
        print(row)
        return
    }
    var rest = args
    var why: String?, what = "", submit = false
    var i = 0
    while i < rest.count {
        switch rest[i] {
        case "--why", "--what":
            guard i + 1 < rest.count else { usage() }
            if rest[i] == "--why" { why = rest[i + 1] } else { what = rest[i + 1] }
            rest.removeSubrange(i...i + 1)
        case "--submit":
            submit = true
            rest.remove(at: i)
        default:
            if rest[i].hasPrefix("-") { usage() }
            i += 1
        }
    }
    guard rest.count == 1 || rest.count == 3 else { usage() }
    let option = rest.count == 3 ? rest[1] : nil, value = rest.count == 3 ? rest[2] : nil
    if let option, !compatOptions.contains(where: { $0.name == option }) {
        fail("report: the matrix has no option \(option) (options: \(compatOptions.map(\.name).joined(separator: ", ")))")
    }
    guard let file = applicationFile(rest[0]), let report = makeReport(file: file, option: option, value: value, why: why) else {
        fail("no application \(rest[0])")
    }
    print(report.json)
    if let row = report.row { print("\nmatrix row:\n\(row)") }
    if submit { openIssue(compatIssueURL(report, whatHappened: what)) }
}

/// The shell's Report Compatibility…: a report with no option chosen (the
/// form asks for it), opened as a new issue to review.
func openCompatReport(app: String) {
    guard let report = makeReport(file: app, option: nil, value: nil, why: nil) else { return }
    openIssue(compatIssueURL(report))
}

/// Opens the prefilled issue in the person's browser, for them to review
/// and submit; nothing is sent from here.
func openIssue(_ url: URL) {
    #if canImport(AppKit)
    print("opening \(url.absoluteString.prefix(80))…")
    NSWorkspace.shared.open(url)
    #else
    print(url.absoluteString)
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/bin/env")
    p.arguments = ["xdg-open", url.absoluteString]
    try? p.run()
    #endif
}

/// The matrix's rows for a program the shell shows, read once a path.
nonisolated(unsafe) private var knownRowsCache: [String: [CompatRow]] = [:]
func knownRowsCached(_ path: String) -> [CompatRow] {
    if let r = knownRowsCache[path] { return r }
    let r = knownRows(application: path)
    knownRowsCache[path] = r
    return r
}

/// What the run says when a program asked for another value of an option
/// (machine_option_hint): on stderr and in the run log, with the command
/// to try.
func reportOptionHint(app: String) {
    var option = [CChar](repeating: 0, count: 32), value = [CChar](repeating: 0, count: 32)
    var why = [CChar](repeating: 0, count: 256)
    guard machine_option_hint(&option, option.count, &value, value.count, &why, why.count) else { return }
    let hint = optionHint(app: app, option: str(option), value: str(value), why: str(why))
    eprint("hint: \(hint)\n")
    appendRunLog(app: app, "hint: \(hint)")
}
