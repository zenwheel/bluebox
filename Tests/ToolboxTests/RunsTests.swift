import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

// The Process Manager between runs (PLAN.md M21 phase 2): each program its
// own host process, the Process Manager's list made from the folder of
// runs listening for Apple events.  Stand-ins (a sleeping process with an
// entry in the folder) and, when the bluebox executable is built, real
// headless runs.  Every test here uses a folder of runs of its own, so the
// user's own runs are never seen, brought forward or asked to quit.

private func code(_ s: String) -> Int32 { Int32(bitPattern: fourCC(s)) }

/// A folder of runs of the test's own (short: a socket's path is at most
/// 104 bytes), used until the returned closure is called.
private func privateRunsFolder() -> (String, () -> Void) {
    let path = testTempRoot.path + "/" + "bbr-" + UUID().uuidString.prefix(8).lowercased()
    aem_set_socket_folder(path)
    return (path, {
        aem_set_socket_folder(nil)
        try? FileManager.default.removeItem(atPath: path)
    })
}

/// A process standing in for a run: listed under a signature, with what it
/// says of itself.
private final class StandIn {
    let process = Process()
    let entry: String
    var pid: Int32 { process.processIdentifier }

    init(folder: String, signature: String, name: String, type: String = "APPL", path: String = "",
         launcher: Int32 = 0, started: Int = Int(Date().timeIntervalSince1970), sizeFlags: UInt16 = 0,
         memory: (UInt32, UInt32)? = nil, gestalt: [(String, UInt32)] = []) throws {
        process.executableURL = URL(fileURLWithPath: "/bin/sleep")
        process.arguments = ["30"]
        try process.run()
        entry = folder + "/\(process.processIdentifier)." + String(format: "%08X", fourCC(signature))
        let n = Array(name.utf8)
        var info = [UInt8(n.count)] + n + Array(type.utf8) + Array(path.utf8) + [0]
        info += be32(UInt32(bitPattern: launcher)) + be32(UInt32(started)) + be16(Int(sizeFlags))
        if let (partition, used) = memory { info += be32(partition) + be32(used) }
        if !gestalt.isEmpty { info += be16(gestalt.count) + gestalt.flatMap { be32(fourCC($0.0)) + be32($0.1) } }
        _ = FileManager.default.createFile(atPath: entry + ".info", contents: Data(info))
        _ = FileManager.default.createFile(atPath: entry, contents: nil)
    }

    func end() {
        unlink(entry)
        unlink(entry + ".info")
        // SIGKILL, not terminate()'s SIGTERM: on Linux, Foundation's Process
        // leaves the child the signals the test's thread blocks, and sleep
        // then ran out its 30 seconds.
        kill(process.processIdentifier, SIGKILL)
        process.waitUntilExit()
    }
}

/// The processes the Process Manager lists, by serial number.
private func listed() -> [(UInt32, UInt32)] {
    let psn = tb_NewPtr(8, false, true)
    var out: [(UInt32, UInt32)] = []
    while tb_GetNextProcess(psn) == 0 { out.append((rd32(psn), rd32(psn + 4))) }
    tb_DisposePtr(psn)
    return out
}

private func psn(_ hi: UInt32, _ lo: UInt32) -> UInt32 {
    let p = tb_NewPtr(8, false, true)
    wr32(p, hi)
    wr32(p + 4, lo)
    return p
}

private func info(of p: UInt32) -> (Int16, UInt32, String) {
    let info = tb_NewPtr(Int32(ProcessInfoRec_SIZEOF), false, true), name = tb_NewPtr(32, false, true)
    wr32(info + UInt32(ProcessInfoRec_processInfoLength_off), UInt32(ProcessInfoRec_SIZEOF))
    wr32(info + UInt32(ProcessInfoRec_processName_off), name)
    wr32(info + UInt32(ProcessInfoRec_processAppSpec_off), 0)
    let err = tb_GetProcessInformation(p, info)
    return (err, info, pstring(at: name))
}

private func same(_ a: UInt32, _ b: UInt32) -> Bool {
    let out = tb_NewPtr(2, false, true)
    #expect(tb_SameProcess(a, b, out) == 0)
    return rd8(out) != 0
}

private func front() -> (UInt32, UInt32) {
    let p = tb_NewPtr(8, false, true)
    #expect(tb_GetFrontProcess(p, 0) == 0)
    return (rd32(p), rd32(p + 4))
}

/// The suspend and resume events waiting (osEvt with message $01: 1 resume, 0 suspend).
private func switchEvents() -> [Bool] {
    let e = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
    var out: [Bool] = []
    while tb_GetNextEvent(Int16(bitPattern: 0x8000), e) != 0 {
        if rd8(e + 2) == 1 { out.append(rd32(e + 2) & 1 != 0) }
    }
    return out
}

/// An AppParameters record holding an Apple event's data, as AECoerceDesc
/// to 'appa' makes it.
private func appParameters(_ cls: String, _ id: String) -> UInt32 {
    let evt = tb_NewPtr(8, false, true), appa = tb_NewPtr(8, false, true)
    _ = tb_AECreateAppleEvent(code(cls), code(id), 0, -1, 0, evt)
    #expect(tb_AECoerceDesc(evt, code("appa"), appa) == 0)
    return rd32(rd32(appa + 4))
}

private nonisolated(unsafe) var seenFlags: UInt16 = 0
private nonisolated(unsafe) var seenEvent: [UInt8] = []
private nonisolated(unsafe) var startedPID: Int32 = 0

extension BlueBox {
    @Suite struct Runs {
        /// Another run's details: who launched it, when, its SIZE flags;
        /// this run under the number the others know it by; a Finder run
        /// listed as the Finder.
        @Test func otherRunsAndTheFinderRun() throws {
            launchTestApp(sizeFlags: 0x0040)
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let other = try StandIn(folder: folder, signature: "OTHR", name: "Other", launcher: getpid(),
                                    started: Int(Date().timeIntervalSince1970) - 1, sizeFlags: 0x5800)
            defer { other.end() }
            let finder = try StandIn(folder: folder, signature: "MACS", name: "Finder", type: "FNDR")
            defer { finder.end() }

            let all = listed()
            #expect(all.first! == (0, 0x1000))
            #expect(all.contains { $0 == (1, UInt32(other.pid)) })
            #expect(all.filter { $0 == (0, 0x1001) }.count == 1) // the Finder run, once
            #expect(!all.contains { $0 == (1, UInt32(finder.pid)) })

            let (err, rec, name) = info(of: psn(1, UInt32(other.pid)))
            #expect(err == 0 && name == "Other")
            #expect(rd32(rec + UInt32(ProcessInfoRec_processLauncher_off)) == 0)
            #expect(rd32(rec + UInt32(ProcessInfoRec_processLauncher_off) + 4) == 0x1000) // launched by us
            #expect(rd32(rec + UInt32(ProcessInfoRec_processMode_off)) == 0x5840)
            #expect(rd32(rec + UInt32(ProcessInfoRec_processLaunchDate_off)) <= rd32(UInt32(LM_Ticks)))

            let (ferr, frec, fname) = info(of: psn(0, 0x1001))
            #expect(ferr == 0 && fname == "Finder")
            #expect(rd32(frec + UInt32(ProcessInfoRec_processType_off)) == fourCC("FNDR"))
            #expect(same(psn(1, UInt32(finder.pid)), psn(0, 0x1001)))
            #expect(same(psn(1, UInt32(getpid())), psn(0, 2))) // us, however named
            #expect(!same(psn(1, UInt32(other.pid)), psn(0, 2)))
        }

