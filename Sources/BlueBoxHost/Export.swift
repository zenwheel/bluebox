// Exported applications (bluebox export): a classic program as a macOS
// application that stands on its own, with its own copy of Blue Box, the
// program's folder and the System Folder items a run uses, so it can be
// copied to another Mac that has no Blue Box.
//
// The bundle stays as it was signed: nothing is written into it.  On first
// launch the program's folder (and the fonts, extensions and theme it
// carries) is copied from Contents/Resources into the application's own
// folder in Application Support, named by its bundle identifier, and the
// program runs from there: its preferences, saved games and the files it
// changes in place all land there, as does the classic disk (Macintosh HD).
//
// In the bundle the AppleDouble sidecars ("._Name", the resource forks and
// Finder information) are kept under another name, ".ad_Name": the Finder,
// Archive Utility and ditto treat "._" files as macOS's own metadata when a
// copy of the application is zipped or unzipped, and would fold them into
// extended attributes, breaking both the signature and the program.
//
// With an image (`--as-image`) the program's folder is carried as one file
// instead, a bare HFS volume (Contents/Resources/Program.hfs) holding every
// fork and the Finder's information of every file, so nothing but a byte
// copy of one file can separate a fork from its file.  The run opens it as
// a disk and copies what the program's folder needs to Application Support,
// as it mounts any disk image (the File Manager works on host folders); the
// image itself is only read.

import CCore
import Foundation
import ForkStore

public enum ExportBundle {
    /// The Info.plist key holding what the exported program is and how it runs
    /// (a dictionary: the ExportInfo keys).
    public static let infoKey = "BlueBoxExport"
    /// The program's folder, in Contents/Resources and in Application Support.
    public static let programFolder = "Program"
    /// System Folder items carried along, in Contents/Resources/System Folder.
    public static let systemFolder = "System Folder"
    /// What a run opens from the System Folder: the fonts (every run opens
    /// them), shared libraries and plug-ins, and the Apple menu's items.
    /// Not Preferences: they are the user's own, and the program makes new ones.
    public static let carriedSystemFolders = ["Fonts", "Extensions", "Apple Menu Items"]
    /// A theme the program's appearance setting names, with its sound sets.
    public static let themesFolder = "Themes"
    /// The program's folder as an HFS volume image, in Contents/Resources.
    public static let imageFile = "Program.hfs"
    /// In Application Support: the export the files there came from.
    public static let stampFile = ".export-stamp"

    /// Files not carried: the import's note of where the program came from
    /// (a path on this Mac), and the Finder's window settings.
    static let leftOut: Set<String> = [".classic-source", ".DS_Store"]
    static let sidecarPrefix = "._"
    static let packedPrefix = ".ad_"

    /// A bundle identifier from the program's creator code and name, e.g.
    /// local.bluebox.export.ttxt.teachtext; characters a bundle identifier
    /// can't hold become hex (a creator) or hyphens (a name).
    public static func bundleIdentifier(creator: UInt32, name: String) -> String {
        var code = ""
        if creator != 0 && creator != 0x3F3F_3F3F {
            for shift in stride(from: 24, through: 0, by: -8) {
                let b = UInt8((creator >> UInt32(shift)) & 0xFF)
                if (b >= 0x30 && b <= 0x39) || (b >= 0x41 && b <= 0x5A) || (b >= 0x61 && b <= 0x7A) {
                    code.append(Character(UnicodeScalar(b)))
                } else {
                    code += "-" + String(format: "%02x", b)
                }
            }
        }
        var slug = ""
        for scalar in name.lowercased().unicodeScalars {
            if scalar.isASCII, CharacterSet.alphanumerics.contains(scalar) {
                slug.unicodeScalars.append(scalar)
            } else if !slug.isEmpty && !slug.hasSuffix("-") {
                slug += "-"
            }
        }
        while slug.hasSuffix("-") { slug.removeLast() }
        if slug.isEmpty { slug = "program" }
        return "local.bluebox.export." + (code.isEmpty ? "" : code + ".") + slug
    }

    /// The exported application's own folder: everything it writes.
    public static func supportFolder(home: String, bundleIdentifier: String) -> String {
        home + "/Library/Application Support/" + bundleIdentifier
    }

    /// Its JIT translations.
    public static func cacheFolder(home: String, bundleIdentifier: String) -> String {
        home + "/Library/Caches/" + bundleIdentifier
    }

