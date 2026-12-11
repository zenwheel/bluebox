// The Blue Box Browser's rules that don't need AppKit, kept here so the
// tests reach them: which part of a name an inline rename selects and
// which names it refuses, the browser's own pasteboard type of paths
// (which a run's window also takes, so a drag from the browser opens in
// the program), the facts its preview column shows, and when Quick Look
// is given Blue Box's own preview of a classic file.

import Foundation
#if canImport(UniformTypeIdentifiers)
import UniformTypeIdentifiers
#endif

public enum BrowserNames {
    /// The part of a name selected when it is edited in place: a file's
    /// name before its extension, as the Finder selects it; all of a
    /// folder's, or of a name whose "extension" is no extension (long, or
    /// with a space in it, or the whole of a dot name).
    public static func editableRange(_ name: String, isFolder: Bool) -> NSRange {
        let ns = name as NSString
        let all = NSRange(location: 0, length: ns.length)
        let ext = ns.pathExtension
        guard !isFolder, !ext.isEmpty, ext.count <= 5, !ext.contains(" "),
              ns.length > (ext as NSString).length + 1 else { return all }
        return NSRange(location: 0, length: ns.length - (ext as NSString).length - 1)
    }

    /// Why a new name can't be used, or nil when it can.
    public static func problem(_ name: String) -> String? {
        if name.trimmingCharacters(in: .whitespaces).isEmpty { return "A name is needed." }
        if name.contains("/") { return "Use a name that doesn't contain “/”." }
        if name == "." || name == ".." || name.hasPrefix("._") {
            return "“\(name)” is a name the system keeps for itself."
        }
        if name.utf8.count > 255 { return "The name is too long." }
        return nil
    }
}

/// The paths a browser drags or copies, on a pasteboard of its own type
/// beside the file promise: a program's window in a Blue Box run takes
/// them as the files they are (an Open Documents event, or its own drag
/// handlers), where the promise would give it a copy.
public enum BrowserPaths {
    public static let pasteboardType = "com.bluebox.browser-paths"

    /// The paths in the strings of the pasteboard's items (one each from a
    /// drag, a line each from Copy), absolute ones only, each once.
    public static func parse(_ strings: [String]) -> [String] {
        var seen = Set<String>(), out: [String] = []
        for s in strings {
            for line in s.split(whereSeparator: \.isNewline) {
                let p = String(line)
                if p.hasPrefix("/"), seen.insert(p).inserted { out.append(p) }
            }
        }
        return out
    }
}

/// What the column view's preview column, and Get Info, say of a file.
public enum ClassicItemFacts {
    public static func rows(kind: String, dataSize: Int, resourceSize: Int, created: Date, modified: Date,
                            type: UInt32, creator: UInt32, isClassic: Bool,
                            dates: DateFormatter) -> [(label: String, value: String)] {
        func bytes(_ n: Int) -> String { ByteCountFormatter.string(fromByteCount: Int64(n), countStyle: .file) }
        var size = bytes(dataSize + resourceSize)
        if resourceSize > 0 { size += " (data \(bytes(dataSize)), resource \(bytes(resourceSize)))" }
        var rows: [(String, String)] = [("Kind", kind), ("Size", size),
                                        ("Created", dates.string(from: created)), ("Modified", dates.string(from: modified))]
        if isClassic && (type != 0 || creator != 0) {
            rows.append(("Type", "‘\(fourCCText(type))’"))
            rows.append(("Creator", "‘\(fourCCText(creator))’"))
        }
        return rows
    }
}

