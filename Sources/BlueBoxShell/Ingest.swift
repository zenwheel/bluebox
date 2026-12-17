// Ingesting classic software: MacBinary (.bin), StuffIt (.sit, .sea), Compact Pro
// (.cpt) and BinHex (.hqx) become AppleDouble files in the library.
//
// MacBinary is decoded natively.  Archives are extracted with The Unarchiver's
// `unar`, which writes resource forks as AppleDouble "._" sidecars, the format
// the library uses.  Archives nested inside archives are extracted too.

import BlueBoxHost
import CCore
import ClassicFiles
import Foundation
import ForkStore

struct IngestedFile {
    var path: String
    var type: UInt32
    var creator: UInt32
    var dataSize: Int
    var rsrcSize: Int
    var hasCODE: Bool
    var hasCfrg: Bool

    var isApplication: Bool { type == fourCCValue("APPL") }
    /// The Finder (type 'FNDR'), which runs as the system's Finder process.
    /// Only one with code: a volume's old Desktop file ('FNDR'/'ERIK', a
    /// System 6 disk's or an install floppy's) has the type and no code.
    var isFinder: Bool { type == fourCCValue("FNDR") && (hasCODE || hasCfrg) }
    /// What `bluebox run` can start: an application or the Finder.
    var isLaunchable: Bool { isApplication || isFinder }
    /// What runs as a program of its own when opened, as the Finder opened
    /// it: an application, the Finder, a control panel (a 'cdev' file in the
    /// Control Panel's host, an 'APPC' application), a background-only
    /// application ('appe') or a desk accessory file ('dfil', in the desk
    /// accessory host).
    /// An application or the Finder without code is none: a file of data
    /// that only has the type, which would stop at once.
    var runsAlone: Bool {
        guard runsAloneTypes.contains(type) else { return false }
        return type == fourCCValue("APPL") || type == fourCCValue("FNDR") ? hasCODE || hasCfrg : true
    }
    /// A Kaleidoscope scheme ('Colr'/'Acid') or a Mac OS 8.5 theme file ('thme', or Apple's own
    /// 'tthm': Apple platinum, whose look Blue Box draws).
    var isTheme: Bool {
        (type == fourCCValue("Colr") && creator == fourCCValue("Acid")) || type == fourCCValue("thme") ||
            type == fourCCValue("tthm")
    }
    var architecture: String {
        switch (hasCODE, hasCfrg) {
        case (true, true): return "68k+PPC"
        case (false, true): return "PPC"
        case (true, false): return "68k"
        default: return "?"
        }
    }
}

enum IngestError: Error, CustomStringConvertible {
    case unreadable(String)
    case unarMissing
    case unarFailed(String, String)
    case notAnArchive(String)
    case diskImage(String, String)
    /// A later part of a segmented image, read with its first.
    case segmentPart(String, String)

    var description: String {
        switch self {
        case .unreadable(let p): return "cannot read \(p)"
        case .unarMissing:
            return "extracting archives needs unar (The Unarchiver): brew install unar, or apt install unar"
        case .unarFailed(let p, let msg): return "unar could not extract \(p): \(msg)"
        case .notAnArchive(let p): return "\(p) is not MacBinary, an archive, a disk image, or an AppleDouble file"
        case .diskImage(let p, let msg), .segmentPart(let p, let msg):
            return "\((p as NSString).lastPathComponent): \(msg)"
        }
    }
}

/// The file types that open as programs of their own (IngestedFile.runsAlone).
let runsAloneTypes: Set<UInt32> = Set(["APPL", "FNDR", "APPC", "appe", "cdev", "dfil"].map(fourCCValue))

func fourCCValue(_ s: String) -> UInt32 {
    Array(s.utf8).reduce(0) { ($0 << 8) | UInt32($1) }
}

/// Where ingested software goes unless the caller says otherwise.
/// Blue Box was called Classic: its folder (Application Support/Classic,
/// or ~/.local/share/classic) moves to the new name the first time, with
/// everything in it, if the new one is not there yet.
func migrateDataFolder() {
    let env = ProcessInfo.processInfo.environment
    let home = env["HOME"] ?? FileManager.default.homeDirectoryForCurrentUser.path
    #if os(macOS)
    let old = home + "/Library/Application Support/Classic", new = home + "/Library/Application Support/Blue Box"
    #else
    let data = env["XDG_DATA_HOME"].flatMap { $0.isEmpty ? nil : $0 } ?? home + "/.local/share"
    let old = data + "/classic", new = data + "/bluebox"
    #endif
    let fm = FileManager.default
    if fm.fileExists(atPath: old) && !fm.fileExists(atPath: new) {
        try? fm.moveItem(atPath: old, toPath: new)
    }
}

func defaultLibrary() -> String {
    // An exported application keeps its own, beside its program.
    if let support = exportSupport() { return support + "/Library" }
    return sharedLibrary()
}

/// Blue Box's data folder (Application Support/Blue Box, or
/// ~/.local/share/bluebox): its preferences, snapshots, the registry of
/// running programs and, unless moved (bluebox locations), the library and
/// the disk.
func dataFolder() -> String {
    let env = ProcessInfo.processInfo.environment
    migrateDataFolder()
    return BlueBoxPreferences.dataFolder(home: env["HOME"] ?? FileManager.default.homeDirectoryForCurrentUser.path,
                                         environment: env)
}

/// Blue Box's preferences (where the library and the disk are kept ...).
func blueBoxPreferences() -> BlueBoxPreferences { BlueBoxPreferences.read(dataFolder: dataFolder()) }

/// Blue Box's own library, an exported application's or not: BLUEBOX_LIBRARY,
/// else where the preferences put it, else in the data folder.
func sharedLibrary() -> String {
    if let lib = ProcessInfo.processInfo.environment["BLUEBOX_LIBRARY"], !lib.isEmpty { return lib }
    let data = dataFolder()
    return BlueBoxPreferences.read(dataFolder: data).libraryPath(dataFolder: data)
}

/// The folder beside the library that holds what goes with it but not in
/// it (the registry of running programs, hibernated snapshots, After Dark's
/// settings, installed bundles): a BLUEBOX_LIBRARY's own folder, else the
/// data folder, wherever the library has been moved.
func sharedSupport() -> String {
    if let lib = ProcessInfo.processInfo.environment["BLUEBOX_LIBRARY"], !lib.isEmpty {
        return (lib as NSString).deletingLastPathComponent
    }
    return dataFolder()
}

/// sharedSupport, or an exported application's own folder.
func defaultSupport() -> String { exportSupport() ?? sharedSupport() }

