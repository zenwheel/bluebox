// The Blue Box shell on Linux (bluebox shell, M12): macOS's shell window
// (Shell.swift) in GTK 4, by Sources/HostGTK/gtkshell.c.  A sidebar lists
// the defaults, the System Folder, the screen saver, the hibernated
// snapshots and every application in the library and on the classic Mac's
// disk, with their own icons and whether each is running, suspended or
// hibernated; an application's page launches it (its own `bluebox run`
// process, the window staying up), brings it to the front, suspends,
// resumes or hibernates it, moves it to the Trash, and holds its settings,
// the same form as macOS's (SettingsFields.swift), saved in the library's
// Settings.json.  A row's menu (right-click) has the same, and Show in
// Files.  Files dropped on the window, or chosen with Import…, are imported
// into the library; the window follows the library, the System Folder and
// the registry of running programs as they change.  The tray icon
// (gtktray.c) is macOS's status item: the running, suspended, hibernated
// and recent programs, the window, Import… and Quit.
//
// The runs are processes of their own: the registry (Running.swift) says
// what each is doing, and the shell asks a run through its socket
// (RunControl): suspend, resume, hibernate, front, debugger.
//
// For trying it without a person: BLUEBOX_SHELL_DRIVE=FILE runs the steps
// in FILE, one a line, through the same widgets a person would use (see
// ShellDriver), then quits.

#if os(Linux)
import Foundation
import BlueBoxHost
import ClassicFiles
import HostGTK

/// Work handed to GTK's main loop from any thread (bbshell_after).
final class MainLoopQueue: @unchecked Sendable {
    static let shared = MainLoopQueue()
    private let lock = NSLock()
    private var work: [Int32: @MainActor () -> Void] = [:]
    private var next: Int32 = 1

    func after(_ ms: Int = 0, _ f: @escaping @MainActor () -> Void) {
        lock.lock()
        let token = next
        next = next == Int32.max ? 1 : next + 1
        work[token] = f
        lock.unlock()
        bbshell_after(Int32(ms), token)
    }

    func take(_ token: Int32) -> (@MainActor () -> Void)? {
        lock.lock()
        defer { lock.unlock() }
        return work.removeValue(forKey: token)
    }
}

func later(_ ms: Int = 0, _ f: @escaping @MainActor () -> Void) { MainLoopQueue.shared.after(ms, f) }

@MainActor final class GTKShell {
    static var shared: GTKShell?

    enum Page: Equatable {
        case defaults, systemFolder, screenSaver, snapshots
        case app(String) /* by path */
    }

    let library = defaultLibrary()
    let disk = defaultDisk()
    var systemFolder: String { disk + "/System Folder" }
    private(set) var contents = ShellContents()
    private(set) var settings: [String: AppSettings] = [:]
    private var loading = true
    private var loads = 0
    private var refreshPending = false
    private(set) var page: Page = .defaults
    private var query = ""
    /// The sidebar's open folders, kept between runs; and those closed
    /// during the current search (all open otherwise while searching).
    private var expanded: Set<String> = Set(UserDefaults.standard.stringArray(forKey: "shellExpanded") ?? []) {
        didSet { UserDefaults.standard.set(Array(expanded), forKey: "shellExpanded") }
    }
    private var searchCollapsed: Set<String> = []
    private(set) var importing: [String] = []
    private(set) var messages: [String] = []
    /// Each application's icon, 16 and 32 pixels, read with the library.
    private var icons: [String: (small: IconImage?, large: IconImage?)] = [:]
    private var printers: [String] = []
    /// The page's settings fields, by id, and the form they came from.
    private(set) var fields: [String: SettingField] = [:]
    private var form: SettingsFormModel?

    // MARK: Reading the library

    func refreshInBackground() {
        loads += 1
        let load = loads, library = library, systemFolder = systemFolder, disk = disk
        let known = Set(icons.keys)
        DispatchQueue.global(qos: .userInitiated).async {
            let contents = ShellContents.read(library: library, systemFolder: systemFolder, disk: disk)
            // The icons of the applications not seen before, from their own
            // icon resources, as bluebox install draws them.
            var found: [String: (small: IconImage?, large: IconImage?)] = [:]
            for app in contents.apps where !known.contains(app.path) {
                let all = finderBundle(applicationAt: app.path).appIcons
                found[app.path] = (icon(all, at: 16), icon(all, at: 32))
            }
            let settings = loadSettings(library)
            later {
                guard let shell = GTKShell.shared, load == shell.loads else { return }
                shell.icons.merge(found) { _, new in new }
                shell.show(contents, settings: settings)
            }
        }
    }

    /// The library read: the sidebar again if what it lists changed, and
    /// the page if its application went or its settings changed elsewhere
    /// (a run keeps what the program chose: the whole screen, the Chooser's).
    private func show(_ new: ShellContents, settings newSettings: [String: AppSettings]) {
        let wasLoading = loading
        loading = false
        let listed = new.apps != contents.apps || new.systemItems != contents.systemItems || wasLoading
        let themed = new.themes != contents.themes
        let modules = new.modules != contents.modules
        let settled = encoded(newSettings) != encoded(settings)
        contents = new
        settings = newSettings
        if case .app(let path) = page, !contents.apps.contains(where: { $0.path == path }) { page = .defaults }
        watch()
        if listed { buildSidebar() }
        if listed || themed || settled || (modules && page == .screenSaver) { buildPage() }
    }

    private func encoded(_ s: [String: AppSettings]) -> Data? {
        let enc = JSONEncoder()
        enc.outputFormatting = [.sortedKeys]
        return try? enc.encode(s)
    }

    /// A change in a watched folder: read again once it settles.  The
    /// shell's own writes to Settings.json are no change to the list; in the
    /// folders holding the library and the disk, only those two count.  The
    /// registry's folder is the running programs'.
    func folderChanged(_ name: String, in folder: String) {
        if folder == registry.directory { return registryChanged() }
        if name == "Settings.json" || name.hasPrefix(".") || refreshPending { return }
        let places = [library, disk]
        if !places.contains(folder), places.map({ ($0 as NSString).deletingLastPathComponent }).contains(folder),
           !places.map({ ($0 as NSString).lastPathComponent }).contains(name) { return }
        refreshPending = true
        later(500) { [self] in
            refreshPending = false
            refreshInBackground()
        }
    }

    /// The library, the disk, the System Folder's folders and the
    /// registry's, each once it is there (a first run makes the disk; an
    /// import, the library).
    func watch() {
        let parents = Set([library, disk].map { ($0 as NSString).deletingLastPathComponent })
        for dir in parents.sorted() + [library, disk, systemFolder, registry.directory]
            + watchedSystemFolders.map({ systemFolder + "/" + $0 })
            where !watched.contains(dir) && FileManager.default.fileExists(atPath: dir) {
            bbshell_watch(dir)
            watched.insert(dir)
        }
    }

    private var watched: Set<String> = []

    func readPrinters() {
        DispatchQueue.global(qos: .utility).async {
            let names = hostPrinterNames()
            later {
                guard let shell = GTKShell.shared, names != shell.printers else { return }
                shell.printers = names
                shell.buildPage()
            }
        }
    }

    // MARK: The running programs

    /// The registry every run enters itself in (wherever it was started),
    /// and what it says of each program, with the shell's own children.
    let registry = defaultRegistry()
    private(set) var states = ProgramStates()
    private var children: [String: Process] = [:]
    /// Each hibernated program's newest snapshot: whether it resumes here.
    private var snapshotStatus: [String: SnapshotStatus] = [:]
    private var registryPending = false
    /// Recently launched applications, as macOS's status item lists them.
    private(set) var recent: [String] = (UserDefaults.standard.stringArray(forKey: "shellRecent") ?? [])
        .filter { FileManager.default.fileExists(atPath: $0) }

    func isRunning(_ path: String) -> Bool { states.isRunning(path) }

    private func registryChanged() {
        guard !registryPending else { return }
        registryPending = true
        later(150) { [self] in
            registryPending = false
            readRegistry()
        }
    }

