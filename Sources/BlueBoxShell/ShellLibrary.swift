// The shell's model, the same on macOS and Linux: what the library and the
// classic Mac's disk hold (the applications and the System Folder's items
// the sidebar lists, as a tree of their folders), the sidebar's search and
// importing into the library.  macOS's shell (Shell.swift, SwiftUI) and
// Linux's (ShellGTK.swift, GTK 4) are each built from it; the settings
// form's fields are in SettingsFields.swift.

import Foundation
import BlueBoxHost
import ClassicFiles

/// An application the shell can launch.
struct ShellApp: Identifiable, Hashable {
    let path: String
    let place: String        /* "Library" or "Macintosh HD" */
    let folder: String       /* the folder it is in, relative to its place */
    let architecture: String
    let creator: UInt32
    /// Its file type: an application, or a control panel, background
    /// application or desk accessory, which run as programs too.
    var type: UInt32 = fourCCValue("APPL")
    var id: String { path }
    var name: String { (path as NSString).lastPathComponent }
    /// What it is, in words, when it isn't an application.
    var kind: String? { programKind(fourCCString(type)) }
}

/// What a program that isn't an application is, in words (nil for one).
func programKind(_ type: String) -> String? {
    switch type {
    case "cdev", "APPC": return "control panel"
    case "appe": return "background application"
    case "dfil": return "desk accessory"
    default: return nil
    }
}

/// Something an installer put in the classic System Folder.
struct SystemItem: Identifiable, Hashable {
    let path: String
    let folder: String /* Control Panels, Extensions ... */
    let type: String
    let creator: String
    let architecture: String
    /// What it does here, when there is more to say than its kind: an
    /// extension's kind (startup code, a shared library ...), what a
    /// Startup Item opens.
    var detail: String?
    /// An extension with startup code, which loads when asked.
    var loadable = false
    var id: String { path }
    var name: String { (path as NSString).lastPathComponent }
    var isApplication: Bool { type == "APPL" || type == "FNDR" }
    /// Whether it opens as a run of its own: an application, a control
    /// panel, a background application or a desk accessory.
    var isLaunchable: Bool { runsAloneTypes.contains(fourCCValue(type)) }
    /// What it is, in words.
    var kind: String {
        switch type {
        case "APPL": return "application"
        case "FNDR": return "the Finder"
        case "cdev", "APPC": return "control panel"
        case "INIT": return "extension"
        case "appe": return "background application"
        case "FFIL", "tfil": return "font suitcase"
        case "ffil": return "font"
        case "PRER", "PRES": return "printer driver"
        case "RDEV": return "Chooser extension"
        case "thng": return "component"
        case "shlb": return "shared library"
        case "dfil": return "desk accessory"
        default: return "\(type) file"
        }
    }
}

/// What a Startup Item does as the shell starts, in words.
func startupDetail(_ item: StartupItem) -> String {
    guard let program = item.program else { return "passed over: " + (item.skipped ?? "") }
    let name = (program as NSString).lastPathComponent
    return item.documents.isEmpty ? (program == item.path ? "opens at startup" : "opens \(name) at startup")
        : "opens with \(name) at startup"
}

/// What the System Folder page says first, in both shells.
let systemFolderIntro = "What installers have put in the classic Mac's System Folder. Applications, control panels, "
    + "background applications and desk accessories launch here, each in a run of its own. Extensions with startup "
    + "code load at every launch when switched on; the others are found by the programs that use them. Startup Items "
    + "can open as Blue Box starts."

/// The System Folder's folders the shell shows and watches.
let watchedSystemFolders = ["Apple Menu Items", "Control Panels", "Extensions", "Startup Items", "Fonts"]

/// A sidebar entry: the defaults, the System Folder, or one application.
/// The sidebar's tree: a folder, or an application.
struct ShellNode: Identifiable, Hashable {
    let id: String
    let name: String
    var app: ShellApp?
    var children: [ShellNode]? /* nil for an application */
    /// A folder's place and its path there (the outer folder of a joined
    /// label such as "Journeyman.toast_.zip/Journeyman").
    var place = ""
    var folder = ""
    /// A folder's applications, at any depth (for its menu, without
    /// searching the whole library).
    var paths: [String] = []
}

/// The applications a sidebar search finds: those whose folder and name
/// hold every word of the search, ignoring case and diacritics.  An empty
/// search finds them all.
func shellSearch(_ apps: [ShellApp], _ text: String) -> [ShellApp] {
    let words = text.split(whereSeparator: \.isWhitespace)
    guard !words.isEmpty else { return apps }
    return apps.filter { app in
        let whole = app.folder + "/" + app.name
        return words.allSatisfy { whole.range(of: $0, options: [.caseInsensitive, .diacriticInsensitive]) != nil }
    }
}

