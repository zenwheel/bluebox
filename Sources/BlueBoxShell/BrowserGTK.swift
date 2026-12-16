// The Blue Box Browser on Linux (bluebox browser, M23): macOS's browser
// window (BrowserWindow.swift) in GTK 4, by Sources/HostGTK/gtkbrowser.c.
// The model and the rules are the ones macOS's window follows
// (BrowserListing.swift: what a folder holds, opening, dropping, copying;
// BrowserSupport.swift: names), the file operations ClassicFileOps', so a
// classic file stays whole (its sidecar, Finder information, comment and
// catalog entries go with it) whichever window moves it.
//
// A window holds panes in tabs; each pane shows a folder as icons, a list
// or columns, with a sidebar of places, back and forward, search and a
// status bar.  Icons stay where they are dragged (a folder's or classic
// file's Finder information keeps the place, as macOS's browser and the
// Finder in a run do; IconGrid places the rest), the list's folders open in
// place, a drag held over a folder springs it open (SpringLoading), and the
// space bar previews the selection (ClassicPreviewPage's parts, drawn by
// GTK).  Classic programs and documents open in their own `bluebox run`,
// documents for a program already running in that run; host files with the
// desktop's application for them.  Drags carry
// the files with their sidecars (text/uri-list), so the desktop's file
// manager copies a classic file whole; drops from it are copied in (moved
// on the same volume), their own forks (extended attributes) made
// sidecars.
//
// It runs on its own (`bluebox browser [folder]`) or inside the GTK shell
// (File › New Browser Window, a program's Show in Blue Box Browser), on the
// same main loop.  For trying it without a person: BLUEBOX_BROWSER_DRIVE=
// FILE runs the steps in FILE (BrowserDriver), then quits.

#if os(Linux)
import Foundation
import BlueBoxHost
import ClassicFiles
import ForkStore
import Toolbox
import HostGTK

/// Work handed to GTK's main loop from any thread (bbbrowser_after).
final class BrowserLoop: @unchecked Sendable {
    static let shared = BrowserLoop()
    private let lock = NSLock()
    private var work: [Int32: @MainActor () -> Void] = [:]
    private var next: Int32 = 1

    func after(_ ms: Int = 0, _ f: @escaping @MainActor () -> Void) {
        lock.lock()
        let token = next
        next = next == Int32.max ? 1 : next + 1
        work[token] = f
        lock.unlock()
        bbbrowser_after(Int32(ms), token)
    }

    func take(_ token: Int32) -> (@MainActor () -> Void)? {
        lock.lock()
        defer { lock.unlock() }
        return work.removeValue(forKey: token)
    }
}

private func onMain(_ ms: Int = 0, _ f: @escaping @MainActor () -> Void) { BrowserLoop.shared.after(ms, f) }

/// What every browser window shares: the file operations, the icons, the
/// programs started, the questions waiting for answers.
@MainActor final class GTKBrowser {
    static var shared: GTKBrowser?

    /// The operations (which open the catalog beside Macintosh HD), for any thread.
    nonisolated static let ops = ClassicFileOps(disk: defaultDisk())
    nonisolated let applications = ClassicApplicationIndex(roots: [defaultLibrary(), defaultDisk()])
    lazy var lookup = ClassicIconLookup(applications: applications) { path, meta in
        // Desk accessories, suitcases and other bundle-less files: the
        // System's icons, as the Finder had them.
        meta.resourceFork.withUnsafeBufferPointer {
            fileIcons(fork: ResourceFork(fork: $0.baseAddress, length: $0.count), rsrc: $0.baseAddress, length: $0.count,
                      type: meta.type, flags: meta.flags)
        }
    }
    /// Where operations run, one at a time, off the main thread.
    nonisolated let queue = DispatchQueue(label: "Blue Box Browser operations")
    var panes: [Int32: BrowserPane] = [:]
    /// Get Info windows: what each shows.
    var infos: [Int32: String] = [:]
    /// Icons read (or being read), by path, modification and flags.
    private var iconKeys: [String: String] = [:]
    /// The classic icons read, for Get Info and the preview column.
    var iconImages: [String: IconImage] = [:]
    private var runs: [String: Process] = [:]
    /// The runs going (the shell's and every other's), for documents
    /// opened for a program already running.
    nonisolated let registry = defaultRegistry()
    /// The pane the preview shows an item of, and which.
    var previewPane: Int32?
    private var previewing: String?
    private var previewGeneration = 0
    private var previewFolder: String?
    private var answers: [String: (Int) -> Void] = [:]
    private var choices: [String: (String) -> Void] = [:]
    private var tokens = 0
    /// bluebox browser on its own: quitting ends the process.
    var standalone = false
    /// The driver's answers to the questions it causes, in order.
    var scriptedAnswers: [Int] = []

    /// GTK and the handler set up (once); false without a display.
    static func start() -> Bool {
        if shared != nil { return true }
        guard bbbrowser_init(shellAppID, browserEvent) else { return false }
        _ = ops // the catalog opened before the first listing reads it
        shared = GTKBrowser()
        return true
    }

    /// A new window (or a tab beside a pane) on the folder, the paths given selected.
    @discardableResult
    func open(at folder: String? = nil, selecting: [String] = [], beside: Int32 = 0) -> BrowserPane? {
        let id = bbbrowser_pane_new(beside)
        guard id > 0 else { return nil }
        let pane = BrowserPane(id: id, location: folder ?? BrowserPlaces.library)
        panes[id] = pane
        pane.start(selecting: selecting)
        return pane
    }

    /// The item shown, selected, in its folder.
    func reveal(_ path: String) {
        open(at: (path as NSString).deletingLastPathComponent, selecting: [path])
    }

    /// Get Software… (Ctrl+Shift+O, as in the shell): a window on this
    /// main loop, in the shell's process or `bluebox browser`'s own.
    func getSoftware() {
        FileHandle.standardError.write(Data("browser: Get Software\n".utf8))
        guard GTKWeb.start(), GTKWeb.shared?.open(nil) != nil else {
            return alert(0, "The Get Software window could not be opened.")
        }
    }

    // MARK: Icons

    private func key(_ item: BrowserItem) -> String { "\(item.modified.timeIntervalSince1970)|\(item.flags)|\(item.size)" }

    /// The classic items' own icons read off the main thread, each given to
    /// every pane as it comes.
    func loadIcons(_ items: [BrowserItem]) {
        let wanted = items.filter { $0.isClassic && iconKeys[$0.path] != key($0) }
        guard !wanted.isEmpty else { return }
        for item in wanted { iconKeys[item.path] = key(item) }
        let lookup = lookup, ops = Self.ops
        let jobs = wanted.map { ($0.path, $0.isAlias) }
        DispatchQueue.global(qos: .userInitiated).async {
            var done: [(String, IconImage?, IconImage?)] = []
            func flush() {
                let batch = done
                done = []
                onMain {
                    for (path, large, small) in batch {
                        GTKBrowser.shared?.setIcon(path, large: large, small: small)
                    }
                }
            }
            for (path, alias) in jobs {
                var icons = lookup.icons(forFileAt: path)
                // An alias shows its original's icon.
                if icons.isEmpty, alias, let target = ops.aliasTarget(path) { icons = lookup.icons(forFileAt: target) }
                if icons.isEmpty {
                    done.append((path, nil, nil))
                } else {
                    let base = icon(icons, at: 32) ?? icons[0]
                    // Blown up by whole pixels, so they stay sharp.
                    done.append((path, scaled(base, to: 64), icon(icons, at: 16)))
                }
                if done.count >= 16 { flush() }
            }
            flush()
        }
    }

    private func setIcon(_ path: String, large: IconImage?, small: IconImage?) {
        guard let large else { return }
        iconImages[path] = large
        large.rgba.withUnsafeBufferPointer { l in
            if let small {
                small.rgba.withUnsafeBufferPointer { s in
                    bbbrowser_set_icon(path, l.baseAddress, Int32(large.size), s.baseAddress, Int32(small.size))
                }
            } else {
                bbbrowser_set_icon(path, l.baseAddress, Int32(large.size), nil, 0)
            }
        }
    }

    /// Icons read again (after an operation: an application imported, a
    /// type changed).
    func forgetIcons() {
        iconKeys.removeAll()
        iconImages.removeAll()
        lookup.invalidate()
        bbbrowser_forget_icons()
    }

    // MARK: Operations

    /// File operations on the operations' thread; errors shown, every pane
    /// read again and what was made selected in the pane that asked.
    func perform(_ what: String, in pane: BrowserPane?, select: Bool = true,
                 _ work: @escaping @Sendable (ClassicFileOps) throws -> [String]) {
        let ops = Self.ops
        let paneID = pane?.id
        queue.async {
            var made: [String] = []
            var failure: String?
            do { made = try work(ops) } catch { failure = "\(error)" }
            let result = made, message = failure
            onMain {
                guard let browser = GTKBrowser.shared else { return }
                if let message { browser.alert(paneID ?? 0, "Blue Box couldn't \(what) the item.", info: message) }
                browser.lookup.invalidate()
                for p in browser.panes.values { p.reload() }
                if select, !result.isEmpty, let paneID, let p = browser.panes[paneID] { p.select(result) }
                BrowserTrash.tidy()
            }
        }
    }

    // MARK: Questions

