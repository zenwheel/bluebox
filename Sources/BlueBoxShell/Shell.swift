// The Blue Box shell (bluebox shell): one window that is the home of the
// environment.  A sidebar lists the default settings and every application
// in the library and on the classic Mac's disk; an application's page
// launches it (its own `bluebox run` process, as from the command line)
// and holds its settings.  Archives dropped on the window are imported.
//
// Settings live in the library's Settings.json (Settings.swift), which
// `bluebox run` reads; each control here edits one field of AppSettings,
// so a new option is a field there and a control in SettingsForm.

#if canImport(AppKit)
import AppKit
import BlueBoxHost
import SwiftUI
#if canImport(Sparkle)
import Sparkle
#endif

/// An application the shell can launch.
struct ShellApp: Identifiable, Hashable {
    let path: String
    let place: String        /* "Library" or "Macintosh HD" */
    let folder: String       /* the folder it is in, relative to its place */
    let architecture: String
    let creator: UInt32
    var id: String { path }
    var name: String { (path as NSString).lastPathComponent }
}

/// Something an installer put in the classic System Folder.
struct SystemItem: Identifiable, Hashable {
    let path: String
    let folder: String /* Control Panels, Extensions ... */
    let type: String
    let creator: String
    let architecture: String
    var id: String { path }
    var name: String { (path as NSString).lastPathComponent }
    var isApplication: Bool { type == "APPL" || type == "FNDR" }
    /// What it is, in words.
    var kind: String {
        switch type {
        case "APPL": return "application"
        case "FNDR": return "the Finder"
        case "cdev": return "control panel"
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

/// The tree's rows: folders that open and close (remembered; all open
/// while searching) and can be moved to the Trash, and applications tagged
/// for the sidebar's selection.
struct ShellNodeRows: View {
    @ObservedObject var model: ShellModel
    let nodes: [ShellNode]
    var searching = false
    /// The folder whose Move to Trash is being confirmed.
    @Binding var trashing: ShellNode?

    var body: some View {
        ForEach(nodes) { node in
            if let app = node.app {
                HStack {
                    Image(nsImage: model.icon(app)).resizable().interpolation(.none)
                        .frame(width: 16, height: 16)
                    Text(app.name)
                    if model.states.isSuspended(app.path) {
                        Image(systemName: "pause.circle.fill").font(.caption2).foregroundStyle(.orange).help("Suspended")
                    } else if model.states.isRunning(app.path) {
                        Circle().fill(Color.green).frame(width: 6, height: 6).help("Running")
                    } else if let label = model.hibernationLabel(app.path) {
                        Image(systemName: "moon.zzz.fill").font(.caption2).foregroundStyle(.indigo).help(label)
                    }
                }
                .help(app.folder.isEmpty ? app.name : app.folder + "/" + app.name)
                .tag(ShellItem.app(app))
            } else {
                // While searching, folders start open and close for this
                // search only: the outline must always be told what it shows
                // (refusing a collapse left it collapsing rows SwiftUI still
                // had open, and the shell crashed).
                DisclosureGroup(isExpanded: Binding(
                    get: { searching ? !model.searchCollapsed.contains(node.id) : model.expanded.contains(node.id) },
                    set: { open in
                        if searching {
                            if open { model.searchCollapsed.remove(node.id) } else { model.searchCollapsed.insert(node.id) }
                        } else if open {
                            model.expanded.insert(node.id)
                        } else {
                            model.expanded.remove(node.id)
                        }
                    })) {
                    ShellNodeRows(model: model, nodes: node.children ?? [], searching: searching, trashing: $trashing)
                } label: {
                    Label(node.name, systemImage: "folder").lineLimit(1)
                        .contextMenu {
                            let running = node.paths.contains { model.states.isRunning($0) }
                            Button("Move to Trash…") { trashing = node }
                                .disabled(running || !model.canTrash(node))
                                .help(running ? "Quit its applications first" : "Move the whole folder to the Trash")
                            Button("Show in Finder") {
                                if let path = model.folderPath(node) {
                                    NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
                                }
                            }
                        }
                }
            }
        }
    }
}

enum ShellItem: Hashable {
    case defaults
    case systemFolder
    case app(ShellApp)
}

@MainActor final class ShellModel: ObservableObject {
    @Published var apps: [ShellApp] = [] {
        didSet { sidebarCache = nil }
    }
    /// Folders closed during the current search.
    @Published var searchCollapsed: Set<String> = []
    /// The sidebar's open folders, kept between runs.
    @Published var expanded: Set<String> = Set(UserDefaults.standard.stringArray(forKey: "expanded") ?? []) {
        didSet { UserDefaults.standard.set(Array(expanded), forKey: "expanded") }
    }
    @Published var themes: [String] = []
    /// The host's printers, for the settings pages' printing choice, kept
    /// current while the shell runs (refreshHostPrinters()).
    @Published private(set) var hostPrinters: [String] = []
    private var printersWatch: DispatchSourceFileSystemObject?
    private var printersRefresh: DispatchWorkItem?
    private var printersReading = false
    private var printersAgain = false
    @Published var importing: [String] = []
    @Published var messages: [String] = []
    @Published var settings: [String: AppSettings] = [:]
    @Published var systemItems: [SystemItem] = []
    @Published var running: [String: Process] = [:] /* by application path */
    /// The running programs' process IDs, and which are suspended: the
    /// registry's, and the children just launched.
    @Published var states = ProgramStates()
    /// The application Export as App… is showing its options for.
    @Published var exporting: ShellApp?
    /// Each hibernated program's snapshot: whether it resumes here.
    @Published private(set) var snapshotStatus: [String: SnapshotStatus] = [:]
    let registry = defaultRegistry()
    private var registryWatch: DispatchSourceFileSystemObject?
    /// Each registered process, watched for its end (a crash leaves its
    /// entry, which the next reading removes).
    private var exitWatches: [Int32: DispatchSourceProcess] = [:]
    /// Recently launched applications (paths saved before the rename from
    /// Classic follow the moved data folder).
    @Published var recent: [String] = (UserDefaults.standard.stringArray(forKey: "recent") ?? [])
        .map { $0.replacingOccurrences(of: "/Application Support/Classic/", with: "/Application Support/Blue Box/") }
        .filter { FileManager.default.fileExists(atPath: $0) }
    private var watchers: [DispatchSourceFileSystemObject] = []
    private var iconCache: [String: NSImage] = [:]
    private var iconsLoading: Set<String> = []
    private var iconsPublishPending = false
    /// Bumped when icons have arrived, so the rows showing them redraw.
    @Published private(set) var iconsVersion = 0
    private var sidebarCache: (query: String, places: [(place: String, nodes: [ShellNode])])?
    let library = defaultLibrary()
    private static let genericIcon = NSImage(systemSymbolName: "app", accessibilityDescription: nil) ?? NSImage()

    /// An application's own Finder icon (from its bundle), or a generic one
    /// while it is read: off the main thread, as reading a few hundred
    /// resource forks when a search opens every folder stalled typing.
    func icon(_ app: ShellApp) -> NSImage {
        if let cached = iconCache[app.path] { return cached }
        if iconsLoading.insert(app.path).inserted {
            let path = app.path
            DispatchQueue.global(qos: .userInitiated).async {
                let image = dockImage(finderBundle(applicationAt: path).appIcons)
                DispatchQueue.main.async {
                    MainActor.assumeIsolated {
                        self.iconCache[path] = image ?? Self.genericIcon
                        self.iconsLoading.remove(path)
                        // One redraw for a batch of icons, not one each.
                        if !self.iconsPublishPending {
                            self.iconsPublishPending = true
                            DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) {
                                MainActor.assumeIsolated {
                                    self.iconsPublishPending = false
                                    self.iconsVersion += 1
                                }
                            }
                        }
                    }
                }
            }
        }
        return Self.genericIcon
    }

    /// The sidebar's places and their trees for a search, built once per
    /// search and library rather than on every redraw.
    func sidebar(_ query: String) -> [(place: String, nodes: [ShellNode])] {
        if let cache = sidebarCache, cache.query == query { return cache.places }
        let found = shellSearch(apps, query)
        let places = ["Library", "Macintosh HD"].compactMap { place -> (place: String, nodes: [ShellNode])? in
            let here = found.filter { $0.place == place }
            return here.isEmpty ? nil : (place, shellTree(here))
        }
        sidebarCache = (query, places)
        return places
    }

    init() {
        refreshInBackground()
        watchHostPrinters()
        watchSystemFolder()
        watchRegistry()
        watchSuspensions()
        watchFrontRequests()
    }

    /// The printers are read again when CUPS's queues change (it rewrites
    /// printers.conf in /etc/cups), when the print system says its list
    /// changed, when the shell comes to the front (AirPrint printers come
    /// and go on the network without either) and when a settings page shows.
    private func watchHostPrinters() {
        refreshHostPrinters(after: 0)
        let fd = open("/etc/cups", O_EVTONLY)
        if fd >= 0 {
            let source = DispatchSource.makeFileSystemObjectSource(fileDescriptor: fd, eventMask: [.write, .rename, .delete],
                                                                   queue: .main)
            source.setEventHandler { [weak self] in MainActor.assumeIsolated { self?.refreshHostPrinters() } }
            source.setCancelHandler { close(fd) }
            source.resume()
            printersWatch = source
        }
        let changed = Notification.Name("com.apple.printerListChange")
        DistributedNotificationCenter.default().addObserver(forName: changed, object: nil, queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.refreshHostPrinters() }
        }
        NotificationCenter.default.addObserver(forName: NSApplication.didBecomeActiveNotification, object: nil,
                                               queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.refreshHostPrinters() }
        }
    }

