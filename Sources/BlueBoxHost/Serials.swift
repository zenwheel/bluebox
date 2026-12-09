// The user's serials file: what to type into a program's registration
// dialog (name, organization, serial number) when the menu walk comes to
// one.  The walk never makes up a serial, code or password of its own;
// without the user's it presses the dialog's Demo or Not Yet, or ends
// there.  The file is the user's own and lives outside the repository:
// BLUEBOX_SERIALS names it (empty: none), else ~/VAM/serials.tsv; it is
// read only if it is there, and what it says is never printed or saved.
//
// One program a line, tab-separated, as a compatibility row keys a
// program (ProgramKey): its creator (four characters, or 0x and eight hex
// digits; "-" for any, with a name), its versions ("any", "2.0",
// "1.0-1.2", "2.0-"), its file name ("-" for any), then label=text for
// each field: "name", "organization", "serial", "email", the words of a
// field's own label ("Activation Key"), or "field3" (the dialog's third
// field).  Lines starting with # are comments.  The row that fits the
// program best is used, as a table's is (an exact version over a range
// over any, a name over none).
//
//     DIM2	2.0	-	name=A. Person	organization=Home	serial=...

import ClassicFiles
import Foundation
import Toolbox

/// A line of the serials file: which programs, and what to type.
public struct SerialRow: Sendable, Equatable {
    public var creator: UInt32?
    public var versions: VersionRange
    public var name: String?
    /// (label, text) in the file's order.
    public var answers: [Answer]

    public struct Answer: Sendable, Equatable {
        public var label: String
        public var text: String
    }

    public func matches(_ p: ProgramIdentity) -> Bool {
        (creator == nil || creator == p.creator) && versions.contains(p.version)
            && (name == nil || name?.lowercased() == p.name.lowercased())
    }

    var specificity: Int { (creator == nil ? 0 : 16) + versions.specificity * 4 + (name == nil ? 0 : 1) }
}

/// The serials file's path: BLUEBOX_SERIALS, else ~/VAM/serials.tsv (the
/// run's HOME); nil when BLUEBOX_SERIALS is empty.
public func serialsPath(environment: [String: String] = ProcessInfo.processInfo.environment) -> String? {
    if let p = environment["BLUEBOX_SERIALS"] { return p.isEmpty ? nil : p }
    guard let home = environment["HOME"], !home.isEmpty else { return nil }
    return (home as NSString).appendingPathComponent("VAM/serials.tsv")
}

/// A creator as the file writes it: four characters, or "-" for any; nil
/// for anything else.
func parseCreator(_ s: String) -> UInt32?? {
    if s == "-" || s == "*" { return .some(nil) }
    if s.hasPrefix("0x"), s.count == 10, let v = UInt32(s.dropFirst(2), radix: 16) { return v }
    let d = macRomanBytes(s)
    guard d.count == 4, macRomanString(d) == s else { return nil }
    return d.reduce(0) { $0 << 8 | UInt32($1) }
}

/// A creator as the file writes it: its four characters, or 0x and hex
/// where one is not printable.
public func creatorText(_ c: UInt32) -> String {
    let bytes = (0..<4).map { UInt8(c >> (24 - 8 * $0) & 0xFF) }
    if bytes.allSatisfy({ $0 >= 0x20 && $0 != 0x7F && $0 != 0x09 }),
       case let s = macRomanString(bytes), s != "-", !s.hasPrefix("0x") {
        return s
    }
    return String(format: "0x%08X", c)
}

/// The rows of a serials file's text; lines that are not rows (too few
/// columns, a creator or versions that can't be read) are left out, with
/// their numbers in skipped.  (What is skipped is never said: it may hold
/// a serial.)
public func parseSerials(_ text: String, skipped: inout [Int]) -> [SerialRow] {
    var rows: [SerialRow] = []
    for (n, raw) in text.split(separator: "\n", omittingEmptySubsequences: false).enumerated() {
        let line = raw.hasSuffix("\r") ? String(raw.dropLast()) : String(raw)
        if line.trimmingCharacters(in: .whitespaces).isEmpty || line.hasPrefix("#") { continue }
        let cols = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
        guard cols.count >= 4, let creator = parseCreator(cols[0].trimmingCharacters(in: .whitespaces)),
              let versions = VersionRange(text: cols[1] == "-" ? "any" : cols[1]) else {
            skipped.append(n + 1)
            continue
        }
        let name = cols[2].trimmingCharacters(in: .whitespaces)
        if creator == nil && (name.isEmpty || name == "-") {
            skipped.append(n + 1)
            continue
        }
        var answers: [SerialRow.Answer] = []
        for c in cols.dropFirst(3) {
            guard let eq = c.firstIndex(of: "=") else { continue }
            let label = c[..<eq].trimmingCharacters(in: .whitespaces)
            if !label.isEmpty { answers.append(.init(label: label, text: String(c[c.index(after: eq)...]))) }
        }
        guard !answers.isEmpty else {
            skipped.append(n + 1)
            continue
        }
        rows.append(SerialRow(creator: creator, versions: versions, name: name.isEmpty || name == "-" ? nil : name,
                              answers: answers))
    }
    return rows
}

/// The row that fits the program best, or nil.
public func serialRow(_ rows: [SerialRow], for p: ProgramIdentity) -> SerialRow? {
    rows.filter { $0.matches(p) }.max { $0.specificity < $1.specificity }
}

/// How the serials file would name the program: its creator, its version
/// (any where it has none) and its file name, tab-separated.
public func serialsKey(_ p: ProgramIdentity) -> String {
    "\(creatorText(p.creator))\t\(p.version.map(versionString) ?? "any")\t\(p.name)"
}

/// For a menu walk of the program at path: its key, and the user's answers
/// from their serials file when it has a row for it.  Says only whether it
/// found one.
public func giveWalkSerials(app path: String, file: String? = serialsPath()) {
    machine_walk_answer(nil, nil)
    guard let p = ProgramIdentity(path: path) else { return }
    machine_walk_program(serialsKey(p))
    guard let file, let text = try? String(contentsOfFile: file, encoding: .utf8) else { return }
    var skipped: [Int] = []
    let rows = parseSerials(text, skipped: &skipped)
    if !skipped.isEmpty {
        print("walk: lines \(skipped.map(String.init).joined(separator: ", ")) of the serials file are not rows, left out")
    }
    guard let row = serialRow(rows, for: p) else { return }
    for a in row.answers { machine_walk_answer(a.label, a.text) }
    print("walk: the user's serials file has a line for \(p.name)")
}
