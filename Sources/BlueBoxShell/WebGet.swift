// Get Software (bluebox web, the shell's Get Software…): a web browser the
// person drives, for classic software sites such as Macintosh Garden and
// Macintosh Repository, which have no API (and whose robots.txt asks that
// nothing crawl them).  Blue Box fetches nothing the person didn't ask
// for: the window is a plain browser, and only a download it shows starts
// goes anywhere.  What a click downloads is caught: an archive or disk image
// goes through the same import as `bluebox import` and the shell's
// Import… (Ingest.swift, which treats every archive as untrusted), and the
// window says what came of it, with its programs to open; anything else is
// offered to the Downloads folder.
//
// This file is what both systems share: which responses are downloads,
// where they are kept while they come, the downloads' rows and what their
// buttons do (WebDownloads), the start page, the cookie jar's file (macOS),
// and the steps the tests drive a window with (WebDriver).  The windows
// themselves are WebWindow.swift (WKWebView) and WebGTK.swift with
// Sources/HostGTK/gtkweb.c (WebKitGTK 6.0).

import BlueBoxHost
import Foundation

// MARK: - Addresses and the start page

/// The start page's sites.
let webBookmarks: [(name: String, url: String, about: String)] = [
    ("Macintosh Garden", "https://macintoshgarden.org/",
     "Games and applications for the classic Mac OS, kept by its community."),
    ("Macintosh Repository", "https://www.macintoshrepository.org/",
     "A large archive of classic Mac software, disk images and manuals."),
]

/// What was typed in the address field (or given to `bluebox web`) as an
/// address to load: http and https (a bare name gets https://), about:,
/// and a file of the host's; nil for anything else (javascript:, data: ...).
func webAddress(_ typed: String) -> String? {
    let text = typed.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !text.isEmpty, !text.contains(" ") else { return nil }
    if text.hasPrefix("/") { return URL(fileURLWithPath: text).absoluteString }
    if let colon = text.firstIndex(of: ":") {
        let scheme = text[..<colon].lowercased()
        if ["http", "https", "file"].contains(scheme) { return URL(string: text) != nil ? text : nil }
        if scheme == "about" { return text }
        // host:port with no scheme
        if text[text.index(after: colon)...].first?.isNumber == true { return "http://" + text }
        return nil
    }
    guard text.contains(".") || text.hasPrefix("localhost") else { return nil }
    let local = text.hasPrefix("localhost") || text.hasPrefix("127.")
    return (local ? "http://" : "https://") + text
}

/// `bluebox web [address]`'s address ("" for the start page), checked.
func webCommandAddress(_ args: [String]) -> String {
    guard args.count <= 1, !(args.first?.hasPrefix("-") ?? false) else { usage() }
    guard let typed = args.first else { return "" }
    // A file of the host's by its path, relative or not.
    if FileManager.default.fileExists(atPath: typed) { return URL(fileURLWithPath: typed).standardizedFileURL.absoluteString }
    guard let address = webAddress(typed) else { fail("\(typed) is not a web address (http or https)") }
    return address
}

private func htmlEscaped(_ s: String) -> String {
    s.replacingOccurrences(of: "&", with: "&amp;").replacingOccurrences(of: "<", with: "&lt;")
        .replacingOccurrences(of: ">", with: "&gt;").replacingOccurrences(of: "\"", with: "&quot;")
}

/// The page a new window shows: the sites, and what happens to downloads.
func webStartPage() -> String {
    let sites = webBookmarks.map {
        "<a class=site href=\"\(htmlEscaped($0.url))\"><b>\(htmlEscaped($0.name))</b><span>\(htmlEscaped($0.about))</span></a>"
    }.joined(separator: "\n")
    return """
    <!DOCTYPE html>
    <html><head><meta charset="utf-8"><title>Get Software</title>
    <meta name="color-scheme" content="light dark">
    <style>
    body { font: 15px -apple-system, system-ui, "Cantarell", sans-serif; max-width: 40em; margin: 3em auto; padding: 0 1em; }
    h1 { font-size: 1.6em; font-weight: 600; }
    a.site { display: block; padding: 1em 1.2em; margin: 0.8em 0; border-radius: 10px; text-decoration: none;
             color: inherit; border: 1px solid rgba(128,128,128,0.35); }
    a.site:hover { background: rgba(128,128,128,0.12); }
    a.site b { display: block; font-size: 1.15em; color: #2a6ad8; margin-bottom: 0.2em; }
    p { color: rgba(128,128,128,1); line-height: 1.45; }
    </style></head><body>
    <h1>Get Software</h1>
    \(sites)
    <p>Download links work as they do in any browser. An archive or disk image you download
    (StuffIt, Compact Pro, BinHex, MacBinary, zip, Disk Copy, HFS, CD and .dmg images, gzipped or not)
    is imported into the Blue Box library, and its programs are ready to open. Other files can be saved
    to your Downloads folder. Sign-ins and cookies are kept for the next time.</p>
    </body></html>
    """
}