    /// Read the printers again, once for a burst of requests, off the main
    /// thread: lpstat can take a while, and waiting for it there inside
    /// SwiftUI's update left the sidebar no longer following light and
    /// dark mode.
    func refreshHostPrinters(after delay: Double = 0.3) {
        printersRefresh?.cancel()
        let work = DispatchWorkItem { [weak self] in
            MainActor.assumeIsolated { self?.readHostPrinters() }
        }
        printersRefresh = work
        DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: work)
    }

    private func readHostPrinters() {
        // One reading at a time; a request during it reads again after.
        guard !printersReading else { printersAgain = true; return }
        printersReading = true
        DispatchQueue.global(qos: .utility).async {
            let names = hostPrinterNames()
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    if names != self.hostPrinters { self.hostPrinters = names }
                    self.printersReading = false
                    if self.printersAgain {
                        self.printersAgain = false
                        self.readHostPrinters()
                    }
                }
            }
        }
    }

    /// A program of the shell's whose window came up behind the others.
    private func watchFrontRequests() {
        DistributedNotificationCenter.default().addObserver(forName: FrontNotice.request, object: nil,
                                                            queue: .main) { [weak self] note in
            guard let object = note.object as? String, let pid = Int32(object) else { return }
            MainActor.assumeIsolated {
                guard let self, self.states.pids.values.contains(pid) || self.running.values.contains(where: {
                    $0.processIdentifier == pid
                }) else { return }
                bringToFront(pid: pid)
            }
        }
    }

    // MARK: Suspending and resuming

    /// The programs say when they are suspended or resumed (from their own
    /// menus too), having written it in the registry first; a program
    /// ending, however it ends, is neither.
    private func watchSuspensions() {
        DistributedNotificationCenter.default().addObserver(forName: SuspendNotice.state, object: nil,
                                                            queue: .main) { [weak self] note in
            guard let (pid, suspended) = SuspendNotice.parse(note) else { return }
            MainActor.assumeIsolated {
                self?.readRegistry()
                self?.states.noted(pid: pid, suspended: suspended)
            }
        }
    }

    /// The registry's folder changes as programs start, change and end,
    /// wherever they were started.
    private func watchRegistry() {
        try? FileManager.default.createDirectory(atPath: registry.directory, withIntermediateDirectories: true)
        readRegistry()
        let fd = open(registry.directory, O_EVTONLY)
        guard fd >= 0 else { return }
        let source = DispatchSource.makeFileSystemObjectSource(fileDescriptor: fd, eventMask: [.write, .rename, .delete],
                                                               queue: .main)
        source.setEventHandler { [weak self] in MainActor.assumeIsolated { self?.readRegistry() } }
        source.setCancelHandler { close(fd) }
        source.resume()
        registryWatch = source
    }

    func readRegistry() {
        let entries = registry.entries()
        states.registry(entries)
        // Whether each hibernated program's snapshot resumes in this build
        // (the file's head only), once per file.
        for e in entries where e.state == .hibernated {
            if let snap = e.snapshot, snapshotStatus[snap] == nil { snapshotStatus[snap] = SnapshotFile.problem(snap) }
        }
        let pids = Set(entries.filter { $0.state != .hibernated }.map(\.pid))
        for (pid, watch) in exitWatches where !pids.contains(pid) {
            watch.cancel()
            exitWatches[pid] = nil
        }
        for pid in pids where exitWatches[pid] == nil {
            let watch = DispatchSource.makeProcessSource(identifier: pid, eventMask: .exit, queue: .main)
            watch.setEventHandler { [weak self] in MainActor.assumeIsolated { self?.readRegistry() } }
            watch.resume()
            exitWatches[pid] = watch
        }
    }

    /// Open a program: launch it, or bring it to the front if it is running
    /// (from here or anywhere), resumed if it is suspended.
    func openProgram(path: String) {
        switch states.open(path) {
        case .launch:
            // Hibernated from a bundle of its own (installed, or an exported
            // application with its own Blue Box): woken there, to resume in
            // the build that saved it.
            if let url = hibernatedBundle(path) {
                NSWorkspace.shared.openApplication(at: url, configuration: NSWorkspace.OpenConfiguration()) { _, error in
                    guard let error else { return }
                    Task { @MainActor in self.messages.append("Could not open \(url.lastPathComponent): \(error.localizedDescription)") }
                }
                return
            }
            // Hibernated: the shell asks which snapshot, and the run starts
            // told (--resume FILE or --fresh), as any launch from here.  A
            // run's own picker, before its app ran, left the program's
            // window behind the others (or unseen) however it asked to
            // come forward.
            // After the click that asked: a modal picker run from within a
            // SwiftUI action showed no snapshots and took no clicks.
            if states.isHibernated(path) {
                DispatchQueue.main.async {
                    MainActor.assumeIsolated {
                        switch pickSnapshot(program: RunningProgram.canonical(path),
                                            title: (path as NSString).lastPathComponent,
                                            registry: self.registry, standIn: false) {
                        case .resume(let snapshot): self.launch(path: path, extra: ["--resume", snapshot])
                        case .startFresh: self.launch(path: path, extra: ["--fresh"])
                        case .cancel: break
                        }
                        self.readRegistry()
                    }
                }
                return
            }
            launch(path: path)
        case .activate(let pid): bringToFront(pid: pid)
        case .resume(let pid):
            SuspendNotice.ask(pid: pid, suspend: false)
            bringToFront(pid: pid)
        }
    }

    /// Open documents in a program (the browser's double-click): a run of
    /// it given them; one running already takes them itself (registerRun
    /// hands them to it).  A hibernated program asks which snapshot first;
    /// resumed, it goes on as it was saved (the documents are for a fresh
    /// start).
    func openDocuments(_ documents: [String], application path: String) {
        guard !documents.isEmpty else { return openProgram(path: path) }
        if case .launch = states.open(path), hibernatedBundle(path) == nil, states.isHibernated(path) {
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    switch pickSnapshot(program: RunningProgram.canonical(path), title: (path as NSString).lastPathComponent,
                                        registry: self.registry, standIn: false) {
                    case .resume(let snapshot): self.launch(path: path, extra: ["--resume", snapshot])
                    case .startFresh: self.launch(path: path, extra: ["--fresh"] + documents)
                    case .cancel: break
                    }
                    self.readRegistry()
                }
            }
            return
        }
        launch(path: path, extra: documents)
    }

    /// "Hibernated 2026-11-06 01:23" for a hibernated program (its newest
    /// snapshot, how many it has, and whether the newest resumes here), or
    /// nil.
    func hibernationLabel(_ path: String) -> String? {
        guard states.isHibernated(path), let e = states.hibernated[path] else { return nil }
        let count = states.snapshots[path]?.count ?? 1
        let label = SnapshotFile.label(e.hibernatedDate, savePoint: e.savePoint == true)
            + (count > 1 ? " (\(count) snapshots)" : "")
        switch e.snapshot.flatMap({ snapshotStatus[$0] }) {
        case .missing?: return label + " (its snapshot is gone)"
        case .cannotResume?: return label + " (this build of Blue Box cannot resume it)"
        default: return label
        }
    }

    /// Start a hibernated program fresh, without the snapshot picker; its
    /// snapshots are kept (the run does it: --fresh).
    func startFresh(path: String) {
        guard states.isHibernated(path) else { return }
        if let url = hibernatedBundle(path) {
            // Its bundle runs it (taking no arguments): told in its environment.
            let config = NSWorkspace.OpenConfiguration()
            config.environment = [startFreshVariable: "1"]
            NSWorkspace.shared.openApplication(at: url, configuration: config) { _, error in
                guard let error else { return }
                Task { @MainActor in self.messages.append("Could not open \(url.lastPathComponent): \(error.localizedDescription)") }
            }
            return
        }
        launch(path: path, extra: ["--fresh"])
    }

    /// A hibernated program's snapshot files, newest first.
    func snapshotFiles(_ path: String) -> [URL] {
        (states.snapshots[path] ?? []).filter { FileManager.default.fileExists(atPath: $0) }.map { URL(fileURLWithPath: $0) }
    }

    /// The bundle a hibernated program was running from, if it still is
    /// there.
    func hibernatedBundle(_ path: String) -> URL? {
        guard states.isHibernated(path), let e = states.hibernated[path], e.launchedBy == .bundle,
              let id = e.bundle else { return nil }
        return NSWorkspace.shared.urlForApplication(withBundleIdentifier: id)
    }

    /// A snapshot resumed in a process of its own (bluebox resume), as
    /// Hibernated Snapshots' Resume does.
    func resumeSnapshot(_ path: String, title: String) {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = ["resume", path]
        var env = ProcessInfo.processInfo.environment
        env[RunningProgram.launchedByVariable] = "shell"
        p.environment = env
        do {
            try p.run()
            yieldActivation(toChild: p.processIdentifier)
        } catch { messages.append("Could not resume \(title): \(error.localizedDescription)") }
    }

    /// Suspend a running program, or resume a suspended one.
    func toggleSuspend(path: String) {
        guard let pid = states.pids[path] else { return }
        SuspendNotice.ask(pid: pid, suspend: !states.isSuspended(path))
    }

    /// The button where Launch is: Launch, Suspend or Resume.
    func primaryAction(_ app: ShellApp) {
        if states.isRunning(app.path) { toggleSuspend(path: app.path) } else { launch(app) }
    }

    var systemFolder: String { defaultDisk() + "/System Folder" }

    /// Refresh when an installer (or anything else) changes the System
    /// Folder's folders.
    private func watchSystemFolder() {
        for name in watchedSystemFolders {
            let fd = open(systemFolder + "/" + name, O_EVTONLY)
            guard fd >= 0 else { continue }
            let source = DispatchSource.makeFileSystemObjectSource(fileDescriptor: fd, eventMask: [.write, .rename, .delete],
                                                                   queue: .main)
            source.setEventHandler { [weak self] in
                MainActor.assumeIsolated { self?.refreshInBackground() }
            }
            source.setCancelHandler { close(fd) }
            source.resume()
            watchers.append(source)
        }
    }

    /// What the library and the disk hold, as the sidebar lists them.
    struct Contents: Sendable {
        var apps: [ShellApp] = []
        var themes: [String] = []
        var systemItems: [SystemItem] = []
    }

    /// Scan the library and the disk again (after an import or an install).
    func refresh() {
        loads += 1
        show(Self.read(library: library, systemFolder: systemFolder))
    }

    /// The same, read away from the main thread: the window comes up at
    /// once and the list fills in (a library with CDs in it takes seconds
    /// to read when its files aren't in memory).  A refresh started since
    /// wins.
    func refreshInBackground() {
        loads += 1
        let load = loads, library = library, systemFolder = systemFolder
        loading = true
        Task.detached(priority: .userInitiated) {
            let contents = Self.read(library: library, systemFolder: systemFolder)
            await MainActor.run {
                guard load == self.loads else { return }
                self.show(contents)
            }
        }
    }

    private var loads = 0
    /// The first reading of the library isn't in yet.
    @Published private(set) var loading = false

    private func show(_ contents: Contents) {
        apps = contents.apps
        themes = contents.themes
        systemItems = contents.systemItems
        settings = loadSettings(library)
        loading = false
    }

    nonisolated static func read(library: String, systemFolder: String) -> Contents {
        var found: [ShellApp] = []
        // The library is read once (it may hold CDs): its applications and
        // its themes.  Theme archives (Kaleidoscope schemes) often carry an
        // application of their own; their entries are themes, not
        // applications to list.
        let libraryFiles = FileManager.default.fileExists(atPath: library) ? scan(library) : []
        let themePaths = libraryFiles.filter(\.isTheme).map(\.path)
        let themeEntries = Set(themePaths.map { String($0.dropFirst(library.count + 1)).split(separator: "/").first.map(String.init) ?? "" })
        for (root, place) in [(library, "Library"), (defaultDisk(), "Macintosh HD")] {
            guard FileManager.default.fileExists(atPath: root) else { continue }
            for a in (root == library ? libraryFiles : scan(root)).filter({ $0.isLaunchable }) {
                let rel = String(a.path.dropFirst(root.count + 1))
                if rel.hasPrefix("System Folder/") && !rel.hasPrefix("System Folder/Apple Menu Items/") && !a.isFinder {
                    continue
                }
                if place == "Library", let entry = rel.split(separator: "/").first, themeEntries.contains(String(entry)) {
                    continue
                }
                found.append(ShellApp(path: a.path, place: place, folder: (rel as NSString).deletingLastPathComponent,
                                      architecture: a.architecture, creator: a.creator))
            }
        }
        var contents = Contents()
        contents.apps = found.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
        contents.themes = themePaths.map { ($0 as NSString).lastPathComponent }.sorted()
        var items: [SystemItem] = []
        for folder in watchedSystemFolders {
            let root = systemFolder + "/" + folder
            guard FileManager.default.fileExists(atPath: root) else { continue }
            for f in scan(root) {
                items.append(SystemItem(path: f.path, folder: folder, type: fourCCString(f.type),
                                        creator: fourCCString(f.creator), architecture: f.architecture))
            }
        }
        contents.systemItems = items.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
        return contents
    }

    func settingsBinding(_ key: String) -> Binding<AppSettings> {
        Binding(get: { self.settings[key] ?? AppSettings() },
                set: { new in
                    self.settings[key] = new.isEmpty ? nil : new
                    saveSettings(self.settings, library: self.library)
                })
    }

    /// Run an application as `bluebox run` does from a terminal: a process of
    /// its own, with its own Dock icon and rootless windows.
    func launch(_ app: ShellApp) { openProgram(path: app.path) }

    func launch(path: String, extra: [String] = []) {
        let name = (path as NSString).lastPathComponent
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = ["run", path] + extra
        var env = ProcessInfo.processInfo.environment
        env[RunningProgram.launchedByVariable] = "shell"
        p.environment = env
        p.terminationHandler = { [weak self] _ in
            Task { @MainActor in
                self?.running[path] = nil
                self?.states.ended(path) // a crash while suspended too
                self?.readRegistry()
            }
        }
        do {
            try p.run()
            yieldActivation(toChild: p.processIdentifier)
            running[path] = p
            states.launched(path, pid: p.processIdentifier)
            recent.removeAll { $0 == path }
            recent.insert(path, at: 0)
            recent = Array(recent.prefix(8))
            UserDefaults.standard.set(recent, forKey: "recent")
        } catch {
            messages.append("Could not launch \(name): \(error.localizedDescription)")
        }
    }

    /// Move an application (its data file and its AppleDouble sidecar) to
    /// the macOS Trash, from where it can be put back, and forget its
    /// settings.
    func delete(_ app: ShellApp) {
        let fm = FileManager.default
        var trashed = false
        for path in [app.path, sidecarPath(app.path)] where fm.fileExists(atPath: path) {
            do {
                try fm.trashItem(at: URL(fileURLWithPath: path), resultingItemURL: nil)
                trashed = true
            } catch {
                messages.append("Could not move \((path as NSString).lastPathComponent) to the Trash: \(error.localizedDescription)")
            }
        }
        if trashed {
            settings[settingsKey(app.path)] = nil
            saveSettings(settings, library: library)
            recent.removeAll { $0 == app.path }
            UserDefaults.standard.set(recent, forKey: "recent")
            messages.append("Moved \(app.name) to the Trash")
        }
        refresh()
    }

    /// A sidebar folder on disk.
    func folderPath(_ node: ShellNode) -> String? {
        guard node.app == nil, !node.folder.isEmpty else { return nil }
        return (node.place == "Library" ? library : defaultDisk()) + "/" + node.folder
    }

    /// The applications in a sidebar folder, at any depth.
    func apps(in node: ShellNode) -> [ShellApp] {
        apps.filter { $0.place == node.place && ($0.folder == node.folder || $0.folder.hasPrefix(node.folder + "/")) }
    }

    /// Whether a folder may go to the Trash: one inside the library or on
    /// the classic disk, never a place itself nor the disk's System Folder.
    func canTrash(_ node: ShellNode) -> Bool {
        let parts = node.folder.split(separator: "/")
        guard folderPath(node) != nil, ["Library", "Macintosh HD"].contains(node.place), !parts.isEmpty,
              !parts.contains(where: { $0 == "." || $0 == ".." }) else { return false }
        return !(node.place == "Macintosh HD" && parts[0] == "System Folder")
    }

    /// Move a sidebar folder (with any AppleDouble sidecar of its own; those
    /// of what it holds go inside it) to the macOS Trash, and forget the
    /// settings of the applications in it.
    func delete(folder node: ShellNode) {
        guard canTrash(node), let path = folderPath(node) else { return }
        let inside = apps(in: node)
        let name = (node.folder as NSString).lastPathComponent
        if inside.contains(where: { states.isRunning($0.path) }) {
            messages.append("Quit the applications in \(name) before moving it to the Trash")
            return
        }
        let fm = FileManager.default
        var trashed = false
        for p in [path, sidecarPath(path)] where fm.fileExists(atPath: p) {
            do {
                try fm.trashItem(at: URL(fileURLWithPath: p), resultingItemURL: nil)
                trashed = true
            } catch {
                messages.append("Could not move \((p as NSString).lastPathComponent) to the Trash: \(error.localizedDescription)")
            }
        }
        refresh()
        if trashed {
            // Settings go by name, so those of a namesake still here stay.
            let left = Set(apps.map { settingsKey($0.path) })
            for app in inside where !left.contains(settingsKey(app.path)) {
                settings[settingsKey(app.path)] = nil
            }
            saveSettings(settings, library: library)
            recent.removeAll { path in inside.contains { $0.path == path } }
            UserDefaults.standard.set(recent, forKey: "recent")
            expanded = expanded.filter { $0 != node.id && !$0.hasPrefix(node.id + "/") }
            messages.append("Moved \(name) to the Trash")
        }
    }

    /// Import dropped or chosen files into the library, off the main thread.
    /// Ask for files to import (the File menu, the sidebar, the status item).
    func chooseImport() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = true
        panel.canChooseDirectories = false
        panel.prompt = "Import"
        panel.message = "Choose archives (.sit, .sea, .cpt, .hqx, .bin) or disk images (.img, .dsk, .toast, .iso) to import"
        NSApp.activate(ignoringOtherApps: true)
        if panel.runModal() == .OK { importFiles(panel.urls) }
    }

    /// File > Import Fonts from Disk Image…: the fonts of a System disk image
    /// (the user's own) into Blue Box's Fonts folder, for every run after.
    func chooseFontImport() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.prompt = "Import Fonts"
        panel.message = "Choose a System disk image (.img, .dsk, .dmg, or gzipped) to take its fonts from"
        NSApp.activate(ignoringOtherApps: true)
        guard panel.runModal() == .OK, let url = panel.url else { return }
        let path = url.path
        let name = (path as NSString).lastPathComponent
        importing.append(name)
        Task.detached {
            let result: String
            do {
                let added = try importFonts(fromImage: path)
                result = "Fonts from \(name): \(added.joined(separator: ", ")) (used from the next launch)"
            } catch {
                result = "Could not import fonts from \(name): \(error)"
            }
            await MainActor.run {
                self.importing.removeAll { $0 == name }
                self.messages.append(result)
            }
        }
    }

    /// Import files into the library, each off the main thread, saying how
    /// it went in the window; `done` hears each one's library entry, or why
    /// it could not be imported (a script's import).
    func importFiles(_ urls: [URL], force: Bool = false,
                     done: (@MainActor (_ path: String, _ entry: String?, _ error: String?) -> Void)? = nil) {
        let lib = library
        for url in urls {
            let path = url.path
            importing.append((path as NSString).lastPathComponent)
            Task.detached {
                let result: String
                var entry: String?, failure: String?
                do {
                    let (made, notes) = try ingest(path, library: lib, force: force)
                    entry = made
                    result = "Imported \((path as NSString).lastPathComponent) as \((made as NSString).lastPathComponent)"
                        + (notes.isEmpty ? "" : " (\(notes.joined(separator: "; ")))")
                } catch {
                    failure = "\(error)"
                    result = "Could not import \((path as NSString).lastPathComponent): \(error)"
                }
                await MainActor.run { [entry, failure] in
                    self.importing.removeAll { $0 == (path as NSString).lastPathComponent }
                    self.messages.append(result)
                    self.refresh()
                    done?(path, entry, failure)
                }
            }
        }
    }
}

