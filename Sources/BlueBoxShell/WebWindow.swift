// Get Software on macOS (WebGet.swift says what it is): a WKWebView window
// in Blue Box.app's shell, with back, forward, reload, the page's host (the
// whole address on hover; Command-L asks for another) and the start page's
// sites in a menu, and the downloads' rows under the page.
//
// Cookies: the windows share one data store of Blue Box's own, kept in
// memory by WebKit and in Blue Box's data folder by us (WebCookieJar:
// Web/Cookies.json, readable by the person alone), read back before the
// first page loads.  So signing in to a site lasts from run to run, Safari's
// cookies are never seen, and everything stays in Blue Box's folder (moved
// with it, a scratch HOME's in the tests) rather than in ~/Library/WebKit,
// which a data store of WebKit's own (macOS 14's forIdentifier) would use.
//
// Downloads: a response that is a download (webShouldDownload) becomes a
// WKDownload; its bytes go to a staging folder and WebDownloads does the
// rest.  One that follows no click of the person's in the window (an NSEvent
// monitor sees the clicks and keys) is asked about first.  HTTPS errors are
// WebKit's: the load fails and the window says why; nothing bypasses them.
// A download that breaks keeps WKDownload's resume data (Web/Resume), and
// Resume asks for the rest; without any (a server that doesn't take
// ranges) it starts again.  The Downloads button shows the history's list
// beside the page.
//
// Signing in: a server's Basic or Digest sign-in is asked about in a sheet
// (the host, the realm, the user name and password, and whether to
// remember it); a remembered password is an internet password in the
// person's Keychain (WebKeychain) and is used by itself the next time.  The
// tests' runs keep theirs in memory alone.

#if canImport(AppKit) && canImport(WebKit)
import AppKit
import Security
import WebKit

/// Remembered passwords in the person's Keychain: an internet password for
/// the host, with its port, protocol, realm and kind of sign-in.
struct WebKeychain: WebPasswordStore {
    static func query(_ s: WebProtectionSpace) -> [String: Any] {
        var q: [String: Any] = [
            kSecClass as String: kSecClassInternetPassword,
            kSecAttrServer as String: s.host,
            kSecAttrProtocol as String: s.secure ? kSecAttrProtocolHTTPS : kSecAttrProtocolHTTP,
            kSecAttrAuthenticationType as String: s.digest ? kSecAttrAuthenticationTypeHTTPDigest
                : kSecAttrAuthenticationTypeHTTPBasic,
        ]
        if s.port > 0 { q[kSecAttrPort as String] = s.port }
        if !s.realm.isEmpty { q[kSecAttrSecurityDomain as String] = s.realm }
        return q
    }

    func find(_ space: WebProtectionSpace) -> (user: String, password: String)? {
        var q = Self.query(space)
        q[kSecReturnAttributes as String] = true
        q[kSecReturnData as String] = true
        q[kSecMatchLimit as String] = kSecMatchLimitOne
        var out: CFTypeRef?
        guard SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess, let item = out as? [String: Any],
              let user = item[kSecAttrAccount as String] as? String, let data = item[kSecValueData as String] as? Data,
              let password = String(data: data, encoding: .utf8) else { return nil }
        return (user, password)
    }

    func save(_ space: WebProtectionSpace, user: String, password: String) -> Bool {
        let q = Self.query(space)
        let values: [String: Any] = [kSecAttrAccount as String: user, kSecValueData as String: Data(password.utf8)]
        var status = SecItemUpdate(q as CFDictionary, values as CFDictionary)
        if status == errSecItemNotFound {
            var add = q.merging(values) { $1 }
            add[kSecAttrLabel as String] = space.host
            add[kSecAttrComment as String] = "Blue Box Get Software"
            status = SecItemAdd(add as CFDictionary, nil)
        }
        return status == errSecSuccess
    }

    func remove(_ space: WebProtectionSpace) { SecItemDelete(Self.query(space) as CFDictionary) }
}

/// The data store every Get Software window shares, and its cookie jar.
@MainActor final class WebSession: NSObject, WKHTTPCookieStoreObserver {
    static let shared = WebSession()
    let store = WKWebsiteDataStore.nonPersistent()
    /// Sign-ins: remembered in the Keychain, or in memory for the tests'
    /// runs (BLUEBOX_WEB_DRIVE without BLUEBOX_WEB_KEYCHAIN).
    let signIn = WebSignIn(store: WebWindowController.driven
                           && ProcessInfo.processInfo.environment["BLUEBOX_WEB_KEYCHAIN"] == nil
                           ? WebMemoryPasswords() : WebKeychain())
    private var loaded = false
    private var waiting: [() -> Void] = []
    private var saveScheduled = false

    /// The jar's cookies put in the store (once), then `done`.
    func ready(_ done: @escaping () -> Void) {
        if loaded { return done() }
        waiting.append(done)
        guard waiting.count == 1 else { return }
        let cookies = WebCookieJar.read().compactMap(Self.cookie)
        let group = DispatchGroup()
        for c in cookies {
            group.enter()
            store.httpCookieStore.setCookie(c) { group.leave() }
        }
        group.notify(queue: .main) {
            MainActor.assumeIsolated {
                self.loaded = true
                self.store.httpCookieStore.add(self)
                let all = self.waiting
                self.waiting = []
                all.forEach { $0() }
            }
        }
    }

    nonisolated func cookiesDidChange(in cookieStore: WKHTTPCookieStore) {
        DispatchQueue.main.async { MainActor.assumeIsolated { self.scheduleSave() } }
    }

