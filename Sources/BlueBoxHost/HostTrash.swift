// The host's Trash: where a deleted item goes, to be put back from or
// emptied later.  On macOS the Finder's (FileManager.trashItem); on Linux
// the freedesktop.org Trash specification's (1.0), which GNOME's Files,
// KDE's Dolphin and the other desktops' file managers show and put back
// from.
//
//   HostTrash.trash(url)            the item to the Trash; where it went
//
// The specification's way (FreedesktopTrash, here on every system so its
// tests run anywhere): an item on the home folder's filesystem goes to the
// home trash, $XDG_DATA_HOME/Trash (~/.local/share/Trash), as files/NAME
// beside info/NAME.trashinfo, which says where it came from (Path, its
// bytes escaped as in a URL) and when (DeletionDate, local time).  An item
// on another filesystem goes to that volume's own trash, at its top
// folder: $topdir/.Trash/$uid when the administrator made a .Trash there
// (a folder, not a link, with the sticky bit), else $topdir/.Trash-$uid,
// made if need be; its Path is then from the top folder.  The info file is
// made first and alone (O_EXCL), so two programs trashing at once never
// take the same name, and the item is renamed into place, never copied.
// A sidecar ("._NAME") trashed after its file takes its file's name
// there, so the desktop's Trash keeps the pair together.

import Foundation
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

public enum HostTrash {
    /// The item at url moved to the Trash (macOS's, or the freedesktop.org
    /// one); returns where it is now.  Throws when it can't be (no Trash on
    /// its volume, no permission), leaving it where it was.
    @discardableResult
    public static func trash(_ url: URL) throws -> URL {
        #if os(macOS)
        var out: NSURL?
        try FileManager.default.trashItem(at: url, resultingItemURL: &out)
        return (out as URL?) ?? url
        #else
        return URL(fileURLWithPath: try FreedesktopTrash().trash(url.path))
        #endif
    }
}

/// Why an item could not go to the Trash.
public struct HostTrashError: Error, LocalizedError, CustomStringConvertible {
    public let message: String
    public init(_ message: String) { self.message = message }
    public var errorDescription: String? { message }
    public var description: String { message }
}

/// The freedesktop.org Trash specification's trash cans: the home trash
/// and the volumes' own.
public struct FreedesktopTrash {
    /// $XDG_DATA_HOME, or ~/.local/share: the home trash is its Trash.
    public let dataHome: String
    public let uid: uid_t

    public init(dataHome: String? = nil, uid: uid_t = getuid()) {
        let env = ProcessInfo.processInfo.environment
        let home = env["HOME"] ?? NSHomeDirectory()
        // A relative XDG_DATA_HOME is invalid by the Base Directory spec: ignored.
        let xdg = env["XDG_DATA_HOME"].flatMap { $0.hasPrefix("/") ? $0 : nil }
        self.dataHome = dataHome ?? xdg ?? home + "/.local/share"
        self.uid = uid
    }

    public var homeTrash: String { dataHome + "/Trash" }

    /// The trash can an item goes to, and the folder its Path is written
    /// from (nil: written whole, the home trash's way).
    public func can(for path: String) throws -> (trash: String, topdir: String?) {
        var st = stat()
        guard lstat(path, &st) == 0 else { throw HostTrashError("\(path): \(String(cString: strerror(errno)))") }
        if Self.device(nearest: homeTrash) == st.st_dev { return (homeTrash, nil) }
        let top = Self.topdir(of: path, device: st.st_dev)
        // The administrator's .Trash: a real folder with the sticky bit, in
        // which each user has a folder by their uid.
        let shared = top == "/" ? "/.Trash" : top + "/.Trash"
        var t = stat()
        if lstat(shared, &t) == 0, (t.st_mode & mode_t(S_IFMT)) == mode_t(S_IFDIR), (t.st_mode & mode_t(S_ISVTX)) != 0 {
            let mine = shared + "/\(uid)"
            if Self.ownFolder(mine, uid: uid) { return (mine, top) }
        }
        let own = (top == "/" ? "" : top) + "/.Trash-\(uid)"
        if Self.ownFolder(own, uid: uid) { return (own, top) }
        throw HostTrashError("there is no Trash on the volume at \(top) (\(own) could not be made)")
    }