    func ask(_ pane: Int32, _ message: String, info: String = "", buttons: [String], cancel: Int, default def: Int = 0,
             _ answer: @escaping (Int) -> Void) {
        if !scriptedAnswers.isEmpty {
            let i = scriptedAnswers.removeFirst()
            FileHandle.standardError.write(Data("browser: asked “\(message)”, answered \(buttons.indices.contains(i) ? buttons[i] : "\(i)")\n".utf8))
            return onMain { answer(i) }
        }
        tokens += 1
        let token = "q\(tokens)"
        answers[token] = answer
        bbbrowser_ask(pane, token, message, info, buttons.joined(separator: "\n"), Int32(cancel), Int32(def))
    }

    func alert(_ pane: Int32, _ message: String, info: String = "") {
        FileHandle.standardError.write(Data("browser: \(message) \(info)\n".utf8))
        ask(pane, message, info: info, buttons: ["OK"], cancel: 0) { _ in }
    }

    func choose(_ pane: Int32, title: String, accept: String, folder: Bool, start: String?, _ chosen: @escaping (String) -> Void) {
        tokens += 1
        let token = "c\(tokens)"
        choices[token] = chosen
        bbbrowser_choose(pane, token, title, accept, folder, start)
    }

    // MARK: Running programs

    func isRunning(_ path: String) -> Bool {
        runs[path] != nil || registry.entry(for: path) != nil || (GTKShell.shared?.isRunning(path) ?? false)
    }

    /// The window system's token for handing the focus to another process.
    private func activationToken() -> String? {
        guard let t = bbshell_activation_token() else { return nil }
        defer { free(t) }
        return String(cString: t)
    }

    /// A classic program run as the shell runs it (its own `bluebox run`),
    /// with documents to open; through the shell when it is open, which
    /// then shows it running.  Documents for a program already running go
    /// to its run (resumed if suspended, and brought forward), as the Finder
    /// gave them to an application already open.
    func launch(_ program: String, documents: [String] = []) {
        let name = (program as NSString).lastPathComponent
        if !documents.isEmpty, case .running(let pid, let suspended) = BrowserDocumentTarget.of(program, registry: registry) {
            let token = activationToken(), count = documents.count
            DispatchQueue.global(qos: .userInitiated).async {
                let taken = handDocuments(documents, to: pid, resume: suspended, token: token)
                onMain {
                    if taken {
                        FileHandle.standardError.write(Data("browser: handed \(count) document(s) to \(name) (process \(pid))\n".utf8))
                    } else {
                        GTKBrowser.shared?.alert(0, "\(name) is running but couldn't be given the document\(count == 1 ? "" : "s").",
                                                 info: "It isn't taking Apple events from other programs.")
                    }
                }
            }
            return
        }
        if documents.isEmpty, let shell = GTKShell.shared {
            shell.openProgram(path: program)
            return
        }
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = ["run", program] + documents
        var env = ProcessInfo.processInfo.environment
        env[RunningProgram.launchedByVariable] = "shell"
        // The new run's first window takes the focus the browser has.
        env["XDG_ACTIVATION_TOKEN"] = nil
        env["DESKTOP_STARTUP_ID"] = nil
        if let token = activationToken() {
            env["XDG_ACTIVATION_TOKEN"] = token
            env["DESKTOP_STARTUP_ID"] = token
        }
        p.environment = env
        p.terminationHandler = { proc in
            let status = proc.terminationStatus
            onMain {
                GTKBrowser.shared?.runs[program] = nil
                if status != 0 { FileHandle.standardError.write(Data("browser: \(name) ended with status \(status)\n".utf8)) }
            }
        }
        do {
            try p.run()
            runs[program] = p
            FileHandle.standardError.write(Data("browser: launched \(name)\(documents.isEmpty ? "" : " with \(documents.count) document(s)")\n".utf8))
        } catch {
            alert(0, "\(name) could not be launched.", info: error.localizedDescription)
        }
    }

    // MARK: What the windows hear

    func handle(_ event: Int32, pane id: Int32, id key: String, index: Int, text: String) -> Bool {
        switch Int(event) {
        case Int(BBB_TIMER): BrowserLoop.shared.take(Int32(index))?()
        case Int(BBB_ANSWER): answers.removeValue(forKey: key)?(index)
        case Int(BBB_CHOSEN): choices.removeValue(forKey: key)?(text)
        case Int(BBB_INFO): infoChanged(id, field: key, index: index, text: text)
        case Int(BBB_INFO_CLOSED): infos[id] = nil
        case Int(BBB_PREVIEW_CLOSED):
            previewPane = nil
            previewing = nil
        case Int(BBB_PREVIEW_KEY): panes[id]?.previewMove(index)
        case Int(BBB_CLOSED):
            panes[id] = nil
            if panes.isEmpty && standalone { bbbrowser_quit() }
        default:
            guard let pane = panes[id] else { return true }
            return pane.handle(event, id: key, index: index, text: text)
        }
        return true
    }

    /// Every browser window closed (and the process ended, on its own).
    func quit() {
        closePreview()
        for id in Array(panes.keys) { bbbrowser_pane_close(id) }
        if standalone { bbbrowser_quit() }
    }

    // MARK: Get Info

    func showInfo(_ item: BrowserItem, from pane: Int32) {
        let ops = Self.ops
        let info = ops.info(item.path)
        let icon = iconImages[item.path].map { scaled($0, to: 64) }
        let n: Int32 = withRGBA(icon) { rgba, size in
            bbbrowser_info_begin(item.path, "\(item.name) Info", rgba, size,
                                 item.isFolder ? "folder" : genericIcon(item), item.name,
                                 item.isFolder ? "Folder" : byteText(max(0, item.size)))
        }
        guard n > 0 else { return }
        infos[n] = item.path
        let dates = DateFormatter()
        dates.dateStyle = .long
        dates.timeStyle = .short
        bbbrowser_info_row(n, "Kind:", item.kind)
        if !item.isFolder {
            let data = item.size - item.resourceSize
            bbbrowser_info_row(n, "Size:", item.isClassic ? "\(byteText(data)) data, \(byteText(item.resourceSize)) resource"
                : byteText(max(0, item.size)))
        }
        bbbrowser_info_row(n, "Where:", abbreviatingHome(item.parent))
        bbbrowser_info_row(n, "Created:", dates.string(from: item.created))
        bbbrowser_info_row(n, "Modified:", dates.string(from: item.modified))
        if item.isAlias, let target = ops.aliasTarget(item.path) {
            bbbrowser_info_row(n, "Original:", abbreviatingHome(target))
        }
        if !item.isFolder {
            bbbrowser_info_entry(n, "type", "Type:", info.meta.type == 0 ? "" : fourCCString(info.meta.type), "none")
            bbbrowser_info_entry(n, "creator", "Creator:", info.meta.creator == 0 ? "" : fourCCString(info.meta.creator), "none")
        }
        bbbrowser_info_choice(n, "label", "Label:", ClassicLabel.all.map(\.name).joined(separator: "\n"), Int32(info.meta.label))
        bbbrowser_info_check(n, "locked", "Locked", info.locked)
        bbbrowser_info_comment(n, "comment", "Comments:", info.meta.commentText)
        bbbrowser_info_note(n, info.isClassic || item.isFolder
            ? "Classic programs see the label and comment; Locked is kept in the sidecar."
            : "Setting a type and creator makes this a classic file for Blue Box.")
        bbbrowser_info_end(n)
    }

    // MARK: The preview

    /// The item previewed (the space bar, as Quick Look's panel): built off
    /// the main thread (a classic file's pictures and sounds are decoded in
    /// a machine, as macOS's preview decodes them), shown for the pane.
    func preview(_ item: BrowserItem, pane: Int32) {
        if previewPane == pane && previewing == item.path && bbbrowser_preview_shown() { return }
        previewGeneration += 1
        let generation = previewGeneration
        previewPane = pane
        previewing = item.path
        let lookup = lookup
        DispatchQueue.global(qos: .userInitiated).async {
            let content = BrowserPreview(item, lookup: lookup)
            onMain {
                guard let browser = GTKBrowser.shared, browser.previewGeneration == generation, browser.previewPane == pane else { return }
                browser.showPreview(content, item: item, pane: pane)
            }
        }
    }

    private func showPreview(_ content: BrowserPreview, item: BrowserItem, pane: Int32) {
        let page = content.page
        let icon = iconImages[item.path].map { scaled($0, to: 64) }
        let iconName = item.isFolder ? "folder" : item.isClassic ? genericIcon(item) : content.picture != nil ? "image-x-generic" : nil
        withRGBA(icon) { rgba, size in
            bbbrowser_preview_begin(pane, item.name, rgba, size, iconName, page?.name ?? item.name, page?.kind ?? item.kind)
        }
        bbbrowser_preview_facts((page?.facts ?? content.facts).map { "\($0.label)\t\($0.value)" }.joined(separator: "\n"))
        if let picture = content.picture { bbbrowser_preview_picture_file(picture, "") }
        if let text = page?.text ?? content.text {
            bbbrowser_preview_heading("Text")
            bbbrowser_preview_text(text)
        }
        if let page {
            if !page.figures.isEmpty { bbbrowser_preview_heading("Pictures") }
            for f in page.figures {
                f.png.withUnsafeBytes { bbbrowser_preview_picture($0.bindMemory(to: UInt8.self).baseAddress, $0.count, f.caption) }
            }
            // GTK's media controls play files: the sounds written to a
            // folder of the browser's own, replaced each time.
            if !page.clips.isEmpty, let folder = previewSoundFolder() {
                bbbrowser_preview_heading("Sounds")
                for (i, clip) in page.clips.enumerated() {
                    let path = folder + "/sound \(previewGeneration)-\(i).wav"
                    if (try? clip.wav.write(to: URL(fileURLWithPath: path))) != nil { bbbrowser_preview_sound(path, clip.caption) }
                }
            }
            if !page.resourceRows.isEmpty {
                bbbrowser_preview_heading("Resources")
                let rows = ["Type\tCount\tSize\tFirst"] + page.resourceRows.map { "\($0.type)\t\($0.count)\t\($0.size)\t\($0.first)" }
                bbbrowser_preview_table(rows.map { $0.replacingOccurrences(of: "\n", with: " ") }.joined(separator: "\n"))
            }
        }
        bbbrowser_preview_end()
    }