// MARK: - Views

struct ShellView: View {
    @ObservedObject var model: ShellModel
    /// The page shown first (BLUEBOX_SHELL_PAGE=system, or app for the first
    /// application's, for snapshots).
    @State private var selection: ShellItem? = {
        switch ProcessInfo.processInfo.environment["BLUEBOX_SHELL_PAGE"] {
        case "system": return .systemFolder
        default: return .defaults
        }
    }()
    @State private var dropTargeted = false
    @State private var search = ""
    /// The search the sidebar shows: the typed one, once typing pauses.
    @State private var query = ""
    @State private var trashing: ShellNode?

    var body: some View {
        NavigationSplitView {
            List(selection: $selection) {
                Section("Settings") {
                    Label("Defaults", systemImage: "slider.horizontal.3").tag(ShellItem.defaults)
                    Label("System Folder", systemImage: "folder.badge.gearshape").tag(ShellItem.systemFolder)
                }
                let places = model.sidebar(query)
                ForEach(places, id: \.place) { entry in
                    Section(entry.place) {
                        ShellNodeRows(model: model, nodes: entry.nodes, searching: !query.isEmpty, trashing: $trashing)
                    }
                }
                if places.isEmpty && model.loading {
                    HStack(spacing: 6) {
                        ProgressView().controlSize(.small)
                        Text("Reading the library\u{2026}").foregroundStyle(.secondary)
                    }
                } else if places.isEmpty && !query.isEmpty {
                    Text("No applications match").foregroundStyle(.secondary)
                }
            }
            // The search finds applications by name or folder; the folders
            // leading to them are shown open.
            .searchable(text: $search, placement: .sidebar, prompt: "Search applications")
            .task(id: search) {
                // The search applies when typing pauses; clearing it, at once.
                if !search.isEmpty {
                    try? await Task.sleep(nanoseconds: 200_000_000)
                    if Task.isCancelled { return }
                }
                model.searchCollapsed = []
                query = search
            }
            // Double-clicking an application launches it, or brings it to the
            // front (resumed) if it is running; its context menu does that,
            // suspends or resumes it, or shows it in the Finder.
            .contextMenu(forSelectionType: ShellItem.self) { items in
                if case .app(let app)? = items.first {
                    if model.states.isRunning(app.path) {
                        if !model.states.isSuspended(app.path) {
                            Button("Bring to Front") { model.launch(app) }
                        }
                        Button(model.states.action(for: app.path).title) { model.toggleSuspend(path: app.path) }
                    } else if model.states.isHibernated(app.path) {
                        // Opening it offers its snapshots; Start Fresh keeps them.
                        Button("Resume\u{2026}") { model.launch(app) }
                        Button("Start Fresh") { model.startFresh(path: app.path) }
                        let files = model.snapshotFiles(app.path)
                        if !files.isEmpty {
                            Button(files.count == 1 ? "Show Snapshot in Finder" : "Show \(files.count) Snapshots in Finder") {
                                NSWorkspace.shared.activateFileViewerSelecting(files)
                            }
                        }
                    } else {
                        Button("Launch") { model.launch(app) }
                    }
                    Button("Show in Finder") {
                        NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: app.path)])
                    }
                    Button("Show in Blue Box Browser") { BrowserWindowController.reveal(app.path) }
                    Divider()
                    Button("Report Compatibility\u{2026}") { openCompatReport(app: app.path) }
                        .help("Report on GitHub what this program needs (an option's value), with its creator, "
                              + "version and options; only those go in, no file paths or names of yours. You "
                              + "review the report in your browser before submitting it")
                    Button("Export as App\u{2026}") { model.exporting = app }
                }
            } primaryAction: { items in
                if case .app(let app)? = items.first { model.launch(app) }
            }
            .safeAreaInset(edge: .bottom) {
                // The window has no toolbar, so importing is at the foot of the list.
                HStack {
                    Button { model.chooseImport() } label: { Label("Import…", systemImage: "square.and.arrow.down") }
                        .help("Import archives, disk images or MacBinary files into the library")
                    Spacer()
                    Button { BrowserWindowController.open() } label: { Image(systemName: "folder") }
                        .help("Open the Blue Box Browser: the library, Macintosh HD and your files, like the Finder")
                    Button { model.refresh() } label: { Image(systemName: "arrow.clockwise") }
                        .help("Look for changes in the library")
                }
                .buttonStyle(.borderless)
                .padding(.horizontal, 12)
                .padding(.vertical, 8)
            }
            .navigationSplitViewColumnWidth(min: 220, ideal: 260)
        } detail: {
            VStack(spacing: 0) {
                switch selection {
                case .app(let app): AppPage(model: model, app: app)
                case .systemFolder: SystemFolderPage(model: model)
                default: DefaultsPage(model: model)
                }
                StatusBar(model: model)
            }
        }
        .onDrop(of: [.fileURL], isTargeted: $dropTargeted) { providers in
            for provider in providers {
                _ = provider.loadObject(ofClass: URL.self) { url, _ in
                    guard let url else { return }
                    Task { @MainActor in model.importFiles([url]) }
                }
            }
            return true
        }
        .confirmationDialog("Move \(trashing?.name ?? "") to the Trash?", isPresented: Binding(
            get: { trashing != nil }, set: { if !$0 { trashing = nil } }), titleVisibility: .visible,
            presenting: trashing) { node in
            Button("Move to Trash", role: .destructive) { model.delete(folder: node) }
            Button("Cancel", role: .cancel) {}
        } message: { node in
            let count = model.apps(in: node).count
            Text("\(node.place) › \(node.folder), with \(count) application\(count == 1 ? "" : "s") and everything "
                 + "else in it. Their settings are forgotten; you can put it back from the Trash.")
        }
        .sheet(item: $model.exporting) { app in ExportSheet(model: model, app: app) }
        .overlay(dropTargeted ? RoundedRectangle(cornerRadius: 8).stroke(Color.accentColor, lineWidth: 3) : nil)
        .onAppear {
            if ProcessInfo.processInfo.environment["BLUEBOX_SHELL_PAGE"] == "app", let first = model.apps.first {
                selection = .app(first)
            }
        }
        .onChange(of: model.apps) { apps in
            // A deleted application's page goes with it.
            if case .app(let app) = selection, !apps.contains(app) { selection = .defaults }
        }
        .frame(minWidth: 720, minHeight: 440)
    }

}

