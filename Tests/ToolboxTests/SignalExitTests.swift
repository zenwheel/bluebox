import Foundation
import ForkStore
import Testing

/// SIGINT, SIGTERM and SIGHUP end a run through exit, its atexit work done,
/// even while the emulator thread is busy: the exit is made on a queue of
/// its own (Temp.swift's exitOnSignals), not in the signal handler.
@Suite(.trackedBlocks) struct SignalExitTests {
    /// A 68k program that loops for ever (BRA.S to itself).
    private func loopingProgram(in dir: String) -> String {
        let code0 = cat(be32(40), be32(256), be32(8), be32(32), be16(0), be16(0x3F3C), be16(1), be16(0xA9F0))
        let code1 = cat(be16(0), be16(1), be16(0x60FE))
        var fork = buildFork([
            TestResource(type: "CODE", id: 0, data: code0),
            TestResource(type: "CODE", id: 1, data: code1),
            TestResource(type: "SIZE", id: -1, data: cat(be16(0), be32(0x80000), be32(0x80000))),
        ])
        try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        let path = dir + "/Loop"
        var f = mac_file()
        f.has_finder_info = true
        withUnsafeMutableBytes(of: &f.finder_info) { b in
            for (i, c) in "APPLLoop".utf8.enumerated() { b[i] = c }
        }
        var empty: [UInt8] = []
        empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
        fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_write(path, &f, &err, err.count))
        return path
    }

    @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"),
          arguments: [SIGINT, SIGTERM, SIGHUP])
    func aSignalEndsABusyRunThroughExit(sig: Int32) throws {
        let dir = tempDir().path
        let app = loopingProgram(in: dir + "/Program")
        let p = Process()
        p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
        // Far more instructions than it runs in the test's time.
        // (--log seg: the program's segment loaded says it is running)
        p.arguments = ["run", app, "--headless", "--max", "1000000000000", "--log", "seg"]
        var env = ProcessInfo.processInfo.environment
        env["HOME"] = dir
        env["BLUEBOX_LIBRARY"] = nil
        env["TMPDIR"] = dir
        // An atexit procedure that says it ran: the screen's dirty-row check
        // reports at exit.
        env["BLUEBOX_DIRTY_VERIFY"] = "1"
        p.environment = env
        let out = dir + "/out.txt"
        _ = FileManager.default.createFile(atPath: out, contents: nil)
        let handle = try FileHandle(forWritingTo: URL(fileURLWithPath: out))
        p.standardOutput = handle
        p.standardError = handle
        p.standardInput = FileHandle.nullDevice
        try p.run()
        // Running: the program's loop on the emulator thread, once its code
        // is loaded.  Waited for, not slept for: an emulated, loaded host
        // can take seconds to get there, and a sleep there can end early
        // (Rosetta interrupts it at another child's exit).
        let running = waitUntil(60, every: 20_000) {
            ((try? String(contentsOfFile: out, encoding: .utf8)) ?? "").contains("seg: loaded CODE 1")
        }
        #expect(running, "the program never ran")
        usleep(200_000) // into its loop
        #expect(p.isRunning)
        let sent = Date()
        kill(p.processIdentifier, sig)
        p.waitUntilExit()
        try handle.close()
        let text = (try? String(contentsOfFile: out, encoding: .utf8)) ?? ""
        #expect(p.terminationReason == .exit, "ended by the signal itself, not through exit: \(text)")
        #expect(p.terminationStatus == 128 + sig)
        #expect(text.contains("dirty: verified"), "the atexit work: \(text)")
        #expect(Date().timeIntervalSince(sent) < 3) // well before the backstop
    }
}
