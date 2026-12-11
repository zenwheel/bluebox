// Fonts from the user's own System disk images.
//
// Blue Box draws with free look-alikes of the classic fonts.  The real ones
// are Apple's and do not ship with it, but a user with a System disk image
// can bring them in: `bluebox fonts import <image>` (or File > Import Fonts
// from Disk Image… in Blue Box.app) copies the image's font files into Blue
// Box's System Folder, whose Fonts folder every run opens (machine.c), so
// its families take the place of ours.

import CCore
import Foundation
import ForkStore

/// Blue Box's own Fonts folder, which runs open at startup.
func fontsFolder() -> String { defaultDisk() + "/System Folder/Fonts" }

private let fontTypes: [UInt32] = [0x464F_4E44 /* FOND */, 0x4E46_4E54 /* NFNT */, 0x464F_4E54 /* FONT */]

/// Copy the fonts of the System Folder on a disk image (raw, DiskCopy,
/// NDIF, .dmg, or any of these gzipped) into the Fonts folder.  A System 7.1
/// or later image has a Fonts folder of suitcases; an older one keeps its
/// fonts in the System file, and those become one suitcase, "System Fonts".
/// Returns the names of the files added.
func importFonts(fromImage path: String) throws -> [String] {
    let fm = FileManager.default
    let work = HostTemp.path("fonts")
    try fm.createDirectory(atPath: work, withIntermediateDirectories: true)
    defer { try? fm.removeItem(atPath: work) }
    var image = path
    if path.lowercased().hasSuffix(".gz") {
        image = work + "/image"
        guard fm.createFile(atPath: image, contents: nil), let out = FileHandle(forWritingAtPath: image) else {
            throw IngestError.unreadable(path)
        }
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/gunzip")
        p.arguments = ["-c", path]
        p.standardOutput = out
        try p.run()
        p.waitUntilExit()
        try? out.close()
        guard p.terminationStatus == 0 else { throw IngestError.diskImage(path, "could not decompress it") }
    }
    // Only what is in a System Folder's Fonts folder, and System files.
    var notes: [String] = []
    let root = try extractDiskImage(image, into: work + "/volume", notes: &notes) { rel in
        let parts = rel.split(separator: "/").map(String.init)
        guard let i = parts.firstIndex(of: "System Folder") else { return false }
        return (i + 2 < parts.count && parts[i + 1] == "Fonts") || (i + 2 == parts.count && parts[i + 1] == "System")
    }
    // The System Folder nearest the top of the volume.
    var systemFolders: [String] = []
    if let e = fm.enumerator(atPath: root) {
        for case let rel as String in e where (rel as NSString).lastPathComponent == "System Folder" {
            systemFolders.append(root + "/" + rel)
        }
    }
    guard let system = systemFolders.min(by: { $0.split(separator: "/").count < $1.split(separator: "/").count }) else {
        throw IngestError.diskImage(path, "no System Folder on it")
    }
    let dest = fontsFolder()
    try fm.createDirectory(atPath: dest, withIntermediateDirectories: true)
    var added: [String] = []
    let fonts = system + "/Fonts"
    if let names = try? fm.contentsOfDirectory(atPath: fonts), !names.isEmpty {
        for name in names.sorted() where !name.hasPrefix(".") && fontResources(fonts + "/" + name) != nil {
            for f in [name, "._" + name] {
                try? fm.removeItem(atPath: dest + "/" + f)
                try fm.copyItem(atPath: fonts + "/" + f, toPath: dest + "/" + f)
            }
            added.append(name)
        }
        // System 7.1 on: the System file keeps the bitmap strikes of the
        // families whose suitcases hold only outlines (Mac OS 8's Chicago
        // 12, Geneva 9 and 12, Monaco 9); the Font Manager took a family
        // from both by its name, so each strike goes into its family's
        // suitcase here.
        mergeSystemStrikes(system + "/System", into: added.map { dest + "/" + $0 })
    } else if let fork = fontResources(system + "/System") {
        // Before System 7.1: the fonts are in the System file.
        try writeSuitcase(fork, named: "System Fonts", in: dest)
        added.append("System Fonts")
    }
    guard !added.isEmpty else { throw IngestError.diskImage(path, "no fonts in its System Folder") }
    return added
}


