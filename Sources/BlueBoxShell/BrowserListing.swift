// The Blue Box Browser's model, shared by macOS's window (AppKit,
// BrowserWindow.swift) and Linux's (GTK 4, BrowserGTK.swift): what a folder
// holds, as the Finder showed it (a classic file with its sidecar is one
// item, a sidecar alone is a file whose data fork is empty, invisible files
// are left out), the places in the sidebar, and the rules the windows
// follow when something is opened, dropped, copied or searched for.  The
// host's own parts (a host file's kind, the mounted volumes, the Trash) are
// asked of AppKit on macOS and of GIO on Linux.

import Foundation
import BlueBoxHost
import ClassicFiles
import ForkStore
import Toolbox
#if canImport(AppKit)
import AppKit
#elseif os(Linux)
import HostGTK
#endif

/// One item of a folder.
struct BrowserItem: Hashable, @unchecked Sendable {
    let path: String
    let name: String
    let isFolder: Bool
    /// A classic file: a sidecar, or forks of its own.
    let isClassic: Bool
    let type: UInt32
    let creator: UInt32
    let flags: UInt16
    /// Data and resource forks together (folders: -1).
    let size: Int
    let resourceSize: Int
    let modified: Date
    let created: Date
    let kind: String
    /// Where its icon was put in its folder (a folder's or a classic
    /// file's Finder information; host files' are the browser's own).
    var location: ClassicPoint? = nil

    var url: URL { URL(fileURLWithPath: path) }
    var label: Int { Int((flags & FinderFlags.labelMask) >> 1) }
    var isAlias: Bool { isClassic && flags & FinderFlags.isAlias != 0 }
    var isApplication: Bool { isClassic && (type == fourCharCode("APPL") || type == fourCharCode("FNDR")) }
    var isPackage: Bool { !isFolder && (path as NSString).pathExtension == "app" }
    var parent: String { (path as NSString).deletingLastPathComponent }

    static func == (a: BrowserItem, b: BrowserItem) -> Bool { a.path == b.path && a.modified == b.modified && a.flags == b.flags && a.size == b.size
        && a.location == b.location }
    func hash(into h: inout Hasher) { h.combine(path) }
}

enum BrowserListing {
    /// Whether the folder can be read at all (macOS keeps the Trash and
    /// some folders private to apps without Full Disk Access).
    static func readable(_ folder: String) -> Bool {
        guard let d = opendir(folder) else { return false }
        closedir(d)
        return true
    }

    /// A folder's items (not sorted).  hidden: dot files and the Finder's
    /// invisible ones too.
    static func items(in folder: String, showHidden: Bool) -> [BrowserItem] {
        let entries = directoryEntries(folder)
        let names = Set(entries.map(\.name))
        var out: [BrowserItem] = []
        for e in entries {
            var name = e.name
            if name.hasPrefix("._") {
                let bare = String(name.dropFirst(2))
                // A sidecar beside its file is part of it; alone, it is the file.
                if bare.isEmpty || names.contains(bare) { continue }
                name = bare
            }
            if !showHidden && (name.hasPrefix(".") || name == "Icon\r") { continue }
            let path = folder == "/" ? "/" + name : folder + "/" + name
            guard let item = item(path, folder: e.isFolder, sidecar: names.contains("._" + name)) else { continue }
            if !showHidden && item.flags & FinderFlags.isInvisible != 0 { continue }
            out.append(item)
        }
        return out
    }