    // MARK: - Packing

    /// Copy a folder (or one file and its sidecar) into the bundle as `dest`:
    /// resource forks macOS keeps with a file (extended attributes) become
    /// sidecars first, and sidecars are renamed so a zip keeps them as files.
    public static func pack(_ source: String, to dest: String) throws {
        let fm = FileManager.default
        try fm.createDirectory(atPath: (dest as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        if !fm.fileExists(atPath: source) && fm.fileExists(atPath: sidecar(source)) {
            // A program with an empty data fork may be its sidecar alone.
            _ = fm.createFile(atPath: dest, contents: nil)
        } else {
            try fm.copyItem(atPath: source, toPath: dest)
        }
        var isDir: ObjCBool = false
        if fm.fileExists(atPath: dest, isDirectory: &isDir), !isDir.boolValue {
            let side = sidecar(source)
            if fm.fileExists(atPath: side) { try fm.copyItem(atPath: side, toPath: sidecar(dest)) }
            try nativeForksToSidecar(dest)
            try renameSidecar(in: (dest as NSString).deletingLastPathComponent, name: (dest as NSString).lastPathComponent)
            return
        }
        for rel in try fm.subpathsOfDirectory(atPath: dest) {
            let name = (rel as NSString).lastPathComponent
            if leftOut.contains(name) || leadsOutside(rel, in: dest) {
                try fm.removeItem(atPath: (dest as NSString).appendingPathComponent(rel))
                continue
            }
            guard !name.hasPrefix(sidecarPrefix) else { continue }
            try nativeForksToSidecar((dest as NSString).appendingPathComponent(rel))
        }
        // Deepest first, so a folder is renamed after what is in it.
        for rel in try fm.subpathsOfDirectory(atPath: dest).sorted(by: { $0.count > $1.count }) {
            let path = (dest as NSString).appendingPathComponent(rel)
            let name = (path as NSString).lastPathComponent
            if name.hasPrefix(sidecarPrefix) {
                try renameSidecar(in: (path as NSString).deletingLastPathComponent, name: String(name.dropFirst(2)))
            }
        }
    }

    /// Whether `rel` in `folder` is a symbolic link to nothing in `folder`: to
    /// nothing at all once copied, or out of it (as the Apple Menu Items
    /// folder's Scripts, a link to ../Scripts, which a run makes again).
    /// codesign and xattr refuse a link to nothing, and a bundle can't point
    /// out of itself.
    static func leadsOutside(_ rel: String, in folder: String) -> Bool {
        let path = (folder as NSString).appendingPathComponent(rel)
        guard let to = try? FileManager.default.destinationOfSymbolicLink(atPath: path) else { return false }
        let target = to.hasPrefix("/") ? to : ((path as NSString).deletingLastPathComponent as NSString).appendingPathComponent(to)
        let resolved = URL(fileURLWithPath: target).standardizedFileURL.resolvingSymlinksInPath().path
        let root = URL(fileURLWithPath: folder).standardizedFileURL.resolvingSymlinksInPath().path
        return !resolved.hasPrefix(root + "/") || !FileManager.default.fileExists(atPath: resolved)
    }

    /// The sidecar of a file in the program's folder ("._Name").
    static func sidecar(_ path: String) -> String {
        ((path as NSString).deletingLastPathComponent as NSString)
            .appendingPathComponent(sidecarPrefix + (path as NSString).lastPathComponent)
    }

    private static func renameSidecar(in dir: String, name: String) throws {
        let from = (dir as NSString).appendingPathComponent(sidecarPrefix + name)
        guard FileManager.default.fileExists(atPath: from) else { return }
        try FileManager.default.moveItem(atPath: from, toPath: (dir as NSString).appendingPathComponent(packedPrefix + name))
    }

    /// A file whose resource fork or Finder information is in its extended
    /// attributes (as copies made by the Finder have them), and no sidecar:
    /// the sidecar is written from them, since the bundle keeps no
    /// extended attributes (codesign refuses them).
    private static func nativeForksToSidecar(_ path: String) throws {
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: path, isDirectory: &isDir), !isDir.boolValue,
              !fm.fileExists(atPath: sidecar(path)), appledouble_has_native(path) else { return }
        var mf = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        guard appledouble_read(path, &mf, &err, err.count) else { return }
        defer { mac_file_free(&mf) }
        guard appledouble_write(path, &mf, &err, err.count) else {
            throw ExportError("cannot write the resource fork of \(path): \(String(decoding: err.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self))")
        }
    }

    /// Copy a packed folder into place, sidecars under their own names
    /// again, adding only what isn't there yet: a file the program has
    /// changed (or one the user put there) is kept.  Returns how many
    /// files were copied.
    @discardableResult
    public static func unpack(_ packed: String, to dest: String) throws -> Int {
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: packed, isDirectory: &isDir) else { return 0 }
        if !isDir.boolValue {
            return try copyMissing(packed, to: dest)
        }
        try fm.createDirectory(atPath: dest, withIntermediateDirectories: true)
        var copied = 0
        for rel in try fm.subpathsOfDirectory(atPath: packed).sorted() {
            let from = (packed as NSString).appendingPathComponent(rel)
            let parts = rel.split(separator: "/", omittingEmptySubsequences: false).map(String.init)
            let to = parts.map(unpackedName).reduce(dest) { ($0 as NSString).appendingPathComponent($1) }
            guard fm.fileExists(atPath: from, isDirectory: &isDir) else { continue }
            if isDir.boolValue {
                try fm.createDirectory(atPath: to, withIntermediateDirectories: true)
            } else {
                copied += try copyMissing(from, to: to)
            }
        }
        return copied
    }