    /// A folder of the browser's for the preview's sounds (emptied first).
    private func previewSoundFolder() -> String? {
        let fm = FileManager.default
        if previewFolder == nil {
            let dir = (NSTemporaryDirectory() as NSString).appendingPathComponent("bluebox-preview-\(getpid())")
            guard (try? fm.createDirectory(atPath: dir, withIntermediateDirectories: true)) != nil else { return nil }
            previewFolder = dir
        }
        guard let dir = previewFolder else { return nil }
        for f in (try? fm.contentsOfDirectory(atPath: dir)) ?? [] { try? fm.removeItem(atPath: dir + "/" + f) }
        return dir
    }

    func closePreview() {
        bbbrowser_preview_close()
        if let dir = previewFolder { try? FileManager.default.removeItem(atPath: dir) }
        previewFolder = nil
    }

    private func infoChanged(_ n: Int32, field: String, index: Int, text: String) {
        guard let path = infos[n] else { return }
        let name = (path as NSString).lastPathComponent
        switch field {
        case "type", "creator":
            guard let value = BrowserCodes.code(text) else {
                return alert(0, "“\(text)” can't be a \(field).", info: "A type or creator is four characters (or fewer, padded with spaces).")
            }
            let isType = field == "type"
            perform("change", in: nil, select: false) { ops in
                try ops.update(path) { m in if isType { m.type = value } else { m.creator = value } }
                return []
            }
            forgetIcons()
        case "label":
            perform("label", in: nil, select: false) { ops in
                try ops.update(path) { $0.label = index }
                return []
            }
        case "locked":
            do {
                try Self.ops.setLocked(path, index != 0)
            } catch {
                bbbrowser_info_set_check(n, "locked", index == 0)
                alert(0, "“\(name)” could not be \(index != 0 ? "locked" : "unlocked").", info: "\(error)")
            }
        case "comment":
            perform("change", in: nil, select: false) { ops in
                try ops.update(path) { $0.commentText = text }
                return []
            }
        default: break
        }
    }
}

/// What the preview shows of an item: a classic file's page (Blue Box's
/// Quick Look preview, in parts), else its facts and, for a picture or a
/// text file of the host's, the picture or the text.
private struct BrowserPreview: @unchecked Sendable {
    var page: ClassicPreviewPage?
    var facts: [(label: String, value: String)] = []
    var text: String?
    var picture: String?

    static let pictures: Set<String> = ["png", "jpg", "jpeg", "gif", "bmp", "tif", "tiff", "webp", "ico", "svg"]

    init(_ item: BrowserItem, lookup: ClassicIconLookup) {
        if item.isClassic && !item.isFolder, let page = ClassicPreviewPage(path: item.path, lookup: lookup) {
            self.page = page
            return
        }
        let dates = DateFormatter()
        dates.dateStyle = .medium
        dates.timeStyle = .short
        if item.isFolder {
            let n = BrowserListing.items(in: item.path, showHidden: false).count
            facts = [("Kind", item.kind), ("Contents", n == 1 ? "1 item" : "\(n) items"),
                     ("Created", dates.string(from: item.created)), ("Modified", dates.string(from: item.modified))]
            return
        }
        facts = ClassicItemFacts.rows(kind: item.kind, dataSize: max(0, item.size - item.resourceSize),
                                      resourceSize: item.resourceSize, created: item.created, modified: item.modified,
                                      type: item.type, creator: item.creator, isClassic: item.isClassic, dates: dates)
        if Self.pictures.contains((item.name as NSString).pathExtension.lowercased()) {
            picture = item.path
        } else if let text = Self.text(item.path) {
            self.text = text
        }
    }

    /// A text file's start (64 KB), if it is text: UTF-8 with no NULs.
    static func text(_ path: String) -> String? {
        guard let h = FileHandle(forReadingAtPath: path) else { return nil }
        defer { try? h.close() }
        let max = 64 * 1024
        guard let data = try? h.read(upToCount: max + 1), !data.isEmpty, !data.contains(0) else { return nil }
        var bytes = data.prefix(max)
        // A character cut at the end is left out.
        for _ in 0..<4 {
            if String(data: bytes, encoding: .utf8) != nil { break }
            bytes = bytes.dropLast()
        }
        guard let s = String(data: bytes, encoding: .utf8) else { return nil }
        return s + (data.count > max ? "\n…" : "")
    }
}

/// The C side's events, on GTK's main loop (the main thread).
private func browserEvent(_ event: Int32, _ pane: Int32, _ id: UnsafePointer<CChar>?, _ index: Int32,
                          _ text: UnsafePointer<CChar>?) -> Bool {
    let id = id.map { String(cString: $0) } ?? "", text = text.map { String(cString: $0) } ?? ""
    return MainActor.assumeIsolated {
        GTKBrowser.shared?.handle(event, pane: pane, id: id, index: Int(index), text: text) ?? true
    }
}

private func withRGBA<R>(_ icon: IconImage?, _ body: (UnsafePointer<UInt8>?, Int32) -> R) -> R {
    guard let icon else { return body(nil, 0) }
    return icon.rgba.withUnsafeBufferPointer { body($0.baseAddress, Int32(icon.size)) }
}

private func byteText(_ n: Int) -> String { ByteCountFormatter.string(fromByteCount: Int64(n), countStyle: .file) }

private func lines(_ text: String) -> [String] { text.split(separator: "\n").map(String.init).filter { !$0.isEmpty } }

/// The icon a classic item has before its own is read, or when it has none.
private func genericIcon(_ item: BrowserItem) -> String {
    if item.isApplication { return "application-x-executable" }
    if item.type == fourCharCode("TEXT") { return "text-x-generic" }
    return "application-x-generic"
}

/// One tab of a browser window: a folder, its view, history and search.
@MainActor final class BrowserPane {
    enum Mode: Int { case icons = 0, list, columns }

    let id: Int32
    private(set) var location: String
    private var back: [String] = []
    private var forward: [String] = []
    private(set) var mode: Mode
    private var showHidden = false
    private var search = ""
    private var searchGeneration = 0
    private(set) var items: [BrowserItem] = []
    /// What is selected in the view (the last column's list, in columns).
    private(set) var selection: [String] = []
    /// The column view's folders, and what each has selected.
    private(set) var columns: [String] = []
    private var columnSelection: [Int: [String]] = [:]
    private var places: [BrowserPlace] = []
    private var changePending = false
    /// Cut (Ctrl+X) paths, moved when pasted here.
    private static var cut: [String] = []
    /// The icon view: each item's place (nil: the grid's), and the cells
    /// as last laid out, in the items' order.
    private var placed: [CGPoint?] = []
    private(set) var frames: [CGRect] = []
    /// The list's folders opened in place: what each holds.
    private(set) var children: [String: [BrowserItem]] = [:]
    /// Spring-loaded folders: the folder waited on, and the history from
    /// before the first sprang open.
    private var spring = SpringLoading()
    private var springWait: String?
    private var springHistory: (back: [String], forward: [String])?
    /// Host files' places, kept in the browser's defaults (folders and
    /// classic files keep theirs in their Finder information).
    static let hostPositions = HostIconPositions(defaults: .standard)

    init(id: Int32, location: String) {
        self.id = id
        self.location = (location as NSString).standardizingPath
        let env = ProcessInfo.processInfo.environment["BLUEBOX_BROWSER_MODE"]
        let saved = UserDefaults.standard.integer(forKey: "BrowserMode")
        mode = env.flatMap { ["icons": Mode.icons, "list": .list, "columns": .columns][$0] } ?? Mode(rawValue: saved) ?? .icons
    }

    private var browser: GTKBrowser { GTKBrowser.shared! }
    private var ops: ClassicFileOps { GTKBrowser.ops }

    func start(selecting: [String]) {
        bbbrowser_set_view(id, Int32(mode.rawValue))
        go(to: location, remember: false)
        if !selecting.isEmpty { select(selecting) }
    }

    /// The selected items (the column view's last list's).
    var selectedItems: [BrowserItem] {
        let set = Set(selection)
        let fromItems = items.filter { set.contains($0.path) }
        return fromItems.count == selection.count ? fromItems : selection.compactMap { BrowserListing.item($0) }
    }

    // MARK: Going places

    func go(to path: String, remember: Bool = true) {
        let target = (path as NSString).standardizingPath
        if target == BrowserPlaces.trash, !FileManager.default.fileExists(atPath: target) {
            try? FileManager.default.createDirectory(atPath: target, withIntermediateDirectories: true)
        }
        if remember && target != location {
            back.append(location)
            forward.removeAll()
        }
        location = target
        if !search.isEmpty {
            search = ""
            bbbrowser_set_search(id, "")
        }
        selection = []
        columnSelection = [:]
        reload()
        located()
    }