// MARK: - What is a download

/// The extensions of what `bluebox import` takes, and the wrappers web
/// sites put around them.
let webImportableExtensions: Set<String> = [
    "sit", "sea", "cpt", "hqx", "bin", "macbin", "zip", "img", "image", "dsk", "dc42", "iso", "toast", "hfs", "cdr",
    "dmg", "smi", "gz", "tgz", "bz2", "tbz", "tar",
]

/// MIME types servers give archives and disk images (and anything they
/// don't know, octet-stream).
let webDownloadMIMETypes: Set<String> = [
    "application/x-stuffit", "application/x-sit", "application/x-stuffitx", "application/mac-binhex40",
    "application/x-binhex40", "application/x-mac-binhex40", "application/macbinary", "application/x-macbinary",
    "application/x-compactpro", "application/zip", "application/x-zip-compressed", "application/gzip",
    "application/x-gzip", "application/x-bzip2", "application/x-tar", "application/x-apple-diskimage",
    "application/x-iso9660-image", "application/x-diskcopy", "application/octet-stream", "application/x-binary",
]

/// Whether a file's name is one Blue Box imports (Foo.sit, Foo.dsk.gz, Foo.sit.hqx).
func webLooksImportable(_ name: String) -> Bool {
    webImportableExtensions.contains((name as NSString).pathExtension.lowercased())
}

/// Whether a response the window is about to show becomes a download: one
/// sent as an attachment, one the view can't show, an archive's or disk
/// image's MIME type, or an importable name (unless it is a web page).
func webShouldDownload(mime: String?, filename: String?, url: String, canShow: Bool, attachment: Bool) -> Bool {
    if attachment || !canShow { return true }
    let type = (mime ?? "").lowercased().split(separator: ";").first.map {
        String($0).trimmingCharacters(in: .whitespaces)
    } ?? ""
    if webDownloadMIMETypes.contains(type) { return true }
    if let filename, !filename.isEmpty, webLooksImportable(filename) { return true }
    if type.hasPrefix("text/") || type.contains("html") || type.hasPrefix("image/") { return false }
    let path = URL(string: url)?.path ?? ""
    return webLooksImportable(path)
}

/// The file name a Content-Disposition header gives (filename*= in UTF-8,
/// else filename=), nil if none.
func webDispositionFilename(_ header: String) -> String? {
    var plain: String?
    for part in header.split(separator: ";").map({ $0.trimmingCharacters(in: .whitespaces) }) {
        let lower = part.lowercased()
        if lower.hasPrefix("filename*=") {
            let value = String(part.dropFirst("filename*=".count))
            if let quote = value.range(of: "''") {
                return String(value[quote.upperBound...]).removingPercentEncoding
            }
        } else if lower.hasPrefix("filename=") {
            var value = String(part.dropFirst("filename=".count))
            if value.hasPrefix("\"") && value.hasSuffix("\"") && value.count >= 2 { value = String(value.dropFirst().dropLast()) }
            plain = value
        }
    }
    return plain
}

/// A download goes ahead by itself only after the person's own click (or
/// key) in the window, one download for each, within a minute: a page
/// that starts one on its own (a script, a timer, a redirect long after)
/// is asked about first.
final class WebClickGate {
    private var last: Date?
    let window: TimeInterval

    init(window: TimeInterval = 60) { self.window = window }

    /// The person clicked or pressed a key in the page (or followed a link).
    func noteUserInput(at now: Date = Date()) { last = now }

    /// Whether a download starting now follows a click; the click is used up.
    func takeClick(at now: Date = Date()) -> Bool {
        guard let last, now >= last, now.timeIntervalSince(last) <= window else { return false }
        self.last = nil
        return true
    }
}

// MARK: - Folders