    /// The registry read again: the sidebar's marks, the page and the tray's
    /// menu when what they show changed.  (A run that crashed leaves its
    /// entry, which reading removes: it is read every few seconds too.)
    func readRegistry() {
        try? FileManager.default.createDirectory(atPath: registry.directory, withIntermediateDirectories: true)
        let entries = registry.entries()
        let before = states
        states.registry(entries)
        for e in entries where e.state == .hibernated {
            if let snap = e.snapshot, snapshotStatus[snap] == nil { snapshotStatus[snap] = SnapshotFile.problem(snap) }
        }
        guard states != before else { return }
        buildSidebar()
        switch page {
        case .app(let path) where states.isRunning(path) != before.isRunning(path)
            || states.isSuspended(path) != before.isSuspended(path) || states.isHibernated(path) != before.isHibernated(path)
            || states.snapshots[path] != before.snapshots[path]:
            buildPage()
        case .snapshots: buildPage()
        default: break
        }
        buildTray()
    }

    /// Every few seconds, for runs that ended without a word.
    func pollRegistry() {
        later(3000) { [self] in
            readRegistry()
            pollRegistry()
        }
    }

    /// "Hibernated 2026-11-06 01:23" for a hibernated program (its newest
    /// snapshot, how many it has, and whether the newest resumes here), or
    /// nil: macOS's words.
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

    /// Open a program: launch it, resume a hibernated one from its newest
    /// snapshot that resumes here (its page lists the others), or bring it
    /// to the front if it is running (resumed if it is suspended).
    func openProgram(path: String) {
        switch states.open(path) {
        case .launch:
            if states.isHibernated(path), let snapshot = newestResumable(path) {
                launch(path: path, extra: ["--resume", snapshot])
            } else if states.isHibernated(path) {
                launch(path: path, extra: ["--fresh"])
            } else {
                launch(path: path)
            }
        case .activate(let pid): bringToFront(pid: pid)
        case .resume(let pid):
            ask(pid, .resume, name: (path as NSString).lastPathComponent)
            bringToFront(pid: pid)
        }
    }

    /// A hibernated program's snapshots, as opening it offers them.
    func snapshotRows(_ path: String) -> [SnapshotPicker.Row] {
        SnapshotPicker(program: RunningProgram.canonical(path), title: (path as NSString).lastPathComponent,
                       registry: registry).rows
    }

    private func newestResumable(_ path: String) -> String? { snapshotRows(path).first { $0.resumable }?.path }

    /// The button where Launch is: Launch, Suspend or Resume.
    func primaryAction(_ path: String) {
        if states.isRunning(path) { toggleSuspend(path: path) } else { openProgram(path: path) }
    }

    func toggleSuspend(path: String) {
        guard let pid = states.pids[path] else { return }
        ask(pid, states.isSuspended(path) ? .resume : .suspend, name: (path as NSString).lastPathComponent)
    }

    func hibernate(path: String) {
        guard let pid = states.pids[path] else { return }
        let name = (path as NSString).lastPathComponent
        say("Hibernating \(name)\u{2026}")
        ask(pid, .hibernate, name: name, timeout: 60) { shell, answer in
            if answer == .ok { shell.say("\(name) is hibernated: opening it resumes it") }
        }
    }

    func breakIntoDebugger(path: String) {
        guard let pid = states.pids[path] else { return }
        ask(pid, .debugger, name: (path as NSString).lastPathComponent)
    }

    /// Super-Alt-Ctrl-S (Make Save Point) and Super-Alt-Ctrl-R (Restore
    /// Save Point) in the shell, as macOS's run owns them: for the program
    /// whose page is shown, if it is running, forwarded to its run (which
    /// makes or goes back to the save point and shows "Saved"/"Restored"
    /// over its window).  Nothing shown to run: a word in the status bar.
    func makeSavePoint(save: Bool) {
        guard let app, let pid = states.pids[app.path], states.isRunning(app.path) else {
            return say(save ? "Select a running program to make a save point for"
                            : "Select a running program to go back to its save point")
        }
        ask(pid, save ? .savepoint : .restore, name: app.name)
    }

    func bringToFront(pid: Int32) {
        ask(pid, .front(token: activationToken()), name: states.pids.first { $0.value == pid }.map { ($0.key as NSString).lastPathComponent } ?? "it")
    }

    /// Ask a run, off the main thread; why it would not, in the status bar.
    private func ask(_ pid: Int32, _ command: RunCommand, name: String, timeout: Double = 5,
                     then: (@Sendable @MainActor (GTKShell, RunControlAnswer) -> Void)? = nil) {
        DispatchQueue.global(qos: .userInitiated).async {
            let answer = RunControl.send(command, to: pid, timeout: timeout)
            later {
                guard let shell = GTKShell.shared else { return }
                switch answer {
                case .ok: break
                case .refused(let why): shell.say("\(name): \(why)")
                case .unreachable(let why): shell.say("\(name) did not answer: \(why)")
                }
                then?(shell, answer)
                shell.readRegistry()
            }
        }
    }

    /// The focus handed on to a program the shell starts or brings forward.
    private func activationToken() -> String? {
        guard let t = bbshell_activation_token() else { return nil }
        defer { free(t) }
        return String(cString: t)
    }

    // MARK: Pages

    var app: ShellApp? {
        guard case .app(let path) = page else { return nil }
        return contents.apps.first { $0.path == path }
    }

    private var selectedRow: String {
        switch page {
        case .defaults: return "defaults"
        case .systemFolder: return "system"
        case .screenSaver: return "screensaver"
        case .snapshots: return "snapshots"
        case .app(let path): return path
        }
    }

    private var folders: [String: ShellNode] = [:]

    func buildSidebar() {
        folders = [:]
        bbshell_sidebar_begin()
        bbshell_sidebar_heading("Settings")
        bbshell_sidebar_row("defaults", "Defaults", "The settings every application gets unless its own say otherwise",
                            0, nil, 0, "preferences-system-symbolic", nil)
        bbshell_sidebar_row("system", "System Folder", "What installers have put in the classic Mac's System Folder",
                            0, nil, 0, "folder-symbolic", nil)
        bbshell_sidebar_row("screensaver", "Screen Saver", "After Dark modules, in a window or over the whole display",
                            0, nil, 0, "video-display-symbolic", nil)
        bbshell_sidebar_row("snapshots", "Hibernated Snapshots", "Every snapshot kept: resume one, show it or move it to the Trash",
                            0, nil, 0, "document-save-symbolic", nil)
        let places = ShellContents.places(contents.apps, query: query)
        for (place, nodes) in places {
            bbshell_sidebar_heading(place)
            rows(nodes, depth: 0)
        }
        if places.isEmpty && loading {
            bbshell_sidebar_note("Reading the library\u{2026}", true)
        } else if places.isEmpty && !query.isEmpty {
            bbshell_sidebar_note("No applications match", false)
        } else if places.isEmpty {
            bbshell_sidebar_note("No applications yet: import some with Import\u{2026} or drop them here", false)
        }
        bbshell_sidebar_end(selectedRow)
    }

    /// A row's mark: running (a dot), suspended or hibernated (their icons).
    private func badge(_ path: String) -> String? {
        if states.isSuspended(path) { return "icon:media-playback-pause-symbolic" }
        if states.isRunning(path) { return "\u{25CF}" }
        if states.isHibernated(path) { return "icon:weather-clear-night-symbolic" }
        return nil
    }

    private func rows(_ nodes: [ShellNode], depth: Int) {
        for node in nodes {
            if let app = node.app {
                let icon = icons[app.path]?.small
                var tip = app.folder.isEmpty ? app.name : app.folder + "/" + app.name
                if states.isSuspended(app.path) {
                    tip += " (suspended)"
                } else if states.isRunning(app.path) {
                    tip += " (running)"
                } else if let label = hibernationLabel(app.path) {
                    tip += " (\(label))"
                }
                withIcon(icon) { rgba, size in
                    bbshell_sidebar_row(app.path, app.name, tip, Int32(depth), rgba, size, nil, badge(app.path))
                }
            } else {
                folders[node.id] = node
                let open = isOpen(node)
                bbshell_sidebar_row(node.id, node.name, node.folder, Int32(depth), nil, 0,
                                    open ? "folder-open-symbolic" : "folder-symbolic", nil)
                if open { rows(node.children ?? [], depth: depth + 1) }
            }
        }
    }

    private func isOpen(_ node: ShellNode) -> Bool {
        query.isEmpty ? expanded.contains(node.id) : !searchCollapsed.contains(node.id)
    }