    /// What follows a new location: the title, path bar, sidebar, watch.
    private func located() {
        let title = location == "/" ? "Computer" : location == BrowserPlaces.trash ? "Trash"
            : location == BrowserPlaces.disk ? "Macintosh HD" : location == BrowserPlaces.library ? "Library"
            : (location as NSString).lastPathComponent
        bbbrowser_set_title(id, title)
        bbbrowser_set_location(id, location)
        bbbrowser_watch(id, location)
        bbbrowser_set_history(id, !back.isEmpty, !forward.isEmpty)
        var parts: [String] = []
        var path = location
        while true {
            let label = path == "/" ? "Computer" : path == BrowserPlaces.disk ? "Macintosh HD"
                : path == BrowserPlaces.library ? "Library" : (path as NSString).lastPathComponent
            parts.insert("\(label)\t\(path)", at: 0)
            if path == "/" || path == BrowserPlaces.disk || path == BrowserPlaces.library { break }
            path = (path as NSString).deletingLastPathComponent
        }
        bbbrowser_set_path(id, parts.joined(separator: "\n"))
        buildSidebar()
    }

    func buildSidebar() {
        let volumes = BrowserPlaces.volumes()
        let classic = volumes.filter { if case .volume(_, let p) = $0 { return p.hasPrefix(BrowserPlaces.library + "/") }; return false }
        let host = [BrowserPlace.volume(name: "Computer", path: "/")] + volumes.filter { !classic.contains($0) }
        let sections: [(String, [BrowserPlace])] = [("Blue Box", [.library, .disk] + classic), ("Places", [.home, .trash]),
                                                    ("Locations", host)]
        places = sections.flatMap(\.1)
        bbbrowser_sidebar_begin(id)
        for (heading, list) in sections {
            bbbrowser_sidebar_heading(id, heading)
            for place in list {
                let icon = place.path == "/" ? "computer-symbolic" : place.iconName
                bbbrowser_sidebar_row(id, place.path, place.title, icon)
            }
        }
        bbbrowser_sidebar_end(id, BrowserPlaces.place(of: location, among: places)?.path)
    }

    /// Read the folder again and show it, keeping the selection.
    func reload() {
        if !search.isEmpty { return runSearch() }
        items = BrowserListing.sorted(BrowserListing.items(in: location, showHidden: showHidden))
        children = [:]
        if mode == .columns {
            showColumns()
        } else {
            show(items, column: -1, selected: selection)
        }
        browser.loadIcons(items)
        updateStatus()
    }

    private func show(_ list: [BrowserItem], column: Int, selected: [String]) {
        let dates = DateFormatter()
        dates.dateStyle = .medium
        dates.timeStyle = .short
        bbbrowser_items_begin(id, Int32(column))
        for item in list {
            let name = strdup(item.name), path = strdup(item.path), kind = strdup(item.kind)
            let size = strdup(item.size < 0 ? "--" : byteText(item.size)), date = strdup(dates.string(from: item.modified))
            let iconName = item.isClassic ? strdup(genericIcon(item)) : nil
            defer { [name, path, kind, size, date, iconName].forEach { free($0) } }
            var label: Int32 = 0
            if item.label > 0, let l = ClassicLabel.all.first(where: { $0.index == item.label }) {
                label = Int32((Int(l.red >> 8) << 16) | (Int(l.green >> 8) << 8) | Int(l.blue >> 8)) + 1
            }
            var info = bbbrowser_item(path: UnsafePointer(path), name: UnsafePointer(name), kind: UnsafePointer(kind),
                                      size_text: UnsafePointer(size), date_text: UnsafePointer(date),
                                      size: Int64(item.size), modified: Int64(item.modified.timeIntervalSince1970),
                                      folder: item.isFolder, alias: item.isAlias, label: label,
                                      icon_name: UnsafePointer(iconName))
            bbbrowser_items_add(id, &info)
        }
        if column == -1 {
            placed = BrowserListing.iconPlaces(list, in: location, host: Self.hostPositions.positions(in: location))
        }
        bbbrowser_items_end(id, selected.joined(separator: "\n"))
    }

    // MARK: Icons put in places

    /// The icons placed for the view's width: where each was put, the rest
    /// in the grid's free places, as macOS's icon view lays them out.
    func layoutIcons(width: Int) {
        guard width > 0 else { return }
        if placed.count != items.count {
            placed = BrowserListing.iconPlaces(items, in: location, host: Self.hostPositions.positions(in: location))
        }
        frames = IconGrid.frames(placed, width: CGFloat(width))
        let size = IconGrid.contentSize(frames, visible: CGSize(width: CGFloat(width), height: 0))
        let text = zip(items, frames).map { "\(Int($1.minX))\t\(Int($1.minY))\t\($0.path)" }.joined(separator: "\n")
        bbbrowser_icons_place(id, text, Int32(size.width), Int32(size.height))
    }

    /// Icons dragged within the view: moved by how far the drag went, kept.
    func moveIcons(_ paths: [String], by delta: CGPoint) {
        guard search.isEmpty, frames.count == items.count else { return }
        var moves: [(String, ClassicPoint?)] = []
        for (i, item) in items.enumerated() where paths.contains(item.path) {
            let kept = IconGrid.moved(frames[i], by: delta)
            placed[i] = IconGrid.point(kept)
            moves.append((item.path, kept))
        }
        layoutIcons(width: Int(bbbrowser_icons_width(id)))
        keepPlaces(moves)
    }

    /// View › Clean Up: icons put somewhere snap to the grid; by name, every
    /// place forgotten and the icons in name order.
    private func cleanUp(byName: Bool) {
        guard mode == .icons, search.isEmpty, placed.count == items.count else { return }
        let tidy = BrowserListing.cleanUp(items.map(\.path), placed: placed, width: CGFloat(bbbrowser_icons_width(id)), byName: byName)
        placed = tidy.placed
        layoutIcons(width: Int(bbbrowser_icons_width(id)))
        keepPlaces(tidy.moves)
    }

    /// Each place kept where the item keeps it: a folder's or a classic
    /// file's Finder information (where the Finder in a run sees it too),
    /// else the browser's list of host files' places.
    private func keepPlaces(_ moves: [(String, ClassicPoint?)]) {
        guard !moves.isEmpty else { return }
        let positions = Self.hostPositions
        browser.perform("move", in: nil, select: false) { ops in
            for (path, point) in moves {
                // A locked file's place isn't kept, as its other Finder information isn't.
                if (try? ops.setIconLocation(path, point)) ?? true { continue }
                positions.set(point, for: (path as NSString).lastPathComponent, in: (path as NSString).deletingLastPathComponent)
            }
            return []
        }
    }

    /// An arrow key in the icon view: the selection moves to the nearest
    /// icon that way (Shift: added to it), as the Finder's.
    private func arrow(_ direction: Int, extend: Bool) {
        let directions: [IconDirection] = [.up, .down, .left, .right]
        guard directions.indices.contains(direction), !items.isEmpty else { return }
        let chosen = Set(selection)
        guard let last = items.indices.last(where: { chosen.contains(items[$0].path) }) else {
            return select([items[direction == 0 || direction == 2 ? items.count - 1 : 0].path])
        }
        guard frames.count == items.count,
              let next = IconGrid.neighbor(of: last, in: frames, toward: directions[direction]) else { return }
        select(extend ? selection + [items[next].path] : [items[next].path])
    }

    // MARK: The list's folders opened in place

    private func expand(_ folder: String) {
        let list = BrowserListing.sorted(BrowserListing.items(in: folder, showHidden: showHidden))
        children[folder] = list
        show(list, column: -2, selected: [])
        browser.loadIcons(list)
    }

    // MARK: Spring-loaded folders

    /// A drag over a folder (nil: over none): held there, the folder opens
    /// in the pane, as the Finder's spring-loaded folders do.
    func dragHover(_ folder: String?) {
        guard let delay = SpringLoading.delay() else { return }
        spring.delay = delay
        let now = ProcessInfo.processInfo.systemUptime
        switch spring.hover(folder.flatMap { BrowserListing.readable($0) ? $0 : nil }, location: location, at: now) {
        case .none:
            springWait = nil
        case .wait(let f, let until):
            guard springWait != f else { return }
            springWait = f
            onMain(Int(max(0, until - now) * 1000) + 10) { [self] in
                guard springWait == f, browser.panes[id] != nil else { return }
                springWait = nil
                // Still held over this pane (a drag that left without
                // saying so springs nothing).
                guard bbbrowser_drag_inside(id) else { return }
                dragHover(f)
            }
        case .open(let f):
            let first = springHistory == nil
            if first { springHistory = (back, forward) }
            go(to: f)
            if first { springCheck(since: nil) }
        }
    }

    /// While a folder is sprung open: the drag watched (as macOS's window
    /// watches the mouse), the pane going back once it has been gone, or
    /// ended without a drop, for half a second.
    private func springCheck(since gone: TimeInterval?) {
        onMain(100) { [self] in
            guard browser.panes[id] != nil, spring.sprang else { return }
            let now = ProcessInfo.processInfo.systemUptime
            if bbbrowser_drag_inside(id) { return springCheck(since: nil) }
            if let gone, now - gone >= 0.5 { return springBack() }
            springCheck(since: gone ?? now)
        }
    }