/// A font suitcase ('FFIL'/'DMOV') of these font resources, in a folder.
private func writeSuitcase(_ fork: Data, named name: String, in dest: String) throws {
    let fm = FileManager.default
    var mf = mac_file()
    let data = fork.withUnsafeBytes { buf -> UnsafeMutablePointer<UInt8> in
        let p = UnsafeMutablePointer<UInt8>.allocate(capacity: max(buf.count, 1))
        p.initialize(from: buf.bindMemory(to: UInt8.self).baseAddress!, count: buf.count)
        return p
    }
    defer { data.deallocate() }
    mf.rsrc = data
    mf.rsrc_len = fork.count
    withUnsafeMutableBytes(of: &mf.finder_info) { fi in
        for (k, b) in Array("FFILDMOV".utf8).enumerated() { fi[k] = b }
    }
    mf.has_finder_info = true
    withUnsafeMutableBytes(of: &mf.name) { n in
        for (k, b) in Array(name.utf8.prefix(31)).enumerated() { n[k] = b }
    }
    let out = dest + "/" + name
    try? fm.removeItem(atPath: out)
    try? fm.removeItem(atPath: dest + "/._" + name)
    try writeAppleDouble(&mf, to: out)
}

/// The font types of files that are fonts themselves: suitcases ('FFIL',
/// 'tfil' TrueType, 'ffil'), and loose 'FONT' files of Font/DA Mover's day.
private let fontFileTypes: Set<UInt32> = Set(["FFIL", "tfil", "ffil", "FONT", "sfnt"].map(fourCCValue))

/// Copy the user's own fonts into the Fonts folder: a disk image's System
/// Folder (importFonts(fromImage:)), or font files themselves: a suitcase,
/// a System file (whose fonts become one suitcase named after it, "System
/// Fonts" for one called System), a folder of them, or an archive or
/// MacBinary file holding them.  Returns the names of the files added.
func importFonts(from path: String, into dest: String = fontsFolder()) throws -> [String] {
    let fm = FileManager.default
    var isDir: ObjCBool = false
    guard fm.fileExists(atPath: path, isDirectory: &isDir) else { throw IngestError.unreadable(path) }
    var root = path
    var files: [IngestedFile]
    if isDir.boolValue {
        files = scan(path)
    } else {
        switch classify(path) {
        case .diskImage:
            guard dest == fontsFolder() else { throw IngestError.diskImage(path, "a disk image's fonts go to Blue Box's own folder") }
            return try importFonts(fromImage: path)
        case .appleDouble:
            root = (path as NSString).deletingLastPathComponent
            files = summarise(path, sidecar: fm.fileExists(atPath: sidecarPath(path))).map { [$0] } ?? []
        case .macBinary, .archive:
            let work = HostTemp.path("fonts")
            try fm.createDirectory(atPath: work, withIntermediateDirectories: true)
            defer { try? fm.removeItem(atPath: work) }
            let entry = try ingest(path, library: work).entry
            root = entry
            return try importFontFiles(scan(entry), from: root, into: dest)
        case .plain: throw IngestError.notAnArchive(path)
        }
    }
    return try importFontFiles(files, from: root, into: dest)
}

private func importFontFiles(_ files: [IngestedFile], from root: String, into dest: String) throws -> [String] {
    let fm = FileManager.default
    try fm.createDirectory(atPath: dest, withIntermediateDirectories: true)
    var added: [String] = []
    for f in files {
        let name = (f.path as NSString).lastPathComponent
        if fontFileTypes.contains(f.type), fontResources(f.path) != nil {
            for n in [name, "._" + name] {
                let from = ((f.path as NSString).deletingLastPathComponent as NSString).appendingPathComponent(n)
                guard fm.fileExists(atPath: from) else { continue }
                try? fm.removeItem(atPath: dest + "/" + n)
                try fm.copyItem(atPath: from, toPath: dest + "/" + n)
            }
            if !fm.fileExists(atPath: dest + "/" + name) { _ = fm.createFile(atPath: dest + "/" + name, contents: Data()) }
            added.append(name)
        } else if f.type == fourCCValue("zsys"), let fork = fontResources(f.path) {
            let suitcase = name == "System" ? "System Fonts" : name + " Fonts"
            try writeSuitcase(fork, named: suitcase, in: dest)
            added.append(suitcase)
        }
    }
    guard !added.isEmpty else { throw IngestError.diskImage(root, "no fonts in it (suitcases or a System file)") }
    return added
}