        /// Each run tells the others its partition and the memory in use
        /// in it (after its details in the listing): GetProcessInformation
        /// and OSDispatch $75 answer them, an older run's are a stand-in's
        /// megabyte, and a Finder's run counts the others' partitions out
        /// of the largest unused block, as About This Macintosh adds them
        /// up.
        @Test func memoryToldBetweenRuns() throws {
            launchTestApp(sizeFlags: 0x0040)
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let told = try StandIn(folder: folder, signature: "TOLD", name: "Told", memory: (0x0C00_0000, 0x18_0000))
            defer { told.end() }
            let older = try StandIn(folder: folder, signature: "OLDR", name: "Older")
            defer { older.end() }
            let (err, rec, _) = info(of: psn(1, UInt32(told.pid)))
            #expect(err == 0)
            #expect(rd32(rec + UInt32(ProcessInfoRec_processSize_off)) == 0x0C00_0000)
            #expect(rd32(rec + UInt32(ProcessInfoRec_processFreeMem_off)) == 0x0C00_0000 - 0x18_0000)
            let size = tb_NewPtr(4, false, true), used = tb_NewPtr(4, false, true)
            #expect(tb_GetProcessMemoryUse(psn(1, UInt32(told.pid)), size, used) == 0)
            #expect(rd32(size) == 0x0C00_0000 && rd32(used) == 0x18_0000)
            #expect(tb_GetProcessMemoryUse(psn(1, UInt32(older.pid)), size, used) == 0)
            #expect(rd32(size) == 0x10_0000)
            // this run's own: its partition, and what is in use in it
            #expect(tb_GetProcessMemoryUse(psn(0, 2), size, used) == 0)
            let (_, own, _) = info(of: psn(0, 2))
            #expect(rd32(own + UInt32(ProcessInfoRec_processSize_off)) == rd32(size))
            #expect(rd32(used) > 0 && rd32(used) <= rd32(size))
            #expect(tb_GetProcessMemoryUse(psn(1, 99_999), size, used) == -600)
            // the largest unused block: the others' left out in a Finder's
            // run only (a partition of 192 MB, more than the machine's
            // memory leaves after it)
            let alone = UInt32(bitPattern: tb_TempMaxMem(0))
            g_is_finder = true
            defer { g_is_finder = false }
            let withOthers = UInt32(bitPattern: tb_TempMaxMem(0))
            #expect(withOthers < alone && alone - withOthers <= 0x0C00_0000)
        }

        /// A Gestalt value one run registers is another's too, as one Mac's
        /// Gestalt table was everyone's: Find File, its own run, asks for
        /// the 'fndr' Mac OS 8's Finder registers (without it it says the
        /// Finder Scripting Extension is off, and stops with -5550).  This
        /// run's own selectors come first; a value that may be an address
        /// in the run's memory is not told.
        @Test func gestaltValuesToldBetweenRuns() throws {
            launchTestApp()
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let fnd: UInt32 = 0x666E_648C // another the Finder registers ('fnd' $8C)
            let finder = try StandIn(folder: folder, signature: "MACS", name: "Finder", type: "FNDR",
                                     memory: (0x40_0000, 0x20_0000), gestalt: [("fndr", 0x2DF), ("sysv", 0x0810)])
            defer { finder.end() }
            var v: UInt32 = 0
            #expect(tb_Gestalt(code("fndr"), &v) == 0 && v == 0x2DF)
            #expect(tb_Gestalt(code("sysv"), &v) == 0 && v != 0x0810) // this run's own
            #expect(tb_Gestalt(code("zzzz"), &v) == -5550)
            // what this run registers goes into its listing; a pointer into its heap doesn't
            #expect(tb_NewGestaltValue(Int32(bitPattern: fnd), 1) == 0)
            let block = tb_NewPtr(16, false, true)
            #expect(tb_NewGestaltValue(code("hcsl"), Int32(bitPattern: block)) == 0)
            func told() -> [UInt32: UInt32] {
                var sels = [UInt32](repeating: 0, count: 32), vals = sels
                let n = Int(machine_ae_told_gestalt(&sels, &vals, 32))
                return Dictionary(uniqueKeysWithValues: (0..<n).map { (sels[$0], vals[$0]) })
            }
            #expect(told()[fnd] == 1)
            #expect(told()[fourCC("hcsl")] == nil)
            #expect(tb_DeleteGestaltValue(Int32(bitPattern: fnd)) == 0)
            #expect(told()[fnd] == nil)
            #expect(tb_DeleteGestaltValue(code("hcsl")) == 0)
        }

        /// Headless, SetFrontProcess tells the other run to come forward
        /// ('actv' on its socket); this run takes its suspend event, and
        /// GetFrontProcess names the other until this one is told to come
        /// forward again (a resume).
        @Test func setFrontProcessTellsTheOtherRun() throws {
            launchTestApp(sizeFlags: 0x4040)
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let other = try StandIn(folder: folder, signature: "OTHR", name: "Other")
            defer { other.end() }
            // Its socket, answering one control message.
            unlink(other.entry)
            let sock = socket(AF_UNIX, SOCK_STREAM, 0)
            defer { close(sock) }
            var sa = sockaddr_un()
            sa.sun_family = sa_family_t(AF_UNIX)
            withUnsafeMutableBytes(of: &sa.sun_path) { dst in
                _ = other.entry.utf8CString.withUnsafeBytes { memcpy(dst.baseAddress!, $0.baseAddress!, $0.count) }
            }
            let bound = withUnsafePointer(to: &sa) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(sock, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
            }
            #expect(bound == 0 && listen(sock, 1) == 0)
            nonisolated(unsafe) var received: [UInt8] = []
            let got = DispatchSemaphore(value: 0)
            Thread.detachNewThread {
                let fd = accept(sock, nil, nil)
                var buf = [UInt8](repeating: 0, count: 16)
                var n = 0
                while n < 16 {
                    let k = buf.withUnsafeMutableBytes { read(fd, $0.baseAddress! + n, 16 - n) }
                    if k <= 0 { break }
                    n += k
                }
                received = Array(buf.prefix(n))
                let ok: [UInt8] = [0, 0, 0, 4, 0, 0, 0, 0]
                _ = ok.withUnsafeBytes { write(fd, $0.baseAddress, 8) }
                close(fd)
                got.signal()
            }
            _ = switchEvents()
            #expect(tb_SetFrontProcess(psn(1, UInt32(other.pid))) == 0)
            #expect(got.wait(timeout: .now() + 5) == .success)
            #expect(Array(received.prefix(4)) == be32(12))
            #expect(Array(received[4..<8]) == be32(fourCC("BBct")))
            #expect(Array(received[8..<12]) == be32(fourCC("actv")))
            #expect(front() == (1, UInt32(other.pid)))
            #expect(switchEvents() == [false]) // suspended
            // Brought forward again (another run's SetFrontProcess on us).
            #expect(process_control(fourCC("actv"), other.pid) == 0)
            #expect(front() == (0, 0x1000))
            #expect(switchEvents() == [true]) // resumed
            // A run that is not there cannot be brought forward.
            #expect(tb_SetFrontProcess(psn(1, 999_999)) == -600)
        }

