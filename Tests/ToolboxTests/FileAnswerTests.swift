// `bluebox run --headless --file-answer PATH`: a headless run's open and
// save dialogs answered from the command line, one path each, on macOS and
// Linux alike (Linux's runs had them cancelled).  A small 68k program asks
// StandardGetFile for a file and ends at once when it is given one; with
// none it waits until its instructions run out.

import BlueBoxHost
import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

@Suite(.trackedBlocks) struct FileAnswers {
    /// A 68k application at path: StandardGetFile, then _ExitToShell if
    /// the reply's sfGood, else round and round.
    private func writeAsker(_ path: String) {
        let code: [UInt16] = [
            0x4FEF, 0xFFA0,         // 0   lea -96(sp),sp
            0x244F,                 // 4   movea.l sp,a2           the reply
            0x42A7,                 // 6   clr.l -(sp)             no file filter
            0x3F3C, 0xFFFF,         // 8   move.w #-1,-(sp)        every type
            0x42A7,                 // 12  clr.l -(sp)             no type list
            0x2F0A,                 // 14  move.l a2,-(sp)
            0x3F3C, 0x0006,         // 16  move.w #6,-(sp)         StandardGetFile
            0xA9EA,                 // 20  _Pack3
            0x4A12,                 // 22  tst.b (a2)              sfGood
            0x6702,                 // 24  beq.s 28
            0xA9F4,                 // 26  _ExitToShell
            0x60FE,                 // 28  bra.s 28
        ]
        let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0))
        let code0 = cat(be32(40), be32(256), be32(8), be32(32), jt)
        let code1 = cat(be16(0), be16(1), code.flatMap { be16(Int($0)) })
        let size = cat(be16(0x4080), be32(0x80000), be32(0x80000))
        var fork = buildFork([
            TestResource(type: "CODE", id: 0, data: code0),
            TestResource(type: "CODE", id: 1, data: code1),
            TestResource(type: "SIZE", id: -1, data: size),
        ])
        var f = mac_file()
        var empty: [UInt8] = []
        empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
        fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
        withUnsafeMutableBytes(of: &f.finder_info) { raw in
            for (i, b) in Array("APPLAskr".utf8).enumerated() { raw[i] = b }
        }
        f.has_finder_info = true
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_write(path, &f, &err, err.count))
    }

    /// A headless run of the program: its output, and how many
    /// instructions it ran (the run's own count, from --census's line).
    private func run(_ app: String, home: String, extra: [String]) throws -> String {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
        p.arguments = ["run", app, "--headless", "--no-jit", "--max", "40000000"] + extra
        var env = ProcessInfo.processInfo.environment
        env["HOME"] = home
        p.environment = env
        let out = Pipe()
        p.standardOutput = out
        p.standardError = out
        try p.run()
        let text = String(decoding: out.fileHandleForReading.readToEndRetrying(), as: UTF8.self)
        p.waitUntilExit()
        return text
    }

    @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
    func headlessDialogsTakeTheAnswer() throws {
        let root = testTempRoot.appendingPathComponent("bluebox-fileanswer-\(UUID().uuidString.prefix(8))").path
        try FileManager.default.createDirectory(atPath: root + "/home", withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: root) }
        let app = root + "/Asker"
        writeAsker(app)
        let doc = root + "/Letter"
        _ = FileManager.default.createFile(atPath: doc, contents: Data("Dear friend".utf8))
        let answered = try run(app, home: root + "/home", extra: ["--file-answer", doc])
        #expect(answered.contains("file dialog answered with \(doc)"), "\(answered)")
        #expect(!answered.contains("instruction limit"), "\(answered)")
        // Without one the dialog is cancelled: the program goes round until
        // its instructions run out.
        let cancelled = try run(app, home: root + "/home", extra: [])
        #expect(!cancelled.contains("file dialog answered"))
        #expect(cancelled.contains("instruction limit"), "\(cancelled)")
    }
}