    func search(_ text: String) {
        searchCollapsed = []
        query = text
        buildSidebar()
    }

    func select(_ id: String) {
        if folders[id] != nil {
            // A folder opens or closes; the page stays.
            if query.isEmpty {
                if expanded.contains(id) { expanded.remove(id) } else { expanded.insert(id) }
            } else if searchCollapsed.contains(id) {
                searchCollapsed.remove(id)
            } else {
                searchCollapsed.insert(id)
            }
            later { GTKShell.shared?.buildSidebar() }
            return
        }
        switch id {
        case "defaults": page = .defaults
        case "system": page = .systemFolder
        case "screensaver": page = .screenSaver
        case "snapshots": page = .snapshots
        default: page = .app(id)
        }
        buildPage()
    }

    func buildPage() {
        fields = [:]
        form = nil
        switch page {
        case .defaults:
            bbshell_page_begin("defaults")
            bbshell_page_header("Defaults", nil, nil, 0, "preferences-system-symbolic", nil)
            bbshell_page_paragraph("Every classic application gets these unless its own settings say otherwise.")
            buildForm(SettingsFormModel(themes: contents.themes, printers: printers, isDefault: true, fallback: AppSettings()),
                      key: defaultSettingsKey)
            bbshell_page_end()
            bbshell_set_action_enabled("launch", false)
        case .systemFolder:
            bbshell_page_begin("system")
            bbshell_page_header("System Folder", nil, nil, 0, "folder-symbolic", nil)
            bbshell_page_paragraph(systemFolderIntro)
            for folder in watchedSystemFolders {
                bbshell_page_section(folder, nil)
                let items = contents.systemItems.filter { $0.folder == folder }
                if items.isEmpty { bbshell_page_item("", "Empty", nil, nil) }
                for item in items {
                    bbshell_page_item("launch:" + item.path, item.name,
                                      "\(item.detail ?? item.kind) · \(item.type)/\(item.creator)",
                                      item.isLaunchable ? (isRunning(item.path) ? "Running" : "Launch") : nil)
                }
            }
            bbshell_page_end()
            bbshell_set_action_enabled("launch", false)
        case .screenSaver:
            buildScreenSaverPage()
        case .snapshots:
            buildSnapshotsPage()
        case .app:
            guard let app else { page = .defaults; return buildPage() }
            buildAppPage(app)
        }
    }

    private func buildAppPage(_ app: ShellApp) {
        let key = settingsKey(app.path)
        let path = app.path
        let runs = states.isRunning(path), suspended = states.isSuspended(path)
        let sleeping = hibernationLabel(path)
        let state = runs ? (suspended ? "Suspended" : "Running") : sleeping
        bbshell_page_begin("app:" + path)
        withIcon(icons[path]?.large) { rgba, size in
            bbshell_page_header(app.name, "\(app.place)\(app.folder.isEmpty ? "" : " › " + app.folder) · \(app.architecture)",
                                rgba, size, "application-x-executable", state)
        }
        if sleeping != nil {
            bbshell_page_button("fresh", "Start Fresh", 0, true,
                                "Launch it anew, keeping its snapshots (Resume goes on from the newest; its others are below)")
        }
        bbshell_page_button("reveal", "Show in Blue Box Browser", 0, true, "Its folder in a Blue Box Browser window, it selected")
        bbshell_page_button("report", "Report Compatibility\u{2026}", 0, true,
                            "Report on GitHub what this program needs (an option's value), with its creator, "
                                + "version and options; only those go in, no file paths or names of yours. You "
                                + "review the report in your browser before submitting it")
        bbshell_page_button("delete", "Delete\u{2026}", 2, !runs, runs ? "Quit it first" : "Move it to the Trash")
        if runs {
            if !suspended { bbshell_page_button("front", "Bring to Front", 0, true, "Its windows in front of the others") }
            bbshell_page_button("hibernate", "Hibernate", 0, true,
                                "Save it to disk and quit; opening it again resumes it where it was")
        }
        let action = states.action(for: path)
        let tip: String
        switch action {
        case .launch: tip = "Run it in a window of its own (Ctrl+Return)"
        case .suspend: tip = "Hold it still where it is: no time passes for it until Resume (Ctrl+Return)"
        case .resume: tip = "Go on where it was (Ctrl+Return)"
        case .wake: tip = "Go on from its newest snapshot (Ctrl+Return)"
        }
        bbshell_page_button("launch", action.title, 1, true, tip)
        if sleeping != nil { snapshotSection(path) }
        let matrix = matrixValues(rows: knownRowsCached(path), own: settings[key], defaults: settings[defaultSettingsKey])
        buildForm(SettingsFormModel(themes: contents.themes, printers: printers, isDefault: false,
                                    fallback: fallbackSettings(settings[defaultSettingsKey], matrix: matrix), known: matrix),
                  key: key)
        bbshell_page_end()
        bbshell_set_action_enabled("launch", true)
    }

    /// A hibernated program's snapshots on its page, newest first: what
    /// macOS's picker offers when it is opened.
    private func snapshotSection(_ path: String) {
        let rows = snapshotRows(path)
        guard !rows.isEmpty else { return }
        bbshell_page_section("Snapshots", "Resume goes on from the snapshot; Start Fresh launches it anew and keeps them.")
        for row in rows {
            var line = "\(row.when) · \(row.details)"
            if let why = row.problem { line += "\n" + why }
            bbshell_page_item("", row.isSavePoint ? "Save point" : "Hibernated", line, nil)
            pngItem(row.thumbnail)
            bbshell_page_item_button("snapresume:" + row.path, "Resume", 0, row.resumable,
                                     row.problem ?? "Go on from this snapshot")
            bbshell_page_item_button("snaptrash:" + row.path, "Move to Trash\u{2026}", 0, true,
                                     "Delete it; you can put it back from the Trash")
        }
    }

    private func pngItem(_ png: Data?) {
        if let png {
            png.withUnsafeBytes { raw in
                bbshell_page_item_png(raw.bindMemory(to: UInt8.self).baseAddress, raw.count, 96)
            }
        } else {
            bbshell_page_item_png(nil, 0, 96)
        }
    }

    // MARK: Hibernated Snapshots

    private var snapshotList: [SnapshotInfo] = []
    private var snapshotsReading = false

    /// Every snapshot kept, as macOS's Hibernated Snapshots window lists
    /// them: its program, when, on what, whether opening the program offers
    /// it; Resume, Show in Files, Move to Trash.
    private func buildSnapshotsPage() {
        bbshell_page_begin("snapshots")
        bbshell_page_header("Hibernated Snapshots", nil, nil, 0, "document-save-symbolic", nil)
        bbshell_page_button("snapreload", "Look Again", 0, true, "Read the snapshots again")
        bbshell_page_paragraph("Every snapshot kept (a resumed one stays until you delete it), newest first. Opening a "
                               + "hibernated program resumes its newest; any of them can be resumed here.")
        if snapshotList.isEmpty {
            bbshell_page_section(nil, nil)
            bbshell_page_item("", snapshotsReading ? "Reading\u{2026}" : "No hibernated snapshots", nil, nil)
        } else {
            bbshell_page_section(nil, nil)
        }
        for s in snapshotList {
            let state: String
            if let p = s.problem {
                state = "unreadable: \(p)"
            } else if !s.resumable {
                state = "cannot be resumed by this build of Blue Box"
            } else {
                state = s.entered ? "opening \(s.title) offers it" : "not offered when \(s.title) opens: resume it from here"
            }
            bbshell_page_item("", s.title, "\(SnapshotFile.label(s.saved, savePoint: s.isSavePoint)) · \(s.details)\n\(state)",
                              nil)
            pngItem(s.thumbnail)
            let whyNot = snapshotWhyNot(s)
            bbshell_page_item_button("snapresume:" + s.path, "Resume", 0, whyNot == nil, whyNot ?? "Go on from this snapshot")
            bbshell_page_item_button("snapreveal:" + s.path, "Show in Files", 0, true, s.path)
            bbshell_page_item_button("snaptrash:" + s.path, "Move to Trash\u{2026}", 0, true,
                                     "Delete it; you can put it back from the Trash")
        }
        bbshell_page_end()
        bbshell_set_action_enabled("launch", false)
    }