/// The applications of one place as their folders hold them.  A folder that
/// holds only one application is that application; a folder that holds
/// only one folder joins it ("Journeyman.toast_.zip/Journeyman").
func shellTree(_ apps: [ShellApp], prefix: String = "") -> [ShellNode] {
    var folders: [String: [ShellApp]] = [:]
    var nodes: [ShellNode] = []
    for app in apps {
        let rest = prefix.isEmpty ? app.folder : String(app.folder.dropFirst(prefix.count + 1))
        if rest.isEmpty {
            nodes.append(ShellNode(id: app.path, name: app.name, app: app, children: nil))
        } else {
            let first = String(rest.split(separator: "/", maxSplits: 1)[0])
            folders[first, default: []].append(app)
        }
    }
    var folderNodes: [ShellNode] = []
    for (name, inside) in folders {
        let path = prefix.isEmpty ? name : prefix + "/" + name
        var label = name
        var children = shellTree(inside, prefix: path)
        while children.count == 1, let only = children.first, only.app == nil, let deeper = only.children {
            label += "/" + only.name
            children = deeper
        }
        if children.count == 1, let only = children.first, only.app != nil {
            folderNodes.append(only)
        } else {
            let place = inside.first?.place ?? ""
            folderNodes.append(ShellNode(id: "folder:" + place + "/" + path, name: label, app: nil,
                                         children: children, place: place, folder: path, paths: inside.map(\.path)))
        }
    }
    let byName: (ShellNode, ShellNode) -> Bool = { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    return folderNodes.filter { $0.app == nil }.sorted(by: byName)
        + (nodes + folderNodes.filter { $0.app != nil }).sorted(by: byName)
}


/// What the library and the disk hold, as the sidebar lists them.
struct ShellContents: Sendable {
    var apps: [ShellApp] = []
    var themes: [String] = []
    var systemItems: [SystemItem] = []
    /// The After Dark modules (ADgm, A4gm) in the library and on the disk,
    /// by name: what Linux's shell runs as a screen saver.
    var modules: [ShellApp] = []

    /// The sidebar's places and their trees for a search.
    static func places(_ apps: [ShellApp], query: String) -> [(place: String, nodes: [ShellNode])] {
        let found = shellSearch(apps, query)
        return ["Library", "Macintosh HD"].compactMap { place -> (place: String, nodes: [ShellNode])? in
            let here = found.filter { $0.place == place }
            return here.isEmpty ? nil : (place, shellTree(here))
        }
    }

    /// Scan the library and the disk (a library with CDs in it takes
    /// seconds to read when its files aren't in memory: the shells call
    /// this away from their main threads).
    static func read(library: String, systemFolder: String, disk: String = defaultDisk()) -> ShellContents {
        var found: [ShellApp] = []
        // The library is read once (it may hold CDs): its applications and
        // its themes.  Theme archives (Kaleidoscope schemes) often carry an
        // application of their own; their entries are themes, not
        // applications to list.
        let libraryFiles = FileManager.default.fileExists(atPath: library) ? scan(library) : []
        let themePaths = libraryFiles.filter(\.isTheme).map(\.path)
        let themeEntries = Set(themePaths.map { String($0.dropFirst(library.count + 1)).split(separator: "/").first.map(String.init) ?? "" })
        var modules: [ShellApp] = []
        let moduleTypes = [fourCCValue("ADgm"), fourCCValue("A4gm")]
        for (root, place) in [(library, "Library"), (disk, "Macintosh HD")] {
            guard FileManager.default.fileExists(atPath: root) else { continue }
            let files = root == library ? libraryFiles : scan(root)
            for m in files where moduleTypes.contains(m.type) {
                modules.append(ShellApp(path: m.path, place: place,
                                        folder: (String(m.path.dropFirst(root.count + 1)) as NSString).deletingLastPathComponent,
                                        architecture: m.architecture, creator: m.creator))
            }
            for a in files.filter({ $0.runsAlone }) {
                let rel = String(a.path.dropFirst(root.count + 1))
                if rel.hasPrefix("System Folder/") && !rel.hasPrefix("System Folder/Apple Menu Items/") && !a.isFinder {
                    continue
                }
                // A System Folder's control panels and background
                // applications (a Mac OS CD's, a disk image's) belong to
                // that system, not the library's programs.
                if !a.isLaunchable && (rel.hasPrefix("System Folder/") || rel.contains("/System Folder/")) {
                    continue
                }
                if place == "Library", let entry = rel.split(separator: "/").first, themeEntries.contains(String(entry)) {
                    continue
                }
                found.append(ShellApp(path: a.path, place: place, folder: (rel as NSString).deletingLastPathComponent,
                                      architecture: a.architecture, creator: a.creator, type: a.type))
            }
        }
        var contents = ShellContents()
        contents.apps = found.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
        contents.themes = themePaths.map { ($0 as NSString).lastPathComponent }.sorted()
        contents.modules = modules.sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
        var items: [SystemItem] = []
        let extensions = Dictionary(startupFolders.flatMap { extensionItems(systemFolder: systemFolder, in: $0) }
            .map { ($0.path, $0) }) { a, _ in a }
        // (The applications by creator only when a Startup Item is a document.)
        var index: ClassicApplicationIndex?
        let startup = Dictionary(startupItems(systemFolder: systemFolder, disk: disk, applications: { creator in
            if index == nil { index = ClassicApplicationIndex(roots: [library, disk]) }
            return index?.applications(creator: creator) ?? []
        }).map { ($0.path, $0) }) { a, _ in a }
        for folder in watchedSystemFolders {
            let root = systemFolder + "/" + folder
            guard FileManager.default.fileExists(atPath: root) else { continue }
            for f in scan(root) {
                var item = SystemItem(path: f.path, folder: folder, type: fourCCString(f.type),
                                      creator: fourCCString(f.creator), architecture: f.architecture)
                if let e = extensions[f.path] {
                    if folder == "Extensions" { item.detail = e.kind.rawValue }
                    item.loadable = e.loadable
                }
                if let s = startup[f.path] { item.detail = startupDetail(s) }
                items.append(item)
            }
        }
        contents.systemItems = items.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
        return contents
    }
}

// MARK: Moving to the Trash

/// A sidebar folder on disk: in the library or on the classic disk.
func shellFolderPath(_ node: ShellNode, library: String, disk: String) -> String? {
    guard node.app == nil, !node.folder.isEmpty else { return nil }
    return (node.place == "Library" ? library : disk) + "/" + node.folder
}

/// The applications in a sidebar folder, at any depth.
func shellApps(_ apps: [ShellApp], in node: ShellNode) -> [ShellApp] {
    apps.filter { $0.place == node.place && ($0.folder == node.folder || $0.folder.hasPrefix(node.folder + "/")) }
}

/// Whether a folder may go to the Trash: one inside the library or on the
/// classic disk, never a place itself nor the disk's System Folder.
func shellCanTrash(_ node: ShellNode, library: String, disk: String) -> Bool {
    let parts = node.folder.split(separator: "/")
    guard shellFolderPath(node, library: library, disk: disk) != nil, ["Library", "Macintosh HD"].contains(node.place),
          !parts.isEmpty, !parts.contains(where: { $0 == "." || $0 == ".." }) else { return false }
    return !(node.place == "Macintosh HD" && parts[0] == "System Folder")
}

/// A file or folder and its AppleDouble sidecar, those that are there,
/// moved to the Trash by `trash`: whether any went, and a line for each
/// that could not.
func shellTrash(_ path: String, trash: (String) throws -> Void) -> (trashed: Bool, failures: [String]) {
    var trashed = false
    var failures: [String] = []
    for p in [path, sidecarPath(path)] where FileManager.default.fileExists(atPath: p) {
        do {
            try trash(p)
            trashed = true
        } catch {
            failures.append("Could not move \((p as NSString).lastPathComponent) to the Trash: \(error.localizedDescription)")
        }
    }
    return (trashed, failures)
}

/// An application's settings changed in a shell's form: kept under its key
/// (none once nothing is set) and written to the library's Settings.json,
/// which `bluebox run` reads.
func storeSettings(_ new: AppSettings, key: String, in all: inout [String: AppSettings], library: String) {
    all[key] = new.isEmpty ? nil : new
    saveSettings(all, library: library)
}

/// One file imported into the library (Ingest), as a shell says how it
/// went: its library entry, or why it could not be imported, and the line
/// for the window's status bar.
func shellImport(_ path: String, library: String, force: Bool = false) -> (entry: String?, error: String?, message: String) {
    let name = (path as NSString).lastPathComponent
    do {
        let (made, notes) = try ingest(path, library: library, force: force)
        return (made, nil, "Imported \(name) as \((made as NSString).lastPathComponent)"
                    + (notes.isEmpty ? "" : " (\(notes.joined(separator: "; ")))"))
    } catch {
        return (nil, "\(error)", "Could not import \(name): \(error)")
    }
}

/// What the import panels ask for, in words.
let shellImportPrompt = "Choose archives (.sit, .sea, .cpt, .hqx, .bin) or disk images (.img, .dsk, .toast, .iso) to import"

/// The host's network interfaces with an IPv4 address (what LocalTalk over
/// UDP's multicast can use), loopback left out.
struct NetworkInterface {
    let name: String
    let address: String
    var label: String { "\(name) (\(address))" }

    static func all() -> [NetworkInterface] {
        var list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0, let first = list else { return [] }
        defer { freeifaddrs(list) }
        var out = [NetworkInterface]()
        for p in sequence(first: first, next: { $0.pointee.ifa_next }) {
            let i = p.pointee
            guard let sa = i.ifa_addr, Int32(sa.pointee.sa_family) == AF_INET,
                  i.ifa_flags & UInt32(IFF_LOOPBACK) == 0, i.ifa_flags & UInt32(IFF_UP) != 0 else { continue }
            var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            getnameinfo(sa, socklen_t(MemoryLayout<sockaddr_in>.size), &host, socklen_t(host.count), nil, 0, NI_NUMERICHOST)
            let name = String(cString: i.ifa_name)
            if !out.contains(where: { $0.name == name }) {
                let bytes = host.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }
                out.append(NetworkInterface(name: name, address: String(decoding: bytes, as: UTF8.self)))
            }
        }
        return out
    }
}

