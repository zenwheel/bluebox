// Get Software on Linux (WebGet.swift says what it is): WebKitGTK 6.0's
// windows, by Sources/HostGTK/gtkweb.c, with the same rules and rows as
// macOS's (WebDownloads).  Cookies and site data are WebKit's own, in a
// network session whose data is Blue Box's data folder's Web folder
// (~/.local/share/bluebox/Web, the cookies in cookies.sqlite there) and
// whose cache is ~/.cache/bluebox/Web.
//
// It runs on its own (`bluebox web [address]`) or inside the GTK shell
// (Get Software… in its menu and tray menu), on the same main loop.  For
// trying it without a person: BLUEBOX_WEB_DRIVE=FILE (WebDriver).

#if os(Linux)
import Foundation
import HostGTK

/// Work handed to GTK's main loop from any thread (bbweb_after).
final class WebLoop: @unchecked Sendable {
    static let shared = WebLoop()
    private let lock = NSLock()
    private var work: [Int64: @MainActor () -> Void] = [:]
    private var next: Int64 = 1

    func after(_ ms: Int, _ f: @escaping @MainActor () -> Void) {
        lock.lock()
        let token = next
        next += 1
        work[token] = f
        lock.unlock()
        bbweb_after(Int32(ms), token)
    }

    func take(_ token: Int64) -> (@MainActor () -> Void)? {
        lock.lock()
        defer { lock.unlock() }
        return work.removeValue(forKey: token)
    }
}

/// One window: its downloads' rows, shown by gtkweb.c.
@MainActor final class GTKWebWindow: WebDriving {
    let id: Int32
    let downloads: WebDownloads
    /// WebKit's downloads (gtkweb.c's ids) by row, and back.
    var rowOf: [Int32: Int] = [:]
    var downloadOf: [Int: Int32] = [:]

    init(id: Int32) {
        self.id = id
        downloads = WebDownloads(library: defaultLibrary()) { f in WebLoop.shared.after(0, f) }
        downloads.changed = { [weak self] in self?.showRows() }
        downloads.log = { FileHandle.standardError.write(Data("web: \($0)\n".utf8)) }
        downloads.say = { bbweb_status(id, $0) }
        downloads.openProgram = { path in
            if let shell = GTKShell.shared { shell.openProgram(path: path) } else { GTKWeb.run(path) }
        }
        downloads.reveal = { entry in
            if GTKBrowser.start(), let browser = GTKBrowser.shared { browser.reveal(entry) }
        }
        downloads.imported = { _ in GTKShell.shared?.refreshInBackground() }
        downloads.cancel = { [weak self] row in if let dl = self?.downloadOf[row] { bbweb_download_cancel(dl) } }
    }

    private func showRows() {
        bbweb_rows_begin(id)
        for row in downloads.rows {
            let buttons = row.buttons.map { "\($0.id)\t\($0.label)\t\($0.isDefault ? 1 : 0)" }.joined(separator: "\n")
            bbweb_row(id, Int32(row.id), row.text, row.detail, row.progress ?? .nan, buttons)
        }
        bbweb_rows_end(id)
    }

    /// A download WebKit started: its file decided (after asking, without
    /// the person's click).
    func download(_ dl: Int32, url: String, suggested: String?) {
        let go = { [weak self] in
            guard let self, let (row, path) = self.downloads.begin(suggested: suggested, url: url) else {
                return bbweb_download_cancel(dl)
            }
            self.rowOf[dl] = row
            self.downloadOf[row] = dl
            bbweb_download_destination(dl, path)
        }
        if downloads.gate.takeClick() { return go() }
        downloads.ask(name: webSafeName(suggested, url: url), url: url) { yes in
            if yes { go() } else { bbweb_download_cancel(dl) }
        }
    }

    func ended(_ dl: Int32) {
        if let row = rowOf.removeValue(forKey: dl) { downloadOf[row] = nil }
    }

    // MARK: WebDriving

    var isLoading: Bool { bbweb_is_loading(id) }
    var currentURL: String {
        guard let p = bbweb_uri(id) else { return "" }
        defer { free(p) }
        return String(cString: p)
    }

    func load(_ address: String) {
        if address == "about:start" { return bbweb_load_html(id, webStartPage()) }
        guard let text = webAddress(address) else { return bbweb_status(id, "\u{201C}\(address)\u{201D} is not a web address") }
        bbweb_status(id, "")
        bbweb_load(id, text)
    }

    func runScript(_ js: String) { bbweb_eval(id, js) }
    func snap(_ path: String) -> Bool { bbweb_snap(id, path) }
    func after(_ ms: Int, _ f: @escaping @MainActor () -> Void) { WebLoop.shared.after(ms, f) }
    func finish(status: Int32) {
        GTKWeb.status = status
        bbweb_quit()
    }
}