    /// Why a snapshot cannot be resumed from here now, or nil.
    private func snapshotWhyNot(_ s: SnapshotInfo) -> String? {
        if let p = s.unresumable { return "It cannot be resumed here: \(p)" }
        if let program = s.record?.program, states.isRunning(program) { return "\(s.title) is running: quit it first" }
        return nil
    }

    func readSnapshots() {
        guard !snapshotsReading else { return }
        snapshotsReading = true
        let registry = registry
        DispatchQueue.global(qos: .userInitiated).async {
            let list = HibernatedSnapshots.list(folders: hibernatedFolders(), registry: registry)
            later {
                guard let shell = GTKShell.shared else { return }
                shell.snapshotsReading = false
                shell.snapshotList = list
                if shell.page == .snapshots { shell.buildPage() }
            }
        }
    }

    /// A snapshot resumed in a process of its own (bluebox resume).
    func resumeSnapshot(_ path: String) {
        let title = snapshotList.first { $0.path == path }?.title ?? (path as NSString).lastPathComponent
        spawn(["resume", path], what: "resume \(title)")
    }

    func trashSnapshot(_ path: String) {
        do {
            try moveToTrash(path)
            try HibernatedSnapshots.delete(path, registry: registry, toTrash: false)
            say("Moved the snapshot \((path as NSString).lastPathComponent) to the Trash")
        } catch {
            say("Could not move \(path) to the Trash: \(error.localizedDescription)")
        }
        readRegistry()
        readSnapshots()
        buildPage()
    }

    // MARK: The screen saver

    /// The screen saver's settings (IdleSaver.swift), shared with the idle
    /// daemon and the xscreensaver hack; the shell's first ones (kept in
    /// its defaults) taken over the first time.
    private var saverPrefs: ScreenSaverPreferences = ScreenSaverPreferences.read(dataFolder: dataFolder()) ?? {
        let d = UserDefaults.standard
        var p = ScreenSaverPreferences()
        if d.object(forKey: "saverSound") != nil { p.sound = d.bool(forKey: "saverSound") }
        if d.integer(forKey: "saverEvery") > 0 { p.every = d.integer(forKey: "saverEvery") }
        if d.object(forKey: "saverRandom") != nil { p.random = d.bool(forKey: "saverRandom") }
        return p
    }() {
        didSet {
            do {
                try saverPrefs.write(dataFolder: dataFolder())
            } catch {
                say("Could not keep the screen saver's settings: \(error.localizedDescription)")
            }
        }
    }
    private var saver: Process?

    /// The modules taking turns: those chosen, else all of them.
    private var turnModules: [String] {
        saverPrefs.turnModules(available: contents.modules.map(\.path), exists: { FileManager.default.fileExists(atPath: $0) })
    }

    private func moduleChosen(_ path: String) -> Bool { saverPrefs.modules?.contains(path) ?? true }

    /// After Dark's modules, run as After Dark ran them (`bluebox
    /// screensaver`): in a window or over the whole display, until a key, a
    /// click or the mouse moving wakes them; or those ticked taking turns,
    /// as its Randomize; and, when the session is idle, by the daemon
    /// (ScreenSaverDaemon.swift) the switch starts with the session.
    private func buildScreenSaverPage() {
        bbshell_page_begin("screensaver")
        bbshell_page_header("Screen Saver", contents.modules.isEmpty ? nil : "\(contents.modules.count) After Dark modules",
                            nil, 0, "video-display-symbolic", saver != nil ? "Running" : nil)
        let several = turnModules.count > 1
        bbshell_page_button("saverturnswindow", "Take Turns in a Window", 0, several && saver == nil,
                            "The modules ticked below, one after another, in a window")
        bbshell_page_button("saverturnsfull", "Take Turns Full Screen", 1, several && saver == nil,
                            "The modules ticked below, one after another, over the whole display")
        bbshell_page_paragraph("After Dark's graphics modules in the library and on Macintosh HD, run as After Dark ran them: "
                               + "until a key, a click or the mouse moving wakes them. Each module keeps its own settings.")
        bbshell_page_section("When the Computer Is Idle",
                             "The desktop's own lock and screen blanking still come: set their delays (Settings › Privacy "
                             + "› Screen Lock, or Power) longer than this one. When they come up the modules stop, and "
                             + "come back the next time the session is idle. On X11 with xscreensaver, use "
                             + "bluebox screensaver --install-xscreensaver instead.")
        bbshell_page_toggle("saver.daemon", "Run the screen saver when the session is idle",
                            "Starts Blue Box's screen saver daemon with your desktop session (an autostart entry) and now",
                            saverAutostartInstalled())
        let delays = ScreenSaverPreferences.delayChoices.map { $0 == 1 ? "1 minute" : "\($0) minutes" }
        withCStrings(delays) { labels in
            bbshell_page_choice("saver.delay", "After", nil, labels, Int32(delays.count),
                                Int32(ScreenSaverPreferences.delayChoices.firstIndex(of: saverPrefs.delayMinutes) ?? 4))
        }
        bbshell_page_section("Options", nil)
        bbshell_page_toggle("saver.sound", "Sound", "Let the modules play their sounds", saverPrefs.sound == true)
        let minutes = ScreenSaverPreferences.everyChoices.map { $0 == 1 ? "1 minute" : "\($0) minutes" }
        withCStrings(minutes) { labels in
            bbshell_page_choice("saver.every", "Taking turns, a module every", nil, labels, Int32(minutes.count),
                                Int32(ScreenSaverPreferences.everyChoices.firstIndex(of: saverPrefs.everyMinutes) ?? 2))
        }
        withCStrings(["In order", "At random"]) { labels in
            bbshell_page_choice("saver.order", "In what order", nil, labels, 2, saverPrefs.random == true ? 1 : 0)
        }
        bbshell_page_section("Modules", "The switch: whether the module takes its turn (with none on, every module does).")
        if contents.modules.isEmpty {
            bbshell_page_item("", loading ? "Reading the library\u{2026}"
                                          : "No After Dark modules yet: import an archive or disk image that holds some", nil, nil)
        }
        for m in contents.modules {
            bbshell_page_item("", m.name, m.place + (m.folder.isEmpty ? "" : " › " + m.folder), nil)
            bbshell_page_item_button("saverwindow:" + m.path, "Window", 0, saver == nil, "Run it in a window")
            bbshell_page_item_button("saverfull:" + m.path, "Full Screen", 0, saver == nil, "Run it over the whole display")
            bbshell_page_item_switch("saver.use:" + m.path, moduleChosen(m.path), "Takes its turn with the others")
        }
        bbshell_page_end()
        bbshell_set_action_enabled("launch", false)
    }

    func runScreenSaver(_ modules: [String], fullScreen: Bool) {
        guard saver == nil, !modules.isEmpty else { return }
        var args = ["screensaver"] + modules + [fullScreen ? "--fullscreen" : "--window"]
        if fullScreen { args.append("--all-displays") }
        if saverPrefs.sound == true { args.append("--sound") }
        if modules.count > 1 {
            args += ["--every", String(saverPrefs.everyMinutes * 60)]
            if saverPrefs.random == true { args.append("--random") }
        }
        saver = spawn(args, what: "the screen saver") { shell, _, _, _ in
            shell.saver = nil
            if shell.page == .screenSaver { shell.buildPage() }
        }
        if page == .screenSaver { buildPage() }
    }

    /// The page's switches: sound, a module taking its turn, and the
    /// daemon with the session (written and started, or removed and stopped).
    private func saverToggled(_ id: String, on: Bool) {
        if id == "saver.sound" { return saverPrefs.sound = on }
        if id.hasPrefix("saver.use:") {
            let path = String(id.dropFirst("saver.use:".count))
            var chosen = saverPrefs.modules ?? contents.modules.map(\.path)
            chosen.removeAll { $0 == path }
            if on { chosen.append(path) }
            // All of them on is "all", so new modules take their turns too.
            saverPrefs.modules = Set(chosen) == Set(contents.modules.map(\.path)) ? nil : chosen
            return later { GTKShell.shared?.buildPage() }
        }
        guard id == "saver.daemon" else { return }
        if on {
            do {
                _ = try installSaverAutostart()
            } catch {
                say("Could not set up the screen saver: \(error)")
                return later { GTKShell.shared?.buildPage() }
            }
            if runningSaverDaemon() == nil {
                // Its own process, apart from the shell (it outlives it).
                spawn(["screensaver", "--daemon"], what: "the screen saver daemon")
            }
            say("The screen saver runs after \(saverPrefs.delayMinutes) minutes idle, from now and at each login")
        } else {
            removeSaverAutostart()
            stopSaverDaemon()
            say("The screen saver no longer runs when the session is idle")
        }
    }

