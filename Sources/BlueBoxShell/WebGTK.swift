// Get Software on Linux (WebGet.swift says what it is): WebKitGTK 6.0's
// windows, by Sources/HostGTK/gtkweb.c, with the same rules and rows as
// macOS's (WebDownloads).  Cookies and site data are WebKit's own, in a
// network session whose data is Blue Box's data folder's Web folder
// (~/.local/share/bluebox/Web, the cookies in cookies.sqlite there) and
// whose cache is ~/.cache/bluebox/Web.
//
// A server's sign-in is asked about in gtkweb.c's prompt with words from
// here (webAuthText); WebKitGTK remembers a password in the desktop's
// Secret Service (libsecret) when asked to.  A broken download goes on with
// gtkweb.c's own Range request when the server takes ranges (what failure
// reports says so), otherwise it starts again as a new WebKit download.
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
    private var historyObserver: NSObjectProtocol?
    /// Whether the tests drive it: programs and files are named, not opened.
    static let driven = ProcessInfo.processInfo.environment["BLUEBOX_WEB_DRIVE"] != nil

    init(id: Int32) {
        self.id = id
        downloads = WebDownloads(library: defaultLibrary()) { f in WebLoop.shared.after(0, f) }
        downloads.changed = { [weak self] in self?.showRows() }
        downloads.log = { FileHandle.standardError.write(Data("web: \($0)\n".utf8)) }
        downloads.say = { bbweb_status(id, $0) }
        downloads.openProgram = { path in
            if Self.driven { return FileHandle.standardError.write(Data("web: open \(path)\n".utf8)) }
            if let shell = GTKShell.shared { shell.openProgram(path: path) } else { GTKWeb.run(path) }
        }
        downloads.reveal = { entry in
            if Self.driven { return FileHandle.standardError.write(Data("web: reveal \(entry)\n".utf8)) }
            if GTKBrowser.start(), let browser = GTKBrowser.shared { browser.reveal(entry) }
        }
        downloads.openFile = { path in
            if Self.driven { return FileHandle.standardError.write(Data("web: open \(path)\n".utf8)) }
            bbweb_open_file(id, path, false)
        }
        downloads.showFile = { path in
            if Self.driven { return FileHandle.standardError.write(Data("web: show \(path)\n".utf8)) }
            bbweb_open_file(id, path, true)
        }
        downloads.imported = { _ in GTKShell.shared?.refreshInBackground() }
        downloads.cancel = { [weak self] row in if let dl = self?.downloadOf[row] { bbweb_download_cancel(dl) } }
        downloads.resumer = { [weak self] row, url, path, resume in self?.goOn(row, url: url, path: path, resume: resume) }
        historyObserver = NotificationCenter.default.addObserver(forName: .webHistoryChanged, object: nil, queue: nil) {
            [weak self] _ in MainActor.assumeIsolated { self?.showHistoryRows() }
        }
    }

    func close() {
        if let historyObserver { NotificationCenter.default.removeObserver(historyObserver) }
        historyObserver = nil
    }

    /// Resume or Try Again: the rest by gtkweb.c's own Range request, when
    /// the server takes ranges and the bytes so far are there; else WebKit
    /// downloads it all again (its destination then this row's file).
    private func goOn(_ row: Int, url: String, path: String, resume: WebResume?) {
        var dl: Int32 = 0
        if let r = resume, r.canResume, let partial = r.partial {
            dl = bbweb_download_resume(id, url, path, partial, r.validator)
        }
        if dl == 0 {
            if let partial = resume?.partial { try? FileManager.default.removeItem(atPath: partial) }
            dl = bbweb_download_start(id, url)
        }
        guard dl != 0 else { return downloads.failed(row, "Could not start it again") }
        rowOf[dl] = row
        downloadOf[row] = dl
    }

    /// The history's list, made again (while it is shown).
    func showHistoryRows() {
        guard bbweb_history_shown(id) else { return }
        downloads.history.reload()
        bbweb_history_begin(id)
        for row in downloads.history.rows(showLabel: "Show in Folder") {
            let buttons = row.buttons.map { "\($0.id)\t\($0.label)\t\($0.isDefault ? 1 : 0)" }.joined(separator: "\n")
            bbweb_history_row(id, Int32(row.id), row.text, row.detail, buttons)
        }
        bbweb_history_end(id)
    }

    /// A server asks for a user name and password: the prompt, with words from here.
    func askSignIn(host: String, realm: String, user: String?, flags: Int64) {
        let f = Int32(flags)
        let space = WebProtectionSpace(host: host, port: 0, secure: f & Int32(BBWEB_AUTH_SECURE) != 0, realm: realm,
                                       digest: f & Int32(BBWEB_AUTH_DIGEST) != 0)
        let request = WebAuthRequest(space: space, user: user ?? "", retry: f & Int32(BBWEB_AUTH_RETRY) != 0,
                                     canRemember: f & Int32(BBWEB_AUTH_CAN_SAVE) != 0,
                                     remembered: f & Int32(BBWEB_AUTH_SAVED) != 0)
        let text = webAuthText(request)
        bbweb_auth_prompt(id, text.title, text.message, request.user, request.canRemember, request.remembered)
    }

    /// The rows: changed in place when only their words and progress
    /// changed (a progress report at every few kilobytes made them all again,
    /// and a click whose press and release fell on two different Cancel
    /// buttons was lost: Cancel did nothing), else made again.
    private var shownRows: [(id: Int, buttons: [WebButton])] = []

    private func showRows() {
        let layout = downloads.rows.map { (id: $0.id, buttons: $0.buttons) }
        if layout.map(\.id) == shownRows.map(\.id), layout.map(\.buttons) == shownRows.map(\.buttons),
           downloads.rows.allSatisfy({ bbweb_row_update(id, Int32($0.id), $0.text, $0.detail, $0.progress ?? .nan) }) {
            return
        }
        shownRows = layout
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
        // One started again: its row's file.
        if let row = rowOf[dl] {
            guard let path = downloads.path(row) else { return bbweb_download_cancel(dl) }
            return bbweb_download_destination(dl, path)
        }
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
    var pageTitle: String {
        guard let p = bbweb_title(id) else { return "" }
        defer { free(p) }
        return String(cString: p)
    }
    var authPrompt: String? {
        guard let p = bbweb_auth_text(id) else { return nil }
        defer { free(p) }
        return String(cString: p)
    }
    func answerAuth(_ answer: WebAuthAnswer?) {
        bbweb_auth_answer(id, answer?.user ?? "", answer?.password ?? "", answer?.remember ?? false, answer != nil)
    }
    func showHistory(_ shown: Bool) { bbweb_history_show(id, shown) }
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

    func holdPress(row: Int, button: String, ms: Int) {
        if !bbweb_hold_press(id, Int32(row), button, Int32(ms)) {
            FileHandle.standardError.write(Data("web: no such button to press\n".utf8))
        }
    }

    func closeWindow() { bbweb_close(id) }

    /// Keys typed into the X display (xdotool, as the tests' person), to
    /// the window that has the focus; "hold:SECONDS:keys" held that long.
    /// On Wayland, through GNOME Mutter's RemoteDesktop (BLUEBOX_KEYINJECT,
    /// scripts/linux/keyinject.c, which xrun.sh builds for mutter).
    func key(_ keys: String) {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/bin/sh")
        let env = ProcessInfo.processInfo.environment
        if env["WAYLAND_DISPLAY"] != nil, let inject = env["BLUEBOX_KEYINJECT"] {
            guard let steps = webKeyinjectSteps(keys) else {
                return FileHandle.standardError.write(Data("web: no key codes for \(keys)\n".utf8))
            }
            p.executableURL = URL(fileURLWithPath: inject)
            p.arguments = ["--mutter"] + steps
            p.standardOutput = FileHandle.nullDevice
            try? p.run()
            return
        }
        if keys.hasPrefix("hold:") {
            let parts = keys.split(separator: ":", maxSplits: 2).map(String.init)
            let seconds = parts.count == 3 ? parts[1] : "2"
            let combo = parts.last ?? ""
            p.arguments = ["-c", "xdotool keydown \"$1\"; sleep \"$2\"; xdotool keyup \"$1\"", "sh", combo, seconds]
        } else {
            p.arguments = ["-c", "xdotool key \"$1\"", "sh", keys]
        }
        try? p.run()
    }

    var windowCount: Int { GTKWeb.shared?.windows.count ?? 0 }

    func openBrowser() -> Bool {
        guard GTKBrowser.start(), let browser = GTKBrowser.shared else { return false }
        return browser.open(at: NSHomeDirectory()) != nil
    }
}