    /// One item; sidecar says whether "._" + its name is beside it (nil:
    /// look).
    static func item(_ path: String, folder: Bool? = nil, sidecar: Bool? = nil) -> BrowserItem? {
        var st = stat(), side = stat()
        let there = stat(path, &st) == 0
        let hasSidecar = sidecar ?? FileManager.default.fileExists(atPath: classicSidecarPath(path))
        guard there || hasSidecar else { return nil }
        let isDir = folder ?? (there && (st.st_mode & S_IFMT) == S_IFDIR)
        let name = (path as NSString).lastPathComponent
        // A file that is only a sidecar has the sidecar's dates.
        let datedPath = there ? path : classicSidecarPath(path)
        let dated = there ? st : (stat(datedPath, &side) == 0 ? side : st)
        let (modified, created) = dates(dated, path: datedPath)
        let package = isDir && isFilePackage(path)
        if isDir && !package {
            let info = ClassicFileOps.folderInfo(path)
            return BrowserItem(path: path, name: name, isFolder: true, isClassic: false, type: 0, creator: 0, flags: info.flags,
                               size: -1, resourceSize: 0, modified: modified, created: created, kind: "Folder",
                               location: info.location.isPlaced ? info.location : nil)
        }
        let dataSize = there ? Int(st.st_size) : 0
        if !package && (hasSidecar || appledouble_has_native(path)) {
            var s = mac_file_summary()
            if appledouble_read_summary(path, hasSidecar, &s) {
                defer { mac_file_summary_free(&s) }
                let fi = withUnsafeBytes(of: s.finder_info) { Array($0) }
                let type = fi[0..<4].reduce(UInt32(0)) { $0 << 8 | UInt32($1) }
                let creator = fi[4..<8].reduce(UInt32(0)) { $0 << 8 | UInt32($1) }
                let flags = UInt16(fi[8]) << 8 | UInt16(fi[9])
                let at = ClassicPoint(v: Int16(bitPattern: UInt16(fi[10]) << 8 | UInt16(fi[11])),
                                      h: Int16(bitPattern: UInt16(fi[12]) << 8 | UInt16(fi[13])))
                if type != 0 || creator != 0 || s.rsrc_len > 0 || flags != 0 {
                    return BrowserItem(path: path, name: name, isFolder: false, isClassic: true, type: type, creator: creator,
                                       flags: flags, size: dataSize + s.rsrc_len, resourceSize: s.rsrc_len,
                                       modified: modified, created: created, kind: classicKind(type: type, flags: flags),
                                       location: at.isPlaced ? at : nil)
                }
            }
        }
        return BrowserItem(path: path, name: name, isFolder: false, isClassic: false, type: 0, creator: 0, flags: 0,
                           size: package ? -1 : dataSize, resourceSize: 0, modified: modified, created: created,
                           kind: hostKind(path))
    }

    /// When it was last changed, and made (where the host keeps that).
    private static func dates(_ st: stat, path: String) -> (modified: Date, created: Date) {
        #if canImport(Darwin)
        return (Date(timeIntervalSince1970: TimeInterval(st.st_mtimespec.tv_sec)),
                Date(timeIntervalSince1970: TimeInterval(st.st_birthtimespec.tv_sec)))
        #else
        let modified = Date(timeIntervalSince1970: TimeInterval(st.st_mtim.tv_sec))
        // stat has no birth time on Linux: statx's, where the file system keeps one.
        #if os(Linux)
        let born = bbbrowser_birth_time(path)
        if born >= 0 { return (modified, Date(timeIntervalSince1970: TimeInterval(born))) }
        #endif
        return (modified, modified)
        #endif
    }

    /// A folder shown as one file (a macOS bundle); Linux has none.
    private static func isFilePackage(_ path: String) -> Bool {
        #if canImport(AppKit)
        return NSWorkspace.shared.isFilePackage(atPath: path)
        #else
        return false
        #endif
    }