    // MARK: Settings

    private var formKey = defaultSettingsKey

    private func buildForm(_ model: SettingsFormModel, key: String) {
        form = model
        formKey = key
        let s = settings[key] ?? AppSettings()
        for section in model.sections(s) {
            bbshell_page_section(section.title, section.footer)
            for field in section.fields {
                fields[field.id] = field
                switch field.control {
                case .choice(let choices):
                    withCStrings(choices.map(\.label)) { labels in
                        bbshell_page_choice(field.id, field.label, field.help, labels, Int32(choices.count),
                                            Int32(field.selected(s) ?? -1))
                    }
                case .toggle:
                    bbshell_page_toggle(field.id, field.label, field.help, field.get(s) != nil)
                case .text(let prompt):
                    bbshell_page_entry(field.id, field.label, field.help, prompt, field.get(s) ?? "", field.valid?(s) ?? true)
                case .color:
                    bbshell_page_color(field.id, field.label, field.help, field.get(s))
                case .folder(let button):
                    let folder = field.get(s).map { abbreviatingHome($0) } ?? ""
                    bbshell_page_item("folder:" + field.id, folder, nil, button)
                }
            }
        }
    }

    /// One field of the form changed: the settings saved, and the page
    /// drawn again when what it shows follows from it.
    private func edit(_ id: String, redraw: Bool, _ change: (SettingField, inout AppSettings) -> Void) -> Bool {
        guard let field = fields[id] else { return true }
        var s = settings[formKey] ?? AppSettings()
        change(field, &s)
        storeSettings(s, key: formKey, in: &settings, library: library)
        if redraw { later { GTKShell.shared?.buildPage() } }
        return field.valid?(s) ?? true
    }

    func choose(_ id: String, index: Int) {
        switch id {
        case "saver.every":
            if ScreenSaverPreferences.everyChoices.indices.contains(index) { saverPrefs.every = ScreenSaverPreferences.everyChoices[index] }
            return
        case "saver.delay":
            if ScreenSaverPreferences.delayChoices.indices.contains(index) { saverPrefs.delay = ScreenSaverPreferences.delayChoices[index] }
            return
        case "saver.order":
            saverPrefs.random = index == 1
            return
        default: break
        }
        guard let field = fields[id], case .choice(let choices) = field.control, choices.indices.contains(index) else { return }
        let value = choices[index].value
        if field.asksFolder(settings[formKey] ?? AppSettings(), value) {
            // Printing to PDF wants its folder first; until one is chosen
            // the picker shows what is set.
            bbshell_choose_folder(id, "Choose a folder for printed pages")
            later { GTKShell.shared?.buildPage() }
            return
        }
        _ = edit(id, redraw: true) { f, s in f.set(&s, value) }
    }

    func folderChosen(_ path: String) {
        guard let form else { return }
        var s = settings[formKey] ?? AppSettings()
        form.folderChosen(path, &s)
        storeSettings(s, key: formKey, in: &settings, library: library)
        buildPage()
    }

    // MARK: Launching

    /// Run an application as `bluebox run` does from a terminal: a process
    /// of its own, with its own windows; the shell stays up.
    func launch(path: String, extra: [String] = []) {
        guard !isRunning(path) else { return }
        let name = (path as NSString).lastPathComponent
        // Its windows go with its own launcher in the dock, if bluebox install made one.
        let appID = desktopLauncherID(program: path, dataHome: xdgDataHome())
        let p = spawn(["run", path] + extra, what: name, appID: appID, explain: true) { shell, status, signalled, reason in
            shell.children[path] = nil
            shell.states.ended(path)
            if let why = runEndedMessage(name, status: status, signalled: signalled, reason: reason) { shell.say(why) }
            shell.readRegistry()
            shell.buildSidebar()
            shell.buildPage()
        }
        guard let p else { return }
        children[path] = p
        states.launched(path, pid: p.processIdentifier)
        recent.removeAll { $0 == path }
        recent.insert(path, at: 0)
        recent = Array(recent.prefix(8))
        UserDefaults.standard.set(recent, forKey: "shellRecent")
        say("Launched \(name)")
        buildSidebar()
        buildPage()
        buildTray()
    }

    /// A `bluebox` of its own (a run, a resume, the screen saver), handed
    /// the focus the shell has; `ended` hears its exit status (or signal)
    /// and, with `explain`, the line of its standard error that says why
    /// (RunOutput; passed on to the shell's own; a run ignores SIGPIPE, so
    /// one that outlives the shell lives on).
    @discardableResult
    private func spawn(_ args: [String], what: String, appID: String? = nil, explain: Bool = false,
                       ended: (@Sendable @MainActor (GTKShell, Int32, Bool, String?) -> Void)? = nil) -> Process? {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = args
        var env = ProcessInfo.processInfo.environment
        env[RunningProgram.launchedByVariable] = "shell"
        // The windows' app ID (gtkhost.c's set_app_id): a launcher's, else bluebox's.
        env["BLUEBOX_APP_ID"] = appID
        // GTK in the new process takes the token for its first window (each
        // window system reads its own); an old one inherited is stale.
        env["XDG_ACTIVATION_TOKEN"] = nil
        env["DESKTOP_STARTUP_ID"] = nil
        if let token = activationToken() {
            env["XDG_ACTIVATION_TOKEN"] = token
            env["DESKTOP_STARTUP_ID"] = token
        }
        p.environment = env
        let output = RunOutput(), pipe = Pipe()
        if explain {
            p.standardError = pipe
            pipe.fileHandleForReading.readabilityHandler = { h in
                let data = h.availableData
                // (Programs it launches keep the pipe after it ends.)
                if data.isEmpty { h.readabilityHandler = nil; return }
                _ = data.withUnsafeBytes { write(2, $0.baseAddress, $0.count) } // (errors not raised, as FileHandle's are)
                output.take(data)
            }
        }
        p.terminationHandler = { proc in
            let status = proc.terminationStatus, signalled = proc.terminationReason == .uncaughtSignal
            // What it wrote last read first.
            later(200) {
                guard let shell = GTKShell.shared else { return }
                ended?(shell, status, signalled, output.reason)
            }
        }
        do {
            try p.run()
            return p
        } catch {
            pipe.fileHandleForReading.readabilityHandler = nil
            say("Could not \(args.first == "run" ? "launch" : "start") \(what): \(error.localizedDescription)")
            return nil
        }
    }

    // MARK: Deleting, showing in the file manager

    /// Delete…: asked first, as macOS's confirmation dialog asks.
    func askDelete(_ app: ShellApp) {
        guard !isRunning(app.path) else { return say("Quit \(app.name) before moving it to the Trash") }
        bbshell_confirm("delete:" + app.path, "Move \(app.name) to the Trash?",
                        "\(app.place)\(app.folder.isEmpty ? "" : " › " + app.folder). Its settings are forgotten; "
                            + "you can put it back from the Trash.", "Move to Trash")
    }

    /// An application (and its AppleDouble sidecar) to the Trash, its
    /// settings forgotten.
    func delete(path: String) {
        guard let app = contents.apps.first(where: { $0.path == path }), !isRunning(path) else { return }
        let (trashed, failures) = shellTrash(app.path, trash: moveToTrash)
        failures.forEach { say($0) }
        if trashed {
            settings[settingsKey(app.path)] = nil
            saveSettings(settings, library: library)
            recent.removeAll { $0 == app.path }
            UserDefaults.standard.set(recent, forKey: "shellRecent")
            say("Moved \(app.name) to the Trash")
            if page == .app(path) { page = .defaults }
        }
        refreshInBackground()
    }

    func askDelete(folder node: ShellNode) {
        let inside = shellApps(contents.apps, in: node)
        guard !inside.contains(where: { isRunning($0.path) }) else {
            return say("Quit the applications in \((node.folder as NSString).lastPathComponent) before moving it to the Trash")
        }
        bbshell_confirm("deletefolder:" + node.id, "Move \(node.name) to the Trash?",
                        "\(node.place) › \(node.folder), with \(inside.count) application\(inside.count == 1 ? "" : "s") and "
                            + "everything else in it. Their settings are forgotten; you can put it back from the Trash.",
                        "Move to Trash")
    }