    /// The item at path moved to the Trash; returns its path there.
    @discardableResult
    public func trash(_ path: String, now: Date = Date()) throws -> String {
        let path = Self.absolute(path)
        let (can, topdir) = try can(for: path)
        let files = can + "/files", info = can + "/info"
        // The data folder too, the first time (0700, as the Base Directory
        // specification has it).
        if topdir == nil {
            try? FileManager.default.createDirectory(atPath: dataHome, withIntermediateDirectories: true,
                                                     attributes: [.posixPermissions: 0o700])
        }
        for folder in [can, files, info] {
            if mkdir(folder, 0o700) != 0 && errno != EEXIST {
                throw HostTrashError("\(folder) could not be made: \(String(cString: strerror(errno)))")
            }
        }
        // Path: from the volume's top folder in its own trash, else whole.
        var original = path
        if let topdir {
            let prefix = topdir == "/" ? "/" : topdir + "/"
            if path.hasPrefix(prefix) { original = String(path.dropFirst(prefix.count)) }
        }
        let record = "[Trash Info]\nPath=\(Self.escape(original))\nDeletionDate=\(Self.date(now))\n"
        let name = (path as NSString).lastPathComponent
        // A sidecar ("._NAME") goes under its file's name in the Trash when
        // its file went there first, so the pair stays a pair.
        var candidates: [String] = []
        if name.hasPrefix("._"), name.count > 2 {
            let dir = (original as NSString).deletingLastPathComponent
            let file = (dir.isEmpty ? "" : dir + "/") + String(name.dropFirst(2))
            if let paired = Self.trashedName(of: file, info: info) { candidates.append("._" + paired) }
        }
        candidates += (1...10_000).map { Self.name(name, $0) }
        for candidate in candidates {
            let infoPath = info + "/" + candidate + ".trashinfo"
            let filePath = files + "/" + candidate
            var st = stat()
            if lstat(filePath, &st) == 0 { continue }
            let fd = open(infoPath, O_WRONLY | O_CREAT | O_EXCL, 0o600)
            if fd < 0 {
                if errno == EEXIST { continue }
                throw HostTrashError("\(infoPath) could not be made: \(String(cString: strerror(errno)))")
            }
            let bytes = Array(record.utf8)
            let wrote = bytes.withUnsafeBytes { write(fd, $0.baseAddress, $0.count) }
            close(fd)
            guard wrote == bytes.count else {
                unlink(infoPath)
                throw HostTrashError("\(infoPath) could not be written")
            }
            if rename(path, filePath) != 0 {
                let why = String(cString: strerror(errno))
                unlink(infoPath)
                throw HostTrashError("\(path) could not be moved to the Trash: \(why)")
            }
            return filePath
        }
        throw HostTrashError("the Trash has too many items named \(name)")
    }

    /// The name in a trash can's info folder of what was at original (its
    /// Path as written), the latest if several.
    static func trashedName(of original: String, info: String) -> String? {
        let want = "Path=" + escape(original)
        let base = (original as NSString).lastPathComponent
        var best: (name: String, date: String)?
        for i in (try? FileManager.default.contentsOfDirectory(atPath: info)) ?? []
        where i.hasPrefix(base) && i.hasSuffix(".trashinfo") {
            guard let text = try? String(contentsOfFile: info + "/" + i, encoding: .utf8) else { continue }
            let lines = text.split(separator: "\n")
            guard lines.contains(where: { $0 == want }) else { continue }
            let date = lines.first { $0.hasPrefix("DeletionDate=") }.map(String.init) ?? ""
            let name = String(i.dropLast(".trashinfo".count))
            if best == nil || date >= best!.date { best = (name, date) }
        }
        return best?.name
    }

    /// The n-th name tried for an item: its own, then "Name.2.ext" and on.
    static func name(_ name: String, _ n: Int) -> String {
        guard n > 1 else { return name }
        let ext = (name as NSString).pathExtension
        let stem = ext.isEmpty || name.hasPrefix(".") && !name.dropFirst().contains(".")
            ? name : (name as NSString).deletingPathExtension
        return stem == name ? "\(name).\(n)" : "\(stem).\(n).\(ext)"
    }

    /// Path's value: the file system's bytes, escaped as in URLs (RFC 2396),
    /// the slashes kept.
    static func escape(_ s: String) -> String {
        let keep = Set("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~/".utf8)
        var out = ""
        for b in s.utf8 {
            if keep.contains(b) { out.append(Character(UnicodeScalar(b))) } else { out += String(format: "%%%02X", b) }
        }
        return out
    }

    /// DeletionDate's value: YYYY-MM-DDThh:mm:ss in local time.
    static func date(_ d: Date) -> String {
        var t = time_t(d.timeIntervalSince1970)
        var tmv = tm()
        localtime_r(&t, &tmv)
        var buf = [UInt8](repeating: 0, count: 32)
        let n = buf.withUnsafeMutableBufferPointer { b in
            b.baseAddress!.withMemoryRebound(to: CChar.self, capacity: b.count) { strftime($0, b.count, "%Y-%m-%dT%H:%M:%S", &tmv) }
        }
        return String(decoding: buf.prefix(n), as: UTF8.self)
    }

    /// The path whole, its . and .. taken out (its links left as they are).
    static func absolute(_ path: String) -> String {
        URL(fileURLWithPath: path).standardized.path
    }

    /// The device of path, or of the nearest folder above it that is there.
    static func device(nearest path: String) -> dev_t? {
        var p = path
        while true {
            var st = stat()
            if stat(p, &st) == 0 { return st.st_dev }
            let up = (p as NSString).deletingLastPathComponent
            if up == p || up.isEmpty { return nil }
            p = up
        }
    }

    /// The top folder of the filesystem path is on: the highest folder
    /// above it on the same device.
    static func topdir(of path: String, device: dev_t) -> String {
        var dir = (path as NSString).deletingLastPathComponent
        if dir.isEmpty { dir = "/" }
        while dir != "/" {
            let up = (dir as NSString).deletingLastPathComponent
            var st = stat()
            guard stat(up.isEmpty ? "/" : up, &st) == 0, st.st_dev == device else { break }
            dir = up.isEmpty ? "/" : up
        }
        return dir
    }

    /// A folder of the user's own (made, 0700, if it isn't there): a
    /// folder, not a link, theirs.
    static func ownFolder(_ path: String, uid: uid_t) -> Bool {
        var st = stat()
        if lstat(path, &st) != 0 {
            guard mkdir(path, 0o700) == 0, lstat(path, &st) == 0 else { return false }
        }
        return (st.st_mode & mode_t(S_IFMT)) == mode_t(S_IFDIR) && st.st_uid == uid
    }
}