    /// A host file's kind, in the host's words.
    static func hostKind(_ path: String) -> String {
        #if canImport(AppKit)
        return (try? URL(fileURLWithPath: path).resourceValues(forKeys: [.localizedTypeDescriptionKey]))?
            .localizedTypeDescription ?? "Document"
        #elseif os(Linux)
        var out = [CChar](repeating: 0, count: 256)
        guard bbbrowser_content_kind(path, &out, out.count) else { return "Document" }
        return String(decoding: out.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
        #else
        return "Document"
        #endif
    }

    /// A classic file's kind, in the Finder's words.
    static func classicKind(type: UInt32, flags: UInt16) -> String {
        if flags & FinderFlags.isAlias != 0 { return "Classic alias" }
        switch fourCCString(type) {
        case "APPL": return "Classic application"
        case "FNDR": return "Classic Finder"
        case "appe": return "Classic background application"
        case "cdev": return "Classic control panel"
        case "INIT": return "Classic extension"
        case "dfil": return "Desk accessory"
        case "FFIL", "ffil", "tfil", "suit": return "Font"
        case "shlb": return "Classic shared library"
        case "TEXT", "ttro": return "Classic text document"
        case "PICT": return "Classic picture"
        case "thme": return "Classic theme"
        default: return "Classic document"
        }
    }

    /// The browser's order: by name, as the Finder sorts (case and digits).
    static func sorted(_ list: [BrowserItem]) -> [BrowserItem] {
        list.sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    /// Everything under root whose name holds text (ignoring case and
    /// diacritics), at most limit items; for a search, off the main thread.
    static func search(_ text: String, under root: String, showHidden: Bool, limit: Int = 2000,
                       cancelled: () -> Bool = { false }) -> [BrowserItem] {
        var found: [BrowserItem] = []
        var folders = [root]
        while let folder = folders.popLast(), found.count < limit, !cancelled() {
            for item in items(in: folder, showHidden: showHidden) {
                if item.name.range(of: text, options: [.caseInsensitive, .diacriticInsensitive]) != nil { found.append(item) }
                if item.isFolder { folders.append(item.path) }
            }
        }
        return found
    }

    /// The status bar's words: how many items, how many selected, and the
    /// space free on the folder's volume.
    static func status(count n: Int, selected: Int, searching: Bool, free: Int64?) -> String {
        var text = selected > 0 ? "\(selected) of \(n) selected" : "\(n) item\(n == 1 ? "" : "s")"
        if searching { text = "\(n) found" + (selected > 0 ? ", \(selected) selected" : "") }
        if let free { text += ", " + ByteCountFormatter.string(fromByteCount: free, countStyle: .file) + " available" }
        return text
    }

    /// The bytes free to the user on the volume the folder is on.
    static func freeSpace(_ folder: String) -> Int64? {
        var fs = statvfs()
        guard statvfs(folder, &fs) == 0 else { return nil }
        return Int64(fs.f_bavail) * Int64(fs.f_frsize)
    }
}

/// The browser's sidebar places.
enum BrowserPlace: Hashable {
    case library, disk, home, volume(name: String, path: String), trash

    var title: String {
        switch self {
        case .library: return "Library"
        case .disk: return "Macintosh HD"
        case .home: return (BrowserPlaces.home as NSString).lastPathComponent
        case .volume(let name, _): return name
        case .trash: return "Trash"
        }
    }
    var path: String {
        switch self {
        case .library: return BrowserPlaces.library
        case .disk: return BrowserPlaces.disk
        case .home: return BrowserPlaces.home
        case .volume(_, let path): return path
        case .trash: return BrowserPlaces.trash
        }
    }
    /// The SF Symbol macOS draws it with.
    var symbol: String {
        switch self {
        case .library: return "books.vertical"
        case .disk: return "internaldrive"
        case .home: return "house"
        case .volume: return "externaldrive"
        case .trash: return "trash"
        }
    }
    /// The freedesktop.org icon GTK draws it with.
    var iconName: String {
        switch self {
        case .library: return "view-app-grid-symbolic"
        case .disk: return "drive-harddisk-symbolic"
        case .home: return "user-home-symbolic"
        case .volume: return "drive-removable-media-symbolic"
        case .trash: return "user-trash-symbolic"
        }
    }
}

enum BrowserPlaces {
    static var library: String { defaultLibrary() }
    static var disk: String { defaultDisk() }
    static var home: String {
        ProcessInfo.processInfo.environment["HOME"] ?? FileManager.default.homeDirectoryForCurrentUser.path
    }
    /// The host's Trash: macOS's ~/.Trash, the freedesktop.org Trash's
    /// files elsewhere (BrowserTrash.swift).
    static var trash: String {
        #if os(macOS)
        return home + "/.Trash"
        #else
        return BrowserTrash.files
        #endif
    }

    /// Volumes Blue Box mounts in its runs: disk images extracted into the
    /// library (folders marked .classic-volume, named by the mark), and the
    /// host's own volumes.
    static func volumes() -> [BrowserPlace] {
        var out: [BrowserPlace] = []
        func look(_ dir: String, depth: Int) {
            for e in directoryEntries(dir) where e.isFolder && !e.name.hasPrefix(".") {
                let path = dir + "/" + e.name
                if let mark = try? String(contentsOfFile: path + "/.classic-volume", encoding: .utf8) {
                    let name = mark.trimmingCharacters(in: .whitespacesAndNewlines)
                    out.append(.volume(name: name.isEmpty ? e.name : name, path: path))
                } else if depth > 0 {
                    look(path, depth: depth - 1)
                }
            }
        }
        look(library, depth: 2)
        #if canImport(AppKit)
        let keys: [URLResourceKey] = [.volumeLocalizedNameKey, .volumeIsBrowsableKey]
        for url in FileManager.default.mountedVolumeURLs(includingResourceValuesForKeys: keys, options: [.skipHiddenVolumes]) ?? [] {
            let v = try? url.resourceValues(forKeys: Set(keys))
            guard v?.volumeIsBrowsable != false else { continue }
            out.append(.volume(name: v?.volumeLocalizedName ?? url.lastPathComponent, path: url.path))
        }
        #elseif os(Linux)
        // The desktop's own list (GIO's mounts: removable disks, network shares).
        var buf = [CChar](repeating: 0, count: 16384)
        if bbbrowser_mounts(&buf, buf.count) {
            let text = String(decoding: buf.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
            for line in text.split(separator: "\n") {
                let parts = line.split(separator: "\t", maxSplits: 1).map(String.init)
                if parts.count == 2 { out.append(.volume(name: parts[0], path: parts[1])) }
            }
        }
        #endif
        return out.sorted { $0.title.localizedStandardCompare($1.title) == .orderedAscending }
    }

    /// The place a path is in (the deepest), for the sidebar's selection.
    static func place(of path: String, among places: [BrowserPlace]) -> BrowserPlace? {
        places.filter { path == $0.path || path.hasPrefix($0.path == "/" ? "/" : $0.path + "/") }
            .max { $0.path.count < $1.path.count }
    }

    /// Where the column view's first column is: the library, Macintosh HD
    /// or the home folder the folder is in (or the disk's top).
    static func columnRoot(for location: String) -> String {
        let places = [library, disk, home]
        return places.filter { location == $0 || location.hasPrefix($0 + "/") }.max { $0.count < $1.count } ?? "/"
    }

    /// The folders the column view shows for a location: its root's, then
    /// each folder down to the location's.
    static func columnFolders(for location: String) -> [String] {
        let root = columnRoot(for: location)
        var out = [root]
        guard location != root else { return out }
        let rest = location.dropFirst(root == "/" ? 1 : root.count + 1)
        var path = root
        for part in rest.split(separator: "/") {
            path = path == "/" ? "/" + part : path + "/" + part
            out.append(path)
        }
        return out
    }
}

/// A type or creator as Get Info takes it: four characters, as MacRoman,
/// shorter ones padded with spaces; empty is none (0); nil when it can't be one.
enum BrowserCodes {
    static func code(_ s: String) -> UInt32? {
        let bytes = macRomanBytes(s, max: 4)
        guard !s.isEmpty else { return 0 }
        guard bytes.count == s.count, bytes.count <= 4 else { return nil }
        return (bytes + [UInt8](repeating: 0x20, count: 4 - bytes.count)).reduce(0) { $0 << 8 | UInt32($1) }
    }
}

/// What opening items does, as the Finder did: a folder is shown (in this
/// window when it is the only item), a classic program runs, classic
/// documents go to their creator's application in Blue Box (all of one
/// application's together), an alias opens its original, and anything
/// else is the host's to open.
enum BrowserOpening {
    enum Step: Equatable {
        /// Show the folder here.
        case show(String)
        /// In a window of its own (one of several folders opened).
        case window(String)
        case program(String)
        case documents([String], application: String)
        /// A classic document no application in Blue Box claims.
        case noApplication(String)
        /// An alias whose original is gone.
        case brokenAlias(String)
        /// A host file or application: the host opens it.
        case host(String)
    }

    static func plan(_ items: [BrowserItem], ops: ClassicFileOps,
                     application: (UInt32) -> String?) -> [Step] {
        var steps: [Step] = []
        var documents: [(app: String, docs: [String])] = []
        for item in items {
            var item = item
            if item.isAlias {
                guard let target = ops.aliasTarget(item.path), let t = BrowserListing.item(target) else {
                    steps.append(.brokenAlias(item.path))
                    continue
                }
                item = t
            }
            if item.isFolder {
                steps.append(items.count == 1 ? .show(item.path) : .window(item.path))
            } else if item.isApplication {
                steps.append(.program(item.path))
            } else if item.isClassic && item.creator != 0 && item.type != 0 {
                if let app = application(item.creator) {
                    if let i = documents.firstIndex(where: { $0.app == app }) {
                        documents[i].docs.append(item.path)
                    } else {
                        documents.append((app, [item.path]))
                    }
                } else {
                    steps.append(.noApplication(item.path))
                }
            } else {
                steps.append(.host(item.path))
            }
        }
        return steps + documents.map { .documents($0.docs, application: $0.app) }
    }
}

/// Where documents opened for a classic program go, as the Finder handed
/// them to an application already open: to the program's run when one is
/// going (resumed first when it is suspended), else to a new run (which
/// resumes a hibernated program's snapshot, or starts it).
enum BrowserDocumentTarget: Equatable {
    case running(pid: Int32, suspended: Bool)
    case newRun

    static func of(_ program: String, registry: ProgramRegistry) -> BrowserDocumentTarget {
        guard let entry = registry.entry(for: program) else { return .newRun }
        return .running(pid: entry.pid, suspended: entry.state == .suspended)
    }
}

extension BrowserListing {
    /// Each item's place in the icon view, nil for one the grid places:
    /// where it was put (a folder's or classic file's Finder information,
    /// else host, the browser's own list of host files' places by name).
    /// Search results come from many folders: the grid alone.
    static func iconPlaces(_ items: [BrowserItem], in location: String, host: [String: ClassicPoint]) -> [CGPoint?] {
        items.map { item in
            guard item.parent == location, let p = item.location ?? host[item.name] else { return nil }
            return IconGrid.point(p)
        }
    }

    /// View › Clean Up (byName: Clean Up By Name, every place forgotten):
    /// the places to keep for the items that moved (nil: forgotten), and
    /// the view's places after.
    static func cleanUp(_ paths: [String], placed: [CGPoint?], width: CGFloat,
                        byName: Bool) -> (moves: [(String, ClassicPoint?)], placed: [CGPoint?]) {
        let tidy = byName ? placed.map { _ in nil } : IconGrid.cleanUp(placed, width: width)
        var moves: [(String, ClassicPoint?)] = []
        for (i, p) in tidy.enumerated() where p != placed[i] && paths.indices.contains(i) {
            moves.append((paths[i], p.map(IconGrid.classic)))
        }
        return (moves, tidy.map { $0.map { IconGrid.point(IconGrid.classic($0)) } })
    }
}

/// Dropping items into a folder: the Trash takes them as Move to Trash;
/// elsewhere they move on the same volume and are copied across volumes
/// (or when the person asks for a copy), and never into themselves.
enum BrowserDrop {
    enum Operation: Equatable { case none, copy, move, trash }

    static func operation(_ sources: [String], into folder: String, trash: String, canMove: Bool = true,
                          wantsCopy: Bool = false) -> Operation {
        guard !sources.isEmpty else { return .none }
        guard folder == trash || access(folder, W_OK) == 0 else { return .none }
        for s in sources where folder == s || folder.hasPrefix(s + "/") { return .none }
        if folder == trash { return canMove ? .trash : .none }
        if !canMove || wantsCopy { return .copy }
        return sources.allSatisfy { sameVolume($0, folder) } ? .move : .copy
    }

    static func sameVolume(_ a: String, _ b: String) -> Bool {
        var sa = stat(), sb = stat()
        return stat(a, &sa) == 0 && stat(b, &sb) == 0 && sa.st_dev == sb.st_dev
    }

    /// The paths a drag or the clipboard brought, with a sidecar whose file
    /// came too left out (it goes with its file), each once.
    static func sources(_ paths: [String]) -> [String] {
        let set = Set(paths)
        var seen = Set<String>()
        return paths.filter { p in
            let name = (p as NSString).lastPathComponent
            if name.hasPrefix("._"),
               set.contains((p as NSString).deletingLastPathComponent + "/" + String(name.dropFirst(2))) { return false }
            return seen.insert(p).inserted
        }
    }
}

/// Copying or moving items into a folder, a name already there asked
/// about first (Keep Both, Stop or Replace, as the Finder asks).
enum BrowserTransfer {
    struct Step: Equatable {
        var source: String
        var name: String
        /// What is there under the name goes to the Trash first.
        var replace = false
    }

    enum Answer { case keepBoth, stop, replace }

    /// The steps, each name taken asked about (stop: none at all).
    static func plan(_ paths: [String], into folder: String, move: Bool, ops: ClassicFileOps,
                     ask: (_ name: String) -> Answer) -> [Step] {
        var plan: [Step] = []
        for src in paths {
            let name = (src as NSString).lastPathComponent
            let dest = folder + "/" + name
            if move && (src as NSString).deletingLastPathComponent == folder { continue }
            if ops.exists(dest) && dest != src {
                switch ask(name) {
                case .keepBoth: plan.append(Step(source: src, name: ops.freeName(name, in: folder, copy: !move)))
                case .replace: plan.append(Step(source: src, name: name, replace: true))
                case .stop: return []
                }
            } else {
                plan.append(Step(source: src, name: (src == dest && !move) ? ops.freeName(name, in: folder, copy: true) : name))
            }
        }
        return plan
    }

    /// The names already taken in the folder, which plan would ask about.
    static func conflicts(_ paths: [String], into folder: String, move: Bool, ops: ClassicFileOps) -> [String] {
        paths.filter { src in
            let dest = folder + "/" + (src as NSString).lastPathComponent
            return !(move && (src as NSString).deletingLastPathComponent == folder) && ops.exists(dest) && dest != src
        }.map { ($0 as NSString).lastPathComponent }
    }

    /// Done, on the operations' thread; what was made, in order.
    static func perform(_ steps: [Step], into folder: String, move: Bool, ops: ClassicFileOps,
                        trash: (URL) throws -> URL = BrowserTrash.move) throws -> [String] {
        var made: [String] = []
        for step in steps {
            if step.replace { _ = try ops.moveToTrash(folder + "/" + step.name, trash: trash) }
            made.append(move ? try ops.move(step.source, into: folder, name: step.name)
                             : try ops.copy(step.source, into: folder, name: step.name))
        }
        return made
    }
}