    /// The drag left the pane, or ended: unless it was dropped here (a
    /// moment allowed for the drop), the pane goes back where it was.
    private func dragLeft() {
        onMain(500) { [self] in
            guard browser.panes[id] != nil, !bbbrowser_drag_inside(id) else { return }
            springBack()
        }
    }

    private func springBack() {
        springWait = nil
        guard let origin = spring.leave() else { return }
        let history = springHistory
        springHistory = nil
        go(to: origin, remember: false)
        if let history {
            back = history.back
            forward = history.forward
            bbbrowser_set_history(id, !back.isEmpty, !forward.isEmpty)
        }
    }

    /// A drop made in the pane: a folder sprung open stays.
    private func dropped() {
        springWait = nil
        spring.dropped()
        springHistory = nil
    }

    // MARK: The preview

    /// The space bar: the selection previewed, or the preview closed.
    private func preview() {
        if bbbrowser_preview_shown() && browser.previewPane == id {
            return browser.closePreview()
        }
        guard let item = selectedItems.last else { return }
        browser.preview(item, pane: id)
    }

    /// An arrow key in the preview: the selection moves (in the icon view
    /// by where the icons are, else to the item before or after), and the
    /// preview with it.
    func previewMove(_ direction: Int) {
        if mode == .icons && search.isEmpty {
            arrow(direction, extend: false)
        } else {
            let chosen = Set(selection)
            let at = items.indices.last { chosen.contains(items[$0].path) }
            let next = at.map { direction == 0 || direction == 2 ? $0 - 1 : $0 + 1 } ?? 0
            if items.indices.contains(next) { select([items[next].path]) }
        }
        if let item = selectedItems.last { browser.preview(item, pane: id) }
    }

    /// The column view: a list for each folder from the place's top down to
    /// the location, each with the next selected, and the location's own
    /// selection (a file alone: its preview).
    private func showColumns() {
        columns = BrowserPlaces.columnFolders(for: location)
        for (c, folder) in columns.enumerated() {
            let list = c == columns.count - 1 ? items
                : BrowserListing.sorted(BrowserListing.items(in: folder, showHidden: showHidden))
            if c < columns.count - 1 { browser.loadIcons(list) }
            let selected = c + 1 < columns.count ? [columns[c + 1]] : selection
            columnSelection[c] = selected
            show(list, column: c, selected: selected)
        }
        bbbrowser_columns_trim(id, Int32(columns.count))
        previewIfOne()
    }

    private func previewIfOne() {
        guard mode == .columns, selection.count == 1, let item = items.first(where: { $0.path == selection[0] }) ?? BrowserListing.item(selection[0]),
              !item.isFolder else { return }
        let dates = DateFormatter()
        dates.dateStyle = .medium
        dates.timeStyle = .short
        let facts = ClassicItemFacts.rows(kind: item.kind, dataSize: max(0, item.size - item.resourceSize),
                                          resourceSize: item.resourceSize, created: item.created, modified: item.modified,
                                          type: item.type, creator: item.creator, isClassic: item.isClassic, dates: dates)
            .map { "\($0.label)\t\($0.value)" }.joined(separator: "\n")
        let icon = browser.iconImages[item.path].map { scaled($0, to: 128) }
        withRGBA(icon) { rgba, size in
            bbbrowser_columns_preview(id, Int32(columns.count), rgba, size, item.isClassic ? genericIcon(item) : nil, item.name, facts)
        }
    }

    func select(_ paths: [String]) {
        selection = paths
        bbbrowser_select(id, paths.joined(separator: "\n"))
        updateStatus()
    }

    private func updateStatus() {
        let n = items.count
        if n == 0 && search.isEmpty && !BrowserListing.readable(location) {
            bbbrowser_set_status(id, "Blue Box can't read this folder")
            return
        }
        bbbrowser_set_status(id, BrowserListing.status(count: n, selected: selection.count, searching: !search.isEmpty,
                                                       free: BrowserListing.freeSpace(location)))
    }

    private func setMode(_ m: Mode) {
        guard m != mode else { return }
        if search.isEmpty || m != .columns {
            mode = m
        }
        UserDefaults.standard.set(mode.rawValue, forKey: "BrowserMode")
        bbbrowser_set_view(id, Int32(mode.rawValue))
        reload()
    }

    // MARK: Search

    private func runSearch() {
        searchGeneration += 1
        let generation = searchGeneration, root = location, text = search, hidden = showHidden
        bbbrowser_set_status(id, "Searching\u{2026}")
        if mode == .columns { bbbrowser_set_view(id, Int32(Mode.list.rawValue)) }
        DispatchQueue.global(qos: .userInitiated).async {
            let results = BrowserListing.sorted(BrowserListing.search(text, under: root, showHidden: hidden))
            onMain {
                guard let pane = GTKBrowser.shared?.panes.values.first(where: { $0.searchGeneration == generation }),
                      !pane.search.isEmpty else { return }
                pane.items = results
                pane.show(results, column: -1, selected: pane.selection)
                pane.browser.loadIcons(results)
                pane.updateStatus()
            }
        }
    }

    // MARK: What the pane hears

    func handle(_ event: Int32, id key: String, index: Int, text: String) -> Bool {
        switch Int(event) {
        case Int(BBB_GO): go(to: text)
        case Int(BBB_ACTION): action(key)
        case Int(BBB_ACTIVATE):
            open(lines(text).compactMap { p in items.first { $0.path == p } ?? BrowserListing.item(p) })
        case Int(BBB_SELECTION): selectionChanged(lines(text), column: index)
        case Int(BBB_MENU): menu(for: lines(text))
        case Int(BBB_RENAMED): renamed(key, to: text)
        case Int(BBB_DROP_ASK):
            let actions = GdkDragActions(index)
            return BrowserDrop.operation(BrowserDrop.sources(lines(text)), into: key, trash: BrowserPlaces.trash,
                                         canMove: actions.move) == .move
        case Int(BBB_DROP):
            dropped()
            drop(lines(text), into: key, move: index != 0)
        case Int(BBB_LAYOUT): layoutIcons(width: index)
        case Int(BBB_ICONS_MOVED):
            dropped()
            let by = key.split(separator: " ").compactMap { Double($0) }
            if by.count == 2 { moveIcons(lines(text), by: CGPoint(x: by[0], y: by[1])) }
        case Int(BBB_ARROW): arrow(index, extend: key == "extend")
        case Int(BBB_EXPAND): expand(key)
        case Int(BBB_HOVER):
            // Over a folder, or over none (a background); a folder left
            // stops the wait on it (whichever of a leave and the next
            // enter comes first).
            if index != 0 {
                dragHover(key.isEmpty ? nil : key)
            } else if !key.isEmpty && key == springWait {
                dragHover(nil)
            }
        case Int(BBB_DRAG_LEFT): dragLeft()
        case Int(BBB_SEARCH):
            search = text.trimmingCharacters(in: .whitespaces)
            if search.isEmpty {
                bbbrowser_set_view(id, Int32(mode.rawValue))
                reload()
            } else {
                runSearch()
            }
        case Int(BBB_CHANGED): changed()
        case Int(BBB_PASTE):
            let paths = lines(text)
            let move = index != 0 || (!Self.cut.isEmpty && Set(Self.cut) == Set(paths))
            if move { Self.cut = [] }
            transfer(BrowserDrop.sources(paths), into: location, move: move)
        default: break
        }
        return true
    }

    private func selectionChanged(_ paths: [String], column: Int) {
        defer {
            // The preview follows the selection, as Quick Look's panel does.
            if browser.previewPane == id && bbbrowser_preview_shown(), let item = selectedItems.last { browser.preview(item, pane: id) }
        }
        guard column >= 0, mode == .columns else {
            selection = paths
            return updateStatus()
        }
        // A column's choice: a folder alone opens in the next column (and
        // is where the window is); a file alone is previewed there.
        columnSelection[column] = paths
        let folder = columns.indices.contains(column) ? columns[column] : location
        if paths.count == 1, let item = BrowserListing.item(paths[0]), item.isFolder {
            if !(columns.count > column + 1 && columns[column + 1] == item.path) {
                if location != item.path {
                    back.append(location)
                    forward.removeAll()
                }
                location = item.path
                columns = Array(columns.prefix(column + 1)) + [item.path]
                selection = []
                items = BrowserListing.sorted(BrowserListing.items(in: location, showHidden: showHidden))
                show(items, column: column + 1, selected: [])
                browser.loadIcons(items)
                located()
            }
        } else {
            // Back to this column's folder.
            if folder != location {
                location = folder
                items = BrowserListing.sorted(BrowserListing.items(in: location, showHidden: showHidden))
                located()
            }
            columns = Array(columns.prefix(column + 1))
            selection = paths
            bbbrowser_columns_trim(id, Int32(column + 1))
            previewIfOne()
        }
        updateStatus()
    }

    private func changed() {
        guard !changePending else { return }
        changePending = true
        onMain(150) { [self] in
            changePending = false
            guard browser.panes[id] != nil else { return }
            if !FileManager.default.fileExists(atPath: location) {
                return go(to: (location as NSString).deletingLastPathComponent, remember: false)
            }
            reload()
        }
    }

    // MARK: Opening

    func open(_ list: [BrowserItem]) {
        let applications = browser.applications
        for step in BrowserOpening.plan(list, ops: ops, application: { applications.applications(creator: $0).first }) {
            switch step {
            case .show(let folder): go(to: folder)
            case .window(let folder): browser.open(at: folder)
            case .program(let path): browser.launch(path)
            case .documents(let docs, let app): browser.launch(app, documents: docs)
            case .noApplication(let path): chooseApplication(for: path)
            case .brokenAlias(let path): brokenAlias(path)
            // A host file or application: the desktop opens it, as the person asked here.
            case .host(let path): _ = bbbrowser_open_host(path)
            }
        }
    }