/// Every window, and what gtkweb.c hears.
@MainActor final class GTKWeb {
    static var shared: GTKWeb?
    static var status: Int32 = 0
    var windows: [Int32: GTKWebWindow] = [:]

    /// GTK and the network session set up (once); false without a display.
    static func start() -> Bool {
        if shared != nil { return true }
        let sites = webBookmarks.map { "\($0.name)\t\($0.url)" }.joined(separator: "\n")
        guard bbweb_init(shellAppID, webEvent, webDataFolder(), webCacheFolder(), sites) else { return false }
        webCleanStaging()
        shared = GTKWeb()
        return true
    }

    /// A new window on the address (the start page for nil).
    @discardableResult
    func open(_ address: String?) -> GTKWebWindow? {
        let id = bbweb_window_new(false)
        guard id > 0 else { return nil }
        let w = GTKWebWindow(id: id)
        let first = windows.isEmpty
        windows[id] = w
        w.load(address ?? "about:start")
        if first, let script = ProcessInfo.processInfo.environment["BLUEBOX_WEB_DRIVE"] { WebDriver.start(script, host: w) }
        return w
    }

    /// A program opened outside the shell: a run of its own.
    static func run(_ path: String) {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = ["run", path]
        try? p.run()
    }

    private func window(of dl: Int32) -> GTKWebWindow? { windows.values.first { $0.rowOf[dl] != nil } }

    func handle(_ event: Int32, win: Int32, dl: Int32, a: String?, b: String?, c: String?, value: Int64) -> Bool {
        switch Int(event) {
        case Int(BBWEB_RESPONSE):
            let disposition = c ?? ""
            let attachment = disposition.lowercased().trimmingCharacters(in: .whitespaces).hasPrefix("attachment")
            return webShouldDownload(mime: b, filename: webDispositionFilename(disposition), url: a ?? "",
                                     canShow: value != 0, attachment: attachment)
        case Int(BBWEB_GESTURE): windows[win]?.downloads.gate.noteUserInput()
        case Int(BBWEB_DOWNLOAD):
            // A download whose page is gone goes to the first window's rows.
            guard let w = windows[win] ?? windows.values.min(by: { $0.id < $1.id }) else {
                bbweb_download_cancel(dl)
                return true
            }
            w.download(dl, url: a ?? "", suggested: b)
        case Int(BBWEB_PROGRESS):
            if let w = window(of: dl), let row = w.rowOf[dl] { w.downloads.progress(row, Double(a ?? "") ?? 0, bytes: value) }
        case Int(BBWEB_FINISHED):
            if let w = window(of: dl), let row = w.rowOf[dl] {
                w.ended(dl)
                w.downloads.finished(row)
            }
        case Int(BBWEB_FAILED):
            if let w = window(of: dl), let row = w.rowOf[dl] {
                w.ended(dl)
                w.downloads.failed(row, a ?? "")
            }
        case Int(BBWEB_BUTTON):
            if let w = windows[win], let row = Int(a ?? "") { w.downloads.press(row, b ?? "") }
        case Int(BBWEB_ADDRESS):
            if let text = a, !text.isEmpty { windows[win]?.load(text) }
        case Int(BBWEB_CLOSED):
            if let w = windows.removeValue(forKey: win) {
                for dl in w.rowOf.keys { bbweb_download_cancel(dl) }
            }
        case Int(BBWEB_TIMER): WebLoop.shared.take(value)?()
        default: break
        }
        return true
    }
}

private func webEvent(_ event: Int32, _ win: Int32, _ dl: Int32, _ a: UnsafePointer<CChar>?, _ b: UnsafePointer<CChar>?,
                      _ c: UnsafePointer<CChar>?, _ value: Int64) -> Bool {
    let a = a.map { String(cString: $0) }, b = b.map { String(cString: $0) }, c = c.map { String(cString: $0) }
    return MainActor.assumeIsolated {
        GTKWeb.shared?.handle(event, win: win, dl: dl, a: a, b: b, c: c, value: value) ?? false
    }
}

/// `bluebox web [address]` on Linux: its windows until the last is closed.
func webCommand(_ address: String) -> Never {
    let status = MainActor.assumeIsolated { () -> Int32 in
        guard GTKWeb.start(), let web = GTKWeb.shared else {
            fail("Get Software needs a display (DISPLAY or WAYLAND_DISPLAY) that GTK can open")
        }
        guard web.open(address.isEmpty ? nil : address) != nil else { fail("could not open a window") }
        bbweb_run()
        return GTKWeb.status
    }
    exit(status)
}
#endif