    private static func unpackedName(_ name: String) -> String {
        name.hasPrefix(packedPrefix) ? sidecarPrefix + name.dropFirst(packedPrefix.count) : name
    }

    private static func copyMissing(_ from: String, to: String) throws -> Int {
        let fm = FileManager.default
        guard !fm.fileExists(atPath: to) else { return 0 }
        try fm.createDirectory(atPath: (to as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        try fm.copyItem(atPath: from, toPath: to)
        // Writable, though the bundle's copy may not be.
        if let mode = (try? fm.attributesOfItem(atPath: to))?[.posixPermissions] as? Int {
            try? fm.setAttributes([.posixPermissions: mode | 0o200], ofItemAtPath: to)
        }
        return 1
    }


    // MARK: - The program as a disk image

    private static func cMessage(_ buffer: [CChar]) -> String {
        String(decoding: buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
    }

    /// What an image holds: its files and folders and its size in bytes.
    public struct ImageSummary: Equatable, Sendable {
        public var entries: Int
        public var bytes: Int
    }

    /// The folder (or the one file, with its sidecar) as an HFS volume
    /// image written to `dest`: both forks and the Finder's information of
    /// every file inside it, folders as folders.  `volume` is the disk's
    /// name.  Fails for a name longer than a classic disk's 31 characters
    /// and for more than HFS's 2 GB.
    @discardableResult
    public static func packImage(_ source: String, to dest: String, volume: String) throws -> ImageSummary {
        let fm = FileManager.default
        var isDir: ObjCBool = false
        if fm.fileExists(atPath: source, isDirectory: &isDir), isDir.boolValue {
            return try packImage(folder: source, to: dest, volume: volume)
        }
        // One file (or a sidecar alone): a folder of its own to walk.
        try fm.createDirectory(atPath: (dest as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        let tmp = (dest as NSString).deletingLastPathComponent + "/.image-\(UUID().uuidString)"
        try fm.createDirectory(atPath: tmp, withIntermediateDirectories: true)
        defer { try? fm.removeItem(atPath: tmp) }
        let name = (source as NSString).lastPathComponent
        if fm.fileExists(atPath: source) { try fm.copyItem(atPath: source, toPath: tmp + "/" + name) }
        if fm.fileExists(atPath: sidecar(source)) { try fm.copyItem(atPath: sidecar(source), toPath: tmp + "/._" + name) }
        return try packImage(folder: tmp, to: dest, volume: volume)
    }

    private static func packImage(folder root: String, to dest: String, volume: String) throws -> ImageSummary {
        var image: UnsafeMutablePointer<UInt8>?
        var length = 0
        var files = 0
        var err = [CChar](repeating: 0, count: 256)
        guard hfs_pack_folder(root, volume, &image, &length, &files, &err, err.count), let image else {
            throw ExportError("cannot make a disk image: \(cMessage(err))")
        }
        defer { bb_free(image) }
        try FileManager.default.createDirectory(atPath: (dest as NSString).deletingLastPathComponent,
                                                withIntermediateDirectories: true)
        try Data(bytes: image, count: length).write(to: URL(fileURLWithPath: dest))
        return ImageSummary(entries: files, bytes: length)
    }

    /// Whether a file is an HFS volume image the run can open, and how
    /// many files and folders it holds.
    public static func inspectImage(_ path: String) -> ImageSummary? {
        guard let data = try? Data(contentsOf: URL(fileURLWithPath: path), options: .alwaysMapped) else { return nil }
        return data.withUnsafeBytes { raw -> ImageSummary? in
            guard let base = raw.bindMemory(to: UInt8.self).baseAddress else { return nil }
            var err = [CChar](repeating: 0, count: 256)
            guard let v = hfs_open(base, raw.count, &err, err.count) else { return nil }
            defer { hfs_close(v) }
            var list: UnsafeMutablePointer<hfs_entry>?
            var n = 0
            guard hfs_list(v, &list, &n, &err, err.count), let list else { return nil }
            defer { bb_free(list) }
            // (the root folder, ID 2, is the disk itself)
            return ImageSummary(entries: UnsafeBufferPointer(start: list, count: n).filter { $0.cnid != 2 }.count,
                                bytes: raw.count)
        }
    }

    /// Copy what an image holds into `dest`, adding only what isn't there
    /// yet (as `unpack` does for a folder).  Returns how many files were
    /// copied.  The files are made in a folder of their own beside `dest`
    /// first, so a run stopped half way leaves nothing half-written.
    @discardableResult
    public static func unpackImage(_ image: String, to dest: String) throws -> Int {
        let fm = FileManager.default
        guard let data = try? Data(contentsOf: URL(fileURLWithPath: image), options: .alwaysMapped) else {
            throw ExportError("cannot read the disk image \(image)")
        }
        try fm.createDirectory(atPath: (dest as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        let tmp = (dest as NSString).deletingLastPathComponent + "/.unpack-\(UUID().uuidString)"
        try fm.createDirectory(atPath: tmp, withIntermediateDirectories: true)
        defer { try? fm.removeItem(atPath: tmp) }
        var failure: String?
        data.withUnsafeBytes { raw in
            guard let base = raw.bindMemory(to: UInt8.self).baseAddress else { failure = "the disk image is empty"; return }
            var err = [CChar](repeating: 0, count: 256)
            guard let v = hfs_open(base, raw.count, &err, err.count) else {
                failure = cMessage(err)
                return
            }
            defer { hfs_close(v) }
            if !hfs_extract(v, tmp, nil, nil, nil, &err, err.count) { failure = cMessage(err) }
        }
        if let failure { throw ExportError("cannot open the disk image \(image): \(failure)") }
        return try unpack(tmp, to: dest)
    }

    /// Before a run: the program's folder, the System Folder items and the
    /// themes from the bundle's Resources into the application's folder in
    /// Application Support (`support`), once for each export (`stamp`), and
    /// again if the program's file has gone.  `program` is the program's
    /// path inside the Program folder; `image` (a file in Resources) holds
    /// the folder instead, its files going to the folder `imageFolder` names
    /// in the Program folder (none: the Program folder itself).  Returns the
    /// program's path there.
    @discardableResult
    public static func prepare(resources: String, support: String, program: String, stamp: String,
                               image: String? = nil, imageFolder: String = "") throws -> String {
        let fm = FileManager.default
        let app = support + "/" + programFolder + "/" + program
        let stampPath = support + "/" + stampFile
        if fm.fileExists(atPath: app),
           let kept = fm.contents(atPath: stampPath), String(decoding: kept, as: UTF8.self) == stamp {
            return app
        }
        try fm.createDirectory(atPath: support, withIntermediateDirectories: true)
        if let image {
            // The disk image's files, in the folder its disk was made from.
            let into = support + "/" + programFolder + (imageFolder.isEmpty ? "" : "/" + imageFolder)
            try unpackImage(resources + "/" + image, to: into)
        } else {
            try unpack(resources + "/" + programFolder, to: support + "/" + programFolder)
        }
        for folder in carriedSystemFolders {
            try unpack(resources + "/" + systemFolder + "/" + folder, to: support + "/Macintosh HD/System Folder/" + folder)
        }
        try unpack(resources + "/" + themesFolder, to: support + "/" + themesFolder)
        try Data(stamp.utf8).write(to: URL(fileURLWithPath: stampPath))
        return app
    }
}

// MARK: - Standing alone

extension ExportBundle {
    /// Where a library may be loaded from on any Mac: the system's own.
    static func isSystemPath(_ path: String) -> Bool {
        path.hasPrefix("/usr/lib/") || path.hasPrefix("/System/")
    }

    static let lcRpath: UInt32 = 0x8000_001C
    /// LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB, LC_REEXPORT_DYLIB, LC_LAZY_LOAD_DYLIB, LC_LOAD_UPWARD_DYLIB.
    static let lcDylibs: Set<UInt32> = [0xC, 0x8000_0018, 0x8000_001F, 0x20, 0x8000_0023]
    /// What an absolute search path outside the system becomes: the
    /// bundle's own Frameworks folder, or (where that doesn't fit) the
    /// executable's folder.
    static let rpathInside = ["@executable_path/../Frameworks", "@loader_path"]

    /// The 64-bit Mach-O images in an executable (one, or each of a
    /// universal file's), as offsets into it.
    public static func machImages(_ bytes: [UInt8]) -> [Int] {
        func be32(_ at: Int) -> UInt32 {
            at + 4 <= bytes.count ? bytes[at..<at + 4].reduce(0) { $0 << 8 | UInt32($1) } : 0
        }
        func le32(_ at: Int) -> UInt32 {
            at + 4 <= bytes.count ? bytes[at..<at + 4].reversed().reduce(0) { $0 << 8 | UInt32($1) } : 0
        }
        if le32(0) == 0xFEED_FACF { return [0] }
        guard be32(0) == 0xCAFE_BABE else { return [] }
        var out: [Int] = []
        for i in 0..<Int(min(be32(4), 64)) {
            let off = Int(be32(8 + i * 20 + 8))
            if le32(off) == 0xFEED_FACF { out.append(off) }
        }
        return out
    }

    /// Each load command of an image: its command, offset and size.
    public static func loadCommands(_ bytes: [UInt8], image: Int) -> [(cmd: UInt32, at: Int, size: Int)] {
        func le32(_ at: Int) -> UInt32 {
            at + 4 <= bytes.count ? bytes[at..<at + 4].reversed().reduce(0) { $0 << 8 | UInt32($1) } : 0
        }
        var out: [(UInt32, Int, Int)] = []
        var at = image + 32
        let end = at + Int(le32(image + 20))
        for _ in 0..<le32(image + 16) {
            let size = Int(le32(at + 4))
            guard size >= 8, at + size <= min(end, bytes.count) else { break }
            out.append((le32(at), at, size))
            at += size
        }
        return out
    }

    /// The string a load command holds at the offset its third word gives.
    public static func commandString(_ bytes: [UInt8], at: Int, size: Int) -> String? {
        let off = Int(bytes[at + 8..<at + 12].reversed().reduce(0) { $0 << 8 | UInt32($1) })
        guard off >= 12, off < size else { return nil }
        let s = bytes[at + off..<at + size].prefix { $0 != 0 }
        return String(decoding: s, as: UTF8.self)
    }

    /// The executable's search paths for libraries (LC_RPATH) that name a
    /// folder of this Mac outside the system's (the toolchain's, where
    /// the build found Swift's libraries) made the bundle's own, in place,
    /// so the copy refers to nothing outside itself.  Before signing.
    /// Returns the paths replaced.
    @discardableResult
    public static func keepSearchPathsInside(executable: String) throws -> [String] {
        let url = URL(fileURLWithPath: executable)
        var bytes = [UInt8](try Data(contentsOf: url))
        var replaced: [String] = []
        for image in machImages(bytes) {
            for c in loadCommands(bytes, image: image) where c.cmd == lcRpath {
                guard let path = commandString(bytes, at: c.at, size: c.size),
                      path.hasPrefix("/"), !isSystemPath(path) else { continue }
                let off = Int(bytes[c.at + 8..<c.at + 12].reversed().reduce(0) { $0 << 8 | UInt32($1) })
                guard let inside = rpathInside.first(where: { $0.utf8.count < c.size - off }) else { continue }
                for i in c.at + off..<c.at + c.size { bytes[i] = 0 }
                for (i, b) in inside.utf8.enumerated() { bytes[c.at + off + i] = b }
                replaced.append(path)
            }
        }
        if !replaced.isEmpty { try Data(bytes).write(to: url) }
        return replaced
    }

    /// What a bundle refers to outside itself, for a Mac without Blue Box
    /// (or without whatever it names) to lack: libraries and search paths
    /// of its executables that aren't the system's, absolute paths in its
    /// Info.plist, and symbolic links that lead out of it.
    public static func outsideReferences(bundle: String) -> [String] {
        let fm = FileManager.default
        let root = (bundle as NSString).standardizingPath
        var out: [String] = []
        func outside(_ path: String) -> Bool {
            path.hasPrefix("/") && !isSystemPath(path) && path != root && !path.hasPrefix(root + "/")
        }
        for rel in (try? fm.subpathsOfDirectory(atPath: root)) ?? [] {
            let path = root + "/" + rel
            if let dest = try? fm.destinationOfSymbolicLink(atPath: path) {
                let target = dest.hasPrefix("/") ? dest
                    : (((path as NSString).deletingLastPathComponent as NSString).appendingPathComponent(dest) as NSString).standardizingPath
                if outside(target) { out.append("\(rel): a link to \(dest)") }
                continue
            }
            guard fm.isExecutableFile(atPath: path),
                  let data = fm.contents(atPath: path), data.count > 32 else { continue }
            let bytes = [UInt8](data)
            for image in machImages(bytes) {
                for c in loadCommands(bytes, image: image) where c.cmd == lcRpath || lcDylibs.contains(c.cmd) {
                    guard let s = commandString(bytes, at: c.at, size: c.size), outside(s) else { continue }
                    let what = c.cmd == lcRpath ? "searches for libraries in" : "loads"
                    let line = "\(rel): \(what) \(s)"
                    if !out.contains(line) { out.append(line) }
                }
            }
        }
        if let plist = fm.contents(atPath: root + "/Contents/Info.plist"),
           let info = (try? PropertyListSerialization.propertyList(from: plist, format: nil)) as? [String: Any] {
            func walk(_ v: Any, _ key: String) {
                if let s = v as? String, outside(s) { out.append("Info.plist \(key): \(s)") }
                if let a = v as? [Any] { a.forEach { walk($0, key) } }
                if let d = v as? [String: Any] { d.forEach { walk($0.value, key + "." + $0.key) } }
            }
            info.forEach { walk($0.value, $0.key) }
            // A program carried as a disk image: the image is inside, and is
            // one the run can open (a damaged or missing one would send the
            // run looking for the program elsewhere).
            if let export = info[ExportBundle.infoKey] as? [String: Any],
               let image = export[ExportInfo.image] as? String {
                let path = root + "/Contents/Resources/" + image
                if image.hasPrefix("/") || image.contains("..") || ExportBundle.inspectImage(path) == nil {
                    out.append("Info.plist \(ExportBundle.infoKey).\(ExportInfo.image): \(image) is not a disk image inside the bundle")
                }
            }
        }
        return out
    }
}

/// The keys of the Info.plist's BlueBoxExport dictionary.
public enum ExportInfo {
    /// The program, a path inside the Program folder.
    public static let program = "Program"
    /// "run", or "screensaver" for an After Dark module.
    public static let command = "Command"
    /// Options it runs with (e.g. --background).
    public static let options = "Options"
    /// Its settings (AppSettings, as a property list), the bundle's defaults.
    public static let settings = "Settings"
    /// A new value for each export, so a newer one's files are added.
    public static let stamp = "Stamp"
    /// The Blue Box it carries.
    public static let version = "BlueBoxVersion"
    /// The program's folder as a disk image (a file in Resources), when it is carried so.
    public static let image = "Image"
    /// The folder its files go to in Application Support's Program folder (empty: it itself).
    public static let imageFolder = "ImageFolder"
}

public struct ExportError: Error, CustomStringConvertible {
    public let description: String
    public init(_ description: String) { self.description = description }
}

// MARK: - Signing

/// Apple's tools for notarizing, found without the Command Line Tools
/// installer ever being asked to appear.
public struct NotaryTools: Equatable, Sendable {
    /// The developer directory (xcode-select -p), for DEVELOPER_DIR.
    public var developerDir: String
    public var notarytool: String
    public var stapler: String
    public init(developerDir: String, notarytool: String, stapler: String) {
        self.developerDir = developerDir
        self.notarytool = notarytool
        self.stapler = stapler
    }
}

/// How an export can be signed on this Mac.
public struct SigningChoices: Equatable, Sendable {
    /// Ad hoc (codesign is on every Mac): runs on this Mac, and on another
    /// once the Gatekeeper warning is answered.
    public var adHoc = true
    /// The keychain's "Developer ID Application" identities, by name.
    public var developerIDs: [String] = []
    /// Notarizing and stapling, when the tools are there.
    public var notary: NotaryTools?
    /// Why notarizing is not offered, and how to make it possible.
    public var notaryNote: String? {
        if notary == nil { return ExportSigning.toolsNote }
        if developerIDs.isEmpty { return ExportSigning.developerIDNote }
        return nil
    }
    public var canNotarize: Bool { notary != nil && !developerIDs.isEmpty }
    public init(developerIDs: [String] = [], notary: NotaryTools? = nil) {
        self.developerIDs = developerIDs
        self.notary = notary
    }
}

public enum ExportSigning {
    /// Runs a tool and gives its status and output (standard output and
    /// error), or nil when it can't be started.
    public typealias Runner = (_ tool: String, _ arguments: [String], _ environment: [String: String]) -> (status: Int32, output: String)?

    public static let toolsNote = "Notarizing needs Apple's Command Line Tools: run \"xcode-select --install\" in Terminal "
        + "(or install Xcode), then export again."
    public static let developerIDNote = "Notarizing needs a Developer ID Application certificate in the keychain "
        + "(from the Apple Developer Program)."

    /// What this Mac offers.
    public static func detect(environment: [String: String] = ProcessInfo.processInfo.environment,
                              fileExists: (String) -> Bool = { FileManager.default.fileExists(atPath: $0) },
                              run: Runner = runTool) -> SigningChoices {
        SigningChoices(developerIDs: developerIDIdentities(run: run),
                       notary: notaryTools(environment: environment, fileExists: fileExists, run: run))
    }

    /// The valid code-signing identities whose names say Developer ID
    /// Application, as `security find-identity -v -p codesigning` lists them.
    public static func developerIDIdentities(run: Runner = runTool) -> [String] {
        identities(run: run).filter { $0.hasPrefix("Developer ID Application:") }
    }

    /// Every valid code-signing identity's name.
    public static func identities(run: Runner = runTool) -> [String] {
        var names: [String] = []
        for (_, name) in identityList(run: run) where !names.contains(name) {
            names.append(name)
        }
        return names
    }

    /// The keychain's valid code-signing identities, each its SHA-1 (upper
    /// case, as `security` prints it) and its name.
    public static func identityList(run: Runner = runTool) -> [(hash: String, name: String)] {
        guard let r = run("/usr/bin/security", ["find-identity", "-v", "-p", "codesigning"], [:]), r.status == 0 else {
            return []
        }
        var list: [(hash: String, name: String)] = []
        for line in r.output.split(separator: "\n") {
            // "  1) 0123ABCD... "Developer ID Application: Name (TEAMID)""
            guard let open = line.firstIndex(of: "\""), let close = line.lastIndex(of: "\""), open < close,
                  let paren = line[..<open].firstIndex(of: ")") else { continue }
            let hash = line[line.index(after: paren)..<open].trimmingCharacters(in: .whitespaces).uppercased()
            list.append((hash, String(line[line.index(after: open)..<close])))
        }
        return list
    }

    /// The name of the identity `identity` means: its name, part of it, or
    /// its SHA-1 as `security find-identity` prints it (which is what
    /// codesign and scripts/release.sh use); nil when the keychain has none.
    public static func identityName(_ identity: String, run: Runner = runTool) -> String? {
        let list = identityList(run: run)
        let wanted = identity.uppercased()
        if let byHash = list.first(where: { !$0.hash.isEmpty && $0.hash == wanted }) { return byHash.name }
        return list.first(where: { $0.name == identity })?.name
            ?? list.first(where: { $0.name.contains(identity) })?.name
    }

    /// notarytool and stapler, if the developer tools are installed.  On a
    /// Mac without them /usr/bin/xcrun is a stub that offers to install
    /// them, so it is asked only once the developer directory (DEVELOPER_DIR,
    /// else `xcode-select -p`, which never offers) is known to exist and to
    /// hold both tools.
    public static func notaryTools(environment: [String: String] = ProcessInfo.processInfo.environment,
                                   fileExists: (String) -> Bool = { FileManager.default.fileExists(atPath: $0) },
                                   run: Runner = runTool) -> NotaryTools? {
        var dir = environment["DEVELOPER_DIR"] ?? ""
        if dir.isEmpty {
            guard let r = run("/usr/bin/xcode-select", ["-p"], [:]), r.status == 0 else { return nil }
            dir = r.output.trimmingCharacters(in: .whitespacesAndNewlines)
        }
        guard !dir.isEmpty, fileExists(dir), fileExists(dir + "/usr/bin/notarytool"), fileExists(dir + "/usr/bin/stapler") else {
            return nil
        }
        var found: [String] = []
        for tool in ["notarytool", "stapler"] {
            guard let r = run("/usr/bin/xcrun", ["--find", tool], ["DEVELOPER_DIR": dir]), r.status == 0 else { return nil }
            let path = r.output.split(separator: "\n").last.map { $0.trimmingCharacters(in: .whitespaces) } ?? ""
            guard !path.isEmpty, fileExists(path) else { return nil }
            found.append(path)
        }
        return NotaryTools(developerDir: dir, notarytool: found[0], stapler: found[1])
    }

    /// The commands that sign a bundle, in order: its extended attributes
    /// removed (codesign refuses Finder information), then from the inside
    /// out, each with the hardened runtime: `nested` code (deepest first, as
    /// given), then the bundle with the entitlements; ad hoc ("-") without a
    /// timestamp, any other identity with one.  Then a strict check.
    public static func signCommands(bundle: String, nested: [String] = [], identity: String,
                                    entitlements: String) -> [[String]] {
        func sign(_ extra: [String], _ path: String) -> [String] {
            ["/usr/bin/codesign", "--force", "--sign", identity, "--options", "runtime"]
                + (identity == "-" ? [] : ["--timestamp"]) + extra + [path]
        }
        return [["/usr/bin/xattr", "-cr", bundle]]
            + nested.map { sign([], $0) }
            + [sign(["--entitlements", entitlements], bundle),
               ["/usr/bin/codesign", "--verify", "--deep", "--strict", bundle]]
    }

    /// The commands that notarize a signed bundle and staple the ticket to
    /// it: zipped for the notary service (ditto keeps the bundle as it is),
    /// submitted and waited for, then stapled.  Run with DEVELOPER_DIR set
    /// to the tools' developer directory.
    public static func notarizeCommands(bundle: String, zip: String, profile: String) -> [[String]] {
        [["/usr/bin/ditto", "-c", "-k", "--keepParent", bundle, zip],
         ["/usr/bin/xcrun", "notarytool", "submit", zip, "--keychain-profile", profile, "--wait"],
         ["/usr/bin/xcrun", "stapler", "staple", bundle]]
    }

    /// The entitlements Blue Box runs with (scripts/BlueBox.entitlements,
    /// which Blue Box.app does not carry): the translators' JIT, libvlc
    /// from another team, the microphone, and Apple events (the Blue Box
    /// Browser's Empty Trash asking the Finder; the same program).
    public static let entitlements = """
        <?xml version="1.0" encoding="UTF-8"?>
        <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
        <plist version="1.0">
        <dict>
        	<key>com.apple.security.cs.allow-jit</key>
        	<true/>
        	<key>com.apple.security.cs.disable-library-validation</key>
        	<true/>
        	<key>com.apple.security.device.audio-input</key>
        	<true/>
        	<key>com.apple.security.device.camera</key>
        	<true/>
        	<key>com.apple.security.automation.apple-events</key>
        	<true/>
        </dict>
        </plist>

        """

    /// Run a tool, waiting for it; its output and errors together.
    public static func runTool(_ tool: String, _ arguments: [String], _ environment: [String: String]) -> (status: Int32, output: String)? {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: tool)
        p.arguments = arguments
        if !environment.isEmpty {
            p.environment = ProcessInfo.processInfo.environment.merging(environment) { _, new in new }
        }
        let pipe = Pipe()
        p.standardOutput = pipe
        p.standardError = pipe
        p.standardInput = FileHandle.nullDevice
        do { try p.run() } catch { return nil }
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        p.waitUntilExit()
        return (p.terminationStatus, String(decoding: data, as: UTF8.self))
    }
}
