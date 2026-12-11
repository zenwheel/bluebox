// Where the library and the classic Mac's disk are kept (M2b's library and
// disk locations): in Blue Box's data folder unless the user moves them,
// with `bluebox locations` or the shell's Defaults page, into a folder of
// their choosing (another disk with room for CDs, a synced folder ...).
//
// A move is made safely: refused while programs run (they hold files open
// on the disk) or when hibernated snapshots would be left pointing at the
// old place (unless forced); renamed when the new place is on the same
// volume, otherwise copied whole beside its new place, checked against the
// original file by file, and only then put in place, the preferences
// switched and the original removed.  The data folder's old place becomes
// a link to the new one, so what was made with the old paths (bundles from
// `bluebox install`, Dock launchers, scripts, the Quick Look extensions'
// readers before they look again) still finds it.

import BlueBoxHost
import ClassicFiles
import Foundation

enum StorageKind: String, CaseIterable {
    case library, disk

    /// The folder's own name inside the folder chosen for it.
    var folderName: String { self == .library ? BlueBoxPreferences.libraryName : "Macintosh HD" }

    var label: String { self == .library ? "the library" : "the disk (Macintosh HD)" }
}

struct LocationError: Error, CustomStringConvertible {
    let description: String
    init(_ d: String) { description = d }
}

/// Where the library or the disk is, by a data folder's preferences.
func storagePath(_ kind: StorageKind, dataFolder: String) -> String {
    let p = BlueBoxPreferences.read(dataFolder: dataFolder)
    return kind == .library ? p.libraryPath(dataFolder: dataFolder) : p.diskPath(dataFolder: dataFolder)
}

/// Its place in the data folder, where it is when it hasn't been moved.
func storageDefault(_ kind: StorageKind, dataFolder: String) -> String {
    dataFolder + "/" + kind.folderName
}

/// The files that go with the disk: its catalog (and SQLite's journal
/// files), beside Macintosh HD.
let diskCompanions = ["Catalog.sqlite", "Catalog.sqlite-wal", "Catalog.sqlite-shm", "Catalog.sqlite-journal"]

private func expanded(_ path: String) -> String {
    var p = path
    if p == "~" || p.hasPrefix("~/") {
        p = (ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory()) + p.dropFirst()
    }
    if !p.hasPrefix("/") { p = FileManager.default.currentDirectoryPath + "/" + p }
    return (p as NSString).standardizingPath
}

private func isLink(_ path: String) -> Bool {
    (try? FileManager.default.attributesOfItem(atPath: path)[.type] as? FileAttributeType) == .typeSymbolicLink
}

private func resolved(_ path: String) -> String { (path as NSString).resolvingSymlinksInPath }

private func inside(_ a: String, _ b: String) -> Bool { a == b || a.hasPrefix(b.hasSuffix("/") ? b : b + "/") }

/// Every file and folder under a folder with its size (folders 0), by
/// relative path: what a copy is checked against.
private func manifest(_ root: String) -> [String: Int64] {
    var out: [String: Int64] = [:]
    guard let e = FileManager.default.enumerator(atPath: root) else { return out }
    for case let rel as String in e {
        let attrs = e.fileAttributes
        let isFile = attrs?[.type] as? FileAttributeType == .typeRegular
        out[rel] = isFile ? (attrs?[.size] as? NSNumber)?.int64Value ?? 0 : 0
    }
    return out
}

/// Move one file or folder: renamed on one volume; across volumes copied
/// beside the destination, checked, put in place, and the original removed.
private func moveSafely(_ from: String, to: String, copy: Bool) throws {
    let fm = FileManager.default
    if !copy && rename(from, to) == 0 { return }
    guard copy || errno == EXDEV else {
        throw LocationError("could not move \(from) to \(to): \(String(cString: strerror(errno)))")
    }
    let partial = to + ".moving"
    try? fm.removeItem(atPath: partial)
    do {
        try fm.copyItem(atPath: from, toPath: partial)
    } catch {
        try? fm.removeItem(atPath: partial)
        throw LocationError("could not copy \(from) to \(to): \(error.localizedDescription); nothing was moved")
    }
    var isDir: ObjCBool = false
    _ = fm.fileExists(atPath: from, isDirectory: &isDir)
    if isDir.boolValue, manifest(from) != manifest(partial) {
        try? fm.removeItem(atPath: partial)
        throw LocationError("the copy of \(from) differs from it; nothing was moved")
    }
    guard rename(partial, to) == 0 else {
        try? fm.removeItem(atPath: partial)
        throw LocationError("could not put the copy in place at \(to); nothing was moved")
    }
    try fm.removeItem(atPath: from)
}