/// The host's serial devices: macOS's /dev/cu.*, Linux's USB and built-in
/// ports.
func hostSerialDevices() -> [String] {
    let names = (try? FileManager.default.contentsOfDirectory(atPath: "/dev")) ?? []
    #if os(Linux)
    return names.filter { $0.hasPrefix("ttyUSB") || $0.hasPrefix("ttyACM") || $0.hasPrefix("ttyS") }
        .map { "/dev/" + $0 }.sorted()
    #else
    return names.filter { $0.hasPrefix("cu.") }.map { "/dev/" + $0 }.sorted()
    #endif
}

/// A path with the home folder as ~ (NSString's abbreviatingWithTildeInPath,
/// which Linux's Foundation lacks).
func abbreviatingHome(_ path: String) -> String {
    #if canImport(Darwin)
    return (path as NSString).abbreviatingWithTildeInPath
    #else
    let home = ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory()
    guard !home.isEmpty, home != "/" else { return path }
    if path == home { return "~" }
    return path.hasPrefix(home + "/") ? "~" + path.dropFirst(home.count) : path
    #endif
}

// MARK: Why a run ended

/// What a run the shell started writes to its standard error, passed on to
/// the shell's own and its last lines kept, so that a run that ends badly
/// is explained in words (runEndedMessage) and not only by its status.
final class RunOutput: @unchecked Sendable {
    private let lock = NSLock()
    private var partial = ""
    private var said: String? /* the last "bluebox: ..." or "stopped: ..." line */
    private var last: String? /* the last line of any kind but the toolkit's noise */