    private func chooseApplication(for path: String) {
        guard let item = BrowserListing.item(path) else { return }
        browser.ask(id, "There is no application to open “\(item.name)”.",
                    info: "Its creator is ‘\(fourCCString(item.creator))’ and its type ‘\(fourCCString(item.type))’. "
                        + "Import the application that made it into the library, or choose one to open it with.",
                    buttons: ["Cancel", "Choose Application\u{2026}"], cancel: 0, default: 1) { [self] answer in
            guard answer == 1 else { return }
            browser.choose(id, title: "Choose a classic application to open “\(item.name)”", accept: "Open", folder: false,
                           start: BrowserPlaces.library) { [self] app in
                guard let a = BrowserListing.item(app), a.isApplication else {
                    return browser.alert(id, "“\((app as NSString).lastPathComponent)” is not a classic application.")
                }
                browser.launch(app, documents: [path])
            }
        }
    }

    /// An alias whose original can't be found: the Finder's choices.
    private func brokenAlias(_ path: String) {
        let name = (path as NSString).lastPathComponent
        let fixable = BrowserListing.item(path)?.isAlias ?? false
        browser.ask(id, "The alias “\(name)” can't be opened because the original item can't be found.",
                    info: "It may have been moved, renamed or deleted.",
                    buttons: ["OK", "Delete Alias"] + (fixable ? ["Fix Alias\u{2026}"] : []), cancel: 0) { [self] answer in
            switch answer {
            case 1:
                browser.perform("move to the Trash", in: self, select: false) { ops in
                    [try ops.moveToTrash(path, trash: BrowserTrash.move)]
                }
            case 2:
                browser.choose(id, title: "Choose a new original for the alias “\(name)”", accept: "Choose", folder: false,
                               start: BrowserPlaces.library) { [self] target in
                    browser.perform("fix", in: self, select: false) { ops in
                        try ops.retargetAlias(path, to: target)
                        return []
                    }
                }
            default: break
            }
        }
    }

    // MARK: Actions

    func action(_ name: String) {
        let selected = selectedItems
        switch name {
        case "new-window": browser.open(at: location)
        case "new-tab": browser.open(at: location, beside: id)
        case "quit": browser.quit()
        case "get-software": browser.getSoftware()
        case "open": open(selected)
        case "preview": preview()
        case "clean-up": cleanUp(byName: false)
        case "clean-up-name": cleanUp(byName: true)
        case "info":
            for item in selected.isEmpty ? [BrowserListing.item(location)].compactMap({ $0 }) : selected {
                browser.showInfo(item, from: id)
            }
        case "rename":
            guard selected.count == 1 else { return }
            let item = selected[0]
            let r = BrowserNames.editableRange(item.name, isFolder: item.isFolder)
            // GTK counts characters, NSRange UTF-16 units.
            let ns = item.name as NSString
            let start = ns.substring(to: r.location).count, end = ns.substring(to: r.location + r.length).count
            bbbrowser_rename_begin(id, item.path, item.name, Int32(start), Int32(end))
        case "duplicate":
            let paths = selected.map(\.path)
            browser.perform("duplicate", in: self) { ops in try paths.map { try ops.duplicate($0) } }
        case "alias":
            let paths = selected.map(\.path)
            browser.perform("make an alias of", in: self) { ops in try paths.map { try ops.makeAlias($0) } }
        case "original": showOriginal(selected)
        case "trash": moveToTrash(selected)
        case "trash-or-put-back": canPutBack(selected) ? putBack(selected) : moveToTrash(selected)
        case "put-back": putBack(selected)
        case "empty-trash": emptyTrash()
        case "new-folder":
            let dir = location
            browser.perform("make a new folder in", in: self) { ops in
                let path = dir + "/" + ops.freeName("untitled folder", in: dir, copy: false)
                try FileManager.default.createDirectory(atPath: path, withIntermediateDirectories: false)
                return [path]
            }
        case "copy", "cut":
            guard !selected.isEmpty else { return }
            Self.cut = name == "cut" ? selected.map(\.path) : []
            bbbrowser_copy_files(selected.map(\.path).joined(separator: "\n"), name == "cut")
        case "paste": bbbrowser_paste(id)
        case "view-icons": setMode(.icons)
        case "view-list": setMode(.list)
        case "view-columns": setMode(.columns)
        case "back":
            guard let prev = back.popLast() else { return }
            forward.append(location)
            go(to: prev, remember: false)
        case "forward":
            guard let next = forward.popLast() else { return }
            back.append(location)
            go(to: next, remember: false)
        case "up":
            guard location != "/" else { return }
            let from = location
            go(to: (location as NSString).deletingLastPathComponent)
            select([from])
        case "go-library": go(to: BrowserPlaces.library)
        case "go-disk": go(to: BrowserPlaces.disk)
        case "go-home": go(to: BrowserPlaces.home)
        case "go-trash": go(to: BrowserPlaces.trash)
        case "hidden":
            showHidden.toggle()
            reload()
        case "refresh":
            browser.forgetIcons()
            reload()
        case "show-in-files":
            bbbrowser_show_in_files(selected.isEmpty ? location + "/." : selected.map(\.path).joined(separator: "\n"))
        case "macbinary": saveMacBinary(selected)
        case "import": importIntoLibrary(selected)
        default:
            if name.hasPrefix("label-"), let label = Int(name.dropFirst(6)) {
                let paths = selected.map(\.path)
                browser.perform("label", in: self, select: false) { ops in
                    for p in paths { try ops.update(p) { $0.label = label } }
                    return []
                }
            }
        }
    }

    private func renamed(_ path: String, to name: String) {
        let old = (path as NSString).lastPathComponent
        guard name != old else { return }
        if let problem = BrowserNames.problem(name) {
            return browser.alert(id, "The name “\(name)” can't be used.", info: problem)
        }
        browser.perform("rename", in: self) { ops in [try ops.rename(path, to: name)] }
    }

    private func showOriginal(_ list: [BrowserItem]) {
        var originals: [String] = []
        for item in list where item.isAlias {
            guard let target = ops.aliasTarget(item.path), ops.exists(target) else { return brokenAlias(item.path) }
            originals.append(target)
        }
        guard let first = originals.first else { return }
        let folder = (first as NSString).deletingLastPathComponent
        go(to: folder)
        select(originals.filter { ($0 as NSString).deletingLastPathComponent == folder })
        for other in Set(originals.map { ($0 as NSString).deletingLastPathComponent }) where other != folder {
            browser.open(at: other, selecting: originals.filter { ($0 as NSString).deletingLastPathComponent == other })
        }
    }

    private func moveToTrash(_ list: [BrowserItem]) {
        guard !list.isEmpty else { return }
        if let running = list.first(where: { browser.isRunning($0.path) }) {
            return browser.alert(id, "“\(running.name)” is running.", info: "Quit it before moving it to the Trash.")
        }
        let paths = list.map(\.path)
        browser.perform("move to the Trash", in: self, select: false) { ops in
            try paths.map { try ops.moveToTrash($0, trash: BrowserTrash.move) }
        }
    }

    private func canPutBack(_ list: [BrowserItem]) -> Bool {
        !list.isEmpty && list.allSatisfy { ops.putBackLocation($0.path) != nil }
    }

    /// Put Back: each item goes back where it was moved to the Trash from;
    /// a name taken there is asked about, one at a time.
    private func putBack(_ list: [BrowserItem]) {
        var remaining = list.filter { ops.putBackLocation($0.path) != nil }
        var steps: [(src: String, name: String?, replace: String?)] = []
        func next() {
            guard let item = remaining.first else {
                guard !steps.isEmpty else { return }
                let plan = steps
                return browser.perform("put back", in: self, select: false) { ops in
                    var back: [String] = []
                    for step in plan {
                        if let old = step.replace { _ = try ops.moveToTrash(old, trash: BrowserTrash.move) }
                        back.append(try ops.putBack(step.src, name: step.name))
                    }
                    return back
                }
            }
            remaining.removeFirst()
            guard let original = ops.putBackLocation(item.path) else { return next() }
            let name = (original as NSString).lastPathComponent, dir = (original as NSString).deletingLastPathComponent
            guard ops.exists(original) else {
                steps.append((item.path, nil, nil))
                return next()
            }
            browser.ask(id, "An item named “\(name)” already exists in the location it came from. "
                            + "Do you want to replace it with the one you're putting back?",
                        buttons: ["Keep Both", "Stop", "Replace"], cancel: 1) { [self] answer in
                switch answer {
                case 0: steps.append((item.path, ops.freeName(name, in: dir, copy: false), nil))
                case 2: steps.append((item.path, nil, original))
                default: return
                }
                next()
            }
        }
        next()
    }

    private func emptyTrash() {
        browser.ask(id, "Are you sure you want to permanently erase the items in the Trash?", info: "You can't undo this action.",
                    buttons: ["Cancel", "Empty Trash"], cancel: 0, default: 0) { [self] answer in
            guard answer == 1 else { return }
            let trash = BrowserPlaces.trash
            browser.perform("empty the Trash of", in: self, select: false) { ops in
                try ops.emptyTrash(trash)
                return []
            }
        }
    }