/// The folder that is the classic Mac's disk (Macintosh HD), where
/// installers put what they install (see filemgr.c): an exported
/// application's own, else where the preferences put it, else in the data
/// folder.
func defaultDisk() -> String {
    if let support = exportSupport() { return support + "/Macintosh HD" }
    let data = dataFolder()
    return BlueBoxPreferences.read(dataFolder: data).diskPath(dataFolder: data)
}

// MARK: - Recognising inputs

enum InputKind {
    case macBinary
    case archive
    case diskImage    // an HFS disk image (DiskCopy 4.2, Disk Copy 6 NDIF, raw, CD-ROM)
    case appleDouble  // a data file with a "._" sidecar
    case plain
}

private func readPrefix(_ path: String, _ n: Int = 2048) -> [UInt8] {
    guard let h = FileHandle(forReadingAtPath: path) else { return [] }
    defer { try? h.close() }
    return Array((try? h.read(upToCount: n)) ?? Data())
}

/// A sector dump of an MFS floppy, named as a disk image (Blue Chip's
/// Baron.dsk): the signature alone is too weak for a file of any name.
private func looksLikeMFS(_ b: [UInt8]) -> Bool { b.count >= 1026 && b[1024] == 0xD2 && b[1025] == 0xD7 }

let diskExtensions: Set<String> = ["img", "image", "dsk", "dc42", "iso", "toast", "hfs", "cdr", "disk", "dmg",
                                   "smi", "dart"]

/// A DART image: its header, and its blocks' lengths adding up to the file.
private func looksLikeDART(_ path: String, _ prefix: [UInt8]) -> Bool {
    guard prefix.count >= 148, let a = try? FileManager.default.attributesOfItem(atPath: path),
          let n = (a[.size] as? NSNumber)?.uint64Value else { return false }
    return diskimage_dart_header(prefix, prefix.count, n, false)
}

/// An HFS signature where a raw volume or a DiskCopy 4.2 image would have one.
private func looksLikeDiskData(_ b: [UInt8]) -> Bool {
    // An HFS volume ('BD'), or in a Disk Copy image an MFS one ($D2D7: a
    // 400K floppy of 1984-86).
    let volume = { (at: Int) in
        b.count >= at + 2 && ((b[at] == 0x42 && b[at + 1] == 0x44) || (b[at] == 0xD2 && b[at + 1] == 0xD7))
    }
    if b.count >= 1026 && b[1024] == 0x42 && b[1025] == 0x44 { return true }
    if b.count >= 1026 && b[0] == 0x45 && b[1] == 0x52 && b[512] == 0x50 && b[513] == 0x4D { return true }
    // A partition map whose driver descriptor block is zeroed (CD7 4.0's):
    // its first entry still names itself.
    if b.count >= 1026 && b[512] == 0x50 && b[513] == 0x4D
        && b[560..<579].elementsEqual("Apple_partition_map".utf8) { return true }
    // Disk Copy 5's compressed image ('dCmp'): Disk Copy 4.2's header with
    // its private word 0x0101, the disk's size a whole number of sectors.
    if b.count >= 88 && b[0] <= 63 && b[82] == 0x01 && b[83] == 0x01 && b[64..<68] != [0, 0, 0, 0] && b[67] == 0
        && b[66] & 1 == 0 { return true }
    return b.count >= 84 + 1026 && b[0] <= 63 && b[82] == 0x01 && b[83] == 0x00 && volume(84 + 1024)
}

func fourCCString(_ code: UInt32) -> String {
    var s = ""
    for shift in stride(from: 24, through: 0, by: -8) {
        let b = UInt8((code >> UInt32(shift)) & 0xFF)
        s.append(b >= 0x20 && b < 0x7F ? Character(UnicodeScalar(b)) : "?")
    }
    return s
}

func sidecarPath(_ path: String) -> String {
    let url = URL(fileURLWithPath: path)
    return url.deletingLastPathComponent().appendingPathComponent("._" + url.lastPathComponent).path
}

func classify(_ path: String) -> InputKind {
    var prefix = readPrefix(path)
    // A sidecar, or the forks macOS keeps with the file itself (a Mac file
    // copied from a classic volume or extracted with its resource fork).
    let hasSidecar = FileManager.default.fileExists(atPath: sidecarPath(path)) || appledouble_has_native(path)
    let ext = (path as NSString).pathExtension.lowercased()
    // The MacBinary I check is weak; a file that already has Mac forks is only
    // MacBinary if it says so in its name.
    if macbinary_detect(&prefix, prefix.count) && (!hasSidecar || ext == "bin" || ext == "macbin") {
        return .macBinary
    }
    if hasSidecar {
        // An AppleDouble file may itself be an archive (e.g. a .sit with its forks split out).
        var f = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        if appledouble_read(path, &f, &err, err.count) {
            defer { mac_file_free(&f) }
            let name = (path as NSString).lastPathComponent
            if isMacDiskImage(type: mac_file_type(&f), creator: mac_file_creator(&f)) || looksLikeDiskData(prefix) ||
                (diskExtensions.contains(ext) && looksLikeMFS(prefix)) {
                return .diskImage
            }
            // A self-mounting image (an application whose data fork is
            // a Disk Copy 6 image), a .dmg, a DART image.
            switch diskimage_detect(&f) {
            case DISK_NDIF, DISK_UDIF, DISK_DART, DISK_DC5: return .diskImage
            default: break
            }
            if isMacArchive(type: mac_file_type(&f), creator: mac_file_creator(&f), name: name, data: prefix) {
                return .archive
            }
        }
        return .appleDouble
    }
    if archiveExtensions.contains(ext) || looksLikeArchiveData(prefix) || looksCompressed(prefix) { return .archive }
    if isUDIF(path) || looksLikeDART(path, prefix) { return .diskImage }
    if diskExtensions.contains(ext) && (looksLikeDiskData(prefix) || looksLikeMFS(prefix)) { return .diskImage }
    if looksLikeDiskData(prefix) { return .diskImage }
    return .plain
}

// MARK: - Extraction

func findUnar() -> String? {
    // Blue Box.app carries its own beside the program (scripts/make-app.sh).
    var dirs: [String] = []
    if let me = Bundle.main.executableURL?.resolvingSymlinksInPath().deletingLastPathComponent().path {
        dirs.append(me)
    }
    let paths = (ProcessInfo.processInfo.environment["PATH"] ?? "").split(separator: ":").map(String.init)
    for dir in dirs + paths + ["/opt/homebrew/bin", "/usr/local/bin", "/usr/bin"] {
        let p = dir + "/unar"
        if FileManager.default.isExecutableFile(atPath: p) { return p }
    }
    return nil
}

