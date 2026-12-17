// bluebox import of an archive (Ingest.swift): unar unpacks it, the forks
// as "._" sidecars, and the program lands in the library.  The archive is
// a synthetic program in BinHex, which goes through unar as StuffIt and
// Compact Pro do; skipped where unar is not installed.

import CCore
import ForkStore
import Foundation
import Testing
@testable import BlueBoxShell

/// BinHex 4.0 (.hqx) of a file, as BinHex and StuffIt wrote it: the
/// header, the data fork and the resource fork, each with its CRC, 0x90
/// escaped (its run-length marker), six bits to a character.
func binHex(name: String, type: String, creator: String, data: [UInt8], rsrc: [UInt8]) -> String {
    func crc(_ bytes: [UInt8]) -> [UInt8] {
        var c: UInt16 = 0
        for b in bytes {
            c ^= UInt16(b) << 8
            for _ in 0..<8 { c = c & 0x8000 != 0 ? c << 1 ^ 0x1021 : c << 1 }
        }
        return [UInt8(c >> 8), UInt8(c & 0xFF)]
    }
    func be32(_ v: Int) -> [UInt8] { [24, 16, 8, 0].map { UInt8(v >> $0 & 0xFF) } }
    let header = [UInt8(name.utf8.count)] + Array(name.utf8) + [0] + Array(type.utf8) + Array(creator.utf8) + [0, 0]
        + be32(data.count) + be32(rsrc.count)
    let plain = header + crc(header) + data + crc(data) + rsrc + crc(rsrc)
    let escaped = plain.flatMap { $0 == 0x90 ? [0x90, 0] : [$0] }
    let alphabet = Array("!\"#$%&'()*+,-012345689@ABCDEFGHIJKLMNPQRSTUVXYZ[`abcdefhijklmpqr")
    var chars: [Character] = [":"]
    var acc = 0, bits = 0
    for b in escaped {
        acc = acc << 8 | Int(b)
        bits += 8
        while bits >= 6 {
            bits -= 6
            chars.append(alphabet[acc >> bits & 63])
        }
        acc &= (1 << bits) - 1
    }
    if bits > 0 { chars.append(alphabet[acc << (6 - bits) & 63]) }
    chars.append(":")
    let lines = stride(from: 0, to: chars.count, by: 64).map { String(chars[$0..<min($0 + 64, chars.count)]) }
    return "(This file must be converted with BinHex 4.0)\n\n" + lines.joined(separator: "\n") + "\n"
}