struct StatusBar: View {
    @ObservedObject var model: ShellModel
    var body: some View {
        if !model.importing.isEmpty || !model.messages.isEmpty {
            Divider()
            HStack {
                if !model.importing.isEmpty {
                    ProgressView().controlSize(.small)
                    Text("Importing \(model.importing.joined(separator: ", "))…")
                } else if let last = model.messages.last {
                    Text(last).lineLimit(2)
                }
                Spacer()
                if model.importing.isEmpty && !model.messages.isEmpty {
                    Button("Clear") { model.messages.removeAll() }.buttonStyle(.borderless)
                }
            }
            .font(.callout)
            .padding(8)
        }
    }
}

struct DefaultsPage: View {
    @ObservedObject var model: ShellModel
    var body: some View {
        Form {
            Section {
                Text("Every classic application gets these unless its own settings say otherwise.")
                    .foregroundStyle(.secondary)
            }
            SettingsForm(settings: model.settingsBinding(defaultSettingsKey), themes: model.themes,
                         printers: model.hostPrinters, isDefault: true,
                         fallback: AppSettings())
        }
        .formStyle(.grouped)
        .navigationTitle("Defaults")
        .onAppear { model.refreshHostPrinters() }
    }
}

struct SystemFolderPage: View {
    @ObservedObject var model: ShellModel
    var body: some View {
        Form {
            Section {
                Text("What installers have put in the classic Mac's System Folder. Applications in Apple Menu Items "
                     + "can be launched here; control panels and extensions are listed, and run once the "
                     + "environment supports them.")
                    .foregroundStyle(.secondary)
            }
            ForEach(watchedSystemFolders, id: \.self) { folder in
                let items = model.systemItems.filter { $0.folder == folder }
                Section(folder) {
                    if items.isEmpty {
                        Text("Empty").foregroundStyle(.secondary)
                    }
                    ForEach(items) { item in
                        HStack {
                            VStack(alignment: .leading) {
                                Text(item.name)
                                Text("\(item.kind) · \(item.type)/\(item.creator)").font(.caption).foregroundStyle(.secondary)
                            }
                            Spacer()
                            if item.isApplication {
                                Button("Launch") { model.openProgram(path: item.path) }
                            }
                        }
                    }
                }
            }
        }
        .formStyle(.grouped)
        .navigationTitle("System Folder")
    }
}

struct AppPage: View {
    @ObservedObject var model: ShellModel
    let app: ShellApp
    @State private var confirmDelete = false

    /// The compatibility matrix's values that apply to it over its own
    /// settings and the defaults.
    private var matrix: [String: CompatRow] {
        matrixValues(rows: knownRowsCached(app.path), own: model.settings[settingsKey(app.path)],
                     defaults: model.settings[defaultSettingsKey])
    }
    /// What unset settings come to: the defaults, with the matrix's values
    /// (the depth a program known to refuse the default one is given, its
    /// timing, screen ...) over them.
    private var fallback: AppSettings {
        fallbackSettings(model.settings[defaultSettingsKey], matrix: matrix)
    }
    var body: some View {
        Form {
            Section {
                HStack {
                    Image(nsImage: model.icon(app)).resizable().interpolation(.none).frame(width: 32, height: 32)
                    VStack(alignment: .leading) {
                        Text(app.name).font(.title2)
                        Text("\(app.place)\(app.folder.isEmpty ? "" : " › " + app.folder) · \(app.architecture)")
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    if model.states.isRunning(app.path) {
                        Text(model.states.isSuspended(app.path) ? "Suspended" : "Running").foregroundStyle(.secondary)
                    } else if let label = model.hibernationLabel(app.path) {
                        Label(label, systemImage: "moon.zzz.fill").foregroundStyle(.secondary).lineLimit(2)
                            .help("Resume asks which snapshot to go on from; Start Fresh launches it anew, keeping them")
                        Button("Start Fresh") { model.startFresh(path: app.path) }
                    }
                    Button("Report Compatibility\u{2026}") { openCompatReport(app: app.path) }
                        .help("Report on GitHub what this program needs (an option's value), with its creator, "
                              + "version and options; only those go in, no file paths or names of yours. You "
                              + "review the report in your browser before submitting it")
                    Button("Export as App\u{2026}") { model.exporting = app }
                        .help("Make a Mac application of it that runs without Blue Box")
                    Button("Delete…", role: .destructive) { confirmDelete = true }
                        .disabled(model.states.isRunning(app.path))
                        .help(model.states.isRunning(app.path) ? "Quit it first" : "Move it to the Trash")
                    Button(model.states.action(for: app.path).title) { model.primaryAction(app) }
                        .keyboardShortcut(.defaultAction)
                }
            }
            SettingsForm(settings: model.settingsBinding(settingsKey(app.path)), themes: model.themes,
                         printers: model.hostPrinters, isDefault: false,
                         fallback: fallback, known: matrix)
        }
        .formStyle(.grouped)
        .navigationTitle(app.name)
        .onAppear { model.refreshHostPrinters() }
        .confirmationDialog("Move \(app.name) to the Trash?", isPresented: $confirmDelete, titleVisibility: .visible) {
            Button("Move to Trash", role: .destructive) { model.delete(app) }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("\(app.place)\(app.folder.isEmpty ? "" : " › " + app.folder). Its settings are forgotten; "
                 + "you can put it back from the Trash.")
        }
    }
}

/// The settings, as pickers: "Default" leaves one unset (taken from the
/// defaults, or for the defaults themselves from the built-in value).
struct SettingsForm: View {
    @Binding var settings: AppSettings
    let themes: [String]
    /// The host's printers (ShellModel.hostPrinters).
    let printers: [String]
    let isDefault: Bool
    /// What an unset setting comes to: the defaults' values (for an
    /// application), or nothing (the built-in values, for the defaults).
    let fallback: AppSettings
    /// The compatibility matrix's values among the inherited ones, by
    /// option: the pickers say so.
    var known: [String: CompatRow] = [:]

    /// ", known for Prince of Persia" after an inherited value the matrix gave.
    private func knownNote(_ option: String) -> String {
        known[option].map { ", known for \($0.program)" } ?? ""
    }

    private var inherit: String { isDefault ? "Built-in" : "Default" }