extension ClassicPreviewPage {
    /// Whether Quick Look should be given Blue Box's own preview of a
    /// file rather than its own: a classic file whose name says nothing
    /// macOS can show (no extension, or one of a type that isn't content:
    /// an archive, data).  A classic JPEG or text file with its extension
    /// is shown by Quick Look as it is.
    public static func wanted(name: String, isClassic: Bool, isFolder: Bool) -> Bool {
        guard isClassic, !isFolder else { return false }
        let ext = (name as NSString).pathExtension
        guard !ext.isEmpty, ext.count <= 5 else { return true }
        #if canImport(UniformTypeIdentifiers)
        guard let type = UTType(filenameExtension: ext), !type.isDynamic else { return true }
        return !type.conforms(to: .content)
        #else
        // No type registry here: the common kinds of content by extension.
        let content: Set<String> = ["jpg", "jpeg", "png", "gif", "tif", "tiff", "bmp", "txt", "text", "rtf", "pdf",
                                    "html", "htm", "mp3", "wav", "aif", "aiff", "mov", "mp4", "m4a"]
        return !content.contains(ext.lowercased())
        #endif
    }

    /// The page as one HTML file, its pictures and sounds inline (data:
    /// URLs), for a viewer given a file (the browser's Quick Look panel).
    public var selfContainedHTML: String {
        var out = html
        for (name, a) in attachments {
            let mime: String
            switch a.contentType {
            case "public.png": mime = "image/png"
            case "com.microsoft.waveform-audio": mime = "audio/wav"
            default: mime = "application/octet-stream"
            }
            out = out.replacingOccurrences(of: "\"cid:\(name)\"", with: "\"data:\(mime);base64,\(a.data.base64EncodedString())\"")
        }
        return out
    }
}

/// Files promised to a drop on a program's window in a Blue Box run (a
/// classic file from a Blue Box Browser that only promises it, Mail's
/// attachments, a picture from Photos or a web page): there are no files
/// until the drop, when each promise is written into Macintosh HD's
/// "Dropped Items" folder, made Blue Box's form of a classic file, and the
/// files handed to the program together, as a drop of files from the
/// Finder is.
public final class PromisedDrop: @unchecked Sendable {
    /// Where promised files land: a folder on the run's Macintosh HD, so
    /// the program (and the user, later) finds them as files of its own.
    public static func folder(disk: String) -> String { disk + "/Dropped Items" }

    private let lock = NSLock()
    private var expected: Int
    private var arrived: [String] = []
    private var finished = 0
    private var fired = false
    private let done: @Sendable ([String]) -> Void

    /// Waits for `expected` files (written, or failed), then calls done
    /// once with those written, in the order they came.
    public init(expecting expected: Int, done: @escaping @Sendable ([String]) -> Void) {
        self.expected = expected
        self.done = done
        if expected <= 0 { fire() }
    }

    /// One promise kept (its file's path), or broken (nil).
    public func received(_ path: String?) {
        lock.lock()
        if let path { arrived.append(path) }
        finished += 1
        let ready = finished >= expected
        lock.unlock()
        if ready { fire() }
    }

    private func fire() {
        lock.lock()
        let first = !fired
        fired = true
        let paths = arrived
        lock.unlock()
        if first { done(paths) }
    }
}

/// Where host files' icons were put in the browser's icon view, by folder
/// and name, in the browser's defaults: a host file isn't given a sidecar
/// for it (folders and classic files keep theirs in their Finder
/// information, ClassicFileOps.setIconLocation, where the Finder in a run
/// sees it too).
public final class HostIconPositions: @unchecked Sendable {
    public static let key = "BrowserIconPositions"
    private let defaults: UserDefaults?
    private let lock = NSLock()
    private var memory: [String: Any] = [:]

    /// Kept in these defaults; nil: only in memory (a test's window).
    public init(defaults: UserDefaults?) { self.defaults = defaults }

    private var all: [String: Any] {
        get { defaults.map { $0.dictionary(forKey: Self.key) ?? [:] } ?? memory }
        set { if let defaults { defaults.set(newValue, forKey: Self.key) } else { memory = newValue } }
    }

    /// The folder's places, by name.
    public func positions(in folder: String) -> [String: ClassicPoint] {
        lock.lock()
        defer { lock.unlock() }
        guard let names = all[folder] as? [String: [Int]] else { return [:] }
        var out: [String: ClassicPoint] = [:]
        for (name, vh) in names where vh.count == 2 {
            out[name] = ClassicPoint(v: Int16(clamping: vh[0]), h: Int16(clamping: vh[1]))
        }
        return out
    }