@Suite struct ArchiveImport {
    /// A 68k program with no data fork, as most were: unar writes only its
    /// sidecar, and the import gives it an empty data file.  (Linux's unar
    /// refused the -nq macOS's takes, so no archive imported there.)
    @Test(.enabled(if: findUnar() != nil, "needs unar")) func binHexProgramLandsInTheLibrary() throws {
        let folder = NSTemporaryDirectory() + "bluebox-ingest-\(UUID().uuidString)"
        try FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: folder) }
        // CODE 1: moveq #0,d0; rts.  0x90 in the vers resource, escaped.
        let resources: [(UInt32, [UInt8])] = [(0x434F_4445, [0x70, 0x00, 0x4E, 0x75]), (0x7665_7273, [1, 0, 0x90, 0])]
        let all = resources.flatMap { $0.1 }
        var specs: [rsrc_spec] = []
        var fork: UnsafeMutablePointer<UInt8>?
        var len = 0
        let built: Bool = all.withUnsafeBufferPointer { buf in
            var at = 0
            for r in resources {
                specs.append(rsrc_spec(type: r.0, id: 1, name: nil, attrs: 0, data: buf.baseAddress! + at,
                                       len: UInt32(r.1.count), name_len: 0))
                at += r.1.count
            }
            return rsrc_build(&specs, specs.count, &fork, &len)
        }
        try #require(built && fork != nil)
        let rsrc = Array(UnsafeBufferPointer(start: fork, count: len))
        bb_free(fork)
        let archive = folder + "/Hex Test.hqx"
        try binHex(name: "Hex Test", type: "APPL", creator: "BBhx", data: [], rsrc: rsrc)
            .write(toFile: archive, atomically: true, encoding: .utf8)

        let (entry, notes) = try ingest(archive, library: folder + "/Library")
        #expect(notes.isEmpty)
        let files = scan(entry)
        try #require(files.count == 1)
        let program = files[0]
        #expect((program.path as NSString).lastPathComponent == "Hex Test")
        #expect(program.isApplication && program.creator == fourCCValue("BBhx"))
        #expect(program.hasCODE && program.rsrcSize == rsrc.count && program.dataSize == 0)
        #expect(FileManager.default.fileExists(atPath: program.path))
        #expect(FileManager.default.fileExists(atPath: sidecarPath(program.path)))
    }

    /// A document with only a data fork, as Director's movies were: macOS's
    /// unar keeps its type and creator as the file's own Finder info (an
    /// extended attribute), which a copy to Linux loses, and Linux's unar
    /// drops them.  The import gives it a sidecar with them on both.
    @Test(.enabled(if: findUnar() != nil, "needs unar")) func dataOnlyFileGetsASidecar() throws {
        let folder = NSTemporaryDirectory() + "bluebox-ingest-\(UUID().uuidString)"
        try FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: folder) }
        let archive = folder + "/Movie.hqx"
        try binHex(name: "Clashing Rocks", type: "MV93", creator: "MD93", data: Array("XFIR movie".utf8), rsrc: [])
            .write(toFile: archive, atomically: true, encoding: .utf8)

        let (entry, notes) = try ingest(archive, library: folder + "/Library")
        #expect(notes.isEmpty)
        let path = entry + "/Clashing Rocks"
        #expect(FileManager.default.fileExists(atPath: path))
        try #require(FileManager.default.fileExists(atPath: sidecarPath(path)))
        let side = try Data(contentsOf: URL(fileURLWithPath: sidecarPath(path)))
        #expect(side.range(of: Data("MV93MD93".utf8)) != nil)
        #expect(!appledouble_has_native(path))
    }
}

/// A resource fork holding one CODE resource (a 68k program's smallest),
/// for a synthetic application.
private func codeFork() -> [UInt8] {
    var spec = rsrc_spec(type: fourCCValue("CODE"), id: 1, name: nil, attrs: 0,
                         data: nil, len: 4, name_len: 0)
    var fork: UnsafeMutablePointer<UInt8>?
    var len = 0
    let built = [UInt8]([0x70, 0x00, 0x4E, 0x75]).withUnsafeBufferPointer { buf -> Bool in
        spec.data = buf.baseAddress
        return rsrc_build(&spec, 1, &fork, &len)
    }
    guard built, let fork else { return [] }
    defer { bb_free(fork) }
    return Array(UnsafeBufferPointer(start: fork, count: len))
}

/// A bare HFS volume (ForkStore's hfs_build) holding the given files in the
/// root folder, each type/creator/data/rsrc as named.
private func hfsImage(name: String, files: [(name: String, type: String, creator: String, rsrc: [UInt8])]) -> [UInt8]? {
    var entries = [hfs_build_entry](repeating: hfs_build_entry(), count: files.count)
    var buffers: [UnsafeMutablePointer<UInt8>] = []
    defer { buffers.forEach { $0.deallocate() } }
    for (i, f) in files.enumerated() {
        entries[i].cnid = UInt32(16 + i)
        entries[i].parent = 2
        withUnsafeMutableBytes(of: &entries[i].name) { n in
            let b = Array(f.name.utf8); n[0] = UInt8(b.count)
            for (k, c) in b.enumerated() { n[1 + k] = c }
        }
        withUnsafeMutableBytes(of: &entries[i].finder_info) { fi in
            for (k, c) in Array((f.type + f.creator).utf8).enumerated() { fi[k] = c }
        }
        if !f.rsrc.isEmpty {
            let p = UnsafeMutablePointer<UInt8>.allocate(capacity: f.rsrc.count)
            p.initialize(from: f.rsrc, count: f.rsrc.count)
            buffers.append(p)
            entries[i].rsrc = UnsafePointer(p)
            entries[i].rsrc_len = UInt32(f.rsrc.count)
        }
        entries[i].create_date = 0xB000_0000
        entries[i].modify_date = 0xB000_0001
    }
    var p = hfs_build_params()
    withUnsafeMutableBytes(of: &p.name) { n in
        let b = Array(name.utf8); n[0] = UInt8(b.count)
        for (k, c) in b.enumerated() { n[1 + k] = c }
    }
    p.size = 800 * 1024
    var out: UnsafeMutablePointer<UInt8>?
    var err = [CChar](repeating: 0, count: 256)
    guard hfs_build(&p, entries, entries.count, &out, &err, err.count), let out else { return nil }
    defer { bb_free(out) }
    return Array(UnsafeBufferPointer(start: out, count: Int(p.size)))
}