    var body: some View {
        Section("Display") {
            Picker("Scale", selection: $settings.scale) {
                Text("\(inherit) (\(scaleName(fallback.scale ?? 1)))").tag(Double?.none)
                ForEach([1.0, 1.5, 2.0, 3.0], id: \.self) { v in Text(scaleName(v)).tag(Double?.some(v)) }
            }
            Picker("Screen depth", selection: $settings.depth) {
                Text("\(inherit) (\(depthName(fallback.depth ?? 32).lowercased())\(knownNote("depth")))")
                    .tag(Int?.none)
                ForEach([1, 2, 4, 8, 16, 32], id: \.self) { d in
                    Text(depthName(d)).tag(Int?.some(d))
                }
            }
            Picker("Appearance", selection: $settings.appearance) {
                Text("\(inherit) (\(appearanceName(fallback.appearance ?? ((settings.display ?? fallback.display) == "screen" ? "bw" : "native")).lowercased()))")
                    .tag(String?.none)
                Text("Black and white").tag(String?.some("bw"))
                Text("macOS window frames").tag(String?.some("native"))
                Text("Platinum").tag(String?.some("platinum"))
                ForEach(themes, id: \.self) { t in Text("Theme: \(t)").tag(String?.some(t)) }
            }
            Picker("Display", selection: $settings.display) {
                Text("\(inherit) (\(displayName(fallback.display).lowercased()))").tag(String?.none)
                Text(displayName("rootless")).tag(String?.some("rootless"))
                Text(displayName("screen")).tag(String?.some("screen"))
            }
            .help("Rootless: each classic window is a window of its own. The whole screen: the Mac's screen in "
                  + "one window, for programs that draw on the screen outside their windows (games, mostly). By "
                  + "default a program is rootless until it shows it wants the whole screen, which then becomes "
                  + "its setting.")
            Picker("Screen size", selection: $settings.screen) {
                Text("\(inherit) (\(screenName(fallback.screen))\(knownNote("screen")))").tag(String?.none)
                Text(screenName("display")).tag(String?.some("display"))
                ForEach(screenSizes(including: settings.screen), id: \.self) { v in Text(screenName(v)).tag(String?.some(v)) }
            }
            .help("The Mac screen's size. A period size (what classic games were written for) is drawn far faster "
                  + "on a large display: rootless, the windows are placed under the menu bar as usual; when the "
                  + "program takes the whole screen it is scaled up to fit the display. By default the display's "
                  + "size, and 1024×768 once a program first takes the whole screen.")
            HighlightPicker(highlight: $settings.highlight, inherit: inherit,
                            inheritedName: highlightName(fallback.highlight ?? "host"))
        }
        Section("Machine") {
            Picker("Processor", selection: $settings.cpu) {
                Text("\(inherit) (\(known["machine"].map { "as a Mac \($0.value == "se" ? "SE" : "Plus"), known for \($0.program)" } ?? fallback.cpu.map(cpuName).map { $0 + knownNote("cpu") } ?? "PowerPC for fat applications, else 68040"))")
                    .tag(Int?.none)
                Text(cpuName(68040)).tag(Int?.some(68040))
                Text(cpuName(68030)).tag(Int?.some(68030))
                Text(cpuName(68020)).tag(Int?.some(68020))
                Text(cpuName(68000)).tag(Int?.some(68000))
                Text(cpuName(powerPCSetting)).tag(Int?.some(powerPCSetting))
            }
            Picker("PowerPC", selection: $settings.powerpc) {
                Text("\(inherit) (\(powerPCName(fallback.powerpc ?? powerPCDefault)))").tag(String?.none)
                Text(powerPCName("g4")).tag(String?.some("g4"))
                Text(powerPCName("g3")).tag(String?.some("g3"))
            }
            .help("The processor PowerPC code runs on: a G4, with the AltiVec vector unit programs check for "
                  + "and take their fast paths with, or a G3 without it, for a program whose G4 path misbehaves.")
            Picker("3D engine", selection: $settings.raveEngine) {
                Text("\(inherit) (\(fallback.raveEngine == "ati" ? "with ATI's" : "Blue Box's"))").tag(String?.none)
                Text("Blue Box's").tag(String?.some("standard"))
                Text("With ATI's").tag(String?.some("ati"))
            }
            .help("QuickDraw 3D's RAVE engines: Blue Box's own, or an ATI 3D Rage Pro engine as well (Blue Box's, "
                  + "answering as ATI's), for games that want ATI's: Bugdom and Nanosaur then have their fog and "
                  + "larger 3D view.")
            Picker("Floating point", selection: $settings.fpu) {
                Text("\(inherit) (\(fallback.fpu.map(fpuName) ?? "the processor's own"))").tag(Int?.none)
                ForEach([0, 68881, 68882, 68040], id: \.self) { f in Text(fpuName(f)).tag(Int?.some(f)) }
            }
            .help("The FPU: the 68040's is inside it; a 68020 or 68030 had a 68881 or 68882 beside it, or "
                  + "none. By default a 68030 has a 68882 and a 68020 or 68000 none.")
            Picker("Addressing", selection: $settings.addressing) {
                Text("\(inherit) (\(fallback.addressing.map { "\($0)-bit" + knownNote("addressing") } ?? "24-bit unless the program is 32-bit clean"))")
                    .tag(Int?.none)
                Text("24-bit").tag(Int?.some(24))
                Text("32-bit").tag(Int?.some(32))
            }
            .help("24-bit addressing ignores the top byte of every address, as a Mac without 32-bit mode did, "
                  + "for programs that keep flags there; the program then has about 7 MB. A 68000 always has it.")
            Toggle("Accurate timing\(settings.timing == nil ? known["timing"].map { " (known for \($0.program))" } ?? "" : "")", isOn: Binding(get: {
                (settings.timing ?? fallback.timing) == "accurate"
            }, set: { on in
                // Back to unset when it matches what it would inherit.
                let inherited = fallback.timing == "accurate"
                settings.timing = on == inherited ? nil : (on ? "accurate" : "fast")
            }))
            .help("A 68000 at a compact Mac's speed: its clock cycles counted at 7.8336 MHz and QuickDraw's "
                  + "drawing taking ROM QuickDraw's time, for games that time themselves by the Plus "
                  + "(Down Hill Racer and Glypha 3.0 have it unless it is turned off). Off, a 68000 runs at "
                  + "this Mac's speed, still a 68000. Other processors have no cycle model yet: it changes "
                  + "nothing for them.")
            Picker("Translate code (JIT)", selection: $settings.jit) {
                Text("\(inherit) (\((fallback.jit ?? jitByDefault) ? "on" : "off"))").tag(Bool?.none)
                Text("On").tag(Bool?.some(true))
                Text("Off").tag(Bool?.some(false))
            }
            .help("Translate the program's 68k or PowerPC code to this Mac's own as it runs, up to ten times "
                  + "faster than interpreting it. On unless turned off here. The translations are kept between runs.")
            Picker("Hibernated snapshots kept", selection: $settings.keepSnapshots) {
                Text("\(inherit) (\(fallback.keepSnapshots ?? HibernatedSnapshots.defaultKeep))").tag(Int?.none)
                ForEach([1, 3, 5, 10, 20], id: \.self) { n in Text("\(n)").tag(Int?.some(n)) }
            }
            .help("Each time it hibernates a new snapshot is added; beyond this many, the oldest go to the Trash.")
            Picker("Save points kept", selection: $settings.keepSavePoints) {
                Text("\(inherit) (\(fallback.keepSavePoints ?? HibernatedSnapshots.defaultKeepSavePoints))").tag(Int?.none)
                ForEach([1, 3, 5, 10, 20], id: \.self) { n in Text("\(n)").tag(Int?.some(n)) }
            }
            .help("Each save point (Control-Option-Command-S) is kept apart from the hibernated snapshots; beyond this "
                  + "many, the oldest go to the Trash.")
        }
        Section("Network and ports") {
            Picker("AppleTalk", selection: $settings.appletalk) {
                Text("\(inherit) (\(appletalkName(fallback.appletalk ?? "local").lowercased()))").tag(String?.none)
                ForEach(["local", "lan", "off"], id: \.self) { a in Text(appletalkName(a)).tag(String?.some(a)) }
                ForEach(NetworkInterface.all(), id: \.name) { i in
                    Text("Local network through \(i.label)").tag(String?.some("lan:" + i.name))
                }
                ForEach(NetworkInterface.all().filter { !isWireless($0.name) }, id: \.name) { i in
                    Text("EtherTalk bridged onto \(i.name) (asks for a password)").tag(String?.some("bridge:" + i.name))
                }
                Text("Through a router's hub (a tailnet or the internet)")
                    .tag(String?.some(settings.appletalk.map { $0.hasPrefix("router:") ? $0 : "router:" } ?? "router:"))
                // An interface from the settings that isn't up now.
                if let a = settings.appletalk, a.hasPrefix("lan:") || a.hasPrefix("bridge:"),
                   !NetworkInterface.all().contains(where: { a.hasSuffix(":" + $0.name) }) {
                    Text("\(a) (not connected)").tag(String?.some(a))
                } else if let a = settings.appletalk, a.hasPrefix("bridge:"), isWireless(String(a.dropFirst(7))) {
                    Text("\(a) (Wi-Fi, which drops EtherTalk: not used)").tag(String?.some(a))
                }
            }
            .help(Self.appleTalkHelp)
            if let a = settings.appletalk, a.hasPrefix("router:") {
                TextField("Router hub (host or host:port)", text: Binding(get: { String(a.dropFirst(7)) }, set: {
                    settings.appletalk = "router:" + $0.trimmingCharacters(in: .whitespaces)
                }), prompt: Text("e.g. pi.tailnet-name.ts.net"))
                .help("The router's LToUDP hub, by name or address (port 1955 unless given): AppleTalk reaches it by "
                      + "unicast, for networks that carry no multicast, such as a Tailscale tailnet.")
            }
            PortPicker(label: "Modem port", spec: $settings.modemPort, inherit: inherit,
                       inherited: fallback.modemPort ?? "modem")
            PortPicker(label: "Printer port", spec: $settings.printerPort, inherit: inherit,
                       inherited: fallback.printerPort ?? "none")
            TextField("User name", text: Binding(get: { settings.userName ?? "" }, set: {
                let v = String($0.prefix(31))
                settings.userName = v.isEmpty ? nil : v
            }), prompt: Text(fallback.userName ?? hostFullUserName()))
            .help("The Chooser's user name: the name file servers and other Macs on the network know you by.")
            TextField("AppleShare volume", text: Binding(get: { settings.appleShare ?? "" }, set: {
                let v = $0.trimmingCharacters(in: .whitespaces)
                settings.appleShare = v.isEmpty ? nil : v
            }), prompt: Text(fallback.appleShare.map { $0.isEmpty ? "none" : $0 } ?? "tcp:host/Volume or atalk:Server:AFPServer@*/Volume"))
            .help("A file server's volume, mounted as a disk while the program runs: tcp:host/Volume reaches it over "
                  + "TCP/IP, atalk:Server:AFPServer@*/Volume over AppleTalk (with AppleTalk on). Add user:password@ "
                  + "before the server to log in; without it you are a guest.")
        }
        Section("Printing") {
            PrinterPicker(printer: $settings.printer, folder: $settings.printFolder, hosts: printers, inherit: inherit,
                          inherited: fallback)
            Picker("Printer driver", selection: $settings.printDriver) {
                Text("\(inherit) (\(fallback.printDriver == "own" ? "the driver's own" : "Blue Box's"))").tag(String?.none)
                Text("Blue Box's").tag(String?.some("blue-box"))
                Text("The driver's own").tag(String?.some("own"))
            }
            .help("Who prints for a printer driver in the System Folder chosen in the Chooser (Apple's StyleWriter "
                  + "for a StyleWriter, or another driver file): Blue Box, as it prints for the Chooser's own "
                  + "devices, or the driver's own code (its .XPrint driver and PDEFs, as the System's Printing "
                  + "Manager ran them; QuickDraw GX is then not offered).")
        }
        Section {
            internetField("Real name", \.realName)
            internetField("Email address", \.email, example: "you@example.com")
            internetField("Organization", \.organization)
            internetField("Mail account", \.mailAccount, example: "user@pop.example.com")
            internetField("Outgoing mail (SMTP)", \.smtpHost, example: "smtp.example.com")
            internetField("News server (NNTP)", \.newsHost, example: "news.example.com")
            internetField("Home page", \.homePage, example: "http://…")
            internetField("Search page", \.searchPage, example: "http://…")
        } header: {
            Text("Internet")
        } footer: {
            Text("Internet Config's preferences: programs that use Internet Config (Internet Explorer, Netscape 4, "
                 + "Fetch, mail and news readers) read them instead of asking. Programs that keep their own settings "
                 + "still use those.")
        }
        Section("Proxies") {
            internetField("Web proxy (HTTP)", \.httpProxy, example: "host:port", proxy: true)
            internetField("FTP proxy", \.ftpProxy, example: "host:port", proxy: true)
            internetField("Gopher proxy", \.gopherProxy, example: "host:port", proxy: true)
            internetField("SOCKS server", \.socks, example: "host:1080", proxy: true)
            internetField("No proxy for", \.noProxy, example: "local.lan, example.com")
            Picker("Passive FTP", selection: Binding(get: { settings.internet?.passiveFTP }, set: { v in
                var i = settings.internet ?? InternetSettings()
                i.passiveFTP = v
                settings.internet = i.isEmpty ? nil : i
            })) {
                Text("\(inherit) (\(fallback.internet?.passiveFTP.map { $0 ? "on" : "off" } ?? "the program's choice"))")
                    .tag(Bool?.none)
                Text("On").tag(Bool?.some(true))
                Text("Off").tag(Bool?.some(false))
            }
        }
    }

    /// One Internet Config preference as a text field: empty takes the
    /// default's value, shown as the prompt.  A proxy can be "none", which
    /// turns it off over a default that has one.
    private func internetField(_ label: String, _ path: WritableKeyPath<InternetSettings, String?>,
                               example: String? = nil, proxy: Bool = false) -> some View {
        let inherited = fallback.internet?[keyPath: path]
        let value = settings.internet?[keyPath: path]
        let valid = !proxy || value == nil || value == "none" || validHostPort(value!)
        return TextField(label, text: Binding(get: { settings.internet?[keyPath: path] ?? "" }, set: {
            let v = $0.trimmingCharacters(in: .whitespaces)
            var i = settings.internet ?? InternetSettings()
            i[keyPath: path] = v.isEmpty ? nil : v
            settings.internet = i.isEmpty ? nil : i
        }), prompt: Text(inherited.map { "\(inherit): \($0)" } ?? (proxy ? "none (\(example ?? "host:port"))" : example ?? "")))
        .foregroundStyle(valid ? Color.primary : Color.red)
        .help(proxy ? "host:port, or none to turn it off" + (isDefault ? "" : " for this application") + "."
              : "Leave empty for " + (isDefault ? "none." : "the default's."))
    }

    private static let appleTalkHelp: String =
        "LocalTalk over UDP (multicast): copies on this Mac find each other, or, on the local network "
        + "through the interface chosen, other Macs, emulators and AppleTalk routers that speak LToUDP. "
        + "EtherTalk bridged onto a wired interface reaches real Macs, file servers and routers (Wi-Fi "
        + "interfaces aren't offered: access points drop its frames); it "
        + "asks for an administrator password each time AppleTalk opens, for a moment's access to "
        + "the interface's raw frames."

    private func appletalkName(_ a: String) -> String {
        switch a {
        case "lan": return "On the local network (automatic interface)"
        case let b where b.hasPrefix("bridge:"): return "EtherTalk bridged onto \(b.dropFirst(7))"
        case let l where l.hasPrefix("lan:"): return "Local network through \(l.dropFirst(4))"
        case let r where r.hasPrefix("router:"): return "Through the router hub \(r.dropFirst(7))"
        case "off": return "Off"
        default: return "This Mac only"
        }
    }

    private func displayName(_ d: String?) -> String {
        switch d {
        case "rootless": return "Rootless windows"
        case "screen": return "The whole screen in a window"
        default: return "Rootless, or the whole screen when wanted"
        }
    }

    private func screenName(_ s: String?) -> String {
        switch s {
        case nil: return "the display's"
        case "display": return "The display's"
        case let v?: return v.replacingOccurrences(of: "x", with: "×")
        }
    }

    /// Mac screens' own sizes, and one set otherwise.
    private func screenSizes(including set: String?) -> [String] {
        let sizes = ["512x342", "640x480", "832x624", "1024x768", "1152x870", "1280x1024", "1600x1200"]
        guard let set, set != "display", !sizes.contains(set) else { return sizes }
        return sizes + [set]
    }

    private func scaleName(_ v: Double) -> String { v == 1.5 ? "1.5×" : "\(Int(v))×" }
    private func cpuName(_ m: Int) -> String {
        switch m {
        case powerPCSetting: return "PowerPC (fat applications)"
        case 68000: return "68000, a Mac SE (68k code)"
        case 68020: return "68020, a Mac II (68k code)"
        case 68030: return "68030, a Mac IIci (68k code)"
        default: return "68040, a Quadra 800 (68k code)"
        }
    }
    private func powerPCName(_ p: String) -> String { p == "g3" ? "G3 (no AltiVec)" : "G4 (with AltiVec)" }
    private func fpuName(_ f: Int) -> String {
        f == 0 ? "None" : f == 68040 ? "The 68040's own" : "\(f)"
    }
    private func appearanceName(_ a: String) -> String {
        switch a {
        case "bw", "classic": return "Black and white"
        case "native": return "macOS window frames"
        case "platinum": return "Platinum"
        default: return "Theme: \(a)"
        }
    }
    private func highlightName(_ h: String) -> String { h == "host" ? "macOS's selection colour" : h }

    private func depthName(_ d: Int) -> String {
        switch d {
        case 1: return "Black and white"
        case 2: return "4 colours"
        case 4: return "16 colours"
        case 8: return "256 colours"
        case 16: return "Thousands of colours"
        default: return "Millions of colours"
        }
    }
}

/// The highlight colour: the host's selection colour, or one of your own.
struct HighlightPicker: View {
    @Binding var highlight: String?
    let inherit: String
    let inheritedName: String

    private enum Kind: Hashable { case inherit, host, custom }

    var body: some View {
        let kind: Kind = highlight == nil ? .inherit : highlight == "host" ? .host : .custom
        Picker("Highlight colour", selection: Binding(get: { kind }, set: { k in
            switch k {
            case .inherit: highlight = nil
            case .host: highlight = "host"
            case .custom: if kind != .custom { highlight = "#CCCCFF" }
            }
        })) {
            Text("\(inherit) (\(inheritedName))").tag(Kind.inherit)
            Text("macOS's selection colour").tag(Kind.host)
            Text("Custom").tag(Kind.custom)
        }
        if kind == .custom {
            ColorPicker("Custom colour", selection: Binding(get: { color(highlight) }, set: { highlight = hex($0) }),
                        supportsOpacity: false)
        }
    }

    private func color(_ s: String?) -> Color {
        guard let s, let rgb = parseHighlight(s) else { return .blue }
        return Color(red: Double(rgb.0) / 65535, green: Double(rgb.1) / 65535, blue: Double(rgb.2) / 65535)
    }

    private func hex(_ c: Color) -> String {
        let ns = NSColor(c).usingColorSpace(.sRGB) ?? .systemBlue
        func b(_ v: CGFloat) -> Int { Int((v * 255).rounded()) }
        return String(format: "#%02X%02X%02X", b(ns.redComponent), b(ns.greenComponent), b(ns.blueComponent))
    }
}

// MARK: - The application

@MainActor final class ShellDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate, NSMenuItemValidation {
    var window: NSWindow?
    var snapshotsWindow: NSWindow?
    var statusItem: NSStatusItem?
    let model = ShellModel()
#if canImport(Sparkle)
    /// Software updates: only the shell checks for them, and only in
    /// Blue Box.app, whose Info.plist names the feed and whose Frameworks
    /// folder holds Sparkle (weakly linked: a copy of the program on the
    /// PATH runs without it).  Started once the shell has launched.
    let updates: SPUStandardUpdaterController? =
        Bundle.main.bundleIdentifier == shellBundleIdentifier
            && Bundle.main.object(forInfoDictionaryKey: "SUFeedURL") != nil
            && NSClassFromString("SPUStandardUpdaterController") != nil
        ? SPUStandardUpdaterController(startingUpdater: false, updaterDelegate: nil, userDriverDelegate: nil) : nil
#endif
    var checksForUpdates: Bool {
#if canImport(Sparkle)
        return updates != nil
#else
        return false
#endif
    }

    /// `bluebox browser [folder]`: a browser window opens instead of the
    /// shell's.
    var initialBrowser: String?

    /// Blue Box.app's scripting (Scripting.swift): the dictionary's
    /// objects act on this model, and Open Documents and Quit are taken
    /// before the event the shell was launched with arrives.
    func applicationWillFinishLaunching(_ notification: Notification) {
        ShellScripting.backend = ShellScriptingBackend(model: model)
        ShellAppleEvents.shared.dropped = { [model] urls in model.importFiles(urls) }
        ShellAppleEvents.shared.install()
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
#if canImport(Sparkle)
        updates?.startUpdater()
#endif
        BrowserWindowController.model = model
        if let folder = initialBrowser {
            let browser = BrowserWindowController.open(at: folder)
            // For tests and documentation: the window drawn to a PNG (not
            // shown on the screen), then quit.
            if let out = ProcessInfo.processInfo.environment["BLUEBOX_BROWSER_SNAPSHOT"] {
                if let sel = ProcessInfo.processInfo.environment["BLUEBOX_BROWSER_SELECT"] {
                    browser.selectForSnapshot(sel)
                }
                let keys = ProcessInfo.processInfo.environment["BLUEBOX_BROWSER_KEYS"] ?? ""
                DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
                    MainActor.assumeIsolated {
                        browser.runKeysForTest(keys.split(separator: ",").map(String.init)) {
                            browser.snapshot(to: out)
                            NSApp.terminate(nil)
                        }
                    }
                }
                return
            }
        } else {
            showWindow()
        }
        let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        item.button?.image = NSImage(systemSymbolName: "macwindow", accessibilityDescription: "Blue Box")
        let menu = NSMenu()
        menu.delegate = self
        item.menu = menu
        statusItem = item
    }

    /// The status item's menu, built as it opens: running, suspended
    /// (chosen, resumed) and recent applications, the window, quitting.
    private func header(_ title: String) -> NSMenuItem {
        let item = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        item.isEnabled = false
        return item
    }

    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        model.readRegistry()
        let running = model.states.runningPaths
        if !running.isEmpty {
            menu.addItem(header("Running"))
            for path in running {
                let item = NSMenuItem(title: model.states.title(path), action: #selector(showProgram(_:)), keyEquivalent: "")
                item.target = self
                item.representedObject = path
                item.toolTip = "Bring it to the front"
                menu.addItem(item)
            }
            menu.addItem(.separator())
        }
        SuspendedMenuSection.items(model.states.suspendedPaths, target: self, resume: #selector(resumeProgram(_:)))
            .forEach { menu.addItem($0) }
        let sleeping = model.states.hibernatedPaths.compactMap { path in
            model.states.hibernated[path].map { (path: path, title: $0.title, at: $0.hibernatedDate) }
        }
        HibernatedMenuSection.items(sleeping, target: self, resume: #selector(showProgram(_:))).forEach { menu.addItem($0) }
        if !model.recent.isEmpty {
            menu.addItem(header("Recent"))
            for path in model.recent {
                let item = NSMenuItem(title: (path as NSString).lastPathComponent, action: #selector(launchRecent(_:)),
                                      keyEquivalent: "")
                item.target = self
                item.representedObject = path
                menu.addItem(item)
            }
            menu.addItem(.separator())
        }
        let open = NSMenuItem(title: "Open Blue Box", action: #selector(openWindow(_:)), keyEquivalent: "")
        open.target = self
        menu.addItem(open)
        let browse = NSMenuItem(title: "New Browser Window", action: #selector(newBrowserWindow(_:)), keyEquivalent: "")
        browse.target = self
        menu.addItem(browse)
        let snapshots = NSMenuItem(title: "Hibernated Snapshots…", action: #selector(showSnapshots(_:)), keyEquivalent: "")
        snapshots.target = self
        menu.addItem(snapshots)
        let importItem = NSMenuItem(title: "Import…", action: #selector(importFiles(_:)), keyEquivalent: "")
        importItem.target = self
        menu.addItem(importItem)
        menu.addItem(NSMenuItem(title: "Quit Blue Box", action: #selector(NSApplication.terminate(_:)), keyEquivalent: ""))
    }

    @objc func resumeProgram(_ sender: NSMenuItem) {
        if let path = sender.representedObject as? String, model.states.isSuspended(path) {
            model.toggleSuspend(path: path)
        }
    }

    @objc func showProgram(_ sender: NSMenuItem) {
        if let path = sender.representedObject as? String { model.openProgram(path: path) }
    }

    @objc func launchRecent(_ sender: NSMenuItem) {
        if let path = sender.representedObject as? String { model.openProgram(path: path) }
    }

    @objc func openWindow(_ sender: Any?) { showWindow() }
    @objc func newBrowserWindow(_ sender: Any?) {
        // Beside the folder the front browser shows, as the Finder's do.
        let front = NSApp.keyWindow?.windowController as? BrowserWindowController
        BrowserWindowController.open(at: front?.location)
    }

    /// The Dock icon's menu: a new browser window.
    func applicationDockMenu(_ sender: NSApplication) -> NSMenu? {
        let menu = NSMenu()
        let item = NSMenuItem(title: "New Browser Window", action: #selector(newBrowserWindow(_:)), keyEquivalent: "")
        item.target = self
        menu.addItem(item)
        let open = NSMenuItem(title: "Open Blue Box", action: #selector(openWindow(_:)), keyEquivalent: "")
        open.target = self
        menu.addItem(open)
        return menu
    }

    /// The "Open in Blue Box" service (NSServices in Blue Box.app's
    /// Info.plist), for files chosen in the macOS Finder: a classic
    /// program, or a document whose program is in Blue Box, opens in a
    /// run; a folder opens in a browser window; anything else is shown
    /// in one, selected.
    @objc func openInBlueBox(_ pboard: NSPasteboard, userData: String?, error: AutoreleasingUnsafeMutablePointer<NSString?>) {
        let urls = pboard.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true]) as? [URL] ?? []
        guard !urls.isEmpty else {
            error.pointee = "No files were given to open in Blue Box." as NSString
            return
        }
        let reveal = model.openFiles(urls.map(\.path)).filter { FileManager.default.fileExists(atPath: $0) }
        if let first = reveal.first {
            BrowserWindowController.open(at: (first as NSString).deletingLastPathComponent,
                                         selecting: reveal.filter { ($0 as NSString).deletingLastPathComponent
                                             == (first as NSString).deletingLastPathComponent })
        }
    }
    @objc func showSnapshots(_ sender: Any?) {
        if let w = snapshotsWindow {
            w.makeKeyAndOrderFront(nil)
            NSApp.activate(ignoringOtherApps: true)
            return
        }
        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 640, height: 360),
                         styleMask: [.titled, .closable, .miniaturizable, .resizable], backing: .buffered, defer: false)
        w.title = "Hibernated Snapshots"
        w.isReleasedWhenClosed = false
        w.contentView = NSHostingView(rootView: SnapshotsView(model: model))
        w.center()
        w.setFrameAutosaveName("BlueBoxSnapshots")
        w.makeKeyAndOrderFront(nil)
        snapshotsWindow = w
        NSApp.activate(ignoringOtherApps: true)
    }
    @objc func importFiles(_ sender: Any?) { model.chooseImport() }
    @objc func importFonts(_ sender: Any?) { model.chooseFontImport() }
    @objc func refreshLibrary(_ sender: Any?) { model.refresh() }
    @objc func checkForUpdates(_ sender: Any?) {
#if canImport(Sparkle)
        updates?.checkForUpdates(sender)
#endif
    }

    /// The browser window in front, if one is.
    private var frontBrowser: BrowserWindowController? {
        (NSApp.keyWindow ?? NSApp.mainWindow)?.windowController as? BrowserWindowController
    }

    /// Command-O: the browser's Open, or the shell's Import….
    @objc func openOrImport(_ sender: Any?) {
        if let b = frontBrowser { b.openSelection(sender) } else { model.chooseImport() }
    }

    /// Command-R: the browser's Show Original, or Refresh Library.
    @objc func originalOrRefresh(_ sender: Any?) {
        if let b = frontBrowser { b.showOriginal(sender) } else { model.refresh() }
    }

    /// Check for Updates… is dimmed while a check or an install is under way.
    /// The items Command-O and Command-R stand for are named for the window
    /// in front; their plain items (no key) show only beside a browser.
    func validateMenuItem(_ item: NSMenuItem) -> Bool {
        let browser = frontBrowser
        switch item.action {
        case #selector(openOrImport(_:)):
            item.title = browser != nil ? "Open" : "Import…"
            return browser.map { !$0.selectedForMenu.isEmpty } ?? true
        case #selector(originalOrRefresh(_:)):
            item.title = browser != nil ? "Show Original" : "Refresh Library"
            return browser.map { $0.canShowOriginal($0.selectedForMenu) } ?? true
        case #selector(importFiles(_:)), #selector(refreshLibrary(_:)):
            item.isHidden = item.keyEquivalent.isEmpty && browser == nil && item.menu?.title == "File"
            return true
        default: break
        }
#if canImport(Sparkle)
        if item.action == #selector(checkForUpdates(_:)) { return updates?.updater.canCheckForUpdates ?? false }
#endif
        return true
    }

    /// Clicking the Dock icon brings the window back.
    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        if !flag { showWindow() }
        return true
    }

    private func showWindow() {
        if let window {
            window.makeKeyAndOrderFront(nil)
            NSApp.activate(ignoringOtherApps: true)
            return
        }
        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 900, height: 560),
                         styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
                         backing: .buffered, defer: false)
        w.title = "Blue Box"
        w.isReleasedWhenClosed = false
        w.contentView = NSHostingView(rootView: ShellView(model: model))
        w.center()
        w.setFrameAutosaveName("BlueBoxShell")
        w.makeKeyAndOrderFront(nil)
        window = w
        NSApp.activate(ignoringOtherApps: true)
        // For tests and documentation: draw the window to a PNG and quit.
        if let out = ProcessInfo.processInfo.environment["BLUEBOX_SHELL_SNAPSHOT"] {
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
                if let view = w.contentView, let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) {
                    view.cacheDisplay(in: view.bounds, to: rep)
                    try? rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: out))
                }
                NSApp.terminate(nil)
            }
        }
    }

