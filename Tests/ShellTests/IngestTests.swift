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