/// The census reads a disk image sitting in the library as a file and lists
/// the applications inside it, so the walk can run them (applicationsInImage
/// / `bluebox apps`).  A raw HFS floppy with an application and a plain
/// document: only the application is found, named by its path in the volume;
/// a document, an applicationless image, and a folder with no image are not.
@Suite struct ProgramsInsideDiskImages {
    @Test func anApplicationOnAFloppyIsFound() throws {
        let folder = NSTemporaryDirectory() + "bluebox-image-\(UUID().uuidString)"
        try FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: folder) }
        let fork = codeFork()
        try #require(!fork.isEmpty)
        let image = try #require(hfsImage(name: "Floppy", files: [
            ("The Program", "APPL", "BBap", fork),
            ("Read Me", "TEXT", "ttxt", []),
        ]))
        let path = folder + "/Disk.image"
        try Data(image).write(to: URL(fileURLWithPath: path))

        let apps = applicationsInImage(path)
        try #require(apps.count == 1)
        #expect(apps[0].isApplication && apps[0].creator == fourCCValue("BBap"))
        #expect(apps[0].hasCODE && !apps[0].hasCfrg)
        #expect(apps[0].path == "The Program")
    }

    @Test func anImageWithNoApplicationFindsNothing() throws {
        let folder = NSTemporaryDirectory() + "bluebox-image-\(UUID().uuidString)"
        try FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: folder) }
        // A typed APPL with no code (a data file) is not a program.
        let image = try #require(hfsImage(name: "Art", files: [
            ("Picture", "PNTG", "MPNT", []),
            ("Stub", "APPL", "BBap", []),
        ]))
        let path = folder + "/Art.img"
        try Data(image).write(to: URL(fileURLWithPath: path))
        #expect(applicationsInImage(path).isEmpty)
        // A file that is not an image at all is read as holding nothing.
        let notImage = folder + "/plain.image"
        try Data("not a disk image".utf8).write(to: URL(fileURLWithPath: notImage))
        #expect(applicationsInImage(notImage).isEmpty)
    }
}

/// What the library lists as programs: a file with an application's or the
/// Finder's type and no code (a volume's old Desktop file is 'FNDR'/'ERIK')
/// is not one, and a Finder with code is.
@Suite struct ProgramsWithCode {
    func file(_ type: String, _ creator: String, code: Bool = false, ppc: Bool = false) -> IngestedFile {
        IngestedFile(path: "/x", type: fourCCValue(type), creator: fourCCValue(creator), dataSize: 0, rsrcSize: 0,
                     hasCODE: code, hasCfrg: ppc)
    }

    @Test func theDesktopFileIsNotAProgram() {
        let desktop = file("FNDR", "ERIK")
        #expect(!desktop.runsAlone && !desktop.isFinder && !desktop.isLaunchable)
        #expect(!file("APPL", "kajr").runsAlone)
    }

    @Test func finderAndProgramsWithCodeAre() {
        #expect(file("FNDR", "MACS", code: true).isFinder && file("FNDR", "MACS", code: true).runsAlone)
        #expect(file("FNDR", "MACS", ppc: true).isLaunchable)
        #expect(file("APPL", "ttxt", code: true).runsAlone)
        #expect(file("cdev", "xxxx").runsAlone) // run in the Control Panel's host
    }
}