    private func scheduleSave() {
        guard !saveScheduled else { return }
        saveScheduled = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
            MainActor.assumeIsolated {
                self.saveScheduled = false
                self.save()
            }
        }
    }

    /// The store's lasting cookies written to the jar; then `done`.
    func save(_ done: (() -> Void)? = nil) {
        guard loaded else {
            done?()
            return
        }
        store.httpCookieStore.getAllCookies { cookies in
            WebCookieJar.write(cookies.map(Self.webCookie))
            done?()
        }
    }

    static func webCookie(_ c: HTTPCookie) -> WebCookie {
        WebCookie(name: c.name, value: c.value, domain: c.domain, path: c.path,
                  expires: c.expiresDate?.timeIntervalSince1970, secure: c.isSecure, httpOnly: c.isHTTPOnly,
                  sameSite: c.sameSitePolicy?.rawValue)
    }

    static func cookie(_ w: WebCookie) -> HTTPCookie? {
        var p: [HTTPCookiePropertyKey: Any] = [.name: w.name, .value: w.value, .domain: w.domain, .path: w.path]
        if let e = w.expires { p[.expires] = Date(timeIntervalSince1970: e) }
        if w.secure { p[.secure] = "TRUE" }
        if w.httpOnly { p[HTTPCookiePropertyKey("HttpOnly")] = "TRUE" }
        if let s = w.sameSite { p[.sameSitePolicy] = s }
        return HTTPCookie(properties: p)
    }
}

/// A clip view whose document starts at its top (the history's list).
private final class WebFlippedClip: NSClipView {
    override var isFlipped: Bool { true }
}