        /// LaunchApplication's whole interface: the handler sees the control
        /// flags (launchDontSwitch) and the first event when it is not Open
        /// Documents; without launchDontSwitch the new run is in front and
        /// this one takes a suspend event.
        @Test func launchFlagsAndFirstEvent() throws {
            let dir = launchTestApp(sizeFlags: 0x4040)
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let started = try StandIn(folder: folder, signature: "OTHR", name: "Other App")
            defer { started.end() }
            let app = dir.appendingPathComponent("Other App")
            try Data().write(to: app)
            startedPID = started.pid
            machine_set_launch_handler({ _, _, _, _ in
                seenFlags = machine_launch_flags()
                var len: UInt32 = 0
                seenEvent = machine_launch_first_event(&len).map { Array(UnsafeBufferPointer(start: $0, count: Int(len))) } ?? []
                machine_launched_process(startedPID)
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            fm_spec_for_path(app.path, spec)
            let pb = tb_NewPtr(Int32(LaunchParamBlockRec_SIZEOF), false, true)
            wr16(pb + UInt32(LaunchParamBlockRec_launchBlockID_off), 0x4C43)
            wr32(pb + UInt32(LaunchParamBlockRec_launchAppSpec_off), spec)
            wr32(pb + UInt32(LaunchParamBlockRec_launchAppParameters_off), appParameters("Blue", "Ping"))

            _ = switchEvents()
            wr16(pb + UInt32(LaunchParamBlockRec_launchControlFlags_off), 0x4200) // launchContinue + launchDontSwitch
            #expect(tb_LaunchApplication(pb) == 0)
            #expect(seenFlags == 0x4200)
            #expect(Array(seenEvent.prefix(4)) == be32(fourCC("BRec")))
            let text = seenEvent.withUnsafeBufferPointer { String(decoding: $0, as: UTF8.self) }
            #expect(text.contains("Blue") && text.contains("Ping"))
            #expect(switchEvents().isEmpty) // it stays behind
            #expect(front() == (0, 0x1000))

            wr16(pb + UInt32(LaunchParamBlockRec_launchControlFlags_off), 0x4000) // launchContinue
            #expect(tb_LaunchApplication(pb) == 0)
            #expect(switchEvents() == [false])
            #expect(front() == (1, UInt32(started.pid)))
            // Open Documents still goes as documents, with no first event.
            wr32(pb + UInt32(LaunchParamBlockRec_launchAppParameters_off), 0)
            #expect(tb_LaunchApplication(pb) == 0)
            #expect(seenEvent.isEmpty)
        }

        /// The Application menu at the right of a drawn menu bar lists the
        /// processes, the front one checked; its choices are the Process
        /// Manager's (MenuSelect answers 0): Hide hides this program's
        /// windows, Show All shows them again.
        @Test func applicationMenu() throws {
            launchTestApp()
            _ = initToolbox()
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let other = try StandIn(folder: folder, signature: "OTHR", name: "Other")
            defer { other.end() }
            let file = tb_NewMenu(2, pstr("File"))
            tb_AppendMenu(file, pstr("Quit"))
            tb_InsertMenu(file, 0)
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [100, 100, 300, 400].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            _ = tb_NewWindow(0, r, tb_NewPtr(2, false, true), 1, 0, 0xFFFF_FFFF, 0, 0)
            machine_set_application_menu(true)
            defer { machine_set_application_menu(false) }
            tb_DrawMenuBar()

            let flat = UnsafeMutableRawPointer.allocate(byteCount: 8 * 32, alignment: 1)
            defer { flat.deallocate() }
            var front: Int32 = 0
            let n = process_app_menu(flat.assumingMemoryBound(to: Name32.self), 8, &front)
            let names = (0..<Int(n)).map { i -> [UInt8] in
                let p = flat.assumingMemoryBound(to: UInt8.self) + i * 32
                return Array(UnsafeBufferPointer(start: p, count: 32))
            }
            let listedNames = names.map { String(decoding: $0[1..<(1 + Int($0[0]))], as: UTF8.self) }
            #expect(listedNames == ["Test App", "Finder", "Other"])
            #expect(front == 1)

            var w: Int32 = 0, h: Int32 = 0
            machine_screen_size(&w, &h)
            func select(_ item: Int32) -> Int32 {
                defer { machine_script_clear() }
                let x = w - 18
                var t = machine_instruction_count()
                machine_post_mouse(x, 5, 1)
                tb_FlushEvents(-1, 0)
                for s in [(x - 20, 20 + (item - 1) * 16 + 8, Int32(-1)), (x - 20, 20 + (item - 1) * 16 + 8, 0)] {
                    t += 100_000
                    machine_script_add(t, 1, s.0, s.1, s.2)
                }
                return tb_MenuSelect(UInt32(5) << 16 | UInt32(x))
            }
            let us = psn(0, 2)
            #expect(tb_IsProcessVisible(us) != 0)
            #expect(select(1) == 0) // Hide Test App
            #expect(tb_IsProcessVisible(us) == 0)
            #expect(select(3) == 0) // Show All
            #expect(tb_IsProcessVisible(us) != 0)
        }

        /// The shared system heap: the program's NewPtrSys (its trap) comes
        /// from host shared memory at one guest address, a Gestalt selector
        /// pointing there is published, and a real run sharing its heap
        /// finds the selector and reads the block (it quits when it reads
        /// 'HELO'); one that does not share finds nothing.
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
        func sharedSystemHeap() throws {
            let dir = launchTestApp()
            let (folder, done) = privateRunsFolder()
            defer { done() }
            #expect(machine_share_system_heap())
            defer { sharedheap_reset() }
            // The Toolbox's own system heap blocks stay the run's.
            let own = tb_NewPtr(16, true, false)
            #expect(own < 0xE000_0000)
            // The program's NewPtrSys, from its trap.
            let trap = tb_NewPtr(2, false, false)
            wr16(trap, 0xA51E)
            let saved = g_cpu!.pointee.op_pc
            g_cpu!.pointee.op_pc = trap
            let p = tb_NewPtr(16, true, true)
            g_cpu!.pointee.op_pc = saved
            #expect(p >= 0xE000_1000 && p < 0xE080_0000)
            #expect(tb_GetPtrSize(p) == 16)
            for (i, b) in "HELO".utf8.enumerated() { wr8(p + UInt32(i), b) }
            #expect(tb_SetGestaltValue(Int32(bitPattern: fourCC("Shrd")), Int32(bitPattern: p)) == 0)

            let app = dir.appendingPathComponent("Reader").path
            writeProgram(app, creator: "Read", sizeFlags: 0x40C0, code: [ // 32-bit clean
                0x4FEF, 0xFFF0,                 // 0   lea -16(sp),sp
                0x244F,                         // 4   movea.l sp,a2
                0x203C, 0x5368, 0x7264,         // 6   top: move.l #'Shrd',d0
                0xA1AD,                         // 12  _Gestalt
                0x4A40,                         // 14  tst.w d0
                0x660C,                         // 16  bne.s wait            (30 - 18)
                0x2010,                         // 18  move.l (a0),d0
                0x0C80, 0x4845, 0x4C4F,         // 20  cmpi.l #'HELO',d0
                0x6602,                         // 26  bne.s wait            (30 - 28)
                0xA9F4,                         // 28  _ExitToShell
                0x4267,                         // 30  wait: clr.w -(sp)
                0x3F3C, 0xFFFF,                 // 32  move.w #everyEvent,-(sp)
                0x2F0A,                         // 36  move.l a2,-(sp)
                0x2F3C, 0x0000, 0x001E,         // 38  move.l #30,-(sp)
                0x42A7,                         // 44  clr.l -(sp)
                0xA860,                         // 46  _WaitNextEvent
                0x301F,                         // 48  move.w (sp)+,d0
                0x60D2,                         // 50  bra.s top             (6 - 52)
            ])
            let home = dir.appendingPathComponent("home").path
            try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)
            func start(_ extra: [String]) throws -> Process {
                let p = Process()
                p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
                p.arguments = ["run", app, "--headless", "--realtime", "--max", "100000000000"] + extra
                var env = ProcessInfo.processInfo.environment
                env["HOME"] = home
                env["BLUEBOX_AE_FOLDER"] = folder
                p.environment = env
                let log = home + "/run-\(extra.count).log"
                _ = FileManager.default.createFile(atPath: log, contents: nil)
                p.standardOutput = FileHandle(forWritingAtPath: log)
                p.standardError = p.standardOutput
                try p.run()
                return p
            }
            let sharing = try start(["--shared-heap"])
            defer { if sharing.isRunning { sharing.terminate() } }
            let alone = try start([])
            defer { if alone.isRunning { alone.terminate() } }
            let end = Date().addingTimeInterval(20)
            while sharing.isRunning && Date() < end { usleep(50_000) }
            #expect(!sharing.isRunning && sharing.terminationStatus == 0)
            #expect(alone.isRunning) // still looking
            if alone.isRunning == false || sharing.terminationStatus != 0 {
                for f in ["run-1.log", "run-0.log"] {
                    print(f, (try? String(contentsOfFile: home + "/" + f, encoding: .utf8))?.suffix(1500) ?? "")
                }
            }
            tb_DisposePtr(p)
            #expect(memErr() == 0)
        }

        /// The program's NewHandleSys in a run sharing its system heap: the
        /// handle (its master pointer and block) in the shared zone, kept
        /// under the zone's lock as it grows and moves, and another sharing
        /// run finds it through a published Gestalt selector and reads
        /// through it.
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
        func sharedSystemHeapHandles() throws {
            let dir = launchTestApp()
            let (folder, done) = privateRunsFolder()
            defer { done() }
            #expect(machine_share_system_heap())
            defer { sharedheap_reset() }
            let trap = tb_NewPtr(2, false, false)
            wr16(trap, 0xA522) // NewHandle,SYS
            let saved = g_cpu!.pointee.op_pc
            g_cpu!.pointee.op_pc = trap
            let h = tb_NewHandle(8, true, true)
            g_cpu!.pointee.op_pc = saved
            #expect(h >= 0xE000_1000 && h < 0xE080_0000 && rd32(h) >= 0xE000_1000 && rd32(h) < 0xE080_0000)
            #expect(tb_NewHandle(8, true, true) < 0xE000_0000) // the Toolbox's own stay the run's
            let other = tb_NewPtr(64, true, false)             // and so does a NewPtrSys it makes itself
            #expect(other < 0xE000_0000)
            tb_SetHandleSize(h, 4096)
            #expect(memErr() == 0 && tb_GetHandleSize(h) == 4096)
            tb_HLock(h)
            #expect(UInt8(bitPattern: tb_HGetState(h)) & 0x80 != 0)
            tb_HUnlock(h)
            for (i, b) in "HELO".utf8.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            #expect(tb_SetGestaltValue(Int32(bitPattern: fourCC("ShrH")), Int32(bitPattern: h)) == 0)

            let app = dir.appendingPathComponent("Handle Reader").path
            writeProgram(app, creator: "RdrH", sizeFlags: 0x40C0, code: [ // 32-bit clean
                0x4FEF, 0xFFF0,                 // 0   lea -16(sp),sp
                0x244F,                         // 4   movea.l sp,a2
                0x203C, 0x5368, 0x7248,         // 6   top: move.l #'ShrH',d0
                0xA1AD,                         // 12  _Gestalt
                0x4A40,                         // 14  tst.w d0
                0x660E,                         // 16  bne.s wait            (32 - 18)
                0x2050,                         // 18  movea.l (a0),a0       the master pointer
                0x2010,                         // 20  move.l (a0),d0
                0x0C80, 0x4845, 0x4C4F,         // 22  cmpi.l #'HELO',d0
                0x6602,                         // 28  bne.s wait            (32 - 30)
                0xA9F4,                         // 30  _ExitToShell
                0x4267,                         // 32  wait: clr.w -(sp)
                0x3F3C, 0xFFFF,                 // 34  move.w #everyEvent,-(sp)
                0x2F0A,                         // 38  move.l a2,-(sp)
                0x2F3C, 0x0000, 0x001E,         // 40  move.l #30,-(sp)
                0x42A7,                         // 46  clr.l -(sp)
                0xA860,                         // 48  _WaitNextEvent
                0x301F,                         // 50  move.w (sp)+,d0
                0x60D0,                         // 52  bra.s top             (6 - 54)
            ])
            let home = dir.appendingPathComponent("home").path
            try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)
            let p = Process()
            p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
            p.arguments = ["run", app, "--headless", "--realtime", "--max", "100000000000", "--shared-heap"]
            var env = ProcessInfo.processInfo.environment
            env["HOME"] = home
            env["BLUEBOX_AE_FOLDER"] = folder
            p.environment = env
            p.standardOutput = FileHandle.nullDevice
            p.standardError = FileHandle.nullDevice
            try p.run()
            defer { if p.isRunning { p.terminate() } }
            let end = Date().addingTimeInterval(20)
            while p.isRunning && Date() < end { usleep(50_000) }
            #expect(!p.isRunning && p.terminationStatus == 0)
            tb_DisposeHandle(h)
            #expect(memErr() == 0)
        }