    /// The status item keeps the shell in the background, like the Finder.
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    /// Files dropped on the Dock icon are imported too.
    func application(_ application: NSApplication, open urls: [URL]) { model.importFiles(urls) }
}

/// File › Hibernated Snapshots…: every snapshot kept (a resumed one stays
/// until deleted), newest first, each with its thumbnail, its program, when
/// it hibernated, on what, its size and whether opening its program offers
/// it; Resume (that snapshot, in a process of its own), Show in Finder and
/// Move to Trash.
struct SnapshotsView: View {
    @ObservedObject var model: ShellModel
    @State private var snapshots: [SnapshotInfo] = []
    @State private var selection: String?
    @State private var trashing: SnapshotInfo?

    var body: some View {
        VStack(spacing: 0) {
            if snapshots.isEmpty {
                Text("No hibernated snapshots").foregroundStyle(.secondary).frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                List(snapshots, id: \.path, selection: $selection) { s in
                    HStack(spacing: 10) {
                        SnapshotThumbnailView(png: s.thumbnail).scaleEffect(0.75).frame(width: 96, height: 72)
                        VStack(alignment: .leading, spacing: 2) {
                            HStack(spacing: 4) {
                                if s.entered { Image(systemName: "moon.zzz.fill").foregroundStyle(.indigo).font(.caption) }
                                Text(s.title)
                            }
                            Text("\(SnapshotFile.label(s.saved, savePoint: s.isSavePoint)) · \(s.details)").font(.caption)
                                .foregroundStyle(.secondary)
                            Text(state(s)).font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer()
                    }
                    .help(s.path)
                    .contextMenu { actions(s) }
                }
            }
            Divider()
            HStack {
                let chosen = snapshots.first { $0.path == selection }
                Button("Resume") { if let c = chosen { resume(c) } }
                    .disabled(chosen.map { whyNot($0) != nil } ?? true)
                    .help(chosen.flatMap { whyNot($0) } ?? "Go on from this snapshot")
                Button("Show in Finder") {
                    if let c = chosen { NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: c.path)]) }
                }
                .disabled(chosen == nil)
                Button("Move to Trash\u{2026}") { trashing = chosen }.disabled(chosen == nil)
                Spacer()
                Button { reload() } label: { Image(systemName: "arrow.clockwise") }.help("Look again")
            }
            .padding(10)
        }
        .frame(minWidth: 520, minHeight: 260)
        .onAppear { reload() }
        .onReceive(model.$states) { _ in reload() }
        .confirmationDialog("Move the snapshot of \(trashing?.title ?? "") to the Trash?", isPresented: Binding(
            get: { trashing != nil }, set: { if !$0 { trashing = nil } }), titleVisibility: .visible,
            presenting: trashing) { s in
            Button("Move to Trash", role: .destructive) {
                do {
                    try HibernatedSnapshots.delete(s.path, registry: model.registry)
                } catch {
                    model.messages.append("Could not move \(s.path) to the Trash: \(error.localizedDescription)")
                }
                model.readRegistry()
                reload()
            }
            Button("Cancel", role: .cancel) {}
        } message: { s in
            Text(s.entered ? "Opening \(s.title) no longer offers it. You can put it back from the Trash and resume it from here."
                 : "You can put it back from the Trash.")
        }
    }

    @ViewBuilder private func actions(_ s: SnapshotInfo) -> some View {
        Button("Resume") { resume(s) }.disabled(whyNot(s) != nil)
        Button("Show in Finder") { NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: s.path)]) }
        Divider()
        Button("Move to Trash\u{2026}") { trashing = s }
    }

    private func state(_ s: SnapshotInfo) -> String {
        if let p = s.problem { return "unreadable: \(p)" }
        if !s.resumable { return "cannot be resumed by this build of Blue Box" }
        return s.entered ? "opening \(s.title) offers it" : "not offered when \(s.title) opens: resume it from here"
    }

    /// Why it cannot be resumed from here now, or nil: its saved state does
    /// not fit this build (or it is unreadable), or its program is running
    /// (quit it first).
    private func whyNot(_ s: SnapshotInfo) -> String? {
        if let p = s.unresumable { return "It cannot be resumed here: \(p)" }
        if let program = s.record?.program, model.states.isRunning(program) { return "\(s.title) is running: quit it first" }
        return nil
    }

    private func resume(_ s: SnapshotInfo) { model.resumeSnapshot(s.path, title: s.title) }

    private func reload() {
        snapshots = HibernatedSnapshots.list(folders: hibernatedFolders(), registry: model.registry)
        if let sel = selection, !snapshots.contains(where: { $0.path == sel }) { selection = nil }
    }
}