/// Get Software's folder in Blue Box's data folder: the cookies (macOS's
/// jar; WebKitGTK's own files on Linux) and the downloads as they come.
func webDataFolder() -> String { dataFolder() + "/Web" }

/// Where downloads are written until they are imported or saved.
func webStagingFolder() -> String { webDataFolder() + "/Downloads" }

/// WebKitGTK's cache: XDG's cache folder (~/.cache/bluebox/Web).
func webCacheFolder() -> String {
    let env = ProcessInfo.processInfo.environment
    let home = env["HOME"] ?? NSHomeDirectory()
    let cache = env["XDG_CACHE_HOME"].flatMap { $0.isEmpty ? nil : $0 } ?? home + "/.cache"
    return cache + "/bluebox/Web"
}

/// The person's Downloads folder: XDG's (user-dirs.dirs) on Linux, else
/// ~/Downloads.
func webSaveFolder() -> String {
    let env = ProcessInfo.processInfo.environment
    let home = env["HOME"] ?? NSHomeDirectory()
    #if os(Linux)
    let config = env["XDG_CONFIG_HOME"].flatMap { $0.isEmpty ? nil : $0 } ?? home + "/.config"
    if let text = try? String(contentsOfFile: config + "/user-dirs.dirs", encoding: .utf8) {
        for line in text.split(separator: "\n") where line.hasPrefix("XDG_DOWNLOAD_DIR=") {
            var value = String(line.dropFirst("XDG_DOWNLOAD_DIR=".count)).trimmingCharacters(in: .whitespaces)
            if value.hasPrefix("\"") && value.hasSuffix("\"") && value.count >= 2 { value = String(value.dropFirst().dropLast()) }
            value = value.replacingOccurrences(of: "$HOME", with: home)
            if value.hasPrefix("/") && value != home { return value }
        }
    }
    #endif
    return home + "/Downloads"
}

/// A file name a server suggested, made safe to write: its last part, no
/// leading dots, no separators.
func webSafeName(_ suggested: String?, url: String) -> String {
    var name = suggested ?? ""
    if name.isEmpty { name = URL(string: url)?.lastPathComponent ?? "" }
    if name == "/" { name = "" }
    name = (name as NSString).lastPathComponent.replacingOccurrences(of: "/", with: "-")
        .replacingOccurrences(of: "\0", with: "")
    while name.hasPrefix(".") { name.removeFirst() }
    name = name.trimmingCharacters(in: .whitespacesAndNewlines)
    return name.isEmpty ? "download" : String(name.prefix(200))
}

/// A path in folder for name not yet taken: "Name", "Name 2.ext" ...
func webUniquePath(_ folder: String, _ name: String) -> String {
    let fm = FileManager.default
    var path = folder + "/" + name
    let base = (name as NSString).deletingPathExtension, ext = (name as NSString).pathExtension
    var n = 2
    while fm.fileExists(atPath: path) {
        path = folder + "/" + base + " \(n)" + (ext.isEmpty ? "" : "." + ext)
        n += 1
    }
    return path
}

/// Downloads left from an earlier run that ended before they were
/// imported or saved, a day old or more, removed.
func webCleanStaging(olderThan age: TimeInterval = 86_400) {
    let fm = FileManager.default, folder = webStagingFolder()
    for name in (try? fm.contentsOfDirectory(atPath: folder)) ?? [] {
        let path = folder + "/" + name
        let modified = (try? fm.attributesOfItem(atPath: path))?[.modificationDate] as? Date ?? Date()
        if Date().timeIntervalSince(modified) >= age { try? fm.removeItem(atPath: path) }
    }
}

// MARK: - Importing a download

/// What came of importing a download: its library entry and the programs
/// in it, or why it could not be imported.
struct WebImportResult {
    var entry: String?
    var programs: [String]
    var message: String
    var error: String?
}

/// A downloaded file imported into the library as `bluebox import` would
/// (shellImport), its programs listed as `bluebox apps` lists them.
func webImport(_ file: String, library: String) -> WebImportResult {
    let (entry, error, message) = shellImport(file, library: library)
    guard let entry else { return WebImportResult(entry: nil, programs: [], message: message, error: error) }
    return WebImportResult(entry: entry, programs: webPrograms(in: entry), message: message, error: nil)
}