/// Extract an archive into dest with resource forks as AppleDouble sidecars.
/// Some files failing while others came out (an InstallerMaker archive's
/// control entries named as its folders are, a damaged or encrypted file)
/// keeps what came out: returned is what failed, to note.
@discardableResult
private func unar(_ archive: String, into dest: String, options: IngestOptions = IngestOptions()) throws -> String? {
    guard let tool = findUnar() else { throw IngestError.unarMissing }
    let p = Process()
    p.executableURL = URL(fileURLWithPath: tool)
    // -k hidden: forks as "._" AppleDouble; -nq: no quarantine attributes
    // (macOS's unar only: Linux's has no quarantine and refuses the option);
    // -D: no extra containing folder (dest is already one); -f: overwrite.
    #if os(macOS)
    let noQuarantine = ["-nq"]
    #else
    let noQuarantine: [String] = []
    #endif
    // A password (--password, typed at the prompt, or found by --brute-force)
    // for an encrypted archive; -p on an unencrypted one does no harm.
    let password = options.password.map { ["-p", $0] } ?? []
    p.arguments = ["-q"] + noQuarantine + password + ["-k", "hidden", "-D", "-f", "-o", dest, archive]
    var env = ProcessInfo.processInfo.environment
    env["COPYFILE_DISABLE"] = "1"
    p.environment = env
    let errPipe = Pipe()
    p.standardError = errPipe
    p.standardOutput = FileHandle.nullDevice
    p.standardInput = FileHandle.nullDevice
    try p.run()
    // Read before waiting: an archive that fails file after file fills the
    // pipe, and unar would wait on it forever.
    let msg = String(decoding: errPipe.fileHandleForReading.readToEndRetrying(), as: UTF8.self)
    p.waitUntilExit()
    #if !os(macOS)
    finderInfoFromListing(archive, into: dest)
    #endif
    if p.terminationStatus != 0 {
        let failed = msg.split(separator: "\n").filter { $0.contains("Failed!") }
        let out = (try? FileManager.default.contentsOfDirectory(atPath: dest)) ?? []
        let gotSome = out.contains(where: { !$0.hasPrefix(".") })
        // "Continue without it": an archive some of whose members are
        // encrypted comes out save for those, with a note.
        let encrypted = looksEncrypted(msg) || failed.contains { looksEncrypted(String($0)) }
        if !failed.isEmpty && gotSome {
            let first = failed[0].trimmingCharacters(in: .whitespaces)
            let note = failed.count == 1 ? first : "\(first), and \(failed.count - 1) more"
            return encrypted ? note + " (encrypted; give --password to include them)" : note
        }
        // Wholly encrypted and no password that worked: keep whatever came out
        // (nothing, usually) and note it rather than failing the whole import.
        if encrypted {
            return options.password == nil
                ? "encrypted; give --password to extract it (or --brute-force for a weak format)"
                : "encrypted; the password did not open it"
        }
        throw IngestError.unarFailed(archive, msg.trimmingCharacters(in: .whitespacesAndNewlines))
    }
    return nil
}

/// Whether unar's message is about an archive it could not decrypt.
private func looksEncrypted(_ msg: String) -> Bool {
    let m = msg.lowercased()
    return m.contains("password") || m.contains("encrypted") || m.contains("wrong key")
}

/// The types Linux's unar leaves out: it writes a file's Finder info only
/// into the sidecar of a file with a resource fork, so a file with only a
/// data fork (Wrath of the Gods' Director movies, most documents) came out
/// with no type or creator (macOS's unar keeps them as the file's own
/// attributes, which normalise makes a sidecar).  lsar, beside unar, lists
/// them; each such file gets a sidecar holding them.
private func finderInfoFromListing(_ archive: String, into dest: String) {
    guard let unar = findUnar() else { return }
    let lsar = (unar as NSString).deletingLastPathComponent + "/lsar"
    let fm = FileManager.default
    guard fm.isExecutableFile(atPath: lsar) else { return }
    let p = Process()
    p.executableURL = URL(fileURLWithPath: lsar)
    p.arguments = ["-j", archive]
    let out = Pipe()
    p.standardOutput = out
    p.standardError = FileHandle.nullDevice
    p.standardInput = FileHandle.nullDevice
    guard (try? p.run()) != nil else { return }
    let listing = out.fileHandleForReading.readToEndRetrying()
    p.waitUntilExit()
    guard let json = try? JSONSerialization.jsonObject(with: listing) as? [String: Any],
          let entries = json["lsarContents"] as? [[String: Any]] else { return }
    func number(_ e: [String: Any], _ key: String) -> UInt32 { (e[key] as? NSNumber)?.uint32Value ?? 0 }
    for e in entries where number(e, "XADIsDirectory") == 0 && number(e, "XADIsResourceFork") == 0 {
        let type = number(e, "XADFileType"), creator = number(e, "XADFileCreator")
        guard type != 0 || creator != 0, let name = e["XADFileName"] as? String else { continue }
        let path = dest + "/" + name
        guard fm.fileExists(atPath: path), !fm.fileExists(atPath: sidecarPath(path)), !appledouble_has_native(path) else {
            continue
        }
        var meta = ClassicMeta()
        meta.hasFinderInfo = true
        let flags = number(e, "XADFinderFlags")
        for (i, v) in [type, creator].enumerated() {
            for k in 0..<4 { meta.finderInfo[i * 4 + k] = UInt8(v >> (24 - 8 * k) & 0xFF) }
        }
        meta.finderInfo[8] = UInt8(flags >> 8 & 0xFF)
        meta.finderInfo[9] = UInt8(flags & 0xFF)
        try? meta.write(sidecarOf: path)
    }
}

/// Mac names may contain '/', host names may not; Mac names cannot contain ':'.
private func hostName(_ macName: String) -> String {
    macName.replacingOccurrences(of: "/", with: ":")
}

func writeAppleDouble(_ f: inout mac_file, to path: String) throws {
    var err = [CChar](repeating: 0, count: 256)
    if !appledouble_write(path, &f, &err, err.count) {
        throw IngestError.unreadable(String(decoding: err.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self))
    }
}