@MainActor final class WebWindowController: NSWindowController, NSWindowDelegate, WKNavigationDelegate, WKUIDelegate,
    WKDownloadDelegate, WebDriving {
    static var windows: [WebWindowController] = []
    /// Windows closed with downloads still stopping: kept until each is in the history.
    static var closing: [WebWindowController] = []
    /// The tests' steps run, the window never shown (BLUEBOX_WEB_DRIVE).
    static var driven: Bool { ProcessInfo.processInfo.environment["BLUEBOX_WEB_DRIVE"] != nil }

    let webView: WKWebView
    let downloads: WebDownloads
    /// Where the page is: its host and a lock, not a field to type in.
    private let addressLabel = NSTextField(labelWithString: "")
    private let lockImage = NSImageView()
    private let addressBox = NSStackView()
    private let backButton = NSButton(), forwardButton = NSButton(), reloadButton = NSButton()
    private let downloadsButton = NSButton()
    private let rowsStack = NSStackView()
    /// The downloads' history, beside the page while it is shown.
    private let historyPanel = NSStackView()
    private let historyList = NSStackView()
    private var historyObserver: NSObjectProtocol?
    /// The rows as shown (each one's id and buttons), and their changing parts,
    /// so a progress report changes them in place: rows made again at every
    /// report lost a click whose press and release fell on different buttons.
    private var shownRows: [(id: Int, buttons: [WebButton])] = []
    private var rowParts: [Int: (text: NSTextField, detail: NSTextField, bar: NSProgressIndicator)] = [:]
    private let statusLine = NSTextField(labelWithString: "")
    private var observations: [NSKeyValueObservation] = []
    private var monitor: Any?
    private var wkDownloads: [Int: WKDownload] = [:]
    private var ids: [ObjectIdentifier: Int] = [:]
    private var progressObservations: [Int: NSKeyValueObservation] = [:]
    /// Downloads resumed or started again: the file each is written to.
    private var destinations: [ObjectIdentifier: String] = [:]
    /// Downloads being cancelled: the cancel's resume data decides.
    private var cancelling: Set<Int> = []
    /// Sign-in prompts waiting, and the one shown.
    private var authQueue: [(request: WebAuthRequest, reply: (WebAuthAnswer?) -> Void)] = []
    private var authShown: (request: WebAuthRequest, reply: (WebAuthAnswer?) -> Void, alert: NSAlert?)?

    /// A new window on the address (the start page for nil).
    @discardableResult
    static func open(_ address: String? = nil) -> WebWindowController {
        webCleanStaging()
        let c = WebWindowController()
        windows.append(c)
        if !driven {
            c.showWindow(nil)
            NSApp.activate(ignoringOtherApps: true)
        }
        WebSession.shared.ready {
            if let address { c.load(address) } else { c.webView.loadHTMLString(webStartPage(), baseURL: nil) }
        }
        return c
    }

    init() {
        let config = WKWebViewConfiguration()
        config.websiteDataStore = WebSession.shared.store
        webView = WKWebView(frame: NSRect(x: 0, y: 0, width: 1024, height: 700), configuration: config)
        downloads = WebDownloads(library: defaultLibrary()) { f in DispatchQueue.main.async { MainActor.assumeIsolated(f) } }
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 1060, height: 780),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable], backing: .buffered, defer: true)
        window.title = "Get Software"
        window.setFrameAutosaveName("GetSoftware")
        window.isReleasedWhenClosed = false
        super.init(window: window)
        window.delegate = self
        webView.navigationDelegate = self
        webView.uiDelegate = self
        layOut(window)
        observe()
        downloads.changed = { [weak self] in self?.showRows() }
        downloads.log = { FileHandle.standardError.write(Data("web: \($0)\n".utf8)) }
        downloads.say = { [weak self] in self?.say($0) }
        downloads.openProgram = { path in
            if Self.driven { return FileHandle.standardError.write(Data("web: open \(path)\n".utf8)) }
            if let model = BrowserWindowController.model { model.openProgram(path: path) } else { Self.run(path) }
        }
        downloads.reveal = { entry in
            if Self.driven { return FileHandle.standardError.write(Data("web: reveal \(entry)\n".utf8)) }
            BrowserWindowController.reveal(entry)
        }
        downloads.imported = { _ in BrowserWindowController.model?.refresh() }
        downloads.cancel = { [weak self] id in self?.cancelDownload(id) }
        downloads.resumer = { [weak self] id, url, path, resume in self?.goOn(id, url: url, path: path, resume: resume) }
        downloads.openFile = { path in
            if Self.driven { return FileHandle.standardError.write(Data("web: open \(path)\n".utf8)) }
            NSWorkspace.shared.open(URL(fileURLWithPath: path))
        }
        downloads.showFile = { path in
            if Self.driven { return FileHandle.standardError.write(Data("web: show \(path)\n".utf8)) }
            NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
        }
        historyObserver = NotificationCenter.default.addObserver(forName: .webHistoryChanged, object: nil, queue: .main) {
            [weak self] _ in MainActor.assumeIsolated { self?.showHistoryRows() }
        }
        // The person's own clicks and keys in this window: what lets a
        // download go ahead without asking (WebClickGate).
        monitor = NSEvent.addLocalMonitorForEvents(matching: [.leftMouseDown, .keyDown]) { [weak self] event in
            guard let self, event.window === self.window else { return event }
            // Command-L: an address to go to, as in a browser.
            if event.type == .keyDown,
               event.modifierFlags.intersection(.deviceIndependentFlagsMask) == .command,
               event.charactersIgnoringModifiers?.lowercased() == "l" {
                self.goToAddress(nil)
                return nil
            }
            self.downloads.gate.noteUserInput()
            return event
        }
        if let script = ProcessInfo.processInfo.environment["BLUEBOX_WEB_DRIVE"], Self.windows.isEmpty {
            WebDriver.start(script, host: self)
        }
    }

    required init?(coder: NSCoder) { fatalError("not from a nib") }

    /// A program opened outside the shell: a run of its own.
    private static func run(_ path: String) {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = ["run", path]
        try? p.run()
    }

    // MARK: Layout

    private func button(_ b: NSButton, _ symbol: String, _ tip: String, _ action: Selector) {
        b.image = NSImage(systemSymbolName: symbol, accessibilityDescription: tip)
        b.bezelStyle = .texturedRounded
        b.toolTip = tip
        b.target = self
        b.action = action
    }

    private func layOut(_ window: NSWindow) {
        button(backButton, "chevron.left", "Back", #selector(goBack(_:)))
        button(forwardButton, "chevron.right", "Forward", #selector(goForward(_:)))
        button(reloadButton, "arrow.clockwise", "Reload", #selector(reloadOrStop(_:)))
        addressLabel.lineBreakMode = .byTruncatingMiddle
        addressLabel.alignment = .center
        addressLabel.font = .systemFont(ofSize: NSFont.systemFontSize, weight: .medium)
        addressLabel.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        lockImage.contentTintColor = .secondaryLabelColor
        lockImage.isHidden = true
        addressBox.setViews([lockImage, addressLabel], in: .center)
        addressBox.orientation = .horizontal
        addressBox.spacing = 4
        // Centred between the buttons, as Safari's.
        let left = NSView(), right = NSView()
        for v in [left, right] { v.setContentHuggingPriority(.init(1), for: .horizontal) }
        let sites = NSPopUpButton(frame: .zero, pullsDown: true)
        sites.bezelStyle = .texturedRounded
        sites.addItem(withTitle: "Sites")
        for b in webBookmarks {
            let item = NSMenuItem(title: b.name, action: #selector(openBookmark(_:)), keyEquivalent: "")
            item.representedObject = b.url
            item.target = self
            sites.menu?.addItem(item)
        }
        sites.menu?.addItem(.separator())
        let start = NSMenuItem(title: "Start Page", action: #selector(goStart(_:)), keyEquivalent: "")
        start.target = self
        sites.menu?.addItem(start)
        sites.toolTip = "Classic software sites"
        button(downloadsButton, "arrow.down.circle", "Downloads", #selector(toggleHistory(_:)))
        let bar = NSStackView(views: [backButton, forwardButton, reloadButton, left, addressBox, right, downloadsButton,
                                      sites])
        bar.orientation = .horizontal
        bar.spacing = 6
        bar.edgeInsets = NSEdgeInsets(top: 6, left: 8, bottom: 6, right: 8)
        left.widthAnchor.constraint(equalTo: right.widthAnchor).isActive = true
        rowsStack.orientation = .vertical
        rowsStack.alignment = .leading
        rowsStack.spacing = 4
        rowsStack.edgeInsets = NSEdgeInsets(top: 0, left: 10, bottom: 0, right: 10)
        statusLine.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
        statusLine.textColor = .secondaryLabelColor
        statusLine.lineBreakMode = .byTruncatingMiddle
        let foot = NSStackView(views: [statusLine])
        foot.edgeInsets = NSEdgeInsets(top: 2, left: 10, bottom: 4, right: 10)
        layOutHistory()
        let middle = NSStackView(views: [webView, historyPanel])
        middle.orientation = .horizontal
        middle.spacing = 0
        middle.alignment = .top
        for v in [webView, historyPanel] { v.heightAnchor.constraint(equalTo: middle.heightAnchor).isActive = true }
        webView.setContentHuggingPriority(.init(1), for: .horizontal)
        let all = NSStackView(views: [bar, middle, rowsStack, foot])
        all.orientation = .vertical
        all.spacing = 0
        all.alignment = .leading
        for v in [bar, middle, rowsStack, foot] { v.widthAnchor.constraint(equalTo: all.widthAnchor).isActive = true }
        middle.setContentHuggingPriority(.init(1), for: .vertical)
        middle.setContentCompressionResistancePriority(.init(1), for: .vertical)
        webView.setContentHuggingPriority(.init(1), for: .vertical)
        webView.setContentCompressionResistancePriority(.init(1), for: .vertical)
        window.contentView = all
        updateButtons()
    }

    private func observe() {
        func on<V>(_ path: KeyPath<WKWebView, V>, _ f: @escaping @MainActor (WebWindowController) -> Void) {
            observations.append(webView.observe(path, options: []) { [weak self] _, _ in
                DispatchQueue.main.async { MainActor.assumeIsolated { if let self { f(self) } } }
            })
        }
        on(\.url) { $0.showAddress() }
        on(\.title) { c in c.window?.title = (c.webView.title?.isEmpty ?? true) ? "Get Software" : c.webView.title! }
        on(\.canGoBack) { $0.updateButtons() }
        on(\.canGoForward) { $0.updateButtons() }
        on(\.isLoading) { $0.updateButtons() }
    }

    /// The page's host alone, a lock for https, the whole address on hover.
    private func showAddress() {
        let shown = webShownAddress(webView.url?.absoluteString)
        addressLabel.stringValue = shown.text
        switch shown.security {
        case .secure: lockImage.image = NSImage(systemSymbolName: "lock.fill", accessibilityDescription: "Secure")
        case .notSecure:
            lockImage.image = NSImage(systemSymbolName: "lock.open", accessibilityDescription: "Not secure")
        case .none: lockImage.image = nil
        }
        lockImage.isHidden = shown.security == .none
        let tip = shown.full.isEmpty ? nil : (shown.security == .notSecure ? "Not secure: " : "") + shown.full
        addressBox.toolTip = tip
        addressLabel.toolTip = tip
        lockImage.toolTip = tip
    }

    private func updateButtons() {
        backButton.isEnabled = webView.canGoBack
        forwardButton.isEnabled = webView.canGoForward
        let loading = webView.isLoading
        reloadButton.image = NSImage(systemSymbolName: loading ? "xmark" : "arrow.clockwise",
                                     accessibilityDescription: loading ? "Stop" : "Reload")
        reloadButton.toolTip = loading ? "Stop" : "Reload"
    }

    /// The downloads' rows: changed in place when only their words and
    /// progress changed, else made again.
    private func showRows() {
        let layout = downloads.rows.map { (id: $0.id, buttons: $0.buttons) }
        if layout.map(\.id) == shownRows.map(\.id), layout.map(\.buttons) == shownRows.map(\.buttons) {
            for row in downloads.rows {
                guard let parts = rowParts[row.id] else { continue }
                parts.text.stringValue = row.text
                parts.detail.stringValue = row.detail ?? ""
                parts.detail.isHidden = row.detail == nil
                Self.setProgress(parts.bar, row.progress)
            }
            return
        }
        shownRows = layout
        rowParts = [:]
        for v in rowsStack.arrangedSubviews { v.removeFromSuperview() }
        for row in downloads.rows {
            let line = rowView(row, action: #selector(rowButton(_:)))
            rowsStack.addArrangedSubview(line)
            line.widthAnchor.constraint(equalTo: rowsStack.widthAnchor, constant: -20).isActive = true
        }
    }

    private static func setProgress(_ bar: NSProgressIndicator, _ p: Double?) {
        bar.isHidden = p == nil
        guard let p else { return bar.stopAnimation(nil) }
        if p < 0 {
            bar.isIndeterminate = true
            bar.startAnimation(nil)
        } else {
            bar.stopAnimation(nil)
            bar.isIndeterminate = false
            bar.doubleValue = p * 100
        }
    }

    /// A row: its words, its progress, its buttons (each identified as
    /// "row\tbutton" for `action`).
    private func rowView(_ row: WebRow, action: Selector, compact: Bool = false) -> NSView {
        let text = NSTextField(labelWithString: row.text)
        text.font = .systemFont(ofSize: NSFont.systemFontSize, weight: .medium)
        text.lineBreakMode = .byTruncatingMiddle
        var lines: [NSView] = [text]
        if let detail = row.detail ?? (compact ? nil : "") {
            let d = NSTextField(labelWithString: detail)
            d.isHidden = row.detail == nil
            d.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
            d.textColor = .secondaryLabelColor
            d.lineBreakMode = .byTruncatingTail
            d.toolTip = detail
            if compact {
                d.lineBreakMode = .byWordWrapping
                d.maximumNumberOfLines = 3
                d.preferredMaxLayoutWidth = 300
            }
            lines.append(d)
        }
        let words = NSStackView(views: lines)
        words.orientation = .vertical
        words.alignment = .leading
        words.spacing = 1
        words.setContentHuggingPriority(.init(1), for: .horizontal)
        words.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        // A spring between the words and the buttons, which keeps them at the right.
        let spring = NSView()
        spring.setContentHuggingPriority(.init(1), for: .horizontal)
        var parts: [NSView] = [words, spring]
        if !compact {
            let bar = NSProgressIndicator()
            bar.style = .bar
            Self.setProgress(bar, row.progress)
            bar.widthAnchor.constraint(equalToConstant: 160).isActive = true
            bar.setContentHuggingPriority(.defaultHigh, for: .horizontal)
            parts.append(bar)
            if let d = lines.last as? NSTextField, lines.count == 2 { rowParts[row.id] = (text, d, bar) }
        }
        for b in row.buttons {
            let button = NSButton(title: b.label, target: self, action: action)
            button.identifier = NSUserInterfaceItemIdentifier("\(row.id)\t\(b.id)")
            if b.isDefault { button.bezelColor = .controlAccentColor }
            if b.isClose {
                // An × at the row's end.
                button.title = ""
                button.image = NSImage(systemSymbolName: "xmark", accessibilityDescription: b.label)
                button.isBordered = false
                button.toolTip = b.label
            }
            button.controlSize = .small
            button.setContentHuggingPriority(.defaultHigh, for: .horizontal)
            parts.append(button)
        }
        if compact {
            // The history's list: the buttons under the words.
            let buttons = NSStackView(views: Array(parts.dropFirst(2)))
            buttons.orientation = .horizontal
            buttons.spacing = 6
            let entry = NSStackView(views: [words, buttons])
            entry.orientation = .vertical
            entry.alignment = .leading
            entry.spacing = 4
            entry.edgeInsets = NSEdgeInsets(top: 8, left: 0, bottom: 8, right: 0)
            return entry
        }
        let line = NSStackView(views: parts)
        line.orientation = .horizontal
        line.spacing = 8
        line.edgeInsets = NSEdgeInsets(top: 6, left: 0, bottom: 6, right: 0)
        return line
    }

    @objc private func rowButton(_ sender: NSButton) {
        let parts = (sender.identifier?.rawValue ?? "").split(separator: "\t", maxSplits: 1).map(String.init)
        guard parts.count == 2, let id = Int(parts[0]) else { return }
        downloads.press(id, parts[1])
    }

    // MARK: The downloads' history

    private func layOutHistory() {
        let title = NSTextField(labelWithString: "Downloads")
        title.font = .systemFont(ofSize: NSFont.systemFontSize, weight: .semibold)
        let spring = NSView()
        spring.setContentHuggingPriority(.init(1), for: .horizontal)
        let clear = NSButton(title: "Clear", target: self, action: #selector(clearHistory(_:)))
        clear.controlSize = .small
        clear.toolTip = "Remove every download from the list"
        let head = NSStackView(views: [title, spring, clear])
        head.orientation = .horizontal
        head.edgeInsets = NSEdgeInsets(top: 8, left: 12, bottom: 4, right: 12)
        historyList.orientation = .vertical
        historyList.alignment = .leading
        historyList.spacing = 0
        historyList.edgeInsets = NSEdgeInsets(top: 0, left: 12, bottom: 8, right: 12)
        historyList.translatesAutoresizingMaskIntoConstraints = false
        let scroll = NSScrollView()
        scroll.contentView = WebFlippedClip()
        scroll.hasVerticalScroller = true
        scroll.drawsBackground = false
        scroll.documentView = historyList
        historyList.widthAnchor.constraint(equalTo: scroll.contentView.widthAnchor).isActive = true
        historyList.topAnchor.constraint(equalTo: scroll.contentView.topAnchor).isActive = true
        historyPanel.setViews([head, scroll], in: .top)
        historyPanel.orientation = .vertical
        historyPanel.alignment = .leading
        historyPanel.spacing = 0
        for v in [head, scroll] { v.widthAnchor.constraint(equalTo: historyPanel.widthAnchor).isActive = true }
        scroll.setContentHuggingPriority(.init(1), for: .vertical)
        historyPanel.widthAnchor.constraint(equalToConstant: 340).isActive = true
        historyPanel.wantsLayer = true
        historyPanel.layer?.borderWidth = 0.5
        historyPanel.layer?.borderColor = NSColor.separatorColor.cgColor
        historyPanel.isHidden = true
    }

    /// The history's entries, made again (while the list is shown).
    private func showHistoryRows() {
        guard !historyPanel.isHidden else { return }
        for v in historyList.arrangedSubviews { v.removeFromSuperview() }
        downloads.history.reload()
        let rows = downloads.history.rows(showLabel: "Show in Finder")
        if rows.isEmpty {
            let none = NSTextField(labelWithString: "Nothing downloaded yet.")
            none.textColor = .secondaryLabelColor
            historyList.addArrangedSubview(none)
        }
        for (i, row) in rows.enumerated() {
            if i > 0 {
                let line = NSBox()
                line.boxType = .separator
                historyList.addArrangedSubview(line)
                line.widthAnchor.constraint(equalTo: historyList.widthAnchor, constant: -24).isActive = true
            }
            let v = rowView(row, action: #selector(historyButton(_:)), compact: true)
            historyList.addArrangedSubview(v)
            v.widthAnchor.constraint(equalTo: historyList.widthAnchor, constant: -24).isActive = true
        }
    }

    @objc func toggleHistory(_ sender: Any?) { showHistory(historyPanel.isHidden) }

    func showHistory(_ shown: Bool) {
        historyPanel.isHidden = !shown
        downloadsButton.state = shown ? .on : .off
        showHistoryRows()
    }

    @objc private func clearHistory(_ sender: Any?) { downloads.clearHistory() }

    @objc private func historyButton(_ sender: NSButton) {
        let parts = (sender.identifier?.rawValue ?? "").split(separator: "\t", maxSplits: 1).map(String.init)
        guard parts.count == 2, let n = Int(parts[0]) else { return }
        downloads.pressHistory(n, parts[1])
    }

    // MARK: Signing in

    func webView(_ webView: WKWebView, didReceive challenge: URLAuthenticationChallenge,
                 completionHandler: @escaping @MainActor (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
        signIn(challenge, completionHandler)
    }

    func download(_ download: WKDownload, didReceive challenge: URLAuthenticationChallenge,
                  completionHandler: @escaping @MainActor (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
        signIn(challenge, completionHandler)
    }

    /// A server's Basic or Digest sign-in: the remembered password, or the
    /// person asked.  Anything else (a server's certificate, a client
    /// certificate) is WebKit's own handling, as it was.
    private func signIn(_ challenge: URLAuthenticationChallenge,
                        _ done: @escaping @MainActor (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
        let s = challenge.protectionSpace
        let method = s.authenticationMethod
        guard method == NSURLAuthenticationMethodHTTPBasic || method == NSURLAuthenticationMethodHTTPDigest,
              !s.isProxy() else { return done(.performDefaultHandling, nil) }
        let space = WebProtectionSpace(host: s.host, port: s.port, secure: s.protocol?.lowercased() == "https",
                                       realm: s.realm ?? "", digest: method == NSURLAuthenticationMethodHTTPDigest)
        WebSession.shared.signIn.challenge(space, failures: challenge.previousFailureCount,
                                           proposedUser: challenge.proposedCredential?.user,
                                           ask: { [weak self] request, reply in
                                               guard let self else { return reply(nil) }
                                               self.authQueue.append((request, reply))
                                               self.showNextSignIn()
                                           }) { answer in
            guard let answer else { return done(.rejectProtectionSpace, nil) } // the server's refusal page
            done(.useCredential, URLCredential(user: answer.user, password: answer.password, persistence: .forSession))
        }
    }

    /// The next sign-in asked about in a sheet (by the tests' steps, never shown, when driven).
    private func showNextSignIn() {
        guard authShown == nil, !authQueue.isEmpty else { return }
        let (request, reply) = authQueue.removeFirst()
        guard let window else { return reply(nil) }
        let text = webAuthText(request)
        let alert = NSAlert()
        alert.messageText = text.title
        alert.informativeText = text.message
        alert.addButton(withTitle: "Sign In")
        alert.addButton(withTitle: "Cancel")
        let user = NSTextField(frame: NSRect(x: 0, y: 60, width: 300, height: 24))
        user.placeholderString = "User name"
        user.stringValue = request.user
        let password = NSSecureTextField(frame: NSRect(x: 0, y: 30, width: 300, height: 24))
        password.placeholderString = "Password"
        let remember = NSButton(checkboxWithTitle: "Remember this password in my keychain", target: nil, action: nil)
        remember.frame = NSRect(x: 0, y: 0, width: 300, height: 22)
        remember.state = request.remembered ? .on : .off
        remember.isHidden = !request.canRemember
        let box = NSView(frame: NSRect(x: 0, y: 0, width: 300, height: 86))
        for v in [user, password, remember] { box.addSubview(v) }
        user.nextKeyView = password
        password.nextKeyView = remember
        alert.accessoryView = box
        alert.window.initialFirstResponder = request.user.isEmpty ? user : password
        authShown = (request, reply, alert)
        // The tests' steps answer it, never shown (snap draws it).
        if Self.driven { return alert.layout() }
        if let sheet = window.attachedSheet { window.endSheet(sheet, returnCode: .cancel) } // Go to Address
        alert.beginSheetModal(for: window) { [weak self] response in
            let answer = response == .alertFirstButtonReturn
                ? WebAuthAnswer(user: user.stringValue, password: password.stringValue, remember: remember.state == .on) : nil
            self?.authShown = nil
            reply(answer)
            self?.showNextSignIn()
        }
    }

    var authPrompt: String? {
        authShown.map { let t = webAuthText($0.request); return t.title + "\n" + t.message }
    }

    func answerAuth(_ answer: WebAuthAnswer?) {
        guard let shown = authShown else { return }
        if let alert = shown.alert, let window {
            // The sheet's own fields, as the person would fill them in.
            let fields = alert.accessoryView?.subviews ?? []
            (fields.first { $0 is NSTextField && !($0 is NSSecureTextField) } as? NSTextField)?.stringValue = answer?.user ?? ""
            (fields.first { $0 is NSSecureTextField } as? NSSecureTextField)?.stringValue = answer?.password ?? ""
            (fields.first { $0 is NSButton } as? NSButton)?.state = answer?.remember == true ? .on : .off
            if !Self.driven {
                return window.endSheet(alert.window, returnCode: answer != nil ? .alertFirstButtonReturn : .alertSecondButtonReturn)
            }
        }
        authShown = nil
        shown.reply(answer)
        showNextSignIn()
    }

    // MARK: Going places

    func load(_ address: String) {
        guard let text = webAddress(address), let url = URL(string: text) else {
            return say("\u{201C}\(address)\u{201D} is not a web address")
        }
        say("")
        if url.isFileURL {
            webView.loadFileURL(url, allowingReadAccessTo: url.deletingLastPathComponent())
        } else {
            webView.load(URLRequest(url: url))
        }
    }

    private func say(_ text: String) { statusLine.stringValue = text }

    /// Command-L: a sheet asking for an address to go to.
    @objc func goToAddress(_ sender: Any?) {
        guard let window, window.attachedSheet == nil else { return }
        let alert = NSAlert()
        alert.messageText = "Go to Address"
        alert.addButton(withTitle: "Go")
        alert.addButton(withTitle: "Cancel")
        let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 360, height: 24))
        field.placeholderString = "macintoshgarden.org"
        let url = webView.url?.absoluteString ?? ""
        field.stringValue = url.hasPrefix("about:") ? "" : url
        alert.accessoryView = field
        alert.window.initialFirstResponder = field
        alert.beginSheetModal(for: window) { [weak self] answer in
            let text = field.stringValue.trimmingCharacters(in: .whitespaces)
            if answer == .alertFirstButtonReturn, !text.isEmpty { self?.load(text) }
        }
    }

    @objc func goBack(_ sender: Any?) { webView.goBack() }
    @objc func goForward(_ sender: Any?) { webView.goForward() }
    @objc func reloadOrStop(_ sender: Any?) { if webView.isLoading { webView.stopLoading() } else { webView.reload() } }
    @objc func openBookmark(_ sender: NSMenuItem) { if let url = sender.representedObject as? String { load(url) } }
    @objc func goStart(_ sender: Any?) { webView.loadHTMLString(webStartPage(), baseURL: nil) }

    // MARK: Navigation

    func webView(_ webView: WKWebView, decidePolicyFor navigationAction: WKNavigationAction,
                 decisionHandler: @escaping @MainActor (WKNavigationActionPolicy) -> Void) {
        let scheme = navigationAction.request.url?.scheme?.lowercased() ?? ""
        // Links to mail and the like are the host's.
        if ["mailto", "tel"].contains(scheme) {
            if let url = navigationAction.request.url, navigationAction.navigationType == .linkActivated {
                NSWorkspace.shared.open(url)
            }
            return decisionHandler(.cancel)
        }
        decisionHandler(navigationAction.shouldPerformDownload ? .download : .allow)
    }

    func webView(_ webView: WKWebView, decidePolicyFor navigationResponse: WKNavigationResponse,
                 decisionHandler: @escaping @MainActor (WKNavigationResponsePolicy) -> Void) {
        let response = navigationResponse.response
        let disposition = (response as? HTTPURLResponse)?.value(forHTTPHeaderField: "Content-Disposition") ?? ""
        let attachment = disposition.lowercased().trimmingCharacters(in: .whitespaces).hasPrefix("attachment")
        let named = disposition.isEmpty ? nil : response.suggestedFilename
        let download = webShouldDownload(mime: response.mimeType, filename: named, url: response.url?.absoluteString ?? "",
                                         canShow: navigationResponse.canShowMIMEType, attachment: attachment)
        decisionHandler(download ? .download : .allow)
    }

    func webView(_ webView: WKWebView, navigationAction: WKNavigationAction, didBecome download: WKDownload) {
        download.delegate = self
    }

    func webView(_ webView: WKWebView, navigationResponse: WKNavigationResponse, didBecome download: WKDownload) {
        download.delegate = self
    }

    func webView(_ webView: WKWebView, didStartProvisionalNavigation navigation: WKNavigation!) { say("") }

    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        failed(error)
    }

    func webView(_ webView: WKWebView, didFail navigation: WKNavigation!, withError error: Error) { failed(error) }

    /// A page that could not load: why, under it.  (A load stopped because
    /// it became a download, or by the person, is no failure.)
    private func failed(_ error: Error) {
        let e = error as NSError
        if e.domain == NSURLErrorDomain && e.code == NSURLErrorCancelled { return }
        if e.domain == "WebKitErrorDomain" && e.code == 102 { return } // frame load interrupted: a download
        let url = (e.userInfo[NSURLErrorFailingURLStringErrorKey] as? String) ?? ""
        if e.domain == NSURLErrorDomain && (NSURLErrorServerCertificateUntrusted...NSURLErrorSecureConnectionFailed).contains(e.code) {
            return say("Not loaded: \(URL(string: url)?.host ?? url)'s secure connection could not be trusted "
                       + "(\(e.localizedDescription))")
        }
        say("Not loaded: \(e.localizedDescription)\(url.isEmpty ? "" : " (\(url))")")
    }

    // MARK: Pages' windows and panels

    /// A link to a new window opens here.
    func webView(_ webView: WKWebView, createWebViewWith configuration: WKWebViewConfiguration,
                 for navigationAction: WKNavigationAction, windowFeatures: WKWindowFeatures) -> WKWebView? {
        if navigationAction.request.url != nil { webView.load(navigationAction.request) }
        return nil
    }

    func webView(_ webView: WKWebView, runJavaScriptAlertPanelWithMessage message: String,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping @MainActor () -> Void) {
        guard let window, !Self.driven else { return completionHandler() }
        let alert = NSAlert()
        alert.messageText = frame.request.url?.host ?? "This page says"
        alert.informativeText = message
        alert.beginSheetModal(for: window) { _ in completionHandler() }
    }

    func webView(_ webView: WKWebView, runJavaScriptConfirmPanelWithMessage message: String,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping @MainActor (Bool) -> Void) {
        guard let window, !Self.driven else { return completionHandler(false) }
        let alert = NSAlert()
        alert.messageText = frame.request.url?.host ?? "This page asks"
        alert.informativeText = message
        alert.addButton(withTitle: "OK")
        alert.addButton(withTitle: "Cancel")
        alert.beginSheetModal(for: window) { completionHandler($0 == .alertFirstButtonReturn) }
    }

    func webView(_ webView: WKWebView, runOpenPanelWith parameters: WKOpenPanelParameters,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping @MainActor ([URL]?) -> Void) {
        guard let window, !Self.driven else { return completionHandler(nil) }
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = parameters.allowsMultipleSelection
        panel.canChooseDirectories = parameters.allowsDirectories
        panel.beginSheetModal(for: window) { completionHandler($0 == .OK ? panel.urls : nil) }
    }

    // MARK: Downloads

    func download(_ download: WKDownload, decideDestinationUsing response: URLResponse, suggestedFilename: String,
                  completionHandler: @escaping @MainActor (URL?) -> Void) {
        // One resumed or started again goes to its row's file.
        if let path = destinations.removeValue(forKey: ObjectIdentifier(download)) {
            try? FileManager.default.removeItem(atPath: path)
            return completionHandler(URL(fileURLWithPath: path))
        }
        let url = response.url?.absoluteString ?? download.originalRequest?.url?.absoluteString ?? ""
        let go = { [weak self] in
            guard let self, let (id, path) = self.downloads.begin(suggested: suggestedFilename, url: url) else {
                return completionHandler(nil)
            }
            self.wkDownloads[id] = download
            self.ids[ObjectIdentifier(download)] = id
            self.progressObservations[id] = download.progress.observe(\.fractionCompleted) { [weak self] p, _ in
                let fraction = p.fractionCompleted, bytes = p.completedUnitCount
                DispatchQueue.main.async { MainActor.assumeIsolated { self?.downloads.progress(id, fraction, bytes: bytes) } }
            }
            completionHandler(URL(fileURLWithPath: path))
        }
        if downloads.gate.takeClick() { return go() }
        downloads.ask(name: webSafeName(suggestedFilename, url: url), url: url) { yes in
            if yes { go() } else { completionHandler(nil) }
        }
    }

    func downloadDidFinish(_ download: WKDownload) {
        destinations[ObjectIdentifier(download)] = nil
        guard let id = ids.removeValue(forKey: ObjectIdentifier(download)) else { return }
        wkDownloads[id] = nil
        progressObservations[id] = nil
        downloads.finished(id)
    }

    func download(_ download: WKDownload, didFailWithError error: Error, resumeData: Data?) {
        destinations[ObjectIdentifier(download)] = nil
        guard let id = ids[ObjectIdentifier(download)], !cancelling.contains(id) else { return } // cancel's handler says
        let e = error as NSError
        stopped(download, id, e.domain == NSURLErrorDomain && e.code == NSURLErrorCancelled ? "Cancelled" : e.localizedDescription,
                resumeData)
    }

    /// Cancel: WebKit's resume data kept for the history's Resume.
    private func cancelDownload(_ id: Int) {
        guard let download = wkDownloads[id] else { return }
        cancelling.insert(id)
        download.cancel { [weak self] data in
            MainActor.assumeIsolated {
                guard let self else { return }
                self.cancelling.remove(id)
                self.stopped(download, id, "Cancelled", data)
            }
        }
    }

    /// A download stopped: what WebKit kept to go on with it, with its row.
    private func stopped(_ download: WKDownload, _ id: Int, _ message: String, _ resumeData: Data?) {
        guard ids.removeValue(forKey: ObjectIdentifier(download)) != nil else { return }
        let bytes = download.progress.completedUnitCount
        wkDownloads[id] = nil
        progressObservations[id] = nil
        let path = downloads.path(id) ?? ""
        let resume = resumeData.flatMap { webKeepResumeData($0) }.map { WebResume(path: path, data: $0, bytes: bytes) }
        FileHandle.standardError.write(Data("web: stopped at \(bytes) bytes, \(resume != nil ? "resume data kept" : "no resume data")\n".utf8))
        downloads.failed(id, message, resume: resume)
        if downloads.closing && wkDownloads.isEmpty { Self.closing.removeAll { $0 === self } }
    }

    /// Resume or Try Again: the rest asked for with WebKit's resume data, or
    /// the whole file again, into the row's file.
    private func goOn(_ id: Int, url: String, path: String, resume: WebResume?) {
        let adopt: @MainActor (WKDownload) -> Void = { [weak self] download in
            guard let self else { return }
            download.delegate = self
            let key = ObjectIdentifier(download)
            self.ids[key] = id
            self.wkDownloads[id] = download
            self.destinations[key] = path
            self.progressObservations[id] = download.progress.observe(\.fractionCompleted) { [weak self] p, _ in
                let fraction = p.fractionCompleted, bytes = p.completedUnitCount
                DispatchQueue.main.async { MainActor.assumeIsolated { self?.downloads.progress(id, fraction, bytes: bytes) } }
            }
        }
        if let file = resume?.data, let data = FileManager.default.contents(atPath: file) {
            webView.resumeDownload(fromResumeData: data) { download in MainActor.assumeIsolated { adopt(download) } }
        } else if let u = URL(string: url) {
            webView.startDownload(using: URLRequest(url: u)) { download in MainActor.assumeIsolated { adopt(download) } }
        } else {
            downloads.failed(id, "Not a web address")
        }
    }

    // MARK: Closing

    func windowWillClose(_ notification: Notification) {
        if let monitor { NSEvent.removeMonitor(monitor) }
        monitor = nil
        // Downloads under way stop, each kept in the history as interrupted
        // with WebKit's resume data, to resume from a later window or run;
        // the controller stays until they have.
        downloads.closing = true
        if !wkDownloads.isEmpty {
            Self.closing.append(self)
            for id in Array(wkDownloads.keys) { cancelDownload(id) }
        }
        if let historyObserver { NotificationCenter.default.removeObserver(historyObserver) }
        historyObserver = nil
        WebSession.shared.save()
        Self.windows.removeAll { $0 === self }
    }

    // MARK: WebDriving (the tests' steps)

    var isLoading: Bool { webView.isLoading }
    var pageTitle: String { webView.title ?? "" }
    var currentURL: String { webView.url?.absoluteString ?? "" }
    func runScript(_ js: String) { webView.evaluateJavaScript(js, completionHandler: nil) }
    /// The window's controls and rows (the page, drawn by another process, is left blank).
    func snap(_ path: String) -> Bool {
        // A sign-in prompt up: its sheet drawn.
        guard let w = authShown?.alert?.window ?? window, let view = w.contentView else { return false }
        // The tests' pictures in the light appearance, on the window's background.
        w.appearance = NSAppearance(named: .aqua)
        w.layoutIfNeeded()
        view.layoutSubtreeIfNeeded()
        guard let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { return false }
        view.cacheDisplay(in: view.bounds, to: rep)
        guard let png = rep.representation(using: .png, properties: [:]) else { return false }
        return (try? png.write(to: URL(fileURLWithPath: path))) != nil
    }
    /// A row's button pressed as a person does: the press now, the release
    /// ms later, on the same button only if it is still there.
    func holdPress(row: Int, button: String, ms: Int) {
        let id = NSUserInterfaceItemIdentifier("\(row)\t\(button)")
        func find(_ v: NSView) -> NSButton? {
            if let b = v as? NSButton, b.identifier == id { return b }
            for s in v.subviews { if let b = find(s) { return b } }
            return nil
        }
        guard let pressed = find(rowsStack) else {
            return FileHandle.standardError.write(Data("web: no such button to press\n".utf8))
        }
        after(ms) { [weak self] in
            guard let self, pressed.window != nil, pressed.isDescendant(of: self.rowsStack) else {
                return FileHandle.standardError.write(Data("web: the button went while it was held: no click\n".utf8))
            }
            pressed.performClick(nil)
        }
    }

    /// The window closed as its close button does; the run ends a few seconds later.
    func closeWindow() {
        window?.performClose(nil)
        if Self.windows.contains(where: { $0 === self }) { window?.close() }
        DispatchQueue.main.asyncAfter(deadline: .now() + 4) { WebSession.shared.save { exit(0) } }
    }

    /// A key as the person types it, through the application's own event
    /// queue (its menus' key equivalents); "repeat" as a held key's repeat.
    func key(_ keys: String) {
        // Held: the press, then the repeats a held key sends.
        if keys.hasPrefix("hold:") {
            let combo = String(keys.split(separator: ":").last ?? "")
            key(combo)
            for _ in 0..<10 { key("repeat+" + combo) }
            return
        }
        var parts = keys.lowercased().split(separator: "+").map(String.init)
        let isRepeat = parts.first == "repeat"
        if isRepeat { parts.removeFirst() }
        var flags: NSEvent.ModifierFlags = []
        var chars = ""
        var code: UInt16 = 0
        for p in parts {
            switch p {
            case "cmd": flags.insert(.command)
            case "ctrl": flags.insert(.control)
            case "shift": flags.insert(.shift)
            case "alt", "option": flags.insert(.option)
            case "left":
                chars = String(Character(UnicodeScalar(NSLeftArrowFunctionKey)!))
                code = 123
                flags.formUnion([.function, .numericPad])
            case "right":
                chars = String(Character(UnicodeScalar(NSRightArrowFunctionKey)!))
                code = 124
                flags.formUnion([.function, .numericPad])
            default:
                chars = p
                // The US layout's key codes for the keys the tests type.
                code = ["o": 31, "[": 33, "]": 30, "l": 37, "w": 13][p] ?? 0
            }
        }
        let shifted = flags.contains(.shift) ? chars.uppercased() : chars
        guard let event = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: flags, timestamp: 0,
                                           windowNumber: 0, context: nil, characters: shifted,
                                           charactersIgnoringModifiers: shifted, isARepeat: isRepeat, keyCode: code)
        else { return }
        // With the tests' browser window as the key window: its views are
        // asked first, as AppKit asks a key window's before the menus.
        if let w = Self.testBrowser?.window, w.performKeyEquivalent(with: event) {
            return FileHandle.standardError.write(Data("web: the browser window took \(keys)\n".utf8))
        }
        NSApp.postEvent(event, atStart: false)
    }

    var windowCount: Int { Self.windows.count }

    /// The tests' browser window (never shown), the keys' key window.
    private static weak var testBrowser: BrowserWindowController?

    func openBrowser() -> Bool {
        guard BrowserWindowController.ephemeral else { return false } // never on the screen
        Self.testBrowser = BrowserWindowController.open(at: NSHomeDirectory())
        return true
    }

    func after(_ ms: Int, _ f: @escaping @MainActor () -> Void) {
        DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(ms)) { MainActor.assumeIsolated(f) }
    }
    func finish(status: Int32) {
        WebSession.shared.save { exit(status) }
    }
}
#endif
