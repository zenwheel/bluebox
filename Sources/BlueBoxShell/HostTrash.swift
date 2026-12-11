// Moving one item to the host's Trash, for the Blue Box Browser
// (ClassicFileOps.moveToTrash takes this as its trash step): macOS's own
// (FileManager.trashItem), and on Linux the freedesktop.org Trash in its
// simplest form: the home Trash ($XDG_DATA_HOME/Trash) only, the item
// renamed into Trash/files under a free name with its .trashinfo (where it
// came from, when) in Trash/info, so the desktop's file manager lists and
// restores it too.  Items on other volumes are copied there and the
// originals removed (the specification's $topdir/.Trash-$uid is not used).
// The linuxcmds branch has a fuller helper: point HostTrash.move at it once
// both are in.

import ClassicFiles
import Foundation

enum HostTrash {
    /// Move the item to the Trash; where it is now.
    static func move(_ url: URL) throws -> URL {
        #if os(macOS)
        var out: NSURL?
        try FileManager.default.trashItem(at: url, resultingItemURL: &out)
        return (out as URL?) ?? url
        #else
        return try move(url, root: root)
        #endif
    }

    /// The home Trash: $XDG_DATA_HOME/Trash, else ~/.local/share/Trash.
    static var root: String {
        let env = ProcessInfo.processInfo.environment
        let home = env["HOME"] ?? FileManager.default.homeDirectoryForCurrentUser.path
        let data = env["XDG_DATA_HOME"].flatMap { $0.isEmpty ? nil : $0 } ?? home + "/.local/share"
        return data + "/Trash"
    }

    /// Where trashed items are (the browser's Trash place).
    static var files: String { root + "/files" }

    /// The freedesktop.org Trash at root (a test's own, or the home Trash).
    static func move(_ url: URL, root: String) throws -> URL {
        let fm = FileManager.default
        let files = root + "/files", info = root + "/info"
        try fm.createDirectory(atPath: files, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        try fm.createDirectory(atPath: info, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        let src = url.standardizedFileURL.path
        let name = (src as NSString).lastPathComponent
        // A sidecar takes its file's name in the Trash, when its file went first.
        var candidates: [String] = []
        if name.hasPrefix("._"), let file = trashedName(of: (src as NSString).deletingLastPathComponent + "/"
                                                           + String(name.dropFirst(2)), root: root) {
            candidates.append("._" + file)
        }
        let ext = (name as NSString).pathExtension
        let base = ext.isEmpty || ext.count > 5 || name.hasPrefix(".") ? name : (name as NSString).deletingPathExtension
        let suffix = base == name ? "" : "." + ext
        for n in 1...10_000 { candidates.append(n == 1 ? name : "\(base).\(n)\(suffix)") }
        for candidate in candidates {
            // The .trashinfo made first, alone (O_EXCL), claims the name.
            let infoPath = info + "/" + candidate + ".trashinfo"
            guard !fm.fileExists(atPath: files + "/" + candidate) else { continue }
            let fd = open(infoPath, O_WRONLY | O_CREAT | O_EXCL, 0o600)
            guard fd >= 0 else { continue }
            let text = "[Trash Info]\nPath=\(escaped(src))\nDeletionDate=\(deletionDate())\n"
            _ = text.withCString { write(fd, $0, strlen($0)) }
            close(fd)
            let dest = files + "/" + candidate
            do {
                if rename(src, dest) != 0 {
                    // Another volume: copied, then the original removed.
                    guard errno == EXDEV else { throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
                    try fm.copyItem(atPath: src, toPath: dest)
                    try fm.removeItem(atPath: src)
                }
            } catch {
                unlink(infoPath)
                throw error
            }
            return URL(fileURLWithPath: dest)
        }
        throw CocoaError(.fileWriteFileExists)
    }

    /// The name in the Trash of what was at path, the latest if several.
    private static func trashedName(of path: String, root: String) -> String? {
        let want = "Path=" + escaped(path)
        let base = (path as NSString).lastPathComponent
        let infos = directoryEntries(root + "/info").map(\.name)
        var best: (name: String, date: String)?
        for i in infos where i.hasPrefix(base) && i.hasSuffix(".trashinfo") {
            guard let text = try? String(contentsOfFile: root + "/info/" + i, encoding: .utf8),
                  text.split(separator: "\n").contains(where: { $0 == want }) else { continue }
            let date = text.split(separator: "\n").first { $0.hasPrefix("DeletionDate=") }.map(String.init) ?? ""
            let name = String(i.dropLast(".trashinfo".count))
            if best == nil || date >= best!.date { best = (name, date) }
        }
        return best?.name
    }

    /// Each .trashinfo whose item has left the Trash (emptied, put back)
    /// removed.
    static func tidy(root: String = root) {
        // (directoryEntries: macOS's FileManager leaves out "._" names.)
        for i in directoryEntries(root + "/info").map(\.name) where i.hasSuffix(".trashinfo") {
            let file = root + "/files/" + String(i.dropLast(".trashinfo".count))
            var st = stat()
            if lstat(file, &st) != 0 { unlink(root + "/info/" + i) }
        }
    }

    /// A path as the specification writes it: escaped as a URI's path.
    private static func escaped(_ path: String) -> String {
        var allowed = CharacterSet.urlPathAllowed
        allowed.remove(charactersIn: "%;?#[]")
        return path.addingPercentEncoding(withAllowedCharacters: allowed) ?? path
    }

    private static func deletionDate() -> String {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd'T'HH:mm:ss"
        return f.string(from: Date())
    }
}