    /// A sidebar folder (and any sidecar of its own) to the Trash, the
    /// settings of the applications in it forgotten.
    func delete(folder node: ShellNode) {
        guard shellCanTrash(node, library: library, disk: disk), let path = shellFolderPath(node, library: library, disk: disk)
        else { return }
        let inside = shellApps(contents.apps, in: node)
        guard !inside.contains(where: { isRunning($0.path) }) else { return }
        let (trashed, failures) = shellTrash(path, trash: moveToTrash)
        failures.forEach { say($0) }
        if trashed {
            // Settings go by name, so those of a namesake elsewhere stay.
            let left = Set(contents.apps.filter { !inside.contains($0) }.map { settingsKey($0.path) })
            for app in inside where !left.contains(settingsKey(app.path)) { settings[settingsKey(app.path)] = nil }
            saveSettings(settings, library: library)
            recent.removeAll { path in inside.contains { $0.path == path } }
            UserDefaults.standard.set(recent, forKey: "shellRecent")
            expanded = expanded.filter { $0 != node.id && !$0.hasPrefix(node.id + "/") }
            say("Moved \((node.folder as NSString).lastPathComponent) to the Trash")
        }
        refreshInBackground()
    }

    func reveal(_ paths: [String]) {
        bbshell_reveal(paths.joined(separator: "\n"))
    }

    // MARK: A row's menu

    /// Right-click on a row: macOS's context menu, in GTK's way.
    func showMenu(_ id: String) {
        if let node = folders[id] {
            let running = node.paths.contains { isRunning($0) }
            bbshell_menu_begin()
            bbshell_menu_item("trashfolder:" + id, "Move to Trash\u{2026}", !running && shellCanTrash(node, library: library, disk: disk))
            bbshell_menu_item("revealfolder:" + id, "Show in Files", shellFolderPath(node, library: library, disk: disk) != nil)
            return bbshell_menu_end()
        }
        guard let app = contents.apps.first(where: { $0.path == id }) else { return }
        let path = app.path
        bbshell_menu_begin()
        if states.isRunning(path) {
            if !states.isSuspended(path) { bbshell_menu_item("front:" + path, "Bring to Front", true) }
            bbshell_menu_item("suspend:" + path, states.action(for: path).title, true)
            bbshell_menu_item("hibernate:" + path, "Hibernate", true)
            bbshell_menu_item("debugger:" + path, "Break into MacsBug", true)
        } else if states.isHibernated(path) {
            bbshell_menu_item("open:" + path, "Resume", true)
            bbshell_menu_item("fresh:" + path, "Start Fresh", true)
            let files = (states.snapshots[path] ?? []).filter { FileManager.default.fileExists(atPath: $0) }
            if !files.isEmpty {
                bbshell_menu_item("revealsnaps:" + path, files.count == 1 ? "Show Snapshot in Files" : "Show \(files.count) Snapshots in Files",
                                  true)
            }
        } else {
            bbshell_menu_item("open:" + path, "Launch", true)
        }
        bbshell_menu_item("reveal:" + path, "Show in Files", true)
        bbshell_menu_section()
        bbshell_menu_item("report:" + path, "Report Compatibility\u{2026}", true)
        bbshell_menu_item("delete:" + path, "Delete\u{2026}", !states.isRunning(path))
        bbshell_menu_end()
    }

    func menuChosen(_ id: String) {
        guard let colon = id.firstIndex(of: ":") else { return }
        let verb = String(id[..<colon]), arg = String(id[id.index(after: colon)...])
        switch verb {
        case "front": if let pid = states.pids[arg] { bringToFront(pid: pid) }
        case "suspend": toggleSuspend(path: arg)
        case "hibernate": hibernate(path: arg)
        case "debugger": breakIntoDebugger(path: arg)
        case "open": openProgram(path: arg)
        case "fresh": launch(path: arg, extra: ["--fresh"])
        case "revealsnaps": reveal((states.snapshots[arg] ?? []).filter { FileManager.default.fileExists(atPath: $0) })
        case "reveal": reveal([arg])
        case "report": openCompatReport(app: arg)
        case "delete": if let app = contents.apps.first(where: { $0.path == arg }) { askDelete(app) }
        case "trashfolder": if let node = folders[arg] { askDelete(folder: node) }
        case "revealfolder":
            if let node = folders[arg], let path = shellFolderPath(node, library: library, disk: disk) { reveal([path]) }
        default: break
        }
    }

    func confirmed(_ id: String) {
        if id.hasPrefix("deletefolder:") {
            if let node = folders[String(id.dropFirst(13))] { delete(folder: node) }
        } else if id.hasPrefix("delete:") {
            delete(path: String(id.dropFirst(7)))
        } else if id.hasPrefix("snaptrash:") {
            trashSnapshot(String(id.dropFirst(10)))
        }
    }

    // MARK: The Blue Box Browser

    /// A browser window (BrowserGTK.swift) on this main loop: on the
    /// library, or the item's folder with it selected.
    func openBrowser(revealing path: String?) {
        guard GTKBrowser.start(), let browser = GTKBrowser.shared else {
            return say("The Blue Box Browser could not be opened")
        }
        if let path { browser.reveal(path) } else { browser.open(at: library) }
    }

    /// Get Software… (WebGTK.swift): a web window on this main loop.
    func openWeb() {
        guard GTKWeb.start(), let web = GTKWeb.shared, web.open(nil) != nil else {
            return say("The Get Software window could not be opened")
        }
    }

    // MARK: Importing

    func importFiles(_ paths: [String]) {
        let lib = library
        for path in paths where !path.isEmpty {
            let name = (path as NSString).lastPathComponent
            importing.append(name)
            DispatchQueue.global(qos: .userInitiated).async {
                let (_, _, message) = shellImport(path, library: lib)
                later {
                    guard let shell = GTKShell.shared else { return }
                    if let i = shell.importing.firstIndex(of: name) { shell.importing.remove(at: i) }
                    shell.say(message)
                    shell.refreshInBackground()
                }
            }
        }
        showStatus()
    }

    /// Import Fonts from Disk Image…: the fonts of a System disk image (the
    /// person's own) into Blue Box's Fonts folder, for every run after, as
    /// macOS's File menu and `bluebox fonts import` do it.
    func importFontsFrom(_ path: String) {
        let name = (path as NSString).lastPathComponent
        importing.append(name)
        showStatus()
        DispatchQueue.global(qos: .userInitiated).async {
            let result: String
            do {
                let added = try importFonts(fromImage: path)
                result = "Fonts from \(name): \(added.joined(separator: ", ")) (used from the next launch)"
            } catch {
                result = "Could not import fonts from \(name): \(error)"
            }
            later {
                guard let shell = GTKShell.shared else { return }
                if let i = shell.importing.firstIndex(of: name) { shell.importing.remove(at: i) }
                shell.say(result)
            }
        }
    }

    // MARK: The tray icon

    /// Its menu, as macOS's status item's: running (brought to the front),
    /// suspended (resumed), hibernated (resumed) and recent programs, then
    /// the window, the snapshots, Import… and Quit.
    func buildTray() {
        bbshell_tray_begin()
        let running = states.runningPaths
        if !running.isEmpty {
            bbshell_tray_item("", "Running", false)
            for path in running { bbshell_tray_item("show:" + path, states.title(path), true) }
            bbshell_tray_separator()
        }
        let suspended = states.suspendedPaths
        if !suspended.isEmpty {
            bbshell_tray_item("", "Suspended", false)
            for path in suspended { bbshell_tray_item("show:" + path, (path as NSString).lastPathComponent, true) }
            bbshell_tray_separator()
        }
        let sleeping = states.hibernatedPaths
        if !sleeping.isEmpty {
            bbshell_tray_item("", "Hibernated", false)
            for path in sleeping { bbshell_tray_item("show:" + path, states.hibernated[path]?.title ?? path, true) }
            bbshell_tray_separator()
        }
        if !recent.isEmpty {
            bbshell_tray_item("", "Recent", false)
            for path in recent { bbshell_tray_item("show:" + path, (path as NSString).lastPathComponent, true) }
            bbshell_tray_separator()
        }
        bbshell_tray_item("open", "Open Blue Box", true)
        bbshell_tray_item("snapshots", "Hibernated Snapshots\u{2026}", true)
        bbshell_tray_item("import", "Import\u{2026}", true)
        bbshell_tray_item("web", "Get Software\u{2026}", true)
        bbshell_tray_item("quit", "Quit Blue Box", true)
        bbshell_tray_end()
    }