        /// Code in the shared system heap changed by another run: a sharing
        /// run (with the JIT) calls a routine this one wrote there, found
        /// through a published Gestalt selector, until it answers 2; this
        /// run lets it run the routine many times (translated), then changes
        /// its moveq #1 to moveq #2, and the other run, looking at the heap
        /// again (its next Gestalt), runs the new code and quits.
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"),
              .enabled(if: cpu_jit_available(), "the JIT is arm64's only"))
        func sharedSystemHeapCodeChangedByAnotherRun() throws {
            let dir = launchTestApp()
            let (folder, done) = privateRunsFolder()
            defer { done() }
            #expect(machine_share_system_heap())
            defer { sharedheap_reset() }
            let trap = tb_NewPtr(2, false, false)
            wr16(trap, 0xA71E) // NewPtr,SYS,CLEAR
            let saved = g_cpu!.pointee.op_pc
            g_cpu!.pointee.op_pc = trap
            let code = tb_NewPtr(1024, true, true)
            g_cpu!.pointee.op_pc = saved
            #expect(code >= 0xE000_1000 && code < 0xE080_0000)
            // lea counter(pc),a1; addq.l #1,(a1); moveq #1,d0; rts, the
            // counter in a region of its own past it.
            for (i, w) in [0x43FA, 0x01FE, 0x5291, 0x7001, 0x4E75].enumerated() { wr16(code + UInt32(2 * i), UInt16(w)) }
            #expect(tb_SetGestaltValue(Int32(bitPattern: fourCC("Code")), Int32(bitPattern: code)) == 0)

            let app = dir.appendingPathComponent("Caller").path
            writeProgram(app, creator: "Call", sizeFlags: 0x40C0, code: [ // 32-bit clean
                0x4FEF, 0xFFF0,                 // 0   lea -16(sp),sp
                0x244F,                         // 4   movea.l sp,a2
                0x203C, 0x436F, 0x6465,         // 6   top: move.l #'Code',d0
                0xA1AD,                         // 12  _Gestalt
                0x4A40,                         // 14  tst.w d0
                0x6608,                         // 16  bne.s wait            (26 - 18)
                0x4E90,                         // 18  jsr (a0)
                0x5580,                         // 20  subq.l #2,d0
                0x6602,                         // 22  bne.s wait            (26 - 24)
                0xA9F4,                         // 24  _ExitToShell
                0x4267,                         // 26  wait: clr.w -(sp)
                0x3F3C, 0xFFFF,                 // 28  move.w #everyEvent,-(sp)
                0x2F0A,                         // 32  move.l a2,-(sp)
                0x2F3C, 0x0000, 0x0001,         // 34  move.l #1,-(sp)
                0x42A7,                         // 40  clr.l -(sp)
                0xA860,                         // 42  _WaitNextEvent
                0x301F,                         // 44  move.w (sp)+,d0
                0x60D6,                         // 46  bra.s top             (6 - 48)
            ])
            let home = dir.appendingPathComponent("home").path
            try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)
            let p = Process()
            p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
            p.arguments = ["run", app, "--headless", "--realtime", "--max", "100000000000", "--shared-heap", "--jit",
                           "--no-jit-cache"]
            var env = ProcessInfo.processInfo.environment
            env["HOME"] = home
            env["BLUEBOX_AE_FOLDER"] = folder
            p.environment = env
            p.standardOutput = FileHandle.nullDevice
            p.standardError = FileHandle.nullDevice
            try p.run()
            defer { if p.isRunning { p.terminate() } }
            var end = Date().addingTimeInterval(20)
            while rd32(code + 512) < 50 && p.isRunning && Date() < end { usleep(20_000) }
            #expect(rd32(code + 512) >= 50 && p.isRunning) // called, and translated, many times
            wr16(code + 6, 0x7002) // moveq #2,d0
            end = Date().addingTimeInterval(20)
            while p.isRunning && Date() < end { usleep(50_000) }
            #expect(!p.isRunning && p.terminationStatus == 0)
            tb_DisposePtr(code)
        }

        /// ShutDwnPower from a program other than the Finder (an installer's
        /// restart or shut down) ends every run, as the Finder's Shut Down
        /// does: the others asked to quit first, then this one ends.
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
        func shutDownFromAProgramEndsEveryRun() throws {
            let dir = launchTestApp()
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let app = dir.appendingPathComponent("Waiter").path
            writeWaiter(app)
            let home = dir.appendingPathComponent("home").path
            try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)
            let p = Process()
            p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
            p.arguments = ["run", app, "--headless", "--realtime"]
            var env = ProcessInfo.processInfo.environment
            env["HOME"] = home
            env["BLUEBOX_AE_FOLDER"] = folder
            p.environment = env
            p.standardOutput = FileHandle.nullDevice
            p.standardError = FileHandle.nullDevice
            try p.run()
            defer { if p.isRunning { p.terminate() } }
            var seen = false
            for _ in 0..<400 where !seen {
                seen = listed().contains(where: { $0 == (1, UInt32(p.processIdentifier)) })
                if !seen { usleep(50_000) }
            }
            #expect(seen)
            #expect(!g_is_finder)
            g_cpu!.pointee.halted = false
            tb_ShutDwnPower()
            #expect(String(cString: machine_halt_reason()).contains("ShutDwnPower"))
            let end = Date().addingTimeInterval(5)
            while p.isRunning && Date() < end { usleep(50_000) }
            #expect(!p.isRunning)
            g_cpu!.pointee.halted = false
        }

        /// Restart comes up again in the Finder: a Finder run the restart
        /// quit (by its signature) is started again as a new run, which
        /// boots with the System Folder as it is now; Shut Down starts
        /// nothing.  The Finder's own Restart starts itself again.
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
        func restartStartsTheFinderAgain() throws {
            let dir = launchTestApp()
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let app = dir.appendingPathComponent("Finder Stand-in").path
            writeWaiter(app, creator: "MACS")
            let home = dir.appendingPathComponent("home").path
            try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)
            func start() throws -> Process {
                let p = Process()
                p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
                p.arguments = ["run", app, "--headless", "--realtime"]
                var env = ProcessInfo.processInfo.environment
                env["HOME"] = home
                env["BLUEBOX_AE_FOLDER"] = folder
                p.environment = env
                p.standardOutput = FileHandle.nullDevice
                p.standardError = FileHandle.nullDevice
                try p.run()
                // listed as the Finder: its socket, named for its process and signature
                let socket = folder + "/\(p.processIdentifier).4D414353"
                for _ in 0..<400 where !FileManager.default.fileExists(atPath: socket) { usleep(50_000) }
                return p
            }
            func waitGone(_ p: Process) -> Bool {
                let end = Date().addingTimeInterval(5)
                while p.isRunning && Date() < end { usleep(50_000) }
                return !p.isRunning
            }
            launchedPaths = []
            machine_set_launch_handler({ path, _, ndocs, _ in
                launchedPaths.append(String(cString: path!) + (ndocs == 0 ? "" : " with documents"))
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            #expect(!g_is_finder)

            // Shut Down: the Finder quits and nothing starts.
            let first = try start()
            defer { if first.isRunning { first.terminate() } }
            g_cpu!.pointee.halted = false
            tb_ShutDwnPower()
            #expect(waitGone(first))
            #expect(launchedPaths.isEmpty)

            // Restart (an installer's): the Finder quits, then starts again.
            let second = try start()
            defer { if second.isRunning { second.terminate() } }
            g_cpu!.pointee.halted = false
            tb_ShutDwnStart()
            #expect(waitGone(second))
            let why = String(cString: machine_halt_reason())
            #expect(why.hasPrefix("ExitToShell (the program restarted the Mac") && why.contains("the Finder starts again"))
            #expect(launchedPaths.map { ($0 as NSString).lastPathComponent } == ["Finder Stand-in"])

            // With no Finder running, the restart only ends the run.
            launchedPaths = []
            g_cpu!.pointee.halted = false
            tb_ShutDwnStart()
            #expect(launchedPaths.isEmpty)
            #expect(!String(cString: machine_halt_reason()).contains("Finder"))

            // The Finder's own Restart: itself again.
            g_is_finder = true
            defer { g_is_finder = false }
            g_cpu!.pointee.halted = false
            tb_ShutDwnStart()
            #expect(launchedPaths.map { ($0 as NSString).lastPathComponent } == ["Test App"])
            g_cpu!.pointee.halted = false
        }

        /// The PPC Toolbox between runs: a headless run of a small 68k
        /// program opens a port, takes a session (PPCInform, accepting it),
        /// reads a block and writes it back; this run finds the port, starts
        /// a session with it, writes and reads the echo.
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
        func ppcSessionsBetweenRuns() throws {
            let dir = launchTestApp()
            let ports = testTempRoot.path + "/" + "bbp-" + UUID().uuidString.prefix(8).lowercased()
            ppc_toolbox_set_folder(ports)
            defer { ppc_toolbox_set_folder(nil); try? FileManager.default.removeItem(atPath: ports) }
            // PPCOpen, PPCInform (autoAccept), PPCRead, PPCWrite of what was
            // read, PPCRead until the session ends; _ExitToShell.  The
            // parameter blocks, the port's name and the buffer follow the
            // code (tools/asm_echo.py in the agent's scratch made it).
            let code: [UInt16] = [
                0x41FA, 0x0086, 0x43FA, 0x0192, 0x2149, 0x002E, 0x117C, 0x0001, 0x002C, 0x7001, 0xA0DD, 0x4A40,
                0x6600, 0x006C, 0x43FA, 0x00AA, 0x3368, 0x0026, 0x0026, 0x137C, 0x0001, 0x002D, 0x2049, 0x7003,
                0xA0DD, 0x4A40, 0x6600, 0x0050, 0x43FA, 0x00CE, 0x2368, 0x0028, 0x0028, 0x237C, 0x0000, 0x0040,
                0x002C, 0x45FA, 0x0194, 0x234A, 0x0034, 0x2049, 0x7007, 0xA0DD, 0x4A40, 0x6600, 0x002A, 0x43FA,
                0x00F0, 0x2368, 0x0028, 0x0028, 0x2368, 0x0030, 0x002C, 0x234A, 0x0034, 0x2049, 0x7006, 0xA0DD,
                0x4A40, 0x6600, 0x000A, 0x41FA, 0x0088, 0x7007, 0xA0DD, 0xA9F4,
            ]
            #expect(code.count * 2 == 0x88) // the first block's offset
            var name = [UInt8](repeating: 0, count: 72)
            for (i, b) in [UInt8(13)] .enumerated() { name[2 + i] = b }
            for (i, b) in "BBEcho Server".utf8.enumerated() { name[3 + i] = b }
            name[38] = 4
            for (i, b) in "Test".utf8.enumerated() { name[39 + i] = b }
            var data = [UInt8](repeating: 0, count: 64 + 64 + 72 + 72) + name + [UInt8](repeating: 0, count: 64)
            if data.count % 2 == 1 { data.append(0) }
            let words = code + stride(from: 0, to: data.count, by: 2).map { UInt16(data[$0]) << 8 | UInt16(data[$0 + 1]) }
            let app = dir.appendingPathComponent("Echo").path
            writeProgram(app, creator: "Echo", code: words)
            let home = dir.appendingPathComponent("home").path
            try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)
            let p = Process()
            p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
            p.arguments = ["run", app, "--headless", "--realtime", "--max", "100000000000"]
            var env = ProcessInfo.processInfo.environment
            env["HOME"] = home
            env["BLUEBOX_PPC_FOLDER"] = ports
            p.environment = env
            p.standardOutput = FileHandle.nullDevice
            p.standardError = FileHandle.nullDevice
            try p.run()
            defer { if p.isRunning { p.terminate() } }

            // Our port, then a session with the echo's once it is open.
            let open = tb_NewPtr(64, false, true), ours = tb_NewPtr(72, false, true)
            guestPString("BBEcho Client", at: ours + 2)
            guestPString("Test", at: ours + 38)
            wr8(open + 44, 1); wr32(open + 46, ours)
            #expect(ppcErr("PPCOpenSync", [open]) == 0)
            let start = tb_NewPtr(70, false, true), theirs = tb_NewPtr(72, false, true)
            guestPString("BBEcho Server", at: theirs + 2)
            guestPString("Test", at: theirs + 38)
            wr16(start + 38, rd16(open + 38)); wr32(start + 46, theirs)
            var err: Int16 = -906
            for _ in 0..<200 where err == -906 { // destPortErr until it opens
                err = ppcErr("PPCStartSync", [start])
                if err == -906 { usleep(50_000) }
            }
            #expect(err == 0)
            let sess = rd32(start + 40)
            let text = tb_NewPtr(16, false, true), buf = tb_NewPtr(64, false, true)
            for (i, c) in "between runs".utf8.enumerated() { wr8(text + UInt32(i), c) }
            let w = tb_NewPtr(70, false, true), r = tb_NewPtr(70, false, true)
            wr32(w + 40, sess); wr32(w + 44, 12); wr32(w + 52, text)
            #expect(ppcErr("PPCWriteSync", [w]) == 0)
            wr32(r + 40, sess); wr32(r + 44, 64); wr32(r + 52, buf)
            #expect(ppcErr("PPCReadSync", [r]) == 0)
            #expect(rd32(r + 48) == 12)
            #expect(String(decoding: (0..<12).map { rd8(buf + UInt32($0)) }, as: UTF8.self) == "between runs")
            let end = tb_NewPtr(64, false, true)
            wr32(end + 40, sess)
            #expect(ppcErr("PPCEndSync", [end]) == 0)
            let close = tb_NewPtr(64, false, true)
            wr16(close + 38, rd16(open + 38))
            #expect(ppcErr("PPCCloseSync", [close]) == 0)
            let until = Date().addingTimeInterval(10)
            while p.isRunning && Date() < until { usleep(50_000) }
            #expect(!p.isRunning && p.terminationStatus == 0) // its last read ended with the session
        }

        /// A desk accessory file opened from the Finder is a run of its own
        /// (the DA host); from a program, it opens in the program's run.
        @Test func deskAccessoriesFromTheFinderAreRuns() {
            let dir = launchTestApp()
            let da = dir.appendingPathComponent("Puzzle").path
            var fork = buildFork([TestResource(type: "STR ", id: 128, data: [0])])
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            withUnsafeMutableBytes(of: &f.finder_info) { raw in
                for (i, b) in Array("dfilDMOV".utf8).enumerated() { raw[i] = b }
            }
            f.has_finder_info = true
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(da, &f, &err, err.count))
            launchedPaths = []
            machine_set_launch_handler({ path, _, _, _ in
                launchedPaths.append(String(cString: path!))
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            fm_spec_for_path(da, spec)
            // From a program: in its run (this file has no DRVR to open).
            #expect(tb_LaunchDeskAccessory(spec, 0) != 0)
            #expect(launchedPaths.isEmpty)
            g_is_finder = true
            defer { g_is_finder = false }
            #expect(tb_LaunchDeskAccessory(spec, 0) == 0)
            #expect(launchedPaths.map { ($0 as NSString).lastPathComponent } == ["Puzzle"])
        }

        /// One of the System file's desk accessories opened from the Finder:
        /// a desk accessory file of its own (the DRVR and the resources it
        /// owns) in Temporary Items, started as a run.
        @Test func systemFileDeskAccessoryFromTheFinder() {
            launchTestApp()
            let cur = tb_CurResFile()
            tb_UseResFile(Int16(bitPattern: rd16(UInt32(LM_SysMap))))
            func handle(_ bytes: [UInt8]) -> UInt32 {
                let h = tb_NewHandle(Int32(bytes.count), false, false)
                for (i, b) in bytes.enumerated() { wr8(rd32(h) + UInt32(i), b) }
                return h
            }
            let name = tb_NewPtr(256, false, true)
            let text = [UInt8](Array("Test DA".utf8))
            wr8(name, UInt8(text.count + 1)); wr8(name + 1, 0)
            for (i, b) in text.enumerated() { wr8(name + 2 + UInt32(i), b) }
            tb_AddResource(handle([0x04, 0x00, 0, 0, 0, 0, 0, 0] + [UInt8](repeating: 0, count: 32)),
                           Int32(bitPattern: fourCC("DRVR")), 12, name)
            tb_AddResource(handle([5] + Array("owned".utf8)), Int32(bitPattern: fourCC("STR ")), -16000, 0) // $C000 | 12 << 5
            tb_AddResource(handle([5] + Array("other".utf8)), Int32(bitPattern: fourCC("STR ")), -15900, 0)
            tb_UseResFile(cur)
            launchedPaths = []
            machine_set_launch_handler({ path, _, _, _ in
                launchedPaths.append(String(cString: path!))
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            g_is_finder = true
            defer { g_is_finder = false }
            #expect(tb_OpenDeskAcc(name) == 0)
            #expect(launchedPaths.count == 1)
            guard let path = launchedPaths.first else { return }
            #expect((path as NSString).lastPathComponent == "Test DA")
            #expect(path.contains("Temporary Items"))
            var mf = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(path, &mf, &err, err.count))
            defer { mac_file_free(&mf) }
            #expect(withUnsafeBytes(of: mf.finder_info) { Array($0.prefix(8)) } == Array("dfilDMOV".utf8))
            var idx = rsrc_index()
            #expect(rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, &err, err.count))
            defer { rsrc_index_free(&idx) }
            let ids = (0..<idx.count).map { (idx.entries[$0].type, idx.entries[$0].id) }
            #expect(ids.contains(where: { $0 == (fourCC("DRVR"), 12) }))
            #expect(ids.contains(where: { $0 == (fourCC("STR "), -16000) }))
            #expect(!ids.contains(where: { $0.1 == -15900 })) // not its own
            // Not one of the System file's: on as before.
            launchedPaths = []
            #expect(tb_OpenDeskAcc(tb_NewPtr(256, false, true)) == 0 && launchedPaths.isEmpty)
            try? FileManager.default.removeItem(atPath: path)
        }

        /// Two real runs: a headless run of a small program (it waits for
        /// events and quits at Quit Application) is listed with its name
        /// and its launcher, brought forward, and asked to quit with the
        /// others (Restart, Shut Down, Quit All); a run started by
        /// LaunchApplication gets the launch parameters' event first.
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
        func twoRealRuns() throws {
            let dir = launchTestApp(sizeFlags: 0x4040)
            let (folder, done) = privateRunsFolder()
            defer { done() }
            let app = dir.appendingPathComponent("Waiter").path
            writeWaiter(app)
            let home = dir.appendingPathComponent("home").path
            try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)

            func start(_ extra: [String] = []) throws -> Process {
                let p = Process()
                p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
                p.arguments = ["run", app, "--headless", "--realtime"] + extra
                var env = ProcessInfo.processInfo.environment
                env["HOME"] = home
                env["BLUEBOX_AE_FOLDER"] = folder
                env["BLUEBOX_LAUNCHER"] = String(getpid())
                p.environment = env
                p.standardOutput = FileHandle.nullDevice
                p.standardError = FileHandle.nullDevice
                try p.run()
                return p
            }
            func waitListed(_ pid: Int32) -> Bool {
                for _ in 0..<400 {
                    if listed().contains(where: { $0 == (1, UInt32(pid)) }) { return true }
                    usleep(50_000)
                }
                return false
            }
            func waitGone(_ p: Process, seconds: Double) -> Bool {
                let end = Date().addingTimeInterval(seconds)
                while p.isRunning && Date() < end { usleep(50_000) }
                return !p.isRunning
            }

            let run = try start()
            defer { if run.isRunning { run.terminate() } }
            #expect(waitListed(run.processIdentifier))
            let (err, rec, name) = info(of: psn(1, UInt32(run.processIdentifier)))
            #expect(err == 0 && name == "Waiter")
            #expect(rd32(rec + UInt32(ProcessInfoRec_processLauncher_off) + 4) == 0x1000)
            // its memory, told at its event calls: the SIZE resource's 512K
            let size = tb_NewPtr(4, false, true), used = tb_NewPtr(4, false, true)
            for _ in 0..<100 {
                #expect(tb_GetProcessMemoryUse(psn(1, UInt32(run.processIdentifier)), size, used) == 0)
                if rd32(size) != 0x10_0000 { break }
                usleep(50_000)
            }
            #expect(rd32(size) >= 0x7_0000 && rd32(size) < 0x20_0000)
            #expect(rd32(used) > 0 && rd32(used) < rd32(size))
            #expect(tb_SetFrontProcess(psn(1, UInt32(run.processIdentifier))) == 0)
            #expect(front() == (1, UInt32(run.processIdentifier)))
            #expect(machine_quit_other_runs(20_000))
            #expect(waitGone(run, seconds: 5))

            // Started by LaunchApplication with Quit Application as its
            // launch parameters' event: it quits on its own.
            startedPID = 0
            machine_set_launch_handler({ path, _, _, _ in
                var len: UInt32 = 0
                guard let event = machine_launch_first_event(&len) else { return false }
                let file = testTempRoot.path + "/" + "bbr-first-\(UUID().uuidString.prefix(8)).aevt"
                _ = FileManager.default.createFile(atPath: file, contents: Data(bytes: event, count: Int(len)))
                launchArgs = ["--first-event", file]
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            fm_spec_for_path(app, spec)
            let pb = tb_NewPtr(Int32(LaunchParamBlockRec_SIZEOF), false, true)
            wr16(pb + UInt32(LaunchParamBlockRec_launchBlockID_off), 0x4C43)
            wr16(pb + UInt32(LaunchParamBlockRec_launchControlFlags_off), 0x4000)
            wr32(pb + UInt32(LaunchParamBlockRec_launchAppSpec_off), spec)
            wr32(pb + UInt32(LaunchParamBlockRec_launchAppParameters_off), appParameters("aevt", "quit"))
            launchArgs = []
            #expect(tb_LaunchApplication(pb) == 0)
            #expect(launchArgs.count == 2)
            let second = try start(launchArgs)
            defer { if second.isRunning { second.terminate() } }
            #expect(waitGone(second, seconds: 20))
            #expect(second.terminationStatus == 0)
            // Without it, the program goes on waiting.
            let third = try start()
            defer { if third.isRunning { third.terminate() } }
            #expect(waitListed(third.processIdentifier))
            #expect(third.isRunning)
        }
    }
}

#if os(Linux)
/// Xvfb, for a run in the GTK host without a display of the host's.
private func xvfbPath() -> String? {
    let dirs = (ProcessInfo.processInfo.environment["PATH"] ?? "/usr/bin:/bin").split(separator: ":")
    return dirs.map { "\($0)/Xvfb" }.first { FileManager.default.isExecutableFile(atPath: $0) }
}

extension BlueBox {
    /// A run in the GTK host (Linux's window) is on the wall clock, as one
    /// in a macOS window is: 60 Ticks a second of the host's, and
    /// WaitNextEvent's sleep really taken.  It was left on a headless
    /// run's instruction clock, and Maelstrom and Space Junkie, timed by
    /// Ticks, ran a hundred times too fast and more.
    @Suite struct GTKClock {
        @Test(.enabled(if: blueboxExecutable() != nil && xvfbPath() != nil, "bluebox and Xvfb are there"))
        func windowRunIsOnTheWallClock() throws {
            let dir = testTempRoot.appendingPathComponent("gtkclock-" + UUID().uuidString.prefix(8)).path
            try FileManager.default.createDirectory(atPath: dir + "/home", withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(atPath: dir) }
            // DebugStr "start", WaitNextEvent (a second's sleep) until 180
            // ticks have passed, DebugStr "end", quit.
            let app = dir + "/Ticker"
            writeProgram(app, creator: "Tick", code: [
                0x4FEF, 0xFFF0,                 // 0   lea -16(sp),sp
                0x244F,                         // 4   movea.l sp,a2
                0x487A, 0x0032,                 // 6   pea start(pc)         (58 - 8)
                0xABFF,                         // 10  _DebugStr
                0x2638, 0x016A,                 // 12  move.l Ticks,d3
                0x4267,                         // 16  loop: clr.w -(sp)
                0x3F3C, 0xFFFF,                 // 18  move.w #everyEvent,-(sp)
                0x2F0A,                         // 22  move.l a2,-(sp)
                0x2F3C, 0x0000, 0x003C,         // 24  move.l #60,-(sp)
                0x42A7,                         // 30  clr.l -(sp)
                0xA860,                         // 32  _WaitNextEvent
                0x544F,                         // 34  addq.w #2,sp
                0x2038, 0x016A,                 // 36  move.l Ticks,d0
                0x9083,                         // 40  sub.l d3,d0
                0x0C80, 0x0000, 0x00B4,         // 42  cmpi.l #180,d0
                0x6DDE,                         // 48  blt.s loop            (16 - 50)
                0x487A, 0x000C,                 // 50  pea end(pc)           (64 - 52)
                0xABFF,                         // 54  _DebugStr
                0xA9F4,                         // 56  _ExitToShell
                0x0573, 0x7461, 0x7274,         // 58  start: "\pstart"
                0x0365, 0x6E64,                 // 64  end: "\pend"
            ])
            // A display of the test's own.
            var n = 90 + Int(getpid() % 100)
            while FileManager.default.fileExists(atPath: "/tmp/.X11-unix/X\(n)") { n += 1 }
            let x = Process()
            x.executableURL = URL(fileURLWithPath: xvfbPath()!)
            x.arguments = [":\(n)", "-screen", "0", "1280x1024x24", "-nolisten", "tcp"]
            x.standardOutput = FileHandle.nullDevice
            x.standardError = FileHandle.nullDevice
            try x.run()
            // SIGKILL: the test runner's children start with SIGTERM blocked.
            defer { kill(x.processIdentifier, SIGKILL); x.waitUntilExit() }
            let up = Date().addingTimeInterval(20)
            while !FileManager.default.fileExists(atPath: "/tmp/.X11-unix/X\(n)") && Date() < up { usleep(50_000) }

            let p = Process()
            p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
            p.arguments = ["run", app]
            var env = ProcessInfo.processInfo.environment
            env["HOME"] = dir + "/home"
            env["BLUEBOX_AE_FOLDER"] = dir + "/runs"
            env["DISPLAY"] = ":\(n)"
            env["GDK_BACKEND"] = "x11"
            env["WAYLAND_DISPLAY"] = nil
            env["NO_AT_BRIDGE"] = "1"            // no accessibility bus to wait for
            env["BLUEBOX_GTK_QUIT_AFTER"] = "60" // whatever happens
            p.environment = env
            let log = dir + "/run.log"
            _ = FileManager.default.createFile(atPath: log, contents: nil)
            p.standardOutput = FileHandle(forWritingAtPath: log)
            p.standardError = p.standardOutput
            try p.run()
            defer { if p.isRunning { kill(p.processIdentifier, SIGKILL); p.waitUntilExit() } }
            // When each message appears, as the run writes it.
            func said(_ word: String) -> Bool {
                ((try? String(contentsOfFile: log, encoding: .utf8)) ?? "").contains("\"\(word)\"") // debugger: DebugStr "word" ...
            }
            var started: Date?, ended: Date?
            let deadline = Date().addingTimeInterval(90)
            while ended == nil && Date() < deadline {
                let running = p.isRunning
                if started == nil && said("start") { started = Date() }
                if started != nil && said("end") { ended = Date() }
                if !running { break }
                usleep(20_000)
            }
            guard let s = started, let e = ended else {
                Issue.record("the run said: \((try? String(contentsOfFile: log, encoding: .utf8)) ?? "")")
                return
            }
            // 180 ticks are three seconds of the wall's (a little less: the
            // first tick may be nearly over).
            let took = e.timeIntervalSince(s)
            print("GTKClock: 180 ticks in \(took) s")
            #expect(took > 2.7, "180 ticks in \(took) s")
            #expect(took < 30, "180 ticks in \(took) s")
        }
    }
}
#endif

private nonisolated(unsafe) var launchArgs: [String] = []
private nonisolated(unsafe) var launchedPaths: [String] = []

private typealias Name32 = (UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8,
                            UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8,
                            UInt8, UInt8, UInt8, UInt8, UInt8, UInt8)

private func pstr(_ s: String) -> UInt32 {
    let p = tb_NewPtr(256, false, true)
    guestPString(s, at: p)
    return p
}

/// A small 68k program: it installs a Quit Application handler (which
/// ends it), then waits for events, passing high-level ones to
/// AEProcessAppleEvent and quitting at a key.
private func writeWaiter(_ path: String, creator: String = "Wait") {
    writeProgram(path, creator: creator, code: [
        0x4267,                         // 0   clr.w -(sp)
        0x2F3C, 0x6165, 0x7674,         // 2   move.l #'aevt',-(sp)
        0x2F3C, 0x7175, 0x6974,         // 8   move.l #'quit',-(sp)
        0x487A, 0x0042,                 // 14  pea handler(pc)        (82 - 16)
        0x42A7,                         // 18  clr.l -(sp)
        0x4227,                         // 20  clr.b -(sp)
        0x303C, 0x091F, 0xA816,         // 22  AEInstallEventHandler
        0x544F,                         // 28  addq.w #2,sp
        0x4FEF, 0xFFF0,                 // 30  lea -16(sp),sp
        0x244F,                         // 34  movea.l sp,a2
        0x4267,                         // 36  loop: clr.w -(sp)
        0x3F3C, 0xFFFF,                 // 38  move.w #everyEvent,-(sp)
        0x2F0A,                         // 42  move.l a2,-(sp)
        0x2F3C, 0x0000, 0x001E,         // 44  move.l #30,-(sp)
        0x42A7,                         // 50  clr.l -(sp)
        0xA860,                         // 52  _WaitNextEvent
        0x301F,                         // 54  move.w (sp)+,d0
        0x0C52, 0x0003,                 // 56  cmpi.w #keyDown,(a2)
        0x6714,                         // 60  beq.s handler          (82 - 62)
        0x0C52, 0x0017,                 // 62  cmpi.w #kHighLevelEvent,(a2)
        0x66E0,                         // 66  bne.s loop             (36 - 68)
        0x4267,                         // 68  clr.w -(sp)
        0x2F0A,                         // 70  move.l a2,-(sp)
        0x303C, 0x021B, 0xA816,         // 72  AEProcessAppleEvent
        0x544F,                         // 78  addq.w #2,sp
        0x60D2,                         // 80  bra.s loop             (36 - 82)
        0xA9F4,                         // 82  handler: _ExitToShell
    ])
}

/// A 68k program of one code segment, its code at the jump table's entry.
private func writeProgram(_ path: String, creator: String, sizeFlags: Int = 0x4040, code: [UInt16]) {
    let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0))
    let code0 = cat(be32(40), be32(256), be32(8), be32(32), jt)
    let code1 = cat(be16(0), be16(1), code.flatMap { be16(Int($0)) })
    let size = cat(be16(sizeFlags), be32(0x80000), be32(0x80000))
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
        for (i, b) in Array(("APPL" + creator).utf8).enumerated() { raw[i] = b }
    }
    f.has_finder_info = true
    var err = [CChar](repeating: 0, count: 256)
    #expect(appledouble_write(path, &f, &err, err.count))
}