    /// One item's place kept, or forgotten (nil).
    public func set(_ point: ClassicPoint?, for name: String, in folder: String) {
        lock.lock()
        defer { lock.unlock() }
        var everything = all
        var names = everything[folder] as? [String: [Int]] ?? [:]
        if let point, point.isPlaced { names[name] = [Int(point.v), Int(point.h)] } else { names[name] = nil }
        everything[folder] = names.isEmpty ? nil : names
        all = everything
    }
}

/// The browser's icon view laid out as the Finder's: icons put somewhere
/// stay there; the rest take the grid's free places in name order.  An
/// icon's place is kept in Finder coordinates (ClassicPoint), the cell's
/// top left in the view divided by `scale`, so the Finder in a run, with
/// its smaller icons, shows them in the same arrangement.
public enum IconGrid {
    public static let cell = CGSize(width: 104, height: 112)
    public static let spacing: CGFloat = 8
    public static let inset: CGFloat = 12
    public static let scale: CGFloat = 1.75

    public static func point(_ p: ClassicPoint) -> CGPoint { CGPoint(x: CGFloat(p.h) * scale, y: CGFloat(p.v) * scale) }

    /// A cell's top left as the Finder keeps it (never "unplaced").
    public static func classic(_ p: CGPoint) -> ClassicPoint {
        func axis(_ x: CGFloat) -> Int16 { Int16(clamping: max(1, Int((x / scale).rounded()))) }
        return ClassicPoint(v: axis(p.y), h: axis(p.x))
    }

    /// Where an icon whose cell is frame goes when dragged by delta, as
    /// the Finder keeps it (never off the view's top or left edge).
    public static func moved(_ frame: CGRect, by delta: CGPoint) -> ClassicPoint {
        classic(CGPoint(x: max(inset / 2, frame.minX + delta.x), y: max(inset / 2, frame.minY + delta.y)))
    }

    /// The view's size for these cells: at least what is visible, else to
    /// the last cell and a margin.
    public static func contentSize(_ frames: [CGRect], visible: CGSize) -> CGSize {
        CGSize(width: max(visible.width, (frames.map(\.maxX).max() ?? 0) + inset),
               height: max(visible.height, (frames.map(\.maxY).max() ?? 0) + inset))
    }

    public static func columns(width: CGFloat) -> Int {
        max(1, Int((width - 2 * inset + spacing) / (cell.width + spacing)))
    }

    /// The grid's place n (row by row).
    public static func slot(_ n: Int, columns: Int) -> CGRect {
        CGRect(x: inset + CGFloat(n % columns) * (cell.width + spacing), y: inset + CGFloat(n / columns) * (cell.height + spacing),
               width: cell.width, height: cell.height)
    }

    /// Each item's cell: where it was put (placed), or the next grid place
    /// no placed cell covers, in order.
    public static func frames(_ placed: [CGPoint?], width: CGFloat) -> [CGRect] {
        let columns = columns(width: width)
        let taken = placed.compactMap { $0.map { CGRect(origin: $0, size: cell) } }
        var n = 0
        return placed.map { p in
            if let p { return CGRect(origin: p, size: cell) }
            while taken.contains(where: { $0.insetBy(dx: 4, dy: 4).intersects(slot(n, columns: columns)) }) { n += 1 }
            defer { n += 1 }
            return slot(n, columns: columns)
        }
    }

    /// Clean Up: each placed cell moved to the nearest grid place not
    /// already given to another (top rows first); unplaced ones stay so.
    public static func cleanUp(_ placed: [CGPoint?], width: CGFloat) -> [CGPoint?] {
        let columns = columns(width: width)
        var out = placed
        var used = Set<Int>()
        let order = placed.indices.filter { placed[$0] != nil }
            .sorted { (placed[$0]!.y, placed[$0]!.x) < (placed[$1]!.y, placed[$1]!.x) }
        for i in order {
            let p = placed[i]!
            let row = max(0, Int(((p.y - inset) / (cell.height + spacing)).rounded()))
            let rows = max(row, placed.count / columns) + 2
            var best: (n: Int, d: CGFloat)?
            for n in 0..<(rows * columns) where !used.contains(n) {
                let s = slot(n, columns: columns)
                let d = hypot(s.minX - p.x, s.minY - p.y)
                if best == nil || d < best!.d { best = (n, d) }
            }
            if let best {
                used.insert(best.n)
                out[i] = slot(best.n, columns: columns).origin
            }
        }
        return out
    }
}