/// keyinject's steps for keys as xdotool names them ("ctrl+shift+o",
/// "alt+Left"; "hold:SECONDS:keys" held that long): Linux input event
/// codes pressed in order and let go of in reverse.  A Shift tapped first:
/// mutter makes a session's virtual keyboard at its first key and loses it.
func webKeyinjectSteps(_ keys: String) -> [String]? {
    var combo = keys, held = 50
    if keys.hasPrefix("hold:") {
        let parts = keys.split(separator: ":", maxSplits: 2).map(String.init)
        held = Int((Double(parts.count == 3 ? parts[1] : "2") ?? 2) * 1000)
        combo = parts.last ?? ""
    }
    let named: [String: Int] = ["ctrl": 29, "control": 29, "shift": 42, "alt": 56, "super": 125, "left": 105,
                                "right": 106, "up": 103, "down": 108, "bracketleft": 26, "bracketright": 27,
                                "return": 28, "escape": 1, "tab": 15, "space": 57]
    let letters = Array("qwertyuiop"), row2 = Array("asdfghjkl"), row3 = Array("zxcvbnm")
    var codes: [Int] = []
    for part in combo.lowercased().split(separator: "+").map(String.init) {
        if let c = named[part] {
            codes.append(c)
        } else if part.count == 1, let ch = part.first {
            if let i = letters.firstIndex(of: ch) { codes.append(16 + i) }
            else if let i = row2.firstIndex(of: ch) { codes.append(30 + i) }
            else if let i = row3.firstIndex(of: ch) { codes.append(44 + i) }
            else { return nil }
        } else {
            return nil
        }
    }
    guard !codes.isEmpty else { return nil }
    return ["tap:42:30", "sleep:500"] + codes.map { "down:\($0)" } + ["sleep:\(held)"] + codes.reversed().map { "up:\($0)" }
}