/// A resource of a fork, its data copied.
private struct FontRes {
    var type: UInt32, id: Int16, name: [UInt8], attrs: UInt8, data: [UInt8]
}

private func readResources(_ path: String) -> (mac_file, [FontRes])? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    var idx = rsrc_index()
    guard mf.rsrc_len > 0, rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, &err, err.count) else {
        mac_file_free(&mf)
        return nil
    }
    defer { rsrc_index_free(&idx) }
    var out: [FontRes] = []
    for i in 0..<idx.count {
        var e = idx.entries[i]
        let d = rsrc_data(mf.rsrc, &idx, &e)!
        let name = withUnsafeBytes(of: e.name) { Array($0.prefix { $0 != 0 }) }
        out.append(FontRes(type: e.type, id: e.id, name: name, attrs: e.attrs,
                           data: Array(UnsafeBufferPointer(start: d, count: Int(e.data_len)))))
    }
    return (mf, out)
}

private func writeResources(_ mf: inout mac_file, _ res: [FontRes], to path: String) throws {
    var specs: [rsrc_spec] = []
    var keep: [UnsafeMutablePointer<UInt8>] = []
    var names: [UnsafeMutablePointer<CChar>] = []
    defer {
        keep.forEach { $0.deallocate() }
        names.forEach { free($0) }
    }
    for r in res {
        let p = UnsafeMutablePointer<UInt8>.allocate(capacity: max(r.data.count, 1))
        p.initialize(from: r.data, count: r.data.count)
        keep.append(p)
        var spec = rsrc_spec()
        spec.type = r.type
        spec.id = r.id
        spec.attrs = r.attrs
        spec.data = UnsafePointer(p)
        spec.len = UInt32(r.data.count)
        if !r.name.isEmpty, let n = strdup(r.name.map { CChar(bitPattern: $0) } + [0]) {
            names.append(n)
            spec.name = UnsafePointer(n)
        }
        specs.append(spec)
    }
    var out: UnsafeMutablePointer<UInt8>?
    var len = 0
    guard rsrc_build(specs, specs.count, &out, &len), let out else { throw IngestError.unreadable(path) }
    defer { bb_free(out) }
    let saved = (mf.rsrc, mf.rsrc_len)
    mf.rsrc = out
    mf.rsrc_len = len
    defer { mf.rsrc = saved.0; mf.rsrc_len = saved.1 }
    try writeAppleDouble(&mf, to: path)
}

private let FOND: UInt32 = 0x464F_4E44, NFNT: UInt32 = 0x4E46_4E54, FONT: UInt32 = 0x464F_4E54

private func be16(_ d: [UInt8], _ at: Int) -> Int { at + 2 <= d.count ? Int(d[at]) << 8 | Int(d[at + 1]) : 0 }

/// A FOND's name (the resource's), lowercased.
private func familyName(_ r: FontRes) -> String { String(decoding: r.name, as: UTF8.self).lowercased() }

/// A FOND's font association table: (size, style, id).
private func associations(_ fond: [UInt8]) -> [(Int, Int, Int16)] {
    guard fond.count >= 54 else { return [] }
    let n = be16(fond, 52) + 1
    return (0..<n).compactMap { i in
        let at = 54 + i * 6
        guard at + 6 <= fond.count else { return nil }
        return (be16(fond, at), be16(fond, at + 2), Int16(truncatingIfNeeded: be16(fond, at + 4)))
    }
}

