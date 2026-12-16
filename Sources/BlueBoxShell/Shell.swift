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
    /// The library (it moves with Defaults › Locations).
    @Published private(set) var library = defaultLibrary()
    /// Where a library or disk is being moved to, while it is.
    @Published private(set) var moving: [StorageKind: String] = [:]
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
        let places = ShellContents.places(apps, query: query)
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
        openStartupItemsAtStart()
    }

    // MARK: The System Folder's Startup Items and extensions

    /// As the shell starts, the Startup Items open when the preference says
    /// and no classic program is running yet.
    private func openStartupItemsAtStart() {
        guard shellOpensStartupItems(preferences: blueBoxPreferences(), running: runningPrograms()) else { return }
        Task.detached(priority: .userInitiated) {
            let items = ownStartupItems()
            await MainActor.run {
                for args in startupRunArguments(items) {
                    if args.count > 1 {
                        self.openDocuments(Array(args.dropFirst()), application: args[0])
                    } else {
                        self.openProgram(path: args[0])
                    }
                }
            }
        }
    }

    var startupItemsBinding: Binding<Bool> {
        Binding(get: { blueBoxPreferences().startupItems ?? false }, set: { on in
            var p = blueBoxPreferences()
            p.startupItems = on ? true : nil
            do { try p.write(dataFolder: dataFolder()) } catch { self.messages.append("Could not save it: \(error)") }
            self.objectWillChange.send()
        })
    }

    /// An extension's startup code loading at every launch (the defaults'
    /// extensions setting).
    func extensionBinding(_ item: SystemItem) -> Binding<Bool> {
        let ext = ExtensionItem(path: item.path, type: item.type, creator: item.creator, kind: .startup)
        return Binding(get: { extensionLoads(ext, in: self.settings[defaultSettingsKey]) }, set: { on in
            let s = settingExtension(ext, loads: on, in: self.settings[defaultSettingsKey] ?? AppSettings())
            storeSettings(s, key: defaultSettingsKey, in: &self.settings, library: self.library)
        })
    }

    // MARK: Locations

    func storage(_ kind: StorageKind) -> String { moving[kind] ?? (kind == .library ? library : defaultDisk()) }

    /// Defaults › Locations › Move…: a folder to keep the library or the
    /// disk in, then the move, away from the main thread.
    func chooseStorage(_ kind: StorageKind) {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.prompt = "Move Here"
        panel.message = "Choose a folder to keep \(kind.label) in (as \(kind.folderName) inside it)"
        NSApp.activate(ignoringOtherApps: true)
        guard panel.runModal() == .OK, let folder = panel.url?.path else { return }
        let running = runningPrograms()
        guard running.isEmpty else {
            messages.append("Quit the programs running first (\(running.joined(separator: ", "))): they have files open there")
            return
        }
        let snapshots = snapshotCount()
        if snapshots > 0 {
            let a = NSAlert()
            a.messageText = "Move \(kind.label) with hibernated snapshots?"
            a.informativeText = "\(snapshots) hibernated snapshot\(snapshots == 1 ? "" : "s") remember \(kind.label)'s "
                + "old place, and may not resume after the move. Resume or delete them first to be safe."
            a.addButton(withTitle: "Cancel")
            a.addButton(withTitle: "Move Anyway")
            guard a.runModal() == .alertSecondButtonReturn else { return }
        }
        moving[kind] = folder + "/" + kind.folderName
        messages.append("Moving \(kind.label) to \(abbreviatingHome(folder))\u{2026}")
        let data = dataFolder()
        Task.detached(priority: .userInitiated) {
            let result: String
            do {
                let dest = try moveStorage(kind, into: folder, dataFolder: data, running: runningPrograms(),
                                           snapshots: snapshots, force: true)
                result = "Moved \(kind.label) to \(abbreviatingHome(dest))"
            } catch {
                result = "Could not move \(kind.label): \(error)"
            }
            await MainActor.run {
                self.moving[kind] = nil
                self.messages.append(result)
                self.relocated()
            }
        }
    }

    /// The library or the disk moved: read from their places now.
    private func relocated() {
        library = defaultLibrary()
        for w in watchers { w.cancel() }
        watchers = []
        watchSystemFolder()
        sidebarCache = nil
        refreshInBackground()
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

    typealias Contents = ShellContents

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
        ShellContents.read(library: library, systemFolder: systemFolder)
    }

    func settingsBinding(_ key: String) -> Binding<AppSettings> {
        Binding(get: { self.settings[key] ?? AppSettings() },
                set: { new in storeSettings(new, key: key, in: &self.settings, library: self.library) })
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
        let (trashed, failures) = shellTrash(app.path, trash: moveToTrash)
        messages += failures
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
    func folderPath(_ node: ShellNode) -> String? { shellFolderPath(node, library: library, disk: defaultDisk()) }

    /// The applications in a sidebar folder, at any depth.
    func apps(in node: ShellNode) -> [ShellApp] { shellApps(apps, in: node) }

    /// Whether a folder may go to the Trash: one inside the library or on
    /// the classic disk, never a place itself nor the disk's System Folder.
    func canTrash(_ node: ShellNode) -> Bool { shellCanTrash(node, library: library, disk: defaultDisk()) }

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
        let (trashed, failures) = shellTrash(path, trash: moveToTrash)
        messages += failures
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
        // Get Software's tests drive the menus and never show a window.
        if WebWindowController.driven {
            return FileHandle.standardError.write(Data("web: Import… chosen (no panel while driven)\n".utf8))
        }
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = true
        panel.canChooseDirectories = false
        panel.prompt = "Import"
        panel.message = shellImportPrompt
        NSApp.activate(ignoringOtherApps: true)
        if panel.runModal() == .OK { importFiles(panel.urls) }
    }

    /// File > Import Fonts…: the fonts of a System disk image, or the font
    /// files themselves (the user's own), into Blue Box's Fonts folder, for
    /// every run after.
    func chooseFontImport() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = true
        panel.prompt = "Import Fonts"
        panel.message = "Choose a System disk image (.img, .dsk, .dmg, or gzipped), or font suitcases, a System file, "
            + "a folder or an archive of them, to take the fonts from"
        NSApp.activate(ignoringOtherApps: true)
        guard panel.runModal() == .OK, let url = panel.url else { return }
        let path = url.path
        let name = (path as NSString).lastPathComponent
        importing.append(name)
        Task.detached {
            let result: String
            do {
                let added = try importFonts(from: path)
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
                let (entry, failure, result) = shellImport(path, library: lib, force: force)
                await MainActor.run {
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
                    Button { WebWindowController.open() } label: { Label("Get Software…", systemImage: "globe") }
                        .help("Browse Macintosh Garden, Macintosh Repository or any site: what you download is imported")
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
                    Button { model.messages.removeAll() } label: { Image(systemName: "xmark") }
                        .buttonStyle(.borderless)
                        .help("Close")
                        .accessibilityLabel("Close")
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
            Section {
                ForEach(StorageKind.allCases, id: \.self) { kind in
                    LabeledContent(kind == .library ? "Library" : "Macintosh HD") {
                        HStack {
                            Text(abbreviatingHome(model.storage(kind))).lineLimit(1).truncationMode(.middle)
                                .foregroundStyle(.secondary)
                            Button("Move\u{2026}") { model.chooseStorage(kind) }
                                .disabled(!model.moving.isEmpty)
                        }
                    }
                }
            } header: {
                Text("Locations")
            } footer: {
                Text("Where the library and the classic Mac's disk are kept. Moving one waits until no classic program "
                     + "runs; across disks it is copied and checked before the original goes.")
            }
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
                Text(systemFolderIntro).foregroundStyle(.secondary)
            }
            ForEach(watchedSystemFolders, id: \.self) { folder in
                let items = model.systemItems.filter { $0.folder == folder }
                Section(folder) {
                    if folder == "Startup Items" {
                        Toggle("Open these when Blue Box starts", isOn: model.startupItemsBinding)
                            .help("As the shell starts with no classic program running, each item opens: a program in a "
                                  + "run of its own, an alias as its original, a document with its application")
                    }
                    if items.isEmpty {
                        Text("Empty").foregroundStyle(.secondary)
                    }
                    ForEach(items) { item in
                        HStack {
                            VStack(alignment: .leading) {
                                Text(item.name)
                                Text("\(item.detail ?? item.kind) · \(item.type)/\(item.creator)").font(.caption)
                                    .foregroundStyle(.secondary)
                            }
                            Spacer()
                            if item.loadable {
                                Toggle("Load at every launch", isOn: model.extensionBinding(item))
                                    .help("Run its startup code (INITs) as every program starts (the defaults' extensions "
                                          + "setting). Try it first with bluebox extensions check.")
                            }
                            if item.isLaunchable {
                                Button(model.states.isRunning(item.path) ? "Running" : "Launch") {
                                    model.openProgram(path: item.path)
                                }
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
/// defaults, or for the defaults themselves from the built-in value).  The
/// fields are SettingsFormModel's (SettingsFields.swift), which Linux's
/// shell draws too.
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
    @State private var devices: [String] = []

    var body: some View {
        let form = SettingsFormModel(themes: themes, printers: printers, isDefault: isDefault, fallback: fallback,
                                     known: known, serialDevices: devices)
        ForEach(form.sections(settings)) { section in
            if let footer = section.footer {
                Section {
                    fields(section, form)
                } header: {
                    Text(section.title)
                } footer: {
                    Text(footer)
                }
            } else {
                Section(section.title) { fields(section, form) }
            }
        }
        .onAppear { devices = hostSerialDevices() }
    }

    private func fields(_ section: SettingSection, _ form: SettingsFormModel) -> some View {
        ForEach(section.fields) { field in SettingFieldView(field: field, form: form, settings: $settings) }
    }
}

/// One field of the settings form.
struct SettingFieldView: View {
    let field: SettingField
    let form: SettingsFormModel
    @Binding var settings: AppSettings

    var body: some View {
        switch field.control {
        case .choice(let choices):
            Picker(field.label, selection: Binding(get: { field.get(settings) }, set: { v in
                if field.asksFolder(settings, v) { chooseFolder() } else { field.set(&settings, v) }
            })) {
                ForEach(choices, id: \.self) { c in Text(c.label).tag(c.value) }
            }
            .helpIfAny(field.help)
        case .toggle:
            Toggle(field.label, isOn: Binding(get: { field.get(settings) != nil }, set: { field.set(&settings, $0 ? "on" : nil) }))
                .helpIfAny(field.help)
        case .text(let prompt):
            let text = TextField(field.label, text: Binding(get: { field.get(settings) ?? "" }, set: { field.set(&settings, $0) }),
                                 prompt: prompt.map { Text($0) })
            if let valid = field.valid {
                text.foregroundStyle(valid(settings) ? Color.primary : Color.red).helpIfAny(field.help)
            } else {
                text.helpIfAny(field.help)
            }
        case .color:
            ColorPicker(field.label, selection: Binding(get: { color(field.get(settings)) }, set: { field.set(&settings, hex($0)) }),
                        supportsOpacity: false)
        case .folder(let button):
            Button(button) { chooseFolder() }
        }
    }

    private func chooseFolder() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.prompt = "Choose"
        if panel.runModal() == .OK, let url = panel.url { form.folderChosen(url.path, &settings) }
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

extension View {
    /// A tooltip, when there is one to show.
    @ViewBuilder func helpIfAny(_ text: String?) -> some View {
        if let text { help(text) } else { self }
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
    /// `bluebox web [address]`: a Get Software window instead (its
    /// address, or the start page for "").
    var initialWeb: String?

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
        if let web = initialWeb {
            WebWindowController.open(web.isEmpty ? nil : web)
            if WebWindowController.driven { return }
        } else if let folder = initialBrowser {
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
        let get = NSMenuItem(title: "Get Software…", action: #selector(getSoftware(_:)), keyEquivalent: "")
        get.target = self
        menu.addItem(get)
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
    /// File › Get Software…: a web window on the classic software sites (WebWindow.swift).
    /// A key held down repeats its key equivalent: one window a press.
    @objc func getSoftware(_ sender: Any?) {
        if let e = NSApp.currentEvent, e.type == .keyDown, e.isARepeat {
            if WebWindowController.driven { FileHandle.standardError.write(Data("web: Command-Shift-O held: no more windows\n".utf8)) }
            return
        }
        WebWindowController.open()
    }

    /// The Get Software window in front (the tests' window, never shown, when driven).
    private var frontWeb: WebWindowController? {
        if let c = NSApp.keyWindow?.windowController as? WebWindowController { return c }
        return WebWindowController.driven ? WebWindowController.windows.first : nil
    }

    /// Command-Left and -Right (and Control's, as the person may type them):
    /// Back and Forward in a Get Software window, as Safari's.  A page's
    /// text field takes them first (WebKit gives the menu only what the page
    /// didn't use).
    @objc func webGoBack(_ sender: Any?) { frontWeb?.goBack(sender) }
    @objc func webGoForward(_ sender: Any?) { frontWeb?.goForward(sender) }
    /// Go › Back and Forward (Command-[ and -]) reach a Get Software window
    /// by its controller; here only when none is key (the tests' window).
    @objc func goBack(_ sender: Any?) { frontWeb?.goBack(sender) }
    @objc func goForward(_ sender: Any?) { frontWeb?.goForward(sender) }
    @objc func importFonts(_ sender: Any?) { model.chooseFontImport() }
    @objc func refreshLibrary(_ sender: Any?) { model.refresh() }
    @objc func checkForUpdates(_ sender: Any?) {
#if canImport(Sparkle)
        updates?.checkForUpdates(sender)
#endif
    }

    /// Install Command Line Tools…: bluebox on the PATH and its tab
    /// completion where the shells look (InstallTools.swift), then what was
    /// done and what is left to add to a startup file.
    @objc func installCommandLineTools(_ sender: Any?) {
        guard let installer = appToolsInstaller() else {
            toolsAlert("The command line tools are installed from Blue Box.app.", "")
            return
        }
        do {
            let report = try installer.install()
            toolsAlert("The command line tools are installed.", report.text)
        } catch {
            toolsAlert("The command line tools could not be installed.", error.localizedDescription)
        }
    }

    /// Uninstall Command Line Tools: the links Install made (those pointing
    /// into a Blue Box.app), taken away.
    @objc func uninstallCommandLineTools(_ sender: Any?) {
        guard let installer = appToolsInstaller() else { return }
        do {
            let gone = try installer.remove()
            toolsAlert(gone.isEmpty ? "No command line tools of Blue Box's were installed." : "The command line tools are removed.",
                       gone.joined(separator: "\n"))
        } catch {
            toolsAlert("The command line tools could not be removed.", error.localizedDescription)
        }
    }

    private func toolsAlert(_ message: String, _ info: String) {
        let alert = NSAlert()
        alert.messageText = message
        alert.informativeText = info
        alert.runModal()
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
        case #selector(webGoBack(_:)), #selector(goBack(_:)): return frontWeb?.webView.canGoBack ?? false
        case #selector(webGoForward(_:)), #selector(goForward(_:)): return frontWeb?.webView.canGoForward ?? false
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

func shellCommand(_ args: [String], browser: String? = nil, web: String? = nil) -> Never {
    MainActor.assumeIsolated {
        let app = NSApplication.shared
        let snapshot = ProcessInfo.processInfo.environment["BLUEBOX_BROWSER_SNAPSHOT"] != nil && browser != nil
        app.setActivationPolicy(snapshot || (web != nil && WebWindowController.driven) ? .prohibited : .regular)
        app.applicationIconImage = blueBoxIconImage()
        let delegate = ShellDelegate()
        delegate.initialBrowser = browser
        delegate.initialWeb = web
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
    appMenu.addItem(withTitle: "Install Command Line Tools…", action: #selector(ShellDelegate.installCommandLineTools(_:)),
                    keyEquivalent: "")
    appMenu.addItem(withTitle: "Uninstall Command Line Tools", action: #selector(ShellDelegate.uninstallCommandLineTools(_:)),
                    keyEquivalent: "")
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
    // "O" (Shift implied), not "o" with Shift in its mask: an event whose
    // characters are "O" matches only this form.
    file.addItem(withTitle: "Get Software…", action: #selector(ShellDelegate.getSoftware(_:)), keyEquivalent: "O")
    file.addItem(withTitle: "Import Fonts…", action: #selector(ShellDelegate.importFonts(_:)),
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
    // Get Software's other Back and Forward keys, not shown: Command- and
    // Control-Left and -Right.
    for (title, action, arrow, mods) in [
        ("Back", #selector(ShellDelegate.webGoBack(_:)), NSLeftArrowFunctionKey, NSEvent.ModifierFlags.command),
        ("Forward", #selector(ShellDelegate.webGoForward(_:)), NSRightArrowFunctionKey, .command),
        ("Back", #selector(ShellDelegate.webGoBack(_:)), NSLeftArrowFunctionKey, .control),
        ("Forward", #selector(ShellDelegate.webGoForward(_:)), NSRightArrowFunctionKey, .control),
    ] {
        let item = NSMenuItem(title: title, action: action, keyEquivalent: String(Character(UnicodeScalar(arrow)!)))
        item.keyEquivalentModifierMask = mods
        item.isHidden = true
        item.allowsKeyEquivalentWhenHidden = true
        go.addItem(item)
    }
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