    func take(_ data: Data) {
        let text = String(decoding: data, as: UTF8.self)
        lock.lock()
        defer { lock.unlock() }
        partial += text
        var lines = partial.components(separatedBy: "\n")
        partial = lines.removeLast()
        for raw in lines {
            let line = raw.trimmingCharacters(in: .whitespaces)
            guard !line.isEmpty, !Self.isNoise(line) else { continue }
            last = line
            if line.hasPrefix("bluebox: ") || line.hasPrefix("stopped: ") { said = line }
        }
    }

    /// The line that best says why it ended.
    var reason: String? {
        lock.lock()
        defer { lock.unlock() }
        return said ?? last
    }

    /// GTK's, GLib's and Mesa's warnings, which say nothing of the program.
    static func isNoise(_ line: String) -> Bool {
        (line.hasPrefix("(") && line.contains("-WARNING **")) || line.hasPrefix("libEGL ") || line.hasPrefix("MESA")
            || line.hasPrefix("Gtk-") || line.hasPrefix("Gdk-") || line.hasPrefix("GLib-")
    }
}

/// What the shell says when a run it started ends: nothing for a normal
/// end; otherwise its last words (a `fail`'s "bluebox: ..." message or the
/// machine's "stopped: ..." reason), else its status or signal.
func runEndedMessage(_ name: String, status: Int32, signalled: Bool, reason: String?) -> String? {
    guard status != 0 else { return nil }
    guard var line = reason, !line.isEmpty else {
        return signalled ? "\(name) crashed (signal \(status))" : "\(name) ended with status \(status)"
    }
    if line.hasPrefix("bluebox: ") { line.removeFirst("bluebox: ".count) }
    if signalled { return "\(name) crashed (signal \(status)): \(line)" }
    if line.hasPrefix("stopped: ") { return "\(name) stopped: " + line.dropFirst("stopped: ".count) }
    return "\(name) could not run: \(line)"
}