    private func isImportable(_ item: BrowserItem) -> Bool {
        let ext = (item.path as NSString).pathExtension.lowercased()
        return !item.isFolder && (archiveExtensions.contains(ext)
            || ["bin", "macbin", "img", "image", "dsk", "dc42", "toast", "iso", "hfs", "cdr", "dmg", "smi", "dart"].contains(ext)
            || isMacArchive(type: item.type, creator: item.creator, name: item.name, data: [])
            || isMacDiskImage(type: item.type, creator: item.creator))
    }

    private func importIntoLibrary(_ list: [BrowserItem]) {
        let lib = BrowserPlaces.library
        let paths = list.filter(isImportable).map(\.path)
        guard !paths.isEmpty else { return }
        bbbrowser_set_status(id, "Importing\u{2026}")
        DispatchQueue.global(qos: .userInitiated).async {
            let messages = paths.map { shellImport($0, library: lib).2 }
            onMain { [self] in
                browser.forgetIcons()
                GTKShell.shared?.refreshInBackground()
                bbbrowser_set_status(id, messages.joined(separator: "; "))
            }
        }
    }

    private func saveMacBinary(_ list: [BrowserItem]) {
        let files = list.filter { !$0.isFolder && $0.isClassic }.map(\.path)
        guard !files.isEmpty else { return }
        browser.choose(id, title: "Choose where to save the MacBinary file\(files.count == 1 ? "" : "s")", accept: "Save",
                       folder: true, start: BrowserPlaces.home) { [self] dir in
            browser.perform("save as MacBinary", in: self, select: false) { ops in
                try files.map { try ops.exportMacBinary($0, into: dir) }
            }
        }
    }

    // MARK: Dragging and the clipboard

    private func drop(_ paths: [String], into folder: String, move: Bool) {
        // Whether it moves was decided as it was dropped (drop_moves: a
        // key held, else BrowserDrop's rule); here only whether it can go.
        let sources = BrowserDrop.sources(paths)
        switch BrowserDrop.operation(sources, into: folder, trash: BrowserPlaces.trash) {
        case .none: return
        case .trash:
            browser.perform("move to the Trash", in: self, select: false) { ops in
                try sources.map { try ops.moveToTrash($0, trash: BrowserTrash.move) }
            }
        case .copy, .move: transfer(sources, into: folder, move: move)
        }
    }

    /// Copy or move paths into a folder, asking about each name already
    /// there (Keep Both, Stop, Replace), one question at a time.
    func transfer(_ paths: [String], into folder: String, move: Bool) {
        var answers: [String: BrowserTransfer.Answer] = [:]
        var conflicts = BrowserTransfer.conflicts(paths, into: folder, move: move, ops: ops)
        func next() {
            guard let name = conflicts.first else {
                let steps = BrowserTransfer.plan(paths, into: folder, move: move, ops: ops) { answers[$0] ?? .stop }
                guard !steps.isEmpty else { return }
                return browser.perform(move ? "move" : "copy", in: self) { ops in
                    try BrowserTransfer.perform(steps, into: folder, move: move, ops: ops)
                }
            }
            conflicts.removeFirst()
            browser.ask(id, "An item named “\(name)” already exists in this location. Do you want to replace it with the one you're "
                            + (move ? "moving?" : "copying?"),
                        buttons: ["Keep Both", "Stop", "Replace"], cancel: 1) { answer in
                switch answer {
                case 0: answers[name] = .keepBoth
                case 2: answers[name] = .replace
                default: return
                }
                next()
            }
        }
        next()
    }

    // MARK: The context menu

    private func menu(for paths: [String]) {
        selection = paths.isEmpty ? [] : paths
        let list = selectedItems
        bbbrowser_menu_begin()
        if list.isEmpty {
            bbbrowser_menu_item("New Folder", "new-folder", "<Control><Shift>n")
            bbbrowser_menu_item("Get Info", "info", "<Control>i")
            bbbrowser_menu_section()
            bbbrowser_menu_item("Paste", "paste", "<Control>v")
            bbbrowser_menu_item(showHidden ? "Hide Hidden Files" : "Show Hidden Files", "hidden", "<Control>h")
            bbbrowser_menu_item("Show in Files", "show-in-files", nil)
            if location == BrowserPlaces.trash { bbbrowser_menu_item("Empty Trash\u{2026}", "empty-trash", nil) }
        } else {
            bbbrowser_menu_item("Open", "open", "<Control>o")
            if list.contains(where: \.isAlias) { bbbrowser_menu_item("Show Original", "original", "<Control>r") }
            bbbrowser_menu_section()
            bbbrowser_menu_item("Get Info", "info", "<Control>i")
            if list.count == 1 { bbbrowser_menu_item("Rename", "rename", "F2") }
            bbbrowser_menu_item("Duplicate", "duplicate", "<Control>d")
            bbbrowser_menu_item("Make Alias", "alias", "<Control>m")
            if canPutBack(list) {
                bbbrowser_menu_item("Put Back", "put-back", "<Control>BackSpace")
            } else {
                bbbrowser_menu_item("Move to Trash", "trash", "Delete")
            }
            bbbrowser_menu_section()
            bbbrowser_menu_item("Copy", "copy", "<Control>c")
            bbbrowser_menu_item("Cut", "cut", "<Control>x")
            if list.contains(where: { !$0.isFolder && $0.isClassic }) { bbbrowser_menu_item("Save as MacBinary\u{2026}", "macbinary", nil) }
            if list.contains(where: isImportable) { bbbrowser_menu_item("Import into Library", "import", nil) }
            bbbrowser_menu_item("Show in Files", "show-in-files", nil)
            bbbrowser_menu_section()
            bbbrowser_menu_submenu_begin("Label")
            for label in ClassicLabel.all {
                let current = list.count == 1 && list[0].label == label.index
                bbbrowser_menu_item((current ? "\u{2713} " : "") + label.name, "label-\(label.index)", nil)
            }
            bbbrowser_menu_submenu_end()
        }
        bbbrowser_menu_show(id)
    }
}

/// GDK's drag actions, as the drop said them.
private struct GdkDragActions {
    let raw: Int
    init(_ raw: Int) { self.raw = raw }
    var move: Bool { raw & 2 != 0 } // GDK_ACTION_MOVE
}

/// `bluebox browser [folder]` on Linux: its windows until the last is closed.
func browserCommand(_ args: [String]) -> Never {
    guard args.count <= 1, !(args.first?.hasPrefix("-") ?? false) else { usage() }
    let folder = args.first.map { URL(fileURLWithPath: $0).standardizedFileURL.path } ?? defaultLibrary()
    let status = MainActor.assumeIsolated { () -> Int32 in
        guard GTKBrowser.start(), let browser = GTKBrowser.shared else {
            fail("the browser needs a display (DISPLAY or WAYLAND_DISPLAY) that GTK can open")
        }
        browser.standalone = true
        var isDir: ObjCBool = false
        if FileManager.default.fileExists(atPath: folder, isDirectory: &isDir), !isDir.boolValue {
            browser.reveal(folder)
        } else {
            browser.open(at: folder)
        }
        if let script = ProcessInfo.processInfo.environment["BLUEBOX_BROWSER_DRIVE"] {
            BrowserDriver.start(script)
        }
        bbbrowser_run()
        // Get Software windows opened from it outlast the last browser
        // window (and their downloads stopping get a few seconds).
        if GTKWeb.shared != nil { bbweb_run() }
        return BrowserDriver.status
    }
    exit(status)
}

/// BLUEBOX_BROWSER_DRIVE's steps, one a line, each done when the one before
/// is (and the window has drawn), through the same code a person's clicks
/// and keys reach, in the first window's front pane:
///
///   wait SECONDS              let the window run
///   go PATH                   show a folder (as the sidebar or path bar does)
///   view icons|list|columns
///   select NAME[|NAME...]     select items of the folder by name (none: nothing)
///   open                      open the selection (double-click, Return)
///   do ACTION                 a menu item or key (duplicate, alias, trash, new-folder, copy, paste, info, new-tab ...)
///   rename NEW                rename the item selected, in place
///   drop FOLDER|PATH|...      files dropped on a folder as they would be with
///                             Control held (a copy), or drop-move with Shift (a move)
///   answer N                  the next question asked is answered with button N
///   search TEXT
///   expect NAME               the folder shows it, or a folder opened in the list (within ten seconds)
///   expect-gone NAME
///   expect-file PATH          the host has it
///   expect-location PATH      the pane shows that folder
///   expect-selected NAME[|NAME...]
///   move NAME|X|Y             an icon dragged within the icon view to (X, Y)
///   expect-at NAME|X|Y        the icon view drew it there
///   key up|down|left|right    an arrow key in the icon view
///   expand NAME, collapse NAME   a folder of the list opened (closed) in place
///   hover FOLDER              a drag held over the folder named (spring-loading)
///   hover-end                 the drag gone, not dropped
///   expect-preview            the preview is open
///   expect-place NAME|V|H     its Finder information keeps the place (Finder coordinates)
///   xdrag NAME|DX|DY          a real drag of the item's cell by (DX, DY), by xdotool
///   xhold NAME|ONTO|SECONDS[|drop]  a real drag of NAME held over ONTO's cell, then taken
///                             out of the window and let go there (drop: let go in the
///                             window, below where it was held); not waited for, so the
///                             steps after see the drag
///   sh COMMAND                a shell command (xdotool), waited for
///   snap FILE                 the window drawn to a PNG
///   shot FILE                 the whole X display, as xwd sees it (other windows too)
///   quit
@MainActor enum BrowserDriver {
    static var status: Int32 = 0
    private static var steps: [String] = []