/// Every window, and what gtkweb.c hears.
@MainActor final class GTKWeb {
    static var shared: GTKWeb?
    static var status: Int32 = 0
    var windows: [Int32: GTKWebWindow] = [:]
    /// Windows closed while their downloads stop: kept until each is in the history.
    var closing: [Int32: GTKWebWindow] = [:]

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

    private func window(of dl: Int32) -> GTKWebWindow? {
        windows.values.first { $0.rowOf[dl] != nil } ?? closing.values.first { $0.rowOf[dl] != nil }
    }

    /// A closed window's download has said how it stopped: the window goes once none is left.
    private func settle(_ w: GTKWebWindow) {
        if w.downloads.closing && w.rowOf.isEmpty { closing[w.id] = nil }
    }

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
                settle(w)
            }
        case Int(BBWEB_FAILED):
            if let w = window(of: dl), let row = w.rowOf[dl] {
                w.ended(dl)
                // The bytes so far, kept by gtkweb.c, and the server's validator if it takes ranges.
                let resume = b.map { WebResume(path: w.downloads.path(row) ?? "", partial: $0, validator: c, bytes: value) }
                w.downloads.failed(row, a ?? "", resume: resume)
                settle(w)
            }
        case Int(BBWEB_AUTH):
            guard let w = windows[win] else { return false }
            w.askSignIn(host: a ?? "", realm: b ?? "", user: c, flags: value)
        case Int(BBWEB_HISTORY): windows[win]?.showHistoryRows()
        case Int(BBWEB_HISTORY_BUTTON):
            guard let w = windows[win] else { break }
            if b == "clear" { w.downloads.clearHistory() } else if let n = Int(a ?? "") { w.downloads.pressHistory(n, b ?? "") }
        case Int(BBWEB_BUTTON):
            if let w = windows[win], let row = Int(a ?? "") { w.downloads.press(row, b ?? "") }
        case Int(BBWEB_ADDRESS):
            if let text = a, !text.isEmpty { windows[win]?.load(text) }
        case Int(BBWEB_CLOSED):
            // Downloads under way stop, each kept in the history as
            // interrupted with its bytes so far, for Resume later.
            if let w = windows.removeValue(forKey: win) {
                w.downloads.closing = true
                if !w.rowOf.isEmpty {
                    closing[win] = w
                    for dl in w.rowOf.keys { bbweb_download_cancel(dl) }
                }
                w.close()
            }
        case Int(BBWEB_NEW_WINDOW): open(nil)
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