/// A program the shell started may come to the front when its window is
/// up, seconds later for a resumed one: macOS lets an app take the front
/// only from the active one, so the shell, while it is active, hands it on
/// once the child is an application (looked for often: the child asks to
/// come forward as soon as it is one, and asks again while the shell is in
/// front, activateFromShell).
@MainActor func yieldActivation(toChild pid: Int32, tries: Int = 200) {
    guard #available(macOS 14, *), tries > 0, NSApp.isActive else { return }
    if let child = NSRunningApplication(processIdentifier: pid), child.activationPolicy != .prohibited {
        NSApp.yieldActivation(to: child)
        return
    }
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) {
        MainActor.assumeIsolated { yieldActivation(toChild: pid, tries: tries - 1) }
    }
}

/// A run comes to the front.  Started by the shell (its parent), it may
/// ask before the shell has handed it the front (yieldActivation), and
/// macOS then leaves the shell's window in front, the program behind it,
/// held back (and its sound with it) as one not seen; so it asks again
/// while the shell is still the front application, for a few seconds.
/// It never takes the front from another application the user went to.
@MainActor func activateFromShell(tries: Int = 30) {
    NSApp.activate(ignoringOtherApps: true)
    guard tries > 0, !NSApp.isActive,
          NSWorkspace.shared.frontmostApplication?.processIdentifier == getppid() else { return }
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) {
        MainActor.assumeIsolated { if !NSApp.isActive { activateFromShell(tries: tries - 1) } }
    }
}

func shellCommand(_ args: [String], browser: String? = nil) -> Never {
    MainActor.assumeIsolated {
        let app = NSApplication.shared
        let snapshot = ProcessInfo.processInfo.environment["BLUEBOX_BROWSER_SNAPSHOT"] != nil && browser != nil
        app.setActivationPolicy(snapshot ? .prohibited : .regular)
        app.applicationIconImage = blueBoxIconImage()
        let delegate = ShellDelegate()
        delegate.initialBrowser = browser
        app.delegate = delegate
        app.servicesProvider = delegate
        app.mainMenu = shellMenu(updates: delegate.checksForUpdates)
        withExtendedLifetime(delegate) { app.run() }
    }
    exit(0)
}