/// Walk an extracted tree: give sidecar-only files an empty data file, decode
/// MacBinary files in place, and extract nested archives (bounded depth).
private func normalise(_ dir: String, depth: Int, notes: inout [String],
                       options: IngestOptions = IngestOptions()) throws {
    let fm = FileManager.default
    // Not contentsOfDirectory: it hides "._" sidecars, so a file with only a
    // resource fork (most 68k programs) never got its empty data file.
    guard let names = directoryNames(dir) else { return }
    for name in names.sorted() {
        let path = dir + "/" + name
        var isDir: ObjCBool = false
        _ = fm.fileExists(atPath: path, isDirectory: &isDir)
        if isDir.boolValue {
            try normalise(path, depth: depth, notes: &notes)
            continue
        }
        if name.hasPrefix("._") {
            let data = dir + "/" + String(name.dropFirst(2))
            if !fm.fileExists(atPath: data) { _ = fm.createFile(atPath: data, contents: Data()) }
        }
    }
    guard let names2 = try? fm.contentsOfDirectory(atPath: dir) else { return }
    for name in names2.sorted() where !name.hasPrefix("._") && !name.hasPrefix(".classic-") {
        let path = dir + "/" + name
        var isDir: ObjCBool = false
        _ = fm.fileExists(atPath: path, isDirectory: &isDir)
        // A segmented image's other parts go once its first is read.
        if isDir.boolValue || !fm.fileExists(atPath: path) { continue }
        // Forks macOS's unar left with the file itself (a document with
        // only a data fork keeps its type and creator as an extended
        // attribute): a sidecar instead, so the library keeps them when it
        // is copied to Linux or anywhere else attributes don't go.
        if !fm.fileExists(atPath: sidecarPath(path)), appledouble_has_native(path), let meta = ClassicMeta.read(path) {
            try? meta.write(sidecarOf: path)
        }
        switch classify(path) {
        case .macBinary:
            do {
                try decodeMacBinary(path, into: dir, depth: depth, notes: &notes, options: options)
                try? fm.removeItem(atPath: path) // only an encoding wrapper
            } catch {
                notes.append("\(name): not decoded (\(error))")
            }
        case .diskImage where depth < 4:
            do {
                // A later part of a segmented image whose parts are all
                // here: read with the first.
                let parts = segmentParts(path)
                if parts.count > 1 && parts[0] != path { continue }
                let vol = try extractDiskImage(path, into: dir, notes: &notes, options: options)
                notes.append("\(name): extracted volume \"\((vol as NSString).lastPathComponent)\""
                             + (parts.count > 1 ? " from its \(parts.count) parts" : ""))
                // The volume replaces the image (a copy: the original stays where it was).
                for part in parts.isEmpty ? [path] : parts {
                    try? fm.removeItem(atPath: part)
                    try? fm.removeItem(atPath: sidecarPath(part))
                }
                try normalise(vol, depth: depth + 1, notes: &notes, options: options)
            } catch IngestError.segmentPart(_, let msg) {
                notes.append("\(name): \(msg)")
            } catch {
                notes.append("\(name): not extracted (\(error))")
            }
        case .archive where depth < 4:
            let sub = dir + "/" + name + " ƒ"
            if !fm.fileExists(atPath: sub) {
                try fm.createDirectory(atPath: sub, withIntermediateDirectories: true)
                do {
                    if let failed = try unar(path, into: sub, options: options) {
                        notes.append("\(name): partly extracted (\(failed))")
                    }
                    try normalise(sub, depth: depth + 1, notes: &notes, options: options)
                } catch {
                    try? fm.removeItem(atPath: sub)
                    notes.append("\(name): not extracted (\(error))")
                }
            }
        default:
            break
        }
    }
}

private func decodeMacBinary(_ path: String, into dir: String, depth: Int, notes: inout [String],
                             options: IngestOptions = IngestOptions()) throws {
    guard let data = FileManager.default.contents(atPath: path) else { throw IngestError.unreadable(path) }
    var bytes = Array(data)
    var f = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard macbinary_parse(&bytes, bytes.count, &f, &err, err.count) else { throw IngestError.unreadable(path) }
    defer { mac_file_free(&f) }
    var name = withUnsafeBytes(of: &f.name) { raw in String(decoding: raw.prefix { $0 != 0 }, as: UTF8.self) }
    if name.isEmpty { name = ((path as NSString).lastPathComponent as NSString).deletingPathExtension }
    let dataPrefix = Array(UnsafeBufferPointer(start: f.data, count: min(f.data_len, 1024)))
    if depth < 4 && isMacArchive(type: mac_file_type(&f), creator: mac_file_creator(&f), name: name, data: dataPrefix) {
        // unar understands MacBinary-wrapped archives directly.
        let sub = dir + "/" + hostName(name) + " ƒ"
        try FileManager.default.createDirectory(atPath: sub, withIntermediateDirectories: true)
        if let failed = try unar(path, into: sub, options: options) {
            notes.append("\(name): partly extracted (\(failed))")
        }
        try normalise(sub, depth: depth + 1, notes: &notes, options: options)
        return
    }
    try writeAppleDouble(&f, to: dir + "/" + hostName(name))
}

// MARK: - Library entries

/// The library folder for a source file: its name without wrapper extensions.
private func entryName(_ source: String) -> String {
    var name = (source as NSString).lastPathComponent
    let wrappers: Set<String> = ["bin", "sit", "sea", "cpt", "hqx", "macbin", "img", "image", "dsk", "dc42",
                                 "iso", "toast", "hfs", "cdr", "dmg", "smi", "dart", "gz", "tgz", "bz2", "tbz", "tar"]
    while wrappers.contains((name as NSString).pathExtension.lowercased()) {
        name = (name as NSString).deletingPathExtension
    }
    return name.isEmpty ? "Untitled" : name
}

private func sourceStamp(_ source: String) -> String {
    let attrs = (try? FileManager.default.attributesOfItem(atPath: source)) ?? [:]
    let size = (attrs[.size] as? NSNumber)?.int64Value ?? -1
    let mtime = (attrs[.modificationDate] as? Date)?.timeIntervalSince1970 ?? 0
    return "\(URL(fileURLWithPath: source).standardizedFileURL.path)\n\(size)\n\(Int64(mtime))\n"
        + "importer \(importerVersion)\n"
}

/// Raised when importing extracts more than it did (a disk image or archive
/// kind newly understood, a decoding fixed): entries made before are made
/// again the next time their source is imported.
let importerVersion = 4