    func trayChosen(_ id: String) {
        if id.hasPrefix("show:") { return openProgram(path: String(id.dropFirst(5))) }
        switch id {
        case "open": bbshell_show_window()
        case "snapshots":
            bbshell_show_window()
            _ = bbshell_test_select("snapshots")
        case "import":
            bbshell_show_window()
            bbshell_choose_files("Import into the Blue Box Library")
        case "web": openWeb()
        case "quit": bbshell_quit()
        default: break
        }
    }

    // MARK: The status bar

    func say(_ message: String) {
        messages.append(message)
        FileHandle.standardError.write(Data("shell: \(message)\n".utf8))
        showStatus()
    }

    func clearMessages() {
        messages.removeAll()
        showStatus()
    }

    func showStatus() {
        if !importing.isEmpty {
            bbshell_status("Importing \(importing.joined(separator: ", "))\u{2026}", true, false)
        } else {
            bbshell_status(messages.last, false, !messages.isEmpty)
        }
    }

    // MARK: What the window hears

    func handle(_ event: Int, id: String, index: Int, text: String) -> Bool {
        switch event {
        case Int(BBSHELL_SELECT):
            select(id)
            if id == "snapshots" { readSnapshots() }
        case Int(BBSHELL_ACTIVATE):
            if folders[id] == nil, contents.apps.contains(where: { $0.path == id }) { openProgram(path: id) }
        case Int(BBSHELL_CHOICE): choose(id, index: index)
        case Int(BBSHELL_TOGGLE):
            if id.hasPrefix("saver.") { saverToggled(id, on: index != 0) } else { _ = edit(id, redraw: true) { f, s in f.set(&s, index != 0 ? "on" : nil) } }
        case Int(BBSHELL_TEXT): return edit(id, redraw: false) { f, s in f.set(&s, text) }
        case Int(BBSHELL_COLOR): _ = edit(id, redraw: false) { f, s in f.set(&s, text) }
        case Int(BBSHELL_FOLDER): folderChosen(text)
        case Int(BBSHELL_FILES): importFiles(text.split(separator: "\n").map(String.init))
        case Int(BBSHELL_FILE): if id == "fonts" { importFontsFrom(text) }
        case Int(BBSHELL_SEARCH): search(text)
        case Int(BBSHELL_CHANGED): folderChanged(id, in: text)
        case Int(BBSHELL_TIMER): MainLoopQueue.shared.take(Int32(index))?()
        case Int(BBSHELL_CONTEXT): showMenu(id)
        case Int(BBSHELL_MENU): menuChosen(id)
        case Int(BBSHELL_CONFIRMED): confirmed(id)
        case Int(BBSHELL_SAY): say(text)
        case Int(BBSHELL_TRAY):
            switch index {
            case 0:
                readRegistry()
                buildTray()
            case 1: bbshell_show_window()
            case 2: trayChosen(id)
            default:
                // A tray host there: closing the window leaves the shell in
                // the tray, as macOS's status item keeps it.
                bbshell_set_hide_on_close(id == "1")
                FileHandle.standardError.write(Data("shell: the tray icon is \(id == "1" ? "shown" : "not shown")\n".utf8))
            }
        case Int(BBSHELL_BUTTON): button(id)
        case Int(BBSHELL_ACTION):
            switch id {
            case "import": bbshell_choose_files("Import into the Blue Box Library")
            case "fonts": bbshell_choose_file("fonts", "Choose a System disk image (.img, .dsk, .dmg, or gzipped) to take its fonts from",
                                              "Import Fonts")
            case "snapshots": _ = bbshell_test_select("snapshots")
            case "refresh":
                refreshInBackground()
                readRegistry()
            case "launch": if let app { primaryAction(app.path) }
            case "savepoint": makeSavePoint(save: true)
            case "restore": makeSavePoint(save: false)
            case "quit": bbshell_quit()
            case "browser": openBrowser(revealing: nil)
            case "web": openWeb()
            default: break
            }
        default: break
        }
        return true
    }

    private func button(_ id: String) {
        if id == "clear" { return clearMessages() }
        if let app {
            switch id {
            case "launch": return primaryAction(app.path)
            case "report": return openCompatReport(app: app.path)
            case "reveal": return openBrowser(revealing: app.path)
            case "delete": return askDelete(app)
            case "fresh": return launch(path: app.path, extra: ["--fresh"])
            case "front": return menuChosen("front:" + app.path)
            case "hibernate": return hibernate(path: app.path)
            default: break
            }
        }
        guard let colon = id.firstIndex(of: ":") else {
            switch id {
            case "snapreload": readSnapshots()
            case "saverturnswindow": runScreenSaver(turnModules, fullScreen: false)
            case "saverturnsfull": runScreenSaver(turnModules, fullScreen: true)
            default: break
            }
            return
        }
        let verb = String(id[..<colon]), arg = String(id[id.index(after: colon)...])
        switch verb {
        case "launch": openProgram(path: arg)
        case "folder": bbshell_choose_folder(arg, "Choose a folder for printed pages")
        case "snapresume":
            // From an application's page, its program; from the list, a process of its own.
            if let app, page == .app(app.path) { launch(path: app.path, extra: ["--resume", arg]) } else { resumeSnapshot(arg) }
        case "snapreveal": reveal([arg])
        case "snaptrash":
            bbshell_confirm("snaptrash:" + arg, "Move the snapshot to the Trash?",
                            "\((arg as NSString).lastPathComponent). You can put it back from the Trash.", "Move to Trash")
        case "saverwindow": runScreenSaver([arg], fullScreen: false)
        case "saverfull": runScreenSaver([arg], fullScreen: true)
        default: break
        }
    }
}

/// The C side's events, on GTK's main loop (the main thread).
private func shellEvent(_ event: Int32, _ id: UnsafePointer<CChar>?, _ index: Int32, _ text: UnsafePointer<CChar>?) -> Bool {
    let id = id.map { String(cString: $0) } ?? "", text = text.map { String(cString: $0) } ?? ""
    return MainActor.assumeIsolated {
        GTKShell.shared?.handle(Int(event), id: id, index: Int(index), text: text) ?? true
    }
}

private func withIcon<R>(_ icon: IconImage?, _ body: (UnsafePointer<UInt8>?, Int32) -> R) -> R {
    guard let icon else { return body(nil, 0) }
    return icon.rgba.withUnsafeBufferPointer { body($0.baseAddress, Int32(icon.size)) }
}

private func withCStrings<R>(_ strings: [String], _ body: (UnsafePointer<UnsafePointer<CChar>?>) -> R) -> R {
    let pointers: [UnsafePointer<CChar>?] = strings.map { UnsafePointer(strdup($0)) }
    defer { pointers.forEach { free(UnsafeMutablePointer(mutating: $0)) } }
    return pointers.withUnsafeBufferPointer { body($0.baseAddress!) }
}

/// `bluebox shell` on Linux: the window until it is closed or quit.
/// BLUEBOX_NO_TRAY=1 leaves the tray icon out.
func shellCommand(_ args: [String]) -> Never {
    guard args.isEmpty else { usage() }
    let status = MainActor.assumeIsolated { () -> Int32 in
        guard bbshell_open("Blue Box", shellAppID, shellEvent) else {
            fail("the shell needs a display (DISPLAY or WAYLAND_DISPLAY) that GTK can open")
        }
        let shell = GTKShell()
        GTKShell.shared = shell
        shell.readRegistry()
        shell.buildSidebar()
        shell.buildPage()
        shell.refreshInBackground()
        shell.readPrinters()
        shell.watch()
        // The Startup Items, when the preference says and nothing runs yet.
        if shellOpensStartupItems(preferences: blueBoxPreferences(), running: runningPrograms()) {
            openStartupItems(ownStartupItems()) { shell.say($0) }
        }
        shell.pollRegistry()
        if ProcessInfo.processInfo.environment["BLUEBOX_NO_TRAY"] != "1" {
            bbshell_tray_start(shellAppID, "Blue Box", shellAppID)
            shell.buildTray()
        }
        if let script = ProcessInfo.processInfo.environment["BLUEBOX_SHELL_DRIVE"] {
            ShellDriver.start(script)
        }
        bbshell_run()
        return ShellDriver.status
    }
    exit(status)
}