/// The programs in a library entry: applications with code, less a
/// self-extracting archive the import expanded beside itself.
func webPrograms(in entry: String) -> [String] {
    scan(entry).filter { f in
        guard f.isApplication, f.hasCODE || f.hasCfrg else { return false }
        var isDir: ObjCBool = false
        return !(FileManager.default.fileExists(atPath: f.path + " ƒ", isDirectory: &isDir) && isDir.boolValue
            && classify(f.path) == .archive)
    }.map(\.path).sorted()
}

// MARK: - The downloads' rows

/// A row under the page: a line, a progress bar while the bytes come, and buttons.
struct WebRow: Equatable {
    let id: Int
    var text: String
    var detail: String?
    var progress: Double?
    var buttons: [WebButton]
}

struct WebButton: Equatable {
    let id: String
    let label: String
    var isDefault = false

    /// A row's close button, drawn as an × at its end.
    static let close = WebButton(id: "dismiss", label: "Close")
    var isClose: Bool { id == "dismiss" }
}

/// What the address bar shows for a page: its host alone ("macintoshgarden.org";
/// a file's name for a file), whether the connection is https, plain http
/// (shown as not secure) or neither, and the whole address for hovering.
struct WebShownAddress: Equatable {
    enum Security { case secure, notSecure, none }
    var text: String
    var security: Security
    var full: String
}

func webShownAddress(_ url: String?) -> WebShownAddress {
    guard let url, !url.isEmpty, !url.hasPrefix("about:") else { return WebShownAddress(text: "", security: .none, full: "") }
    guard let u = URL(string: url) else { return WebShownAddress(text: url, security: .none, full: url) }
    let scheme = u.scheme?.lowercased() ?? ""
    let host = u.host ?? ""
    let text = !host.isEmpty ? host : u.isFileURL ? u.lastPathComponent : url
    let security: WebShownAddress.Security = scheme == "https" ? .secure : scheme == "http" ? .notSecure : .none
    return WebShownAddress(text: text, security: security, full: url)
}

/// A window's downloads, from the moment one is asked for to its import
/// (or save): the rows a window shows, and what their buttons do.  The
/// window gives the files' bytes (WKDownload, WebKitDownload); this decides
/// the rest, the same on both systems.
@MainActor final class WebDownloads {
    private struct Download {
        var name: String
        var url: String
        var path: String?      /* the file being written, in its own staging folder */
        var entry: String?
        var answer: ((Bool) -> Void)?
        var cancelled = false
    }

    private(set) var rows: [WebRow] = []
    private var downloads: [Int: Download] = [:]
    private var next = 1
    let gate = WebClickGate()
    let library: String
    /// Where downloads are written, and saved (the tests' own folders).
    var stagingFolder = webStagingFolder()
    var saveFolder = webSaveFolder()
    /// The rows changed: the window shows them again.
    var changed: () -> Void = {}
    /// Work done off the main thread handed back to it (the platform's
    /// loop: Dispatch's main queue on macOS, GTK's on Linux).
    nonisolated let hop: @Sendable (@escaping @MainActor () -> Void) -> Void
    /// A program opened (the shell's way, or a run of its own).
    var openProgram: (String) -> Void = { _ in }
    /// A library entry shown in the Blue Box Browser.
    var reveal: (String) -> Void = { _ in }
    /// Something went into the library (the shell reads it again).
    var imported: (String) -> Void = { _ in }
    /// For the tests: what each row said, as it said it.
    var log: (String) -> Void = { _ in }
    /// What came of a row's action once its row is gone ("Saved Manual.pdf
    /// to ~/Downloads"): the window's status line.
    var say: (String) -> Void = { _ in }
    /// For the tests: what was said.
    private(set) var said: [String] = []

    private func tell(_ text: String) {
        said.append(text)
        log(text)
        say(text)
    }

    init(library: String, hop: @escaping @Sendable (@escaping @MainActor () -> Void) -> Void) {
        self.library = library
        self.hop = hop
    }

    private func set(_ id: Int, _ text: String, detail: String? = nil, progress: Double? = nil, buttons: [WebButton] = []) {
        let row = WebRow(id: id, text: text, detail: detail, progress: progress, buttons: buttons)
        if let i = rows.firstIndex(where: { $0.id == id }) {
            if rows[i] == row { return }
            let logged = rows[i].text != text || rows[i].buttons != buttons
            rows[i] = row
            if logged { log(text + (detail.map { " — " + $0 } ?? "")) }
        } else {
            rows.append(row)
            log(text + (detail.map { " — " + $0 } ?? ""))
        }
        changed()
    }