    static func start(_ file: String) {
        guard let text = try? String(contentsOfFile: file, encoding: .utf8) else { fail("cannot read \(file)") }
        steps = text.split(separator: "\n").map { $0.trimmingCharacters(in: .whitespaces) }
            .filter { !$0.isEmpty && !$0.hasPrefix("#") }
        onMain(1500) { next() }
    }

    private static func failed(_ step: String, _ why: String) {
        FileHandle.standardError.write(Data("browser: step failed: \(step): \(why)\n".utf8))
        status = 1
        GTKBrowser.shared?.quit()
        bbbrowser_quit()
    }

    /// A shell command started.
    private static func started(_ command: String, _ args: [String] = []) -> Process {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/bin/sh")
        p.arguments = ["-c", command, "sh"] + args
        try? p.run()
        return p
    }

    /// A shell command run to its end (the window's loop waits).
    private static func shell(_ command: String, _ args: String...) { started(command, args).waitUntilExit() }

    /// The newest tab or window: the one a new-tab step made.
    private static var pane: BrowserPane? { GTKBrowser.shared?.panes.values.max { $0.id < $1.id } }

    private static func until(_ step: String, seconds: Double = 10, _ condition: @escaping @MainActor () -> Bool) {
        let start = Date()
        func check() {
            if condition() { return onMain(300) { next() } }
            if Date().timeIntervalSince(start) > seconds { return failed(step, "timed out") }
            onMain(100) { check() }
        }
        check()
    }

    static func next() {
        guard let browser = GTKBrowser.shared, let pane else { return }
        guard !steps.isEmpty else { return browser.quit() }
        let step = steps.removeFirst()
        FileHandle.standardError.write(Data("browser: step: \(step)\n".utf8))
        let parts = step.split(separator: " ", maxSplits: 1).map(String.init)
        let verb = parts[0], rest = parts.count > 1 ? parts[1] : ""
        switch verb {
        case "wait": return onMain(Int((Double(rest) ?? 1) * 1000)) { next() }
        case "go": pane.go(to: rest)
        case "view": pane.action("view-" + rest)
        case "select":
            let names = Set(rest.split(separator: "|").map(String.init))
            let paths = pane.items.filter { names.contains($0.name) }.map(\.path)
            guard paths.count == names.count else { return failed(step, "not in the folder") }
            pane.select(paths)
        case "open":
            guard bbbrowser_test_activate(pane.id) else { return failed(step, "nothing selected") }
        case "do": pane.action(rest)
        case "rename":
            pane.action("rename")
            return onMain(400) {
                guard bbbrowser_test_rename(pane.id, rest) else { return failed(step, "no name being edited") }
                onMain(400) { next() }
            }
        case "drop", "drop-move":
            let words = rest.split(separator: "|").map(String.init)
            guard words.count >= 2 else { return failed(step, "drop FOLDER|PATH...") }
            bbbrowser_test_drop(pane.id, words[0], words.dropFirst().joined(separator: "\n"),
                                verb == "drop" ? 1 /* GDK_ACTION_COPY */ : 2 /* GDK_ACTION_MOVE */)
        case "answer": browser.scriptedAnswers.append(Int(rest) ?? 0)
        case "search":
            bbbrowser_set_search(pane.id, rest)
            _ = pane.handle(Int32(BBB_SEARCH), id: "", index: 0, text: rest)
        case "expect":
            return until(step) { pane.items.contains { $0.name == rest } || pane.children.values.contains { $0.contains { $0.name == rest } } }
        case "expect-location": return until(step) { pane.location == rest }
        case "expect-selected":
            let names = Set(rest.split(separator: "|").map(String.init))
            return until(step) { Set(pane.selectedItems.map(\.name)) == names }
        case "move", "expect-at":
            let words = rest.split(separator: "|").map(String.init)
            guard words.count == 3, let x = Int(words[1]), let y = Int(words[2]),
                  let item = pane.items.first(where: { $0.name == words[0] }) else { return failed(step, "NAME|X|Y, NAME in the folder") }
            if verb == "move" {
                // To (X, Y): dragged by the way there.
                guard let i = pane.items.firstIndex(of: item), pane.frames.indices.contains(i) else { return failed(step, "not laid out") }
                pane.moveIcons([item.path], by: CGPoint(x: CGFloat(x) - pane.frames[i].minX, y: CGFloat(y) - pane.frames[i].minY))
            } else {
                // Within a point or two: a real drag's place is where the pointer went.
                return until(step) {
                    var ax: Int32 = 0, ay: Int32 = 0
                    return bbbrowser_test_icon_at(pane.id, item.path, &ax, &ay) && abs(Int(ax) - x) <= 2 && abs(Int(ay) - y) <= 2
                }
            }
        case "key":
            guard let d = ["up", "down", "left", "right"].firstIndex(of: rest) else { return failed(step, "key up|down|left|right") }
            _ = pane.handle(Int32(BBB_ARROW), id: "", index: d, text: "")
        case "expand", "collapse":
            let all = pane.items + pane.children.values.flatMap { $0 }
            guard let item = all.first(where: { $0.name == rest && $0.isFolder }),
                  bbbrowser_test_expand(pane.id, item.path, verb == "expand") else { return failed(step, "no such folder in the list") }
        case "hover":
            guard let item = pane.items.first(where: { $0.name == rest && $0.isFolder }) else { return failed(step, "no such folder") }
            bbbrowser_test_drag(pane.id, true)
            _ = pane.handle(Int32(BBB_HOVER), id: item.path, index: 1, text: "")
        case "hover-end":
            bbbrowser_test_drag(pane.id, false)
            _ = pane.handle(Int32(BBB_DRAG_LEFT), id: "", index: 0, text: "")
        case "expect-preview": return until(step) { bbbrowser_preview_shown() }
        case "xdrag":
            let words = rest.split(separator: "|").map(String.init)
            var x: Int32 = 0, y: Int32 = 0
            guard words.count == 3, let dx = Int(words[1]), let dy = Int(words[2]),
                  let item = (pane.items + pane.children.values.flatMap { $0 }).first(where: { $0.name == words[0] }),
                  bbbrowser_test_cell_point(pane.id, item.path, &x, &y) else { return failed(step, "NAME|DX|DY, NAME drawn") }
            // Pressed, moved past GTK's drag threshold in steps, let go.
            var moves = ""
            for i in 1...10 { moves += " mousemove_relative --sync -- \(dx / 10 + (i == 10 ? dx % 10 : 0)) \(dy / 10 + (i == 10 ? dy % 10 : 0)) sleep 0.05" }
            let p = started("w=$(xdotool getactivewindow) && xdotool mousemove --window $w --sync \(x) \(y) sleep 0.2 mousedown 1 sleep 0.2"
                            + moves + " sleep 0.4 mouseup 1")
            // GTK's loop goes on (the drag is its) until xdotool is done.
            return until(step, seconds: 30) { !p.isRunning }
        case "xhold":
            let words = rest.split(separator: "|").map(String.init)
            var x: Int32 = 0, y: Int32 = 0, tx: Int32 = 0, ty: Int32 = 0
            guard words.count == 3 || words.count == 4, let hold = Double(words[2]),
                  let a = pane.items.first(where: { $0.name == words[0] }), let b = pane.items.first(where: { $0.name == words[1] }),
                  bbbrowser_test_cell_point(pane.id, a.path, &x, &y),
                  bbbrowser_test_cell_point(pane.id, b.path, &tx, &ty) else { return failed(step, "NAME|ONTO|SECONDS, both drawn") }
            var moves = ""
            for i in 1...10 { moves += " mousemove --window $w --sync \(x + (tx - x) * Int32(i) / 10) \(y + (ty - y) * Int32(i) / 10) sleep 0.05" }
            let end = words.count == 4 ? " mousemove --window $w --sync \(tx) \(ty + 150) sleep 0.3"
                : " mousemove --sync 1275 1015 sleep 1"
            _ = started("w=$(xdotool getactivewindow) && xdotool mousemove --window $w --sync \(x) \(y) sleep 0.2 mousedown 1 sleep 0.2"
                        + moves + " sleep \(hold)" + end + " mouseup 1")
        case "expect-place":
            let words = rest.split(separator: "|").map(String.init)
            guard words.count == 3, let v = Int16(words[1]), let h = Int16(words[2]),
                  let item = pane.items.first(where: { $0.name == words[0] }) else { return failed(step, "NAME|V|H") }
            return until(step) { GTKBrowser.ops.iconLocation(item.path) == ClassicPoint(v: v, h: h) }
        case "sh":
            let p = started(rest)
            return until(step, seconds: 30) { !p.isRunning }
        case "expect-gone": return until(step) { !pane.items.contains { $0.name == rest } }
        case "expect-file": return until(step) { FileManager.default.fileExists(atPath: rest) }
        case "snap":
            // Tried again for a moment: just after a drag the window may not draw yet.
            return until(step, seconds: 5) {
                guard bbbrowser_snap(pane.id, rest) else { return false }
                FileHandle.standardError.write(Data("browser: the window in \(rest)\n".utf8))
                return true
            }
        case "shot": shell("xwd -root -silent | convert xwd:- \"png:$1\"", rest)
        case "quit": return browser.quit()
        default: return failed(step, "unknown step")
        }
        onMain(700) { next() }
    }
}
#endif