/// BLUEBOX_SHELL_DRIVE's steps, one a line, each done when the one before
/// is (and the window has drawn), through the widgets' own signals:
///
///   wait SECONDS              let the window run
///   search TEXT               type in the sidebar's search field
///   select NAME               choose an application (its file name), or defaults,
///                             system, screensaver or snapshots
///   set FIELD CHOICE          a picker's choice, by its value or its words
///   text FIELD TEXT           a text field's text
///   toggle FIELD on|off
///   click BUTTON              a page's button (launch, report, delete, hibernate ...)
///   menu NAME                 a row's menu shown, as a right-click shows it
///   present                   the window brought to the front
///   choose ITEM NAME          an application's row's menu item (front, suspend,
///                             hibernate, debugger, open, fresh, reveal, delete ...),
///                             its menu shown first if it is not
///   savepoint                 Make Save Point for the shown running program
///                             (Super-Alt-Ctrl-S)
///   restore                   Restore Save Point for it (Super-Alt-Ctrl-R)
///   wait-savepoint NAME       until a save point of it has been written
///   confirm                   the question showing answered yes
///   drop PATH                 a file dropped on the window
///   fonts PATH                a disk image chosen for Import Fonts
///   tray ITEM                 the tray menu's item (open, quit, show:PATH ...)
///   expect-tray TEXT          the tray's menu has an item that says TEXT
///   wait-import               until nothing is being imported
///   wait-running NAME         until the application has been launched and is running
///   wait-registered NAME      until its run has entered itself in the registry
///   wait-suspended NAME       until it is suspended
///   wait-resumed NAME         until it runs, not suspended
///   wait-hibernated NAME      until it is hibernated (its process gone)
///   wait-ended NAME           until it has ended
///   wait-gone NAME            until the sidebar no longer lists it
///   wait-said TEXT            until the status bar has said something with TEXT in it
///   expect-app NAME           the sidebar lists it
///   snap FILE                 the window drawn to a PNG
///   xshot FILE                the whole display, by whatever drives the display
///                             beside the shell (BLUEBOX_X_DRIVE): FILE.request
///                             is made, and the step waits for FILE
///   quit
@MainActor enum ShellDriver {
    static var status: Int32 = 0
    private static var steps: [String] = []

    static func start(_ file: String) {
        guard let text = try? String(contentsOfFile: file, encoding: .utf8) else {
            fail("cannot read \(file)")
        }
        steps = text.split(separator: "\n").map { $0.trimmingCharacters(in: .whitespaces) }
            .filter { !$0.isEmpty && !$0.hasPrefix("#") }
        later(1000) { next() }
    }

    private static func failed(_ step: String, _ why: String) {
        FileHandle.standardError.write(Data("shell: step failed: \(step): \(why)\n".utf8))
        status = 1
        bbshell_quit()
    }

    private static func app(_ name: String) -> ShellApp? {
        GTKShell.shared?.contents.apps.first { $0.name == name }
    }

    /// Until the condition holds (a tenth of a second apart), then the next step.
    private static func until(_ step: String, seconds: Double = 60, _ condition: @escaping @MainActor () -> Bool) {
        let start = Date()
        func check() {
            if condition() { return later(200) { next() } }
            if Date().timeIntervalSince(start) > seconds { return failed(step, "timed out") }
            later(100) { check() }
        }
        check()
    }

    static func next() {
        guard let shell = GTKShell.shared else { return }
        guard !steps.isEmpty else { return bbshell_quit() }
        let step = steps.removeFirst()
        FileHandle.standardError.write(Data("shell: step: \(step)\n".utf8))
        let parts = step.split(separator: " ", maxSplits: 1).map(String.init)
        let verb = parts[0], rest = parts.count > 1 ? parts[1] : ""
        let words = rest.split(separator: " ", maxSplits: 1).map(String.init)
        let (first, second) = (words.first ?? "", words.count > 1 ? words[1] : "")
        func state(_ name: String, _ test: @escaping @MainActor (ProgramStates, String) -> Bool) -> @MainActor () -> Bool {
            { app(name).map { test(shell.states, $0.path) } ?? false }
        }
        switch verb {
        case "wait": return later(Int((Double(rest) ?? 1) * 1000)) { next() }
        case "search": _ = bbshell_test_search(rest)
        case "select":
            let id = ["defaults", "system", "screensaver", "snapshots"].contains(rest) ? rest : app(rest)?.path
            guard let id, bbshell_test_select(id) else { return failed(step, "no such row") }
        case "set":
            if first.hasPrefix("saver.") {
                guard let i = Int(second) else { return failed(step, "the screen saver's choices go by number") }
                _ = bbshell_test_choose(first, Int32(i))
            } else {
                guard let field = shell.fields[first], case .choice(let choices) = field.control,
                      let i = choices.firstIndex(where: { $0.value == second || $0.label == second }) else {
                    return failed(step, "no such picker or choice")
                }
                _ = bbshell_test_choose(first, Int32(i))
            }
        case "text":
            guard bbshell_test_entry(first, second) else { return failed(step, "no such text field") }
        case "toggle":
            guard bbshell_test_toggle(first, second == "on") else { return failed(step, "no such switch") }
        case "click":
            guard bbshell_test_click(rest) else { return failed(step, "no such button, or it is dimmed") }
        case "menu":
            guard let a = app(rest), bbshell_test_context(a.path) else { return failed(step, "no such row") }
        case "present": bbshell_show_window()
        case "choose":
            guard let a = app(second) else { return failed(step, "no such application") }
            if !bbshell_test_menu(first + ":" + a.path) {
                guard bbshell_test_context(a.path), bbshell_test_menu(first + ":" + a.path) else {
                    return failed(step, "its menu has no such item, or it is dimmed")
                }
            }
        case "savepoint": shell.makeSavePoint(save: true)
        case "restore": shell.makeSavePoint(save: false)
        case "wait-savepoint": return until(step, state(rest) { s, p in !(s.snapshots[p]?.isEmpty ?? true) })
        case "confirm":
            guard bbshell_test_confirm() else { return failed(step, "no question is showing") }
        case "drop": bbshell_test_drop(rest + "\n")
        case "fonts": shell.importFontsFrom(rest)
        case "tray": shell.trayChosen(rest)
        case "expect-tray":
            return until(step, seconds: 10) {
                shell.buildTray()
                guard let items = bbshell_tray_items() else { return false }
                defer { free(items) }
                return String(cString: items).split(separator: "\n").contains { $0.hasSuffix("\t" + rest) }
            }
        case "wait-import": return until(step) { shell.importing.isEmpty }
        case "wait-running": return until(step, state(rest) { s, p in s.isRunning(p) })
        case "wait-registered": return until(step, state(rest) { s, p in s.registered[p] != nil })
        case "wait-suspended": return until(step, state(rest) { s, p in s.isSuspended(p) })
        case "wait-resumed": return until(step, state(rest) { s, p in s.isRunning(p) && !s.isSuspended(p) })
        case "wait-hibernated": return until(step, seconds: 120, state(rest) { s, p in s.isHibernated(p) })
        case "wait-ended": return until(step, seconds: 120, state(rest) { s, p in !s.isRunning(p) })
        case "wait-gone": return until(step, seconds: 30) { app(rest) == nil }
        case "wait-said": return until(step, seconds: 180) { shell.messages.contains { $0.contains(rest) } }
        case "expect-app": return until(step, seconds: 30) { app(rest) != nil }
        case "snap":
            guard bbshell_snap(rest) else { return failed(step, "could not draw the window") }
            FileHandle.standardError.write(Data("shell: the window in \(rest)\n".utf8))
        case "xshot":
            _ = FileManager.default.createFile(atPath: rest + ".request", contents: nil)
            return until(step, seconds: 30) { FileManager.default.fileExists(atPath: rest) }
        case "quit": return bbshell_quit()
        default: return failed(step, "unknown step")
        }
        later(400) { next() }
    }
}
#endif