/// Ingest a file into the library.  Re-ingesting an unchanged source reuses
/// the existing entry.  Returns the entry folder and any notes.
func ingest(_ source: String, library: String, force: Bool = false,
            options: IngestOptions = IngestOptions()) throws -> (entry: String, notes: [String]) {
    let fm = FileManager.default
    guard fm.isReadableFile(atPath: source) else { throw IngestError.unreadable(source) }
    let entry = library + "/" + entryName(source)
    let stampPath = entry + "/.classic-source"
    let stamp = sourceStamp(source)
    if !force, let old = fm.contents(atPath: stampPath), String(decoding: old, as: UTF8.self) == stamp {
        return (entry, ["already in the library (unchanged)"])
    }
    if fm.fileExists(atPath: entry) { try fm.removeItem(atPath: entry) }
    try fm.createDirectory(atPath: entry, withIntermediateDirectories: true)
    var notes = [String]()
    do {
        switch classify(source) {
        case .macBinary:
            try decodeMacBinary(source, into: entry, depth: 0, notes: &notes, options: options)
        case .archive:
            if let failed = try unar(source, into: entry, options: options) {
                notes.append("partly extracted (\(failed))")
            }
            try normalise(entry, depth: 1, notes: &notes, options: options)
        case .appleDouble, .diskImage:
            // A segmented image's other parts come with it.
            for part in [source] + segmentParts(source).filter({ $0 != source }) {
                let name = (part as NSString).lastPathComponent
                try fm.copyItem(atPath: part, toPath: entry + "/" + name)
                if fm.fileExists(atPath: sidecarPath(part)) {
                    try fm.copyItem(atPath: sidecarPath(part), toPath: entry + "/._" + name)
                }
            }
            try normalise(entry, depth: 1, notes: &notes, options: options)
        case .plain:
            throw IngestError.notAnArchive(source)
        }
    } catch {
        try? fm.removeItem(atPath: entry)
        throw error
    }
    // Something left unextracted (or encrypted without a password) is tried
    // again next time, so a later import with --password can finish it.
    if !notes.contains(where: { $0.contains("not extracted") || $0.contains("not decoded")
            || $0.contains("encrypted") }) {
        _ = fm.createFile(atPath: stampPath, contents: Data(stamp.utf8))
    }
    return (entry, notes)
}

/// The names in a folder, including "._" sidecars (which Foundation's
/// directory listings hide); nil if it cannot be read.
/// A readdir entry's name, read in place up to its NUL (Darwin's entry is
/// only as long as its name; glibc's d_name is a whole array).
func direntName(_ e: UnsafeMutablePointer<dirent>) -> String {
    #if canImport(Darwin)
    let room = Int(e.pointee.d_namlen) + 1
    #else
    let room = MemoryLayout.size(ofValue: e.pointee.d_name)
    #endif
    return withUnsafePointer(to: &e.pointee.d_name) {
        $0.withMemoryRebound(to: CChar.self, capacity: room) { String(cString: $0) }
    }
}

func directoryNames(_ dir: String) -> [String]? {
    guard let d = opendir(dir) else { return nil }
    defer { closedir(d) }
    var out: [String] = []
    while let e = readdir(d) {
        let name = direntName(e)
        if name != "." && name != ".." { out.append(name) }
    }
    return out
}

/// Every file under root, relative paths, including "._" sidecars (which
/// Foundation's directory listings hide).
func walkFiles(_ root: String) -> [String] {
    var out: [String] = []
    func walk(_ rel: String) {
        let dirPath = rel.isEmpty ? root : root + "/" + rel
        guard let d = opendir(dirPath) else { return }
        defer { closedir(d) }
        while let e = readdir(d) {
            // In place, up to its NUL: readdir's entry is only as long as
            // its name, so copying the whole d_name field reads past it.
            let name = direntName(e)
            if name == "." || name == ".." { continue }
            let child = rel.isEmpty ? name : rel + "/" + name
            if e.pointee.d_type == UInt8(DT_DIR) { walk(child) } else { out.append(child) }
        }
    }
    walk("")
    return out
}

/// Every Mac file (data file + optional sidecar) under a folder, or only
/// those whose names `matching` accepts, whose forks alone are read
/// (finding a program by name in a library of CDs).
func scan(_ root: String, matching: ((String) -> Bool)? = nil) -> [IngestedFile] {
    let fm = FileManager.default
    var out = [IngestedFile]()
    let rels = walkFiles(root)
    let listed = Set(rels)
    for rel in rels {
        var name = (rel as NSString).lastPathComponent
        var path = root + "/" + rel
        let dir = (rel as NSString).deletingLastPathComponent
        func sibling(_ n: String) -> String { dir.isEmpty ? n : dir + "/" + n }
        if name.hasPrefix("._") {
            // A sidecar whose file has no data fork stands for that file.
            let bare = String(name.dropFirst(2))
            if listed.contains(sibling(bare)) || fm.fileExists(atPath: root + "/" + sibling(bare)) { continue }
            path = root + "/" + sibling(bare)
            name = bare
        } else if name == ".classic-source" || name.hasPrefix(".") {
            continue
        }
        if let matching, !matching(name) { continue }
        if let file = summarise(path, sidecar: listed.contains(sibling("._" + name))) { out.append(file) }
    }
    return out.sorted { $0.path < $1.path }
}

/// One file's Finder info and code (nil for a folder or a file with no Mac
/// metadata); `sidecar` says whether its "._" file is there.
func summarise(_ path: String, sidecar: Bool) -> IngestedFile? {
    // The Finder info and the resource map only, and from what the
    // listing says is there: reading every file whole (a CD's movies,
    // disk images and big resource forks) made running a program by
    // name take seconds with a few CDs in the library.
    var st = stat()
    let hasData = stat(path, &st) == 0
    if hasData && (st.st_mode & S_IFMT) == S_IFDIR { return nil }
    var f = mac_file_summary()
    guard appledouble_read_summary(path, sidecar, &f) else { return nil }
    defer { mac_file_summary_free(&f) }
    let types = UnsafeBufferPointer(start: f.types, count: f.ntypes)
    var hasCODE = types.contains(fourCCValue("CODE")), hasCfrg = types.contains(fourCCValue("cfrg"))
    if hasCODE || hasCfrg {
        // Code only in a fork whose every resource is in range, as
        // the Resource Manager will find it: a damaged one is not a
        // program to run.
        var whole = mac_file()
        var idx = rsrc_index()
        var err = [CChar](repeating: 0, count: 256)
        if appledouble_read_meta(path, &whole), rsrc_parse(whole.rsrc, whole.rsrc_len, &idx, &err, err.count) {
            rsrc_index_free(&idx)
        } else {
            hasCODE = false
            hasCfrg = false
        }
        mac_file_free(&whole)
    }
    let finder = withUnsafeBytes(of: f.finder_info) { Array($0) }
    func be32(_ at: Int) -> UInt32 { finder[at..<at + 4].reduce(0) { $0 << 8 | UInt32($1) } }
    return IngestedFile(path: path, type: be32(0), creator: be32(4),
                        dataSize: hasData ? Int(st.st_size) : 0, rsrcSize: f.rsrc_len,
                        hasCODE: hasCODE, hasCfrg: hasCfrg)
}

// MARK: - Disk images

/// MacRoman bytes as a String.
func macRoman(_ bytes: [UInt8]) -> String {
    macRomanString(bytes)
}

private func pascal<T>(_ tuple: inout T) -> [UInt8] {
    withUnsafeBytes(of: &tuple) { raw in
        let n = Int(raw[0])
        return Array(raw[1..<min(1 + n, raw.count)])
    }
}

private func uniquePath(_ base: String) -> String {
    var path = base
    var n = 2
    while FileManager.default.fileExists(atPath: path) {
        path = "\(base) \(n)"
        n += 1
    }
    return path
}

