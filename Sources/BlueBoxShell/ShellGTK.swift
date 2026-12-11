// The Blue Box shell on Linux (bluebox shell, M12): macOS's shell window
// (Shell.swift) in GTK 4, by Sources/HostGTK/gtkshell.c.  A sidebar lists
// the defaults, the System Folder and every application in the library and
// on the classic Mac's disk, with their own icons; an application's page
// launches it (its own `bluebox run` process, the window staying up) and
// holds its settings, the same form as macOS's (SettingsFields.swift),
// saved in the library's Settings.json.  Files dropped on the window, or
// chosen with Import…, are imported into the library; the window follows
// the library and the System Folder as they change.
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
        case defaults, systemFolder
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
    /// The programs started here, by path.
    func isRunning(_ path: String) -> Bool { running[path] != nil }
    private var running: [String: Process] = [:]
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
        let settled = encoded(newSettings) != encoded(settings)
        contents = new
        settings = newSettings
        if case .app(let path) = page, !contents.apps.contains(where: { $0.path == path }) { page = .defaults }
        watch()
        if listed { buildSidebar() }
        if listed || themed || settled { buildPage() }
    }

    private func encoded(_ s: [String: AppSettings]) -> Data? {
        let enc = JSONEncoder()
        enc.outputFormatting = [.sortedKeys]
        return try? enc.encode(s)
    }

    /// A change in a watched folder: read again once it settles.  The
    /// shell's own writes to Settings.json are no change to the list; in the
    /// folders holding the library and the disk, only those two count.
    func folderChanged(_ name: String, in folder: String) {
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

    /// The library, the disk and the System Folder's folders, each once it
    /// is there (a first run makes the disk; an import, the library).
    func watch() {
        let parents = Set([library, disk].map { ($0 as NSString).deletingLastPathComponent })
        for dir in parents.sorted() + [library, disk, systemFolder] + watchedSystemFolders.map({ systemFolder + "/" + $0 })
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

    // MARK: The sidebar

    var app: ShellApp? {
        guard case .app(let path) = page else { return nil }
        return contents.apps.first { $0.path == path }
    }

    private var selectedRow: String {
        switch page {
        case .defaults: return "defaults"
        case .systemFolder: return "system"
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

    private func rows(_ nodes: [ShellNode], depth: Int) {
        for node in nodes {
            if let app = node.app {
                let icon = icons[app.path]?.small
                let tip = app.folder.isEmpty ? app.name : app.folder + "/" + app.name
                withIcon(icon) { rgba, size in
                    bbshell_sidebar_row(app.path, app.name, tip, Int32(depth), rgba, size, nil,
                                        isRunning(app.path) ? "\u{25CF}" : nil)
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
        if let node = folders[id] {
            // A folder opens or closes; the page stays.
            if query.isEmpty {
                if expanded.contains(id) { expanded.remove(id) } else { expanded.insert(id) }
            } else if searchCollapsed.contains(id) {
                searchCollapsed.remove(id)
            } else {
                searchCollapsed.insert(id)
            }
            _ = node
            later { GTKShell.shared?.buildSidebar() }
            return
        }
        switch id {
        case "defaults": page = .defaults
        case "system": page = .systemFolder
        default: page = .app(id)
        }
        buildPage()
    }

    // MARK: Pages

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
        case .app:
            guard let app else { page = .defaults; return buildPage() }
            let key = settingsKey(app.path)
            let runs = isRunning(app.path)
            bbshell_page_begin("app:" + app.path)
            withIcon(icons[app.path]?.large) { rgba, size in
                bbshell_page_header(app.name, "\(app.place)\(app.folder.isEmpty ? "" : " › " + app.folder) · \(app.architecture)",
                                    rgba, size, "application-x-executable", runs ? "Running" : nil)
            }
            bbshell_page_button("report", "Report Compatibility\u{2026}", 0, true,
                                "Report on GitHub what this program needs (an option's value), with its creator, "
                                    + "version and options; only those go in, no file paths or names of yours. You "
                                    + "review the report in your browser before submitting it")
            bbshell_page_button("launch", "Launch", 1, !runs,
                                runs ? "It is running" : "Run it in a window of its own (Ctrl+Return)")
            let matrix = matrixValues(rows: knownRowsCached(app.path), own: settings[key], defaults: settings[defaultSettingsKey])
            buildForm(SettingsFormModel(themes: contents.themes, printers: printers, isDefault: false,
                                        fallback: fallbackSettings(settings[defaultSettingsKey], matrix: matrix), known: matrix),
                      key: key)
            bbshell_page_end()
            bbshell_set_action_enabled("launch", !runs)
        }
    }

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
    func launch(_ path: String) {
        guard !isRunning(path) else { return }
        let name = (path as NSString).lastPathComponent
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = ["run", path]
        var env = ProcessInfo.processInfo.environment
        env[RunningProgram.launchedByVariable] = "shell"
        p.environment = env
        p.terminationHandler = { proc in
            let status = proc.terminationStatus
            later {
                guard let shell = GTKShell.shared else { return }
                shell.running[path] = nil
                if status != 0 { shell.say("\(name) ended with status \(status)") }
                shell.buildSidebar()
                shell.buildPage()
            }
        }
        do {
            try p.run()
            running[path] = p
            say("Launched \(name)")
            buildSidebar()
            buildPage()
        } catch {
            say("Could not launch \(name): \(error.localizedDescription)")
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
        case Int(BBSHELL_SELECT): select(id)
        case Int(BBSHELL_ACTIVATE):
            if folders[id] == nil, contents.apps.contains(where: { $0.path == id }) { launch(id) }
        case Int(BBSHELL_CHOICE): choose(id, index: index)
        case Int(BBSHELL_TOGGLE): _ = edit(id, redraw: true) { f, s in f.set(&s, index != 0 ? "on" : nil) }
        case Int(BBSHELL_TEXT): return edit(id, redraw: false) { f, s in f.set(&s, text) }
        case Int(BBSHELL_COLOR): _ = edit(id, redraw: false) { f, s in f.set(&s, text) }
        case Int(BBSHELL_FOLDER): folderChosen(text)
        case Int(BBSHELL_FILES): importFiles(text.split(separator: "\n").map(String.init))
        case Int(BBSHELL_SEARCH): search(text)
        case Int(BBSHELL_CHANGED): folderChanged(id, in: text)
        case Int(BBSHELL_TIMER): MainLoopQueue.shared.take(Int32(index))?()
        case Int(BBSHELL_BUTTON):
            if id == "clear" {
                clearMessages()
            } else if id == "launch", let app {
                launch(app.path)
            } else if id == "report", let app {
                openCompatReport(app: app.path)
            } else if id.hasPrefix("launch:") {
                launch(String(id.dropFirst(7)))
            } else if id.hasPrefix("folder:") {
                bbshell_choose_folder(String(id.dropFirst(7)), "Choose a folder for printed pages")
            }
        case Int(BBSHELL_ACTION):
            switch id {
            case "import": bbshell_choose_files("Import into the Blue Box Library")
            case "refresh": refreshInBackground()
            case "launch": if let app { launch(app.path) }
            case "quit": bbshell_quit()
            default: break
            }
        default: break
        }
        return true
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
func shellCommand(_ args: [String]) -> Never {
    guard args.isEmpty else { usage() }
    let status = MainActor.assumeIsolated { () -> Int32 in
        guard bbshell_open("Blue Box", shellAppID, shellEvent) else {
            fail("the shell needs a display (DISPLAY or WAYLAND_DISPLAY) that GTK can open")
        }
        let shell = GTKShell()
        GTKShell.shared = shell
        shell.buildSidebar()
        shell.buildPage()
        shell.refreshInBackground()
        shell.readPrinters()
        shell.watch()
        // The Startup Items, when the preference says and nothing runs yet.
        if shellOpensStartupItems(preferences: blueBoxPreferences(), running: runningPrograms()) {
            openStartupItems(ownStartupItems()) { shell.say($0) }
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
///   select NAME               choose an application (its file name), or defaults or system
///   set FIELD CHOICE          a picker's choice, by its value or its words
///   text FIELD TEXT           a text field's text
///   toggle FIELD on|off
///   click BUTTON              a page's button (launch, report ...)
///   drop PATH                 a file dropped on the window
///   wait-import               until nothing is being imported
///   wait-running NAME         until the application has been launched and is running
///   wait-ended NAME           until it has ended
///   expect-app NAME           the sidebar lists it
///   snap FILE                 the window drawn to a PNG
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
        switch verb {
        case "wait": return later(Int((Double(rest) ?? 1) * 1000)) { next() }
        case "search": _ = bbshell_test_search(rest)
        case "select":
            let id = rest == "defaults" || rest == "system" ? rest : app(rest)?.path
            guard let id, bbshell_test_select(id) else { return failed(step, "no such row") }
        case "set":
            guard let field = shell.fields[first], case .choice(let choices) = field.control,
                  let i = choices.firstIndex(where: { $0.value == second || $0.label == second }) else {
                return failed(step, "no such picker or choice")
            }
            _ = bbshell_test_choose(first, Int32(i))
        case "text":
            guard bbshell_test_entry(first, second) else { return failed(step, "no such text field") }
        case "toggle":
            guard bbshell_test_toggle(first, second == "on") else { return failed(step, "no such switch") }
        case "click":
            guard bbshell_test_click(rest) else { return failed(step, "no such button, or it is dimmed") }
        case "drop": bbshell_test_drop(rest + "\n")
        case "wait-import": return until(step) { shell.importing.isEmpty }
        case "wait-running":
            return until(step) { app(rest).map { shell.isRunning($0.path) } ?? false }
        case "wait-ended":
            return until(step, seconds: 120) { app(rest).map { !shell.isRunning($0.path) } ?? false }
        case "expect-app": return until(step, seconds: 30) { app(rest) != nil }
        case "snap":
            guard bbshell_snap(rest) else { return failed(step, "could not draw the window") }
            FileHandle.standardError.write(Data("shell: the window in \(rest)\n".utf8))
        case "quit": return bbshell_quit()
        default: return failed(step, "unknown step")
        }
        later(400) { next() }
    }
}
#endif