/// Spring-loaded folders, as the Finder's: a drag held over a folder for a
/// moment opens it in the window; the window goes back where it was when
/// the drag leaves it or ends elsewhere, and stays when the drop is made in
/// it.
public struct SpringLoading: Sendable {
    public enum Step: Equatable, Sendable {
        case none
        /// Over a folder: ask again at this time.
        case wait(folder: String, until: TimeInterval)
        /// Held long enough: open the folder.
        case open(String)
    }

    public var delay: TimeInterval
    /// Where the window was before the drag first sprang a folder open.
    public private(set) var origin: String?
    private var over: String?
    private var since: TimeInterval = 0

    public init(delay: TimeInterval = 0.5) { self.delay = delay }

    /// The macOS setting (System Settings › Accessibility › Pointer
    /// Control: spring-loading on or off, and its delay), nil when off.
    public static func delay(from defaults: UserDefaults = .standard) -> TimeInterval? {
        if defaults.object(forKey: "com.apple.springing.enabled") != nil, !defaults.bool(forKey: "com.apple.springing.enabled") {
            return nil
        }
        let d = defaults.double(forKey: "com.apple.springing.delay")
        return d > 0 ? d : 0.5
    }

    public var sprang: Bool { origin != nil }

    /// The drag is over folder (nil: over no folder) at a time, the window
    /// showing location.
    public mutating func hover(_ folder: String?, location: String, at now: TimeInterval) -> Step {
        guard let folder, folder != location else {
            over = nil
            return .none
        }
        if folder != over {
            over = folder
            since = now
            return .wait(folder: folder, until: now + delay)
        }
        guard now - since >= delay else { return .wait(folder: folder, until: since + delay) }
        if origin == nil { origin = location }
        over = nil
        return .open(folder)
    }

    /// The drag left the window, or ended without a drop in it: where the
    /// window goes back to (nil if nothing sprang open).
    public mutating func leave() -> String? {
        defer { reset() }
        return origin
    }

    /// The drop was made: the window stays where it is.
    public mutating func dropped() { reset() }

    private mutating func reset() {
        origin = nil
        over = nil
    }
}

public enum IconDirection: Sendable { case up, down, left, right }

extension IconGrid {
    /// The icon an arrow key moves the selection to from icon i, as the
    /// Finder's: the nearest in that direction in its row (left, right) or
    /// column (up, down), else the nearest that way at all; nil at the edge.
    public static func neighbor(of i: Int, in frames: [CGRect], toward d: IconDirection) -> Int? {
        guard frames.indices.contains(i) else { return nil }
        let c = CGPoint(x: frames[i].midX, y: frames[i].midY)
        func ahead(_ p: CGPoint) -> CGFloat {
            switch d {
            case .left: return c.x - p.x
            case .right: return p.x - c.x
            case .up: return c.y - p.y
            case .down: return p.y - c.y
            }
        }
        func across(_ p: CGPoint) -> CGFloat { d == .left || d == .right ? abs(p.y - c.y) : abs(p.x - c.x) }
        let band = d == .left || d == .right ? cell.height / 2 : cell.width / 2
        let candidates = frames.indices.filter { $0 != i }.map { ($0, CGPoint(x: frames[$0].midX, y: frames[$0].midY)) }
            .filter { ahead($0.1) > 1 }
        let inLine = candidates.filter { across($0.1) < band }
        if let best = inLine.min(by: { ahead($0.1) < ahead($1.1) }) { return best.0 }
        return candidates.min { hypot(ahead($0.1), across($0.1)) < hypot(ahead($1.1), across($1.1)) }?.0
    }
}