    private func remove(_ id: Int) {
        rows.removeAll { $0.id == id }
        if let path = downloads[id]?.path { try? FileManager.default.removeItem(atPath: (path as NSString).deletingLastPathComponent) }
        downloads[id] = nil
        changed()
    }

    /// A download a page started without a click: asked about in a row;
    /// `answer` hears whether to go ahead.
    func ask(name: String, url: String, answer: @escaping (Bool) -> Void) {
        let id = next
        next += 1
        downloads[id] = Download(name: name, url: url, answer: answer)
        let host = URL(string: url)?.host ?? url
        set(id, "\(host) wants to download \(name)", buttons: [
            WebButton(id: "ignore", label: "Ignore"), WebButton(id: "download", label: "Download", isDefault: true),
        ])
    }

    /// A download starting: its id and the file to write it to (in a
    /// staging folder of its own, so the library entry keeps its name).
    func begin(suggested: String?, url: String) -> (id: Int, path: String)? {
        let name = webSafeName(suggested, url: url)
        let folder = stagingFolder + "/" + UUID().uuidString.prefix(8)
        do {
            try FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
        } catch {
            return nil
        }
        let id = next
        next += 1
        let path = folder + "/" + name
        downloads[id] = Download(name: name, url: url, path: path)
        set(id, "Downloading \(name)\u{2026}", detail: URL(string: url)?.host, progress: 0,
            buttons: [WebButton(id: "cancel", label: "Cancel")])
        return (id, path)
    }

    /// Cancel asked for: the window stops the bytes, then calls failed.
    var cancel: (Int) -> Void = { _ in }

    func progress(_ id: Int, _ fraction: Double, bytes: Int64 = 0) {
        // Only while its bytes come (a late report after the end is dropped).
        guard let d = downloads[id], d.path != nil, let i = rows.firstIndex(where: { $0.id == id }),
              let shown = rows[i].progress, shown >= 0, rows[i].text.hasPrefix("Downloading") else { return }
        let size = bytes > 0 ? ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file) : nil
        let detail = [URL(string: d.url)?.host, size].compactMap { $0 }.joined(separator: " · ")
        set(id, rows[i].text, detail: detail.isEmpty ? nil : detail, progress: max(0, min(1, fraction)),
            buttons: rows[i].buttons)
    }

    /// All its bytes are there: an archive or disk image is imported, off
    /// the main thread; anything else is offered to the Downloads folder.
    func finished(_ id: Int) {
        guard let d = downloads[id], let path = d.path else { return }
        guard FileManager.default.fileExists(atPath: path), classify(path) != .plain else {
            return set(id, "\(d.name) is not an archive or disk image Blue Box can import", buttons: [
                WebButton(id: "discard", label: "Discard"),
                WebButton(id: "save", label: "Save to Downloads", isDefault: true),
            ])
        }
        set(id, "Importing \(d.name)\u{2026}", progress: -1)
        let library = library, hop = hop
        DispatchQueue.global(qos: .userInitiated).async {
            let result = webImport(path, library: library)
            hop { self.importDone(id, result) }
        }
    }

    private func importDone(_ id: Int, _ result: WebImportResult) {
        guard var d = downloads[id] else { return }
        guard let entry = result.entry else {
            return set(id, "Could not import \(d.name)", detail: result.error, buttons: [
                WebButton(id: "discard", label: "Discard"), WebButton(id: "save", label: "Save to Downloads"),
            ])
        }
        // In the library now: the download itself is not kept.
        if let path = d.path { try? FileManager.default.removeItem(atPath: (path as NSString).deletingLastPathComponent) }
        d.path = nil
        d.entry = entry
        downloads[id] = d
        imported(entry)
        let names = result.programs.map { ($0 as NSString).lastPathComponent }
        let detail = names.isEmpty ? "No programs in it: documents or other files"
            : (names.count == 1 ? "Program: " : "Programs: ") + names.joined(separator: ", ")
        var buttons = result.programs.prefix(3).map { WebButton(id: "open:" + $0, label: "Open " + ($0 as NSString).lastPathComponent) }
        if !buttons.isEmpty { buttons[0].isDefault = true }
        buttons.append(WebButton(id: "reveal", label: "Show in Blue Box Browser"))
        buttons.append(.close)
        set(id, "Imported \(d.name) into the library as \((entry as NSString).lastPathComponent)", detail: detail,
            buttons: buttons)
    }

    /// The bytes stopped coming (or Cancel, whose row then goes).
    func failed(_ id: Int, _ message: String) {
        guard let d = downloads[id] else { return }
        if let path = d.path { try? FileManager.default.removeItem(atPath: (path as NSString).deletingLastPathComponent) }
        downloads[id]?.path = nil
        if d.cancelled {
            remove(id)
            return tell("Cancelled \(d.name)")
        }
        set(id, "Could not download \(d.name)", detail: message, buttons: [.close])
    }

    /// A row's button: what it does done, its row goes (a save that failed
    /// stays, to say why and try again).
    func press(_ id: Int, _ button: String) {
        guard let d = downloads[id] else { return }
        if button.hasPrefix("open:") {
            remove(id)
            return openProgram(String(button.dropFirst(5)))
        }
        switch button {
        case "download", "ignore":
            downloads[id]?.answer = nil
            remove(id)
            d.answer?(button == "download")
        case "cancel":
            downloads[id]?.cancelled = true
            cancel(id)
        case "reveal":
            remove(id)
            if let entry = d.entry { reveal(entry) }
        case "dismiss", "discard": remove(id)
        case "save":
            guard let path = d.path else { return }
            let folder = saveFolder
            do {
                try FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
                let dest = webUniquePath(folder, d.name)
                try FileManager.default.moveItem(atPath: path, toPath: dest)
                try? FileManager.default.removeItem(atPath: (path as NSString).deletingLastPathComponent)
                downloads[id]?.path = nil
                remove(id)
                tell("Saved \((dest as NSString).lastPathComponent) to \(abbreviatingHome(folder))")
            } catch {
                set(id, "Could not save \(d.name)", detail: error.localizedDescription,
                    buttons: [WebButton(id: "discard", label: "Discard"), WebButton(id: "save", label: "Try Again")])
            }
        default: break
        }
    }

    /// Rows that ask a question, for the tests.
    var asking: Bool { downloads.values.contains { $0.answer != nil } }
}