@MainActor private func shellMenu(updates: Bool) -> NSMenu {
    let main = NSMenu()
    let appItem = NSMenuItem()
    main.addItem(appItem)
    let appMenu = NSMenu()
    appMenu.addItem(withTitle: "About Blue Box", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)),
                    keyEquivalent: "")
    if updates {
        // Sent up the responder chain to the application's delegate.
        appMenu.addItem(withTitle: "Check for Updates…", action: #selector(ShellDelegate.checkForUpdates(_:)),
                        keyEquivalent: "")
    }
    appMenu.addItem(.separator())
    appMenu.addItem(withTitle: "Hide Blue Box", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
    appMenu.addItem(withTitle: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)),
                    keyEquivalent: "h").keyEquivalentModifierMask = [.command, .option]
    appMenu.addItem(withTitle: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "")
    appMenu.addItem(.separator())
    appMenu.addItem(withTitle: "Quit Blue Box", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
    appItem.submenu = appMenu
    let fileItem = NSMenuItem()
    main.addItem(fileItem)
    let file = NSMenu(title: "File")
    // The browser's items go up the responder chain to the front browser
    // window, and are dimmed without one.  Command-O and Command-R are the
    // browser's Open and Show Original with a browser in front, else the
    // shell's Import… and Refresh Library (one item each, renamed as the
    // front window changes: a menu gives a key to its first item that has
    // it, enabled or not).
    file.addItem(withTitle: "New Browser Window", action: #selector(ShellDelegate.newBrowserWindow(_:)), keyEquivalent: "n")
    file.addItem(withTitle: "New Tab", action: #selector(NSResponder.newWindowForTab(_:)), keyEquivalent: "t")
    file.addItem(withTitle: "New Folder", action: #selector(BrowserWindowController.newFolder(_:)), keyEquivalent: "n")
        .keyEquivalentModifierMask = [.command, .shift]
    file.addItem(withTitle: "Open", action: #selector(ShellDelegate.openOrImport(_:)), keyEquivalent: "o")
    file.addItem(withTitle: "Quick Look", action: #selector(BrowserWindowController.quickLook(_:)), keyEquivalent: "y")
    file.addItem(.separator())
    file.addItem(withTitle: "Get Info", action: #selector(BrowserWindowController.getInfo(_:)), keyEquivalent: "i")
    file.addItem(withTitle: "Rename", action: #selector(BrowserWindowController.rename(_:)), keyEquivalent: "")
    file.addItem(withTitle: "Duplicate", action: #selector(BrowserWindowController.duplicate(_:)), keyEquivalent: "d")
    file.addItem(withTitle: "Make Alias", action: #selector(BrowserWindowController.makeAlias(_:)), keyEquivalent: "a")
        .keyEquivalentModifierMask = [.command, .control]
    file.addItem(withTitle: "Show Original", action: #selector(ShellDelegate.originalOrRefresh(_:)), keyEquivalent: "r")
    file.addItem(withTitle: "Move to Trash", action: #selector(BrowserWindowController.moveToTrashOrPutBack(_:)),
                 keyEquivalent: "\u{8}")
    file.addItem(withTitle: "Empty Trash…", action: #selector(BrowserWindowController.emptyTrash(_:)), keyEquivalent: "\u{8}")
        .keyEquivalentModifierMask = [.command, .shift]
    file.addItem(withTitle: "Save as MacBinary…", action: #selector(BrowserWindowController.saveMacBinary(_:)), keyEquivalent: "")
    file.addItem(withTitle: "Import into Library", action: #selector(BrowserWindowController.importIntoLibrary(_:)),
                 keyEquivalent: "")
    file.addItem(.separator())
    // Sent up the responder chain to the application's delegate.
    file.addItem(withTitle: "Import…", action: #selector(ShellDelegate.importFiles(_:)), keyEquivalent: "")
    file.addItem(withTitle: "Import Fonts from Disk Image…", action: #selector(ShellDelegate.importFonts(_:)),
                 keyEquivalent: "")
    file.addItem(withTitle: "Refresh Library", action: #selector(ShellDelegate.refreshLibrary(_:)), keyEquivalent: "")
    file.addItem(.separator())
    file.addItem(withTitle: "Hibernated Snapshots…", action: #selector(ShellDelegate.showSnapshots(_:)), keyEquivalent: "")
    file.addItem(.separator())
    file.addItem(withTitle: "Close Window", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
    fileItem.submenu = file
    let editItem = NSMenuItem()
    main.addItem(editItem)
    // The standard Edit menu, sent to whatever has the focus (the search
    // field, the settings' text fields).
    let edit = NSMenu(title: "Edit")
    edit.addItem(withTitle: "Undo", action: Selector(("undo:")), keyEquivalent: "z")
    edit.addItem(withTitle: "Redo", action: Selector(("redo:")), keyEquivalent: "z").keyEquivalentModifierMask = [.command, .shift]
    edit.addItem(.separator())
    edit.addItem(withTitle: "Cut", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
    edit.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
    edit.addItem(withTitle: "Paste", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
    edit.addItem(withTitle: "Delete", action: #selector(NSText.delete(_:)), keyEquivalent: "")
    edit.addItem(withTitle: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
    edit.addItem(.separator())
    edit.addItem(withTitle: "Find", action: #selector(BrowserWindowController.focusSearch(_:)), keyEquivalent: "f")
    editItem.submenu = edit
    // The browser's View and Go menus.
    let viewItem = NSMenuItem()
    main.addItem(viewItem)
    let view = NSMenu(title: "View")
    view.addItem(withTitle: "as Icons", action: #selector(BrowserWindowController.viewAsIcons(_:)), keyEquivalent: "1")
    view.addItem(withTitle: "as List", action: #selector(BrowserWindowController.viewAsList(_:)), keyEquivalent: "2")
    view.addItem(withTitle: "as Columns", action: #selector(BrowserWindowController.viewAsColumns(_:)), keyEquivalent: "3")
    view.addItem(.separator())
    view.addItem(withTitle: "Clean Up", action: #selector(BrowserWindowController.cleanUp(_:)), keyEquivalent: "")
    view.addItem(withTitle: "Clean Up By Name", action: #selector(BrowserWindowController.cleanUpByName(_:)), keyEquivalent: "")
    view.addItem(.separator())
    view.addItem(withTitle: "Show Hidden Files", action: #selector(BrowserWindowController.toggleHidden(_:)), keyEquivalent: ".")
        .keyEquivalentModifierMask = [.command, .shift]
    view.addItem(withTitle: "Show Sidebar", action: #selector(NSSplitViewController.toggleSidebar(_:)), keyEquivalent: "s")
        .keyEquivalentModifierMask = [.command, .control]
    viewItem.submenu = view
    let goItem = NSMenuItem()
    main.addItem(goItem)
    let go = NSMenu(title: "Go")
    go.addItem(withTitle: "Back", action: #selector(BrowserWindowController.goBack(_:)), keyEquivalent: "[")
    go.addItem(withTitle: "Forward", action: #selector(BrowserWindowController.goForward(_:)), keyEquivalent: "]")
    go.addItem(withTitle: "Enclosing Folder", action: #selector(BrowserWindowController.goUp(_:)),
               keyEquivalent: String(Character(UnicodeScalar(NSUpArrowFunctionKey)!)))
    go.addItem(.separator())
    go.addItem(withTitle: "Library", action: #selector(BrowserWindowController.goLibrary(_:)), keyEquivalent: "l")
        .keyEquivalentModifierMask = [.command, .shift]
    go.addItem(withTitle: "Macintosh HD", action: #selector(BrowserWindowController.goDisk(_:)), keyEquivalent: "c")
        .keyEquivalentModifierMask = [.command, .shift]
    go.addItem(withTitle: "Home", action: #selector(BrowserWindowController.goHome(_:)), keyEquivalent: "h")
        .keyEquivalentModifierMask = [.command, .shift]
    go.addItem(withTitle: "Trash", action: #selector(BrowserWindowController.goTrash(_:)), keyEquivalent: "")
    goItem.submenu = go
    let windowItem = NSMenuItem()
    main.addItem(windowItem)
    let window = NSMenu(title: "Window")
    window.addItem(withTitle: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
    window.addItem(withTitle: "Zoom", action: #selector(NSWindow.performZoom(_:)), keyEquivalent: "")
    windowItem.submenu = window
    NSApp.windowsMenu = window
    return main
}
#endif

/// What a serial port connects to: a kind, and for some kinds a value
/// (a port number, host:port, or a device), kept as the spec that
/// `bluebox run --modem-port` takes.
struct PortPicker: View {
    let label: String
    @Binding var spec: String?
    let inherit: String
    let inherited: String
    @State private var devices: [String] = []

    enum Kind: String, CaseIterable { case modem, answer, tcp, listen, pty, device, stylewriter, none }

    private var kind: Kind? {
        guard let s = spec else { return nil }
        if s == "modem" { return .modem }
        if s.hasPrefix("modem:") { return .answer }
        if s.hasPrefix("tcp:") { return .tcp }
        if s.hasPrefix("listen:") { return .listen }
        if s == "pty" { return .pty }
        if s.hasPrefix("/") { return .device }
        if s == "stylewriter" || s.hasPrefix("stylewriter:") { return .stylewriter }
        return Kind.none /* "nothing", not unset */
    }

    private var value: String {
        guard let s = spec, let k = kind else { return "" }
        switch k {
        case .answer: return String(s.dropFirst(6))
        case .tcp: return String(s.dropFirst(4))
        case .listen: return String(s.dropFirst(7))
        case .device: return s
        case .stylewriter: return s.hasPrefix("stylewriter:") ? String(s.dropFirst(12)) : "2"
        default: return ""
        }
    }

    private func set(_ k: Kind?, _ v: String) {
        guard let k else { spec = nil; return }
        switch k {
        case .modem: spec = "modem"
        case .answer: spec = "modem:" + (v.isEmpty ? "2323" : v)
        case .tcp: spec = "tcp:" + (v.isEmpty ? "localhost:23" : v)
        case .listen: spec = "listen:" + (v.isEmpty ? "2323" : v)
        case .pty: spec = "pty"
        case .device: spec = v.hasPrefix("/") ? v : (devices.first ?? "/dev/cu.usbserial")
        case .stylewriter: spec = v.isEmpty || v == "2" ? "stylewriter" : "stylewriter:" + v
        case .none: spec = "none"
        }
    }

    private func name(_ k: Kind) -> String {
        switch k {
        case .modem: return "Modem (dials over the internet)"
        case .answer: return "Modem that answers calls on a port"
        case .tcp: return "TCP connection to a host"
        case .listen: return "TCP connection from a host"
        case .pty: return "Pseudo-terminal"
        case .device: return "Serial device"
        case .stylewriter: return "StyleWriter (prints what it is sent)"
        case .none: return "Nothing"
        }
    }

    private func describe(_ s: String) -> String {
        if s == "modem" { return "modem" }
        if s == "none" { return "nothing" }
        if s == "pty" { return "pseudo-terminal" }
        return s
    }

    var body: some View {
        Picker(label, selection: Binding(get: { kind }, set: { set($0, value) })) {
            Text("\(inherit) (\(describe(inherited)))").tag(Kind?.none)
            ForEach(Kind.allCases, id: \.self) { k in Text(name(k)).tag(Kind?.some(k)) }
        }
        .onAppear { devices = Self.serialDevices() }
        switch kind {
        case .answer?, .listen?:
            TextField("Port", text: Binding(get: { value }, set: { set(kind, $0) }))
        case .tcp?:
            TextField("Host:port", text: Binding(get: { value }, set: { set(kind, $0) }))
        case .device?:
            Picker("Device", selection: Binding(get: { value }, set: { set(.device, $0) })) {
                ForEach(Array(Set(devices + [value])).sorted(), id: \.self) { d in Text(d).tag(d) }
            }
        case .stylewriter?:
            Picker("Model", selection: Binding(get: { value }, set: { set(.stylewriter, $0) })) {
                ForEach([("1", "StyleWriter"), ("2", "StyleWriter II"), ("1200", "StyleWriter 1200"),
                         ("1500", "Color StyleWriter 1500"), ("2200", "Color StyleWriter 2200"),
                         ("2400", "Color StyleWriter 2400"), ("2500", "Color StyleWriter 2500")], id: \.0) { m in
                    Text(m.1).tag(m.0)
                }
            }
        default:
            EmptyView()
        }
    }

    /// The host's serial devices (/dev/cu.*).
    static func serialDevices() -> [String] {
        let names = (try? FileManager.default.contentsOfDirectory(atPath: "/dev")) ?? []
        return names.filter { $0.hasPrefix("cu.") }.map { "/dev/" + $0 }.sorted()
    }
}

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
            guard let sa = i.ifa_addr, sa.pointee.sa_family == UInt8(AF_INET),
                  i.ifa_flags & UInt32(IFF_LOOPBACK) == 0, i.ifa_flags & UInt32(IFF_UP) != 0 else { continue }
            var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            getnameinfo(sa, socklen_t(sa.pointee.sa_len), &host, socklen_t(host.count), nil, 0, NI_NUMERICHOST)
            let name = String(cString: i.ifa_name)
            if !out.contains(where: { $0.name == name }) {
                let bytes = host.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }
                out.append(NetworkInterface(name: name, address: String(decoding: bytes, as: UTF8.self)))
            }
        }
        return out
    }
}

/// Printing, as the Chooser chooses it: the print panel, a host printer
/// printed to without it, a LaserWriter on AppleTalk, or every job saved as
/// a PDF in a folder.
struct PrinterPicker: View {
    @Binding var printer: String?
    @Binding var folder: String?
    let hosts: [String]
    let inherit: String
    let inherited: AppSettings

    /// What a printer setting (with its folder) means, in words.
    static func describe(_ printer: String?, _ folder: String?) -> String {
        let p = printer ?? ((folder ?? "").isEmpty ? "panel" : "pdf")
        if p == "pdf" { return "saved as PDF in \((folder ?? "").isEmpty ? "a folder" : (folder! as NSString).abbreviatingWithTildeInPath)" }
        if p.hasPrefix("host:") { return "printed on \(p.dropFirst(5).replacingOccurrences(of: "_", with: " "))" }
        if p.hasPrefix("laserwriter:") { return "printed on the LaserWriter \(p.dropFirst(12).split(separator: "@").first ?? "")" }
        if p.hasPrefix("driver:") { return "the print panel (\(p.dropFirst(7)) chosen)" }
        for (prefix, name) in [("imagewriter:", "ImageWriter"), ("lq-imagewriter:", "LQ ImageWriter")] where p.hasPrefix(prefix) {
            return "printed on the \(name) on the \(p.dropFirst(prefix.count)) port"
        }
        if p.hasPrefix("stylewriter:") { return "the print panel (StyleWriter chosen)" }
        return "the print panel"
    }

    var body: some View {
        let current = printer ?? (folder.map { $0.isEmpty ? "panel" : "pdf" })
        Picker("Printed pages", selection: Binding(get: { current ?? "" }, set: { v in
            switch v {
            case "": printer = nil; folder = nil
            case "pdf":
                if (folder ?? "").isEmpty { choose() }
                if !(folder ?? "").isEmpty { printer = "pdf" }
            default: printer = v
            }
        })) {
            Text("\(inherit) (\(Self.describe(inherited.printer, inherited.printFolder)))").tag("")
            Text("The print panel").tag("panel")
            Text(Self.describe("pdf", folder) + (current == "pdf" ? "" : "…")).tag("pdf")
            ForEach(hosts, id: \.self) { h in
                Text(h.replacingOccurrences(of: "_", with: " ")).tag("host:" + h)
            }
            if let c = current, c.hasPrefix("laserwriter:") || c.hasPrefix("driver:") || c.hasPrefix("imagewriter:") || c.hasPrefix("lq-imagewriter:") || c.hasPrefix("stylewriter:") || (c.hasPrefix("host:") && !hosts.contains(String(c.dropFirst(5)))) {
                Text(Self.describe(c, folder)).tag(c)
            }
        }
        .help("Where a program's printing goes, as its Chooser chooses: the print panel, one of this Mac's printers "
              + "(no panel), or a PDF file in a folder, named after the document and the time. LaserWriters on "
              + "AppleTalk are chosen in the Chooser, in the Apple menu.")
        if current == "pdf" {
            Button("Choose Folder…") { choose() }
        }
    }

    private func name(_ path: String) -> String { (path as NSString).abbreviatingWithTildeInPath }

    private func choose() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.prompt = "Choose"
        if panel.runModal() == .OK, let url = panel.url {
            folder = url.path
            printer = "pdf"
        }
    }
}