/// The strikes of the System file's families put into the suitcases with
/// families of the same names (their FONDs given the entries, each strike
/// an NFNT of an ID the suitcase doesn't use), unless a suitcase has that
/// size and style already.
private func mergeSystemStrikes(_ systemFile: String, into suitcases: [String]) {
    guard let (sysFile, sys) = readResources(systemFile) else { return }
    var sysMF = sysFile
    mac_file_free(&sysMF)
    for fond in sys where fond.type == FOND {
        let strikes = associations(fond.data).filter { $0.0 != 0 }
        guard !strikes.isEmpty else { continue }
        for path in suitcases {
            guard var (mf, res) = readResources(path) else { continue }
            defer { mac_file_free(&mf) }
            guard let fi = res.firstIndex(where: { $0.type == FOND && familyName($0) == familyName(fond) }) else { continue }
            var assoc = associations(res[fi].data)
            var used = Set(res.filter { $0.type == NFNT || $0.type == FONT || $0.type == 0x7366_6E74 }.map { $0.id })
            var changed = false
            for (size, style, id) in strikes where !assoc.contains(where: { $0.0 == size && $0.1 == style }) {
                guard let font = sys.first(where: { ($0.type == NFNT || $0.type == FONT) && $0.id == id }) else { continue }
                var newID = id
                while used.contains(newID) { newID = newID == Int16.max ? 1024 : newID + 1 }
                used.insert(newID)
                res.append(FontRes(type: NFNT, id: newID, name: [], attrs: font.attrs, data: font.data))
                assoc.append((size, style, newID))
                changed = true
            }
            guard changed else { break }
            assoc.sort { ($0.0, $0.1) < ($1.0, $1.1) }
            // the table grows: the offsets past it (widths, kerning, styles) move with it
            var d = res[fi].data
            let oldLen = 2 + associations(d).count * 6
            var table: [UInt8] = [UInt8((assoc.count - 1) >> 8), UInt8((assoc.count - 1) & 0xFF)]
            for (size, style, id) in assoc {
                table += [UInt8(size >> 8), UInt8(size & 0xFF), UInt8(style >> 8), UInt8(style & 0xFF),
                          UInt8(UInt16(bitPattern: id) >> 8), UInt8(UInt16(bitPattern: id) & 0xFF)]
            }
            let delta = table.count - oldLen
            for off in [16, 20, 24] where d.count >= off + 4 {
                let v = Int(d[off]) << 24 | Int(d[off + 1]) << 16 | Int(d[off + 2]) << 8 | Int(d[off + 3])
                if v > 52 {
                    let nv = v + delta
                    d[off] = UInt8(nv >> 24 & 0xFF); d[off + 1] = UInt8(nv >> 16 & 0xFF)
                    d[off + 2] = UInt8(nv >> 8 & 0xFF); d[off + 3] = UInt8(nv & 0xFF)
                }
            }
            d = Array(d[0..<52]) + table + Array(d[(52 + oldLen)...])
            res[fi].data = d
            try? writeResources(&mf, res, to: path)
            break
        }
    }
}

/// A file's font resources (FOND, NFNT, FONT) as a resource fork, or nil
/// if it has none.
private func fontResources(_ path: String) -> Data? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    guard mf.rsrc_len > 0 else { return nil }
    var idx = rsrc_index()
    guard rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, &err, err.count) else { return nil }
    let hasFont = (0..<idx.count).contains { fontTypes.contains(idx.entries[$0].type) }
    rsrc_index_free(&idx)
    guard hasFont else { return nil }
    var out: UnsafeMutablePointer<UInt8>?
    var len = 0
    guard rsrc_filter(mf.rsrc, mf.rsrc_len, fontTypes, fontTypes.count, &out, &len, &err, err.count), let out else {
        return nil
    }
    defer { bb_free(out) }
    return Data(bytes: out, count: len)
}

/// The font files in the Fonts folder.
func installedFonts() -> [String] {
    ((try? FileManager.default.contentsOfDirectory(atPath: fontsFolder())) ?? [])
        .filter { !$0.hasPrefix(".") }.sorted()
}

/// bluebox fonts [import <disk image or font files>...]
func fontsCommand(_ args: [String]) {
    guard let first = args.first else {
        let fonts = installedFonts()
        print(fonts.isEmpty ? "no fonts in \(fontsFolder()): Blue Box's own look-alikes are used" :
              fonts.joined(separator: "\n"))
        return
    }
    guard first == "import", args.count > 1 else { usage() }
    var failed = false
    for image in args.dropFirst() {
        do {
            let added = try importFonts(from: image)
            print("\((image as NSString).lastPathComponent): \(added.joined(separator: ", "))")
        } catch {
            FileHandle.standardError.write("\((image as NSString).lastPathComponent): \(error)\n".data(using: .utf8)!)
            failed = true
        }
    }
    if failed { exit(1) }
}