func cError(_ err: [CChar]) -> String {
    String(decoding: err.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
}

/// Extract every file of the image's HFS volume into a folder named after the
/// volume, next to the image.  Returns that folder.
/// A modern Mac disk image (UDIF, .dmg): its trailer starts with 'koly'.
func isUDIF(_ path: String) -> Bool {
    guard let h = FileHandle(forReadingAtPath: path) else { return false }
    defer { try? h.close() }
    guard let end = try? h.seekToEnd(), end >= 512 else { return false }
    try? h.seek(toOffset: end - 512)
    return (try? h.read(upToCount: 4)) == Data("koly".utf8)
}

/// The parts of the segmented image path is one of, first to last (path
/// among them); empty when it is a whole image, or parts are missing (the
/// import's error then names them).
func segmentParts(_ path: String) -> [String] {
    var paths: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?
    var num: UInt32 = 0, count: UInt32 = 0
    var err = [CChar](repeating: 0, count: 256)
    guard diskimage_segment_paths(path, &paths, &num, &count, &err, err.count) == 1, let paths else { return [] }
    defer { diskimage_segments_free(paths, count) }
    return (0..<Int(count)).compactMap { paths[$0].map { String(cString: $0) } }
}

#if os(macOS)
/// A .dmg Blue Box could not decode itself (encrypted, or a kind it doesn't
/// know), converted to a raw image by the system's hdiutil.
private func rawFromUDIF(_ path: String) throws -> String {
    let out = HostTemp.path("udif") + ".img"
    HostTemp.adopt(out + ".cdr")
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/bin/hdiutil")
    p.arguments = ["convert", path, "-format", "UDTO", "-quiet", "-o", out]
    p.standardOutput = FileHandle.nullDevice
    p.standardError = FileHandle.nullDevice
    try p.run()
    p.waitUntilExit()
    let produced = FileManager.default.fileExists(atPath: out) ? out : out + ".cdr"
    guard p.terminationStatus == 0, FileManager.default.fileExists(atPath: produced) else {
        throw IngestError.diskImage(path, "hdiutil could not convert the .dmg either")
    }
    return produced
}
#endif

/// The volume of a disk image as a folder in dir; only the files whose path
/// in the volume ("System Folder/Fonts/Chicago") `keep` accepts, if given.
/// Decode a disk image to its volume bytes and run `body` on them, with any
/// notes it made (the hdiutil conversion below).  A raw image (a bare
/// volume, or behind a partition map) is read where it lies, mapped from the
/// file — a CD or hard disk image can be gigabytes — and other kinds are
/// decoded into memory; `format` names the kind for messages.  A
/// ShrinkWrap-encrypted NDIF image is decrypted with `options` (a password,
/// or a 40-bit key search with --brute-force).  Shared by extractDiskImage,
/// which copies the volume out, and the census's read-only listing of what
/// an image holds (applicationsInImage).
func withDiskImageVolume<T>(_ path: String, options: IngestOptions = IngestOptions(),
                            _ body: (UnsafeMutablePointer<UInt8>, Int, String) throws -> T) throws -> (T, [String]) {
    var err = [CChar](repeating: 0, count: 256)
    var mapped: UnsafeMutableRawPointer?
    var mappedLen = 0
    defer { if let mapped { munmap(mapped, mappedLen) } }
    var vol: UnsafeMutablePointer<UInt8>?
    var vlen = 0
    var owned = false
    var format = "a raw volume"
    let fd = diskimage_is_ndif(path) ? -1 : open(path, O_RDONLY)
    if fd >= 0 {
        var st = stat()
        if fstat(fd, &st) == 0, st.st_size > 1536,
           let m = mmap(nil, Int(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0), m != MAP_FAILED {
            var off = 0, len = 0
            if diskimage_plain_volume(m.assumingMemoryBound(to: UInt8.self), Int(st.st_size), &off, &len) {
                mapped = m
                mappedLen = Int(st.st_size)
                vol = m.assumingMemoryBound(to: UInt8.self) + off
                vlen = len
            } else {
                munmap(m, Int(st.st_size))
            }
        }
        close(fd)
    }
    if vol == nil {
        var f = mac_file()
        guard appledouble_read(path, &f, &err, err.count) else { throw IngestError.unreadable(path) }
        defer { mac_file_free(&f) }
        // A segmented image: its parts joined, read from the first.
        switch diskimage_join_segments(path, &f, &err, err.count) {
        case -1: throw IngestError.diskImage(path, cError(err))
        case 2: throw IngestError.segmentPart(path, cError(err))
        default: break
        }
        let kind = diskimage_detect(&f)
        switch kind {
        case DISK_NDIF:
            format = mac_file_type(&f) == fourCCValue("APPL") ? "a self-mounting (NDIF) image" : "a Disk Copy 6 (NDIF) image"
        case DISK_DC42: format = "a Disk Copy 4.2 image"
        case DISK_UDIF: format = "a UDIF (.dmg) image"
        case DISK_DART: format = "a DART image"
        case DISK_DC5: format = "a Disk Copy 5 compressed image"
        default: break
        }
        // A ShrinkWrap-encrypted (40-bit RC4) NDIF image: decrypt with the
        // password, or — with --brute-force — search its 40-bit key.
        if kind == DISK_NDIF, diskimage_ndif_encrypted(&f) {
            if let password = options.password {
                var key = [UInt8](repeating: 0, count: 5)
                diskimage_ndif_key(password, &key)
                if diskimage_decode_key(&f, &key, &vol, &vlen, &err, err.count) {
                    owned = true
                }
            }
            if vol == nil, options.bruteForce, let found = searchNDIFKey(&f, options: options) {
                vol = found.vol
                vlen = found.len
                owned = true
            }
            guard vol != nil else {
                let how = options.password != nil ? "the password did not decrypt it"
                    : options.bruteForce ? "its 40-bit key was not found"
                    : "give its password with --password, or search its 40-bit key with --brute-force"
                throw IngestError.diskImage(path, "the image is encrypted (ShrinkWrap 40-bit RC4): \(how)")
            }
        } else {
            guard diskimage_decode(&f, &vol, &vlen, &err, err.count) else {
                #if os(macOS)
                // What Blue Box can't decode, macOS's own hdiutil may.
                if kind == DISK_UDIF, let raw = try? rawFromUDIF(path) {
                    defer { try? FileManager.default.removeItem(atPath: raw) }
                    let (result, more) = try withDiskImageVolume(raw, options: options, body)
                    return (result, ["\((path as NSString).lastPathComponent): \(cError(err)); converted with hdiutil"] + more)
                }
                #endif
                throw IngestError.diskImage(path, cError(err))
            }
            owned = true
        }
    }
    defer { if owned { bb_free(vol) } }
    guard let vol else { throw IngestError.diskImage(path, "no volume (\(format))") }
    return (try body(vol, vlen, format), [])
}

/// The launchable applications inside a disk image, read with Blue Box's own
/// image reading without writing anything to disk (the volume's catalog and
/// each application's resource fork): the type, creator, architecture and
/// path inside the volume of every file that is an application (or a Finder)
/// with code.  Empty if the image can't be read, isn't a Mac HFS volume, or
/// holds no such program.
func applicationsInImage(_ path: String) -> [IngestedFile] {
    (try? withDiskImageVolume(path) { vol, vlen, _ -> [IngestedFile] in
        var err = [CChar](repeating: 0, count: 256)
        guard let v = hfs_open(vol, vlen, &err, err.count) else { return [] }
        defer { hfs_close(v) }
        var entries: UnsafeMutablePointer<hfs_entry>?
        var count = 0
        guard hfs_list(v, &entries, &count, &err, err.count), let entries else { return [] }
        defer { bb_free(entries) }
        let list = UnsafeBufferPointer(start: entries, count: count)
        // Each entry's name and parent, to name an application by its path
        // inside the volume (what `bluebox run --app` takes to tell apart
        // applications of the same name).
        var names = [UInt32: String](minimumCapacity: count)
        var parents = [UInt32: UInt32](minimumCapacity: count)
        for e in list {
            var ent = e
            names[ent.cnid] = withUnsafeBytes(of: &ent.name) { macRoman(Array($0[1..<(1 + Int($0[0]))])) }
            parents[ent.cnid] = ent.parent
        }
        func inside(_ cnid: UInt32) -> String {
            var parts = [String](), id = cnid, hops = 0
            while let nm = names[id], let p = parents[id], hops < 64 {
                parts.append(nm)
                if p <= 2 { break } // the root folder (CNID 2) is the volume itself
                id = p
                hops += 1
            }
            return parts.reversed().joined(separator: "/")
        }
        let appl = fourCCValue("APPL"), fndr = fourCCValue("FNDR")
        let code = fourCCValue("CODE"), cfrg = fourCCValue("cfrg")
        var out = [IngestedFile]()
        for e in list where !e.is_dir {
            var ent = e
            let (type, creator): (UInt32, UInt32) = withUnsafeBytes(of: &ent.finder_info) { raw in
                func be32(_ at: Int) -> UInt32 {
                    (UInt32(raw[at]) << 24) | (UInt32(raw[at + 1]) << 16) | (UInt32(raw[at + 2]) << 8) | UInt32(raw[at + 3])
                }
                return (be32(0), be32(4))
            }
            guard (type == appl || type == fndr) && ent.rsrc_len > 0 else { continue }
            // Code only when the resource fork holds a CODE (68k) or cfrg
            // (PowerPC) resource, which `bluebox run` needs to launch it.
            var buf: UnsafeMutablePointer<UInt8>?
            var len = 0
            guard hfs_read_fork(v, &ent, true, &buf, &len, &err, err.count), let buf else { continue }
            defer { bb_free(buf) }
            var idx = rsrc_index()
            guard rsrc_parse(buf, len, &idx, &err, err.count) else { continue }
            defer { rsrc_index_free(&idx) }
            let types = UnsafeBufferPointer(start: idx.entries, count: idx.count)
            let hasCODE = types.contains { $0.type == code }
            let hasCfrg = types.contains { $0.type == cfrg }
            guard hasCODE || hasCfrg else { continue }
            out.append(IngestedFile(path: inside(ent.cnid), type: type, creator: creator,
                                    dataSize: Int(ent.data_len), rsrcSize: Int(ent.rsrc_len),
                                    hasCODE: hasCODE, hasCfrg: hasCfrg))
        }
        return out
    })?.0 ?? []
}

/// Extract every file of the image's HFS volume into a folder named after the
/// volume, next to the image.  Returns that folder.
func extractDiskImage(_ path: String, into dir: String, notes: inout [String],
                      keep: ((String) -> Bool)? = nil, options: IngestOptions = IngestOptions()) throws -> String {
    var found = [String]()
    let (root, more) = try withDiskImageVolume(path, options: options) { vol, vlen, format in
        try extractMacVolume(vol, vlen, format: format, path: path, into: dir, notes: &found, keep: keep)
    }
    notes += found + more
    return root
}

/// Copy a decoded Mac volume's files into a folder named after the volume,
/// under `dir` (next to the image).  Returns that folder; a Lisa or other
/// non-Mac volume is copied out as data or reported.
private func extractMacVolume(_ vol: UnsafeMutablePointer<UInt8>, _ vlen: Int, format: String,
                              path: String, into dir: String, notes: inout [String],
                              keep: ((String) -> Bool)?) throws -> String {
    var err = [CChar](repeating: 0, count: 256)
    // What was read, with what it held: a report then says which kind of
    // image a volume didn't come out of, and whether there was anything.
    guard let v = hfs_open(vol, vlen, &err, err.count) else {
        let empty = vlen >= 1536 && UnsafeBufferPointer(start: vol, count: 1536).allSatisfy { $0 == 0 }
        // A disk of another computer's (the PC disks of Apple's Windows
        // software, an Apple II's) is named for what it is.
        if let root = try extractLisaVolume(vol, vlen, path: path, into: dir, format: format,
                                                    notes: &notes, keep: keep) {
            return root
        }
        if let other = diskimage_other_volume(vol, vlen) {
            throw IngestError.diskImage(path, "\(String(cString: other)), not a Mac volume (\(format) of \(vlen / 1024)K)")
        }
        throw IngestError.diskImage(path, "\(cError(err)) (\(format) of \(vlen / 1024)K, type '\(classicTypeCreator(path))'"
                                        + (empty ? ", its first sectors empty)" : ")"))
    }
    defer { hfs_close(v) }
    // An HFS+ volume's name is its root folder's, read with the catalog.
    let sig = hfs_volume_info(v).pointee.signature
    if sig == 0x482B || sig == 0x4858 {
        var entries: UnsafeMutablePointer<hfs_entry>?
        var count = 0
        if hfs_list(v, &entries, &count, &err, err.count) { bb_free(entries) }
    }
    let volName = macRoman(Array(UnsafeBufferPointer(start: hfs_volume_name(v) + 1,
                                                     count: Int(hfs_volume_name(v)[0]))))
    let root = uniquePath(dir + "/" + hostName(volName.isEmpty ? "Untitled" : volName))
    let fm = FileManager.default
    try fm.createDirectory(atPath: root, withIntermediateDirectories: true)
    // The folder stands for the volume: runs mount it under its name.
    try? Data((volName.isEmpty ? "Untitled" : volName).utf8).write(to: URL(fileURLWithPath: root + "/.classic-volume"))

    // The volume's folders and files copied out (ForkStore's hfs_extract,
    // which Blue Box also mounts a program's disks with).
    final class Context {
        let keep: ((String) -> Bool)?
        var notes: [String] = []
        init(keep: ((String) -> Bool)?) { self.keep = keep }
    }
    let ctx = Context(keep: keep)
    let keepFn: hfs_keep_fn = { raw, rel in
        let ctx = Unmanaged<Context>.fromOpaque(raw!).takeUnretainedValue()
        return ctx.keep.map { $0(String(cString: rel!)) } ?? true
    }
    let noteFn: hfs_note_fn = { raw, msg in
        Unmanaged<Context>.fromOpaque(raw!).takeUnretainedValue().notes.append(String(cString: msg!))
    }
    let ok = hfs_extract(v, root, keepFn, noteFn, Unmanaged.passUnretained(ctx).toOpaque(), &err, err.count)
    notes += ctx.notes
    guard ok else { throw IngestError.diskImage(path, cError(err)) }
    keepFloppy(path, in: root)
    return root
}

/// A Lisa's disk (the Lisa Office System's, the Pascal Workshop's): its
/// files copied out as plain data into a folder named for the volume, to
/// read or convert; nothing on it runs on a Mac.  nil if vol is no Lisa
/// volume.
private func extractLisaVolume(_ vol: UnsafeMutablePointer<UInt8>, _ vlen: Int, path: String, into dir: String,
                               format: String, notes: inout [String],
                               keep: ((String) -> Bool)?) throws -> String? {
    var name = [CChar](repeating: 0, count: 33)
    guard lisafs_volume(vol, vlen, &name) else { return nil }
    let image = (path as NSString).lastPathComponent
    var err = [CChar](repeating: 0, count: 256)
    var entries: UnsafeMutablePointer<lisa_entry>?
    var count = 0
    guard lisafs_list(vol, vlen, &entries, &count, &err, err.count), let entries else {
        throw IngestError.diskImage(path, "a Lisa volume, not a Mac one (\(format) of \(vlen / 1024)K): \(cError(err))")
    }
    defer { lisafs_free(entries, count) }
    let lisaName = { (e: lisa_entry) -> String in
        withUnsafeBytes(of: e.name) { macRoman(Array($0.prefix { $0 != 0 })) }
    }
    let volName = macRoman(name.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) })
    let root = uniquePath(dir + "/" + hostName(volName.isEmpty ? "Lisa" : volName))
    let fm = FileManager.default
    try fm.createDirectory(atPath: root, withIntermediateDirectories: true)
    // Folders by their ids, each under its parent (0: the top).
    let list = Array(UnsafeBufferPointer(start: entries, count: count))
    var folders: [UInt16: String] = [0: ""]
    var pending = list.filter { $0.dir }
    while !pending.isEmpty {
        let before = pending.count
        pending.removeAll { e in
            guard let parent = folders[e.parent] else { return false }
            folders[e.id] = (parent.isEmpty ? "" : parent + "/") + hostName(lisaName(e))
            return true
        }
        if pending.count == before { break } // a folder whose parent isn't there: left out
    }
    // The Lisa counts seconds from 1901.
    let lisaEpoch = Date(timeIntervalSince1970: -2_177_452_800)
    var files = 0, short = [String]()
    for e in list where !e.dir {
        guard let folder = folders[e.parent] else { continue }
        let rel = (folder.isEmpty ? "" : folder + "/") + hostName(lisaName(e))
        if let keep, !keep(rel) { continue }
        let at = root + "/" + rel
        try fm.createDirectory(atPath: (at as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        let data = e.size > 0 ? Data(bytes: e.data, count: Int(e.size)) : Data()
        guard fm.createFile(atPath: at, contents: data) else { throw IngestError.diskImage(path, "cannot write \(at)") }
        if e.modified != 0 && e.modified < 0x8000_0000 {
            try? fm.setAttributes([.modificationDate: lisaEpoch.addingTimeInterval(TimeInterval(e.modified))],
                                  ofItemAtPath: at)
        }
        files += 1
        if e.partial { short.append(rel) }
    }
    notes.append("\(image): a Lisa volume, not a Mac one (\(format)): its \(files) files copied out as data,"
                 + " for reading; Lisa programs don't run on a Mac")
    if !short.isEmpty {
        notes.append("\(image): cut short (the rest of their block maps is in the disk's tags, which the image"
                     + " doesn't have): \(short.joined(separator: ", "))")
    }
    return root
}

/// A file's type and creator as 'TYPE'/'CRTR', for messages.
private func classicTypeCreator(_ path: String) -> String {
    var f = mac_file_summary()
    guard appledouble_read_summary(path, FileManager.default.fileExists(atPath: sidecarPath(path)), &f) else { return "?" }
    defer { mac_file_summary_free(&f) }
    let fi = withUnsafeBytes(of: f.finder_info) { Array($0) }
    func cc(_ at: Int) -> String { fourCCString(fi[at..<at + 4].reduce(0) { $0 << 8 | UInt32($1) }) }
    return "\(cc(0))'/'\(cc(4))"
}

/// A floppy disk's image (a sector dump of 400K, 720K, 800K or 1440K, or
/// Disk Copy 4.2 with its tags) is kept beside the volume it was, as
/// .classic-floppy: a program run from it then finds its disk in the
/// floppy drive, as its key-disk check expects (`floppyFor`).
func keepFloppy(_ path: String, in root: String) {
    let sizes: Set<Int> = [409_600, 737_280, 819_200, 1_474_560]
    guard let a = try? FileManager.default.attributesOfItem(atPath: path),
          let n = (a[.size] as? NSNumber)?.intValue else { return }
    var floppy = sizes.contains(n)
    if !floppy, n > 84, let h = FileHandle(forReadingAtPath: path) {
        let head = (try? h.read(upToCount: 84)) ?? Data()
        try? h.close()
        if head.count == 84, head[82] == 1, head[83] == 0 { // Disk Copy 4.2's 0x0100
            let be32 = { (o: Int) in head[o..<o + 4].reduce(0) { $0 << 8 | Int($1) } }
            floppy = sizes.contains(be32(64)) && 84 + be32(64) + be32(68) == n
        }
    }
    if floppy { try? FileManager.default.copyItem(atPath: path, toPath: root + "/.classic-floppy") }
}

/// The floppy image kept with the volume an application is on (keepFloppy).
func floppyFor(app: String) -> String? {
    guard let (root, _) = volumeRoot(containing: app) else { return nil }
    let f = root + "/.classic-floppy"
    return FileManager.default.fileExists(atPath: f) ? f : nil
}