// MARK: - The cookie jar's file (macOS)

/// A cookie as the jar keeps it: what HTTPCookie's properties hold.
struct WebCookie: Codable, Equatable {
    var name: String
    var value: String
    var domain: String
    var path: String
    var expires: Double?   /* seconds since 1970; nil: a session's */
    var secure: Bool
    var httpOnly: Bool
    var sameSite: String?
}

/// The jar's file (Web/Cookies.json, readable by the person alone):
/// cookies that last (an expiry date, not yet passed), for the next run.
enum WebCookieJar {
    static var path: String { webDataFolder() + "/Cookies.json" }

    static func read(from file: String = path, now: Date = Date()) -> [WebCookie] {
        guard let data = FileManager.default.contents(atPath: file),
              let all = try? JSONDecoder().decode([WebCookie].self, from: data) else { return [] }
        return all.filter { ($0.expires ?? 0) > now.timeIntervalSince1970 }
    }

    static func write(_ cookies: [WebCookie], to file: String = path, now: Date = Date()) {
        let lasting = cookies.filter { ($0.expires ?? 0) > now.timeIntervalSince1970 }
            .sorted { ($0.domain, $0.path, $0.name) < ($1.domain, $1.path, $1.name) }
        let fm = FileManager.default
        try? fm.createDirectory(atPath: (file as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        guard let data = try? JSONEncoder().encode(lasting) else { return }
        let temp = file + ".new"
        guard fm.createFile(atPath: temp, contents: data, attributes: [.posixPermissions: 0o600]) else { return }
        _ = rename(temp, file)
    }
}

// MARK: - The tests' steps

/// What a window gives the steps (BLUEBOX_WEB_DRIVE).
@MainActor protocol WebDriving: AnyObject {
    var downloads: WebDownloads { get }
    var isLoading: Bool { get }
    var currentURL: String { get }
    func load(_ address: String)
    func runScript(_ js: String)
    func after(_ ms: Int, _ f: @escaping @MainActor () -> Void)
    func finish(status: Int32)
    /// The window drawn to a PNG (the page itself too where the system can).
    func snap(_ path: String) -> Bool
}

/// BLUEBOX_WEB_DRIVE=FILE: the steps in FILE, one a line, each once the one
/// before is done, in the first window:
///
///   wait SECONDS
///   go URL              load an address (as typed in the address field)
///   loaded              wait until the page has loaded
///   click SELECTOR      the element clicked, as the person's own click
///                       (the click counted, then the page's click())
///   script-click SELECTOR   the same by the page's own script, two seconds later: no
///                       click of the person's
///   expect-ask          a row asks whether to download (within 20 seconds)
///   expect-row TEXT     a row says TEXT (within 60 seconds)
///   press BUTTON        the newest row with that button pressed (download, save, open:..., dismiss ...)
///   expect-said TEXT    the status line said TEXT after a row's action (within 60 seconds)
///   expect-rows N       N rows under the page (within 20 seconds)
///   expect-url TEXT     the page's address has TEXT in it
///   snap FILE           the window drawn to a PNG
///   quit
@MainActor enum WebDriver {
    private static var steps: [String] = []
    private static weak var host: WebDriving?

    static func start(_ file: String, host: WebDriving) {
        guard let text = try? String(contentsOfFile: file, encoding: .utf8) else { fail("cannot read \(file)") }
        steps = text.split(separator: "\n").map { $0.trimmingCharacters(in: .whitespaces) }
            .filter { !$0.isEmpty && !$0.hasPrefix("#") }
        self.host = host
        host.after(1000) { next() }
    }

    private static func say(_ s: String) { FileHandle.standardError.write(Data("web: \(s)\n".utf8)) }

    private static func failed(_ step: String, _ why: String) {
        say("step failed: \(step): \(why)")
        host?.finish(status: 1)
    }

    private static func until(_ step: String, seconds: Double, _ condition: @escaping @MainActor () -> Bool) {
        let start = Date()
        func check() {
            guard let host else { return }
            if condition() { return host.after(200) { next() } }
            if Date().timeIntervalSince(start) > seconds { return failed(step, "timed out") }
            host.after(100) { check() }
        }
        check()
    }

    private static func jsString(_ s: String) -> String {
        let data = (try? JSONSerialization.data(withJSONObject: [s])) ?? Data("[\"\"]".utf8)
        return String(String(decoding: data, as: UTF8.self).dropFirst().dropLast())
    }

    static func next() {
        guard let host else { return }
        guard !steps.isEmpty else { return host.finish(status: 0) }
        let step = steps.removeFirst()
        say("step: \(step)")
        let parts = step.split(separator: " ", maxSplits: 1).map(String.init)
        let verb = parts[0], rest = parts.count > 1 ? parts[1] : ""
        let downloads = host.downloads
        switch verb {
        case "wait": return host.after(Int((Double(rest) ?? 1) * 1000)) { next() }
        case "go":
            host.load(rest)
            return host.after(500) { next() }
        case "loaded": return until(step, seconds: 30) { !host.isLoading }
        case "click", "script-click":
            // A script WebKit runs for its caller counts as a gesture (and
            // so does a timer it sets of up to a second): the page's own
            // click comes after two seconds, as a page's script would.
            if verb == "click" { downloads.gate.noteUserInput() }
            let delay = verb == "click" ? 0 : 2000
            host.runScript("(function(){var e=document.querySelector(\(jsString(rest)));"
                           + "if(e)setTimeout(function(){e.click();},\(delay));})()")
            return host.after(300) { next() }
        case "expect-ask": return until(step, seconds: 20) { downloads.asking }
        case "expect-row": return until(step, seconds: 60) { downloads.rows.contains { $0.text.contains(rest) } }
        case "expect-url": return until(step, seconds: 20) { host.currentURL.contains(rest) }
        case "expect-said": return until(step, seconds: 60) { downloads.said.contains { $0.contains(rest) } }
        case "expect-rows": return until(step, seconds: 20) { downloads.rows.count == Int(rest) ?? -1 }
        case "press":
            guard let row = downloads.rows.last(where: { $0.buttons.contains { $0.id == rest } }) else {
                return failed(step, "no row has that button")
            }
            downloads.press(row.id, rest)
            return host.after(300) { next() }
        case "snap":
            if !host.snap(rest) { return failed(step, "could not draw the window") }
            return host.after(100) { next() }
        case "quit": return host.finish(status: 0)
        default: return failed(step, "unknown step")
        }
    }
}