/// Move the library or the disk into a folder (as `folder/Library` or
/// `folder/Macintosh HD`, the disk's catalog beside it), and keep the new
/// place in the preferences.  `running` names the programs running now,
/// which stop a move; `snapshots` is how many hibernated snapshots there
/// are, which stop it too unless `force`.  `copy` copies as across
/// volumes even on one (for tests).  Returns where it went.
@discardableResult
func moveStorage(_ kind: StorageKind, into folder: String, dataFolder: String, running: [String] = [],
                 snapshots: Int = 0, force: Bool = false, copy: Bool = false) throws -> String {
    let fm = FileManager.default
    let target = expanded(folder)
    let dest = target + "/" + kind.folderName
    let home = storageDefault(kind, dataFolder: dataFolder)
    var prefs = BlueBoxPreferences.read(dataFolder: dataFolder)
    let current = kind == .library ? prefs.libraryPath(dataFolder: dataFolder) : prefs.diskPath(dataFolder: dataFolder)
    // The data folder's link to a moved one is not where it is.
    let source = isLink(current) ? resolved(current) : current
    // (Its place in the data folder is a link to it when it has moved.)
    let destReal = dest == home && isLink(home) ? dest : resolved(dest)
    if destReal == resolved(source) || dest == source {
        throw LocationError("\(kind.label) is in \(target) already")
    }
    if inside(resolved(target), resolved(source)) {
        throw LocationError("\(target) is inside \(kind.label) itself")
    }
    if !running.isEmpty {
        throw LocationError("quit the programs running first (\(running.joined(separator: ", "))): they have files open there")
    }
    if snapshots > 0 && !force {
        throw LocationError("there are \(snapshots) hibernated snapshot\(snapshots == 1 ? "" : "s"), which would resume "
                            + "with \(kind.label)'s old place; resume or delete them first, or move with --force")
    }
    // Back to the data folder: its link there goes first.
    if dest == home && isLink(home) { try fm.removeItem(atPath: home) }
    var isDir: ObjCBool = false
    if fm.fileExists(atPath: dest, isDirectory: &isDir) {
        let empty = isDir.boolValue && ((try? fm.contentsOfDirectory(atPath: dest))?.isEmpty ?? false)
        guard empty else { throw LocationError("\(dest) is there already; choose a folder without one") }
        try fm.removeItem(atPath: dest)
    }
    let companions = kind == .disk ? diskCompanions : []
    let sourceParent = (source as NSString).deletingLastPathComponent
    for c in companions where fm.fileExists(atPath: sourceParent + "/" + c) && fm.fileExists(atPath: target + "/" + c) {
        throw LocationError("\(target) has a \(c) already; choose a folder without one")
    }
    try fm.createDirectory(atPath: target, withIntermediateDirectories: true)
    if fm.fileExists(atPath: source) {
        try moveSafely(source, to: dest, copy: copy)
        for c in companions where fm.fileExists(atPath: sourceParent + "/" + c) {
            try moveSafely(sourceParent + "/" + c, to: target + "/" + c, copy: copy)
        }
    } else {
        try fm.createDirectory(atPath: dest, withIntermediateDirectories: true)
    }
    if kind == .library { prefs.library = dest == home ? nil : dest } else { prefs.disk = dest == home ? nil : dest }
    try prefs.write(dataFolder: dataFolder)
    // The data folder's place links to the new one (made or followed).
    if dest != home {
        if isLink(home) { try? fm.removeItem(atPath: home) }
        if !fm.fileExists(atPath: home) { try? fm.createSymbolicLink(atPath: home, withDestinationPath: dest) }
    }
    return dest
}

/// The programs running now (suspended ones too), by title.
func runningPrograms() -> [String] {
    ProgramRegistry(directory: sharedSupport() + "/Running").entries()
        .filter { $0.state != .hibernated }.map(\.title)
}

/// How many hibernated snapshots there are.
func snapshotCount() -> Int {
    hibernatedFolders().reduce(0) { n, folder in
        let e = FileManager.default.enumerator(atPath: folder)
        var k = 0
        while let rel = e?.nextObject() as? String { if rel.hasSuffix(".bbhib") { k += 1 } }
        return n + k
    }
}

/// bluebox locations [library|disk <folder> [--force]]
func locationsCommand(_ args: [String]) {
    let data = dataFolder()
    guard let first = args.first else {
        for kind in StorageKind.allCases {
            let path = kind == .library ? sharedLibrary() : defaultDisk()
            let moved = path != storageDefault(kind, dataFolder: data)
            print("\(kind.rawValue): \(path)\(moved ? "" : " (in Blue Box's data folder)")")
        }
        return
    }
    guard let kind = StorageKind(rawValue: first), args.count >= 2 else { usage() }
    let rest = Array(args.dropFirst())
    let force = rest.contains("--force")
    let folders = rest.filter { $0 != "--force" }
    guard folders.count == 1 else { usage() }
    if kind == .library, let lib = ProcessInfo.processInfo.environment["BLUEBOX_LIBRARY"], !lib.isEmpty {
        fail("BLUEBOX_LIBRARY names the library (\(lib)); unset it to move Blue Box's own")
    }
    do {
        let dest = try moveStorage(kind, into: folders[0], dataFolder: data, running: runningPrograms(),
                                   snapshots: snapshotCount(), force: force)
        print("\(kind.rawValue): \(dest)")
    } catch {
        fail("\(error)")
    }
}

/// A granted folder as a run mounts it: its path (~ expanded) and the
/// volume's name (the folder's, shortened to HFS's 27 characters and made
/// different from the others'), or the folder as given when it isn't there.
struct GrantedVolume: Equatable {
    var path: String
    var name: String
    var missing: String?
}

/// A list setting's items, trimmed, the empty ones left out (the form
/// keeps a list as typed).
func listItems(_ list: [String]) -> [String] {
    list.map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
}

func grantedVolumes(_ folders: [String]) -> [GrantedVolume] {
    var taken: Set<String> = ["macintosh hd"]
    var out: [GrantedVolume] = []
    for given in listItems(folders) {
        let path = expanded(given)
        var isDir: ObjCBool = false
        guard FileManager.default.fileExists(atPath: path, isDirectory: &isDir), isDir.boolValue else {
            out.append(GrantedVolume(path: path, name: "", missing: given))
            continue
        }
        let base = String((path as NSString).lastPathComponent.replacingOccurrences(of: ":", with: "-").prefix(27))
        var name = base, n = 2
        while taken.contains(name.lowercased()) {
            let suffix = " \(n)"
            name = String(base.prefix(27 - suffix.count)) + suffix
            n += 1
        }
        taken.insert(name.lowercased())
        out.append(GrantedVolume(path: path, name: name))
    }
    return out
}
