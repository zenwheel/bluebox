import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// What a call to TickCount costs a program spinning on it: a 68k
    /// loop (SUBQ, _TickCount, MOVE.L (SP)+, ADDQ, BRA) interpreted and through
    /// the JIT, and a PowerPC one calling InterfaceLib's TickCount through
    /// its transition vector, headless.  Run only with BLUEBOX_TICK_BENCH
    /// set (`swift test -c release --filter TickBench`); each prints the
    /// nanoseconds a call.
    @Suite(.serialized) struct TickBench {
        static let on = ProcessInfo.processInfo.environment["BLUEBOX_TICK_BENCH"] != nil
        /// BLUEBOX_TICK_BENCH=N: N calls (two million by default), a
        /// quarter of them interpreted.
        static let calls = UInt64(ProcessInfo.processInfo.environment["BLUEBOX_TICK_BENCH"] ?? "") ?? 2_000_000

        func report(_ name: String, _ seconds: Double, _ calls: UInt64) {
            print(String(format: "tickbench %-10@ %8.1f ns a call (%llu calls in %.3f s)", name as NSString,
                         seconds * 1e9 / Double(calls), calls, seconds))
        }

        func code68k(_ words: [UInt16]) -> UInt32 {
            let p = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(p + UInt32(i * 2), w) }
            return p
        }

        /// What the Sound Manager has going while the loop spins: nothing,
        /// a channel open and quiet (a game between sounds), or a long
        /// sound playing with a callBackCmd queued behind it.
        enum Sound: String { case none = "", open = "+open", playing = "+play" }

        func soundStart(_ sound: Sound) -> UInt32 {
            guard sound != .none else { return 0 }
            machine_set_sound_handler({ _, _, _, _, _, _, _ in }, nil)
            let chanp = tb_NewPtr(4, false, true)
            _ = tb_SndNewChannel(chanp, 5, 0, 0)
            let chan = rd32(chanp)
            guard sound == .playing else { return chan }
            // 100,000 samples at 1 kHz: longer than any run
            let n: UInt32 = 100_000
            let h = tb_NewPtr(Int32(22 + n), false, true)
            wr32(h + 4, n)
            wr32(h + 8, 0x03E8_0000)
            wr8(h + 21, 60)
            for i in 0..<n { wr8(h + 22 + i, 0x80) }
            let cmd = tb_NewPtr(8, false, true)
            wr16(cmd, 81); wr32(cmd + 4, h)          // bufferCmd
            _ = tb_SndDoImmediate(chan, cmd)
            wr16(cmd, 13); wr32(cmd + 4, 0)          // callBackCmd
            _ = tb_SndDoCommand(chan, cmd, 1)
            return chan
        }

        func soundEnd(_ chan: UInt32) {
            if chan != 0 { _ = tb_SndDisposeChannel(chan, 1) }
            machine_set_sound_handler(nil, nil)
        }

        func spin68k(jit: Bool, sound: Sound = .none) {
            launchTestApp()
            let chan = soundStart(sound)
            defer { soundEnd(chan) }
            // (The stack well away from the code: a store near code goes
            // through the JIT's store watch.)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 32768
            // loop: SUBQ.L #4,SP; _TickCount; MOVE.L (SP)+,D0; ADDQ.L #1,D7; BRA.S loop
            g_cpu!.pointee.pc = code68k([0x598F, 0xA975, 0x201F, 0x5287, 0x60F6])
            g_cpu!.pointee.d.7 = 0
            g_cpu!.pointee.halted = false
            let was = cpu_jit_enabled
            cpu_jit_enabled = jit
            defer { cpu_jit_enabled = was }
            let n = jit ? Self.calls : Self.calls / 4
            let t0 = Date()
            _ = machine_run(n * 5)
            report((jit ? "68k-jit" : "68k-interp") + sound.rawValue, Date().timeIntervalSince(t0), UInt64(max(g_cpu!.pointee.d.7, 1)))
        }

        func threadCPU() -> Double {
            var ts = timespec()
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)
            return Double(ts.tv_sec) + Double(ts.tv_nsec) / 1e9
        }

        /// The host's processor a 68k program waiting on TickCount takes
        /// on the wall clock (--realtime), for two seconds: a loop calling
        /// it until a tick that never comes.
        @Test func m68kWaitOnTheWallClock() {
            guard Self.on else { return }
            launchTestApp()
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 32768
            // MOVE.L #$7FFFFFFF,D1; loop: SUBQ.L #4,SP; _TickCount; MOVE.L (SP)+,D0; CMP.L D1,D0; BLT.S loop
            g_cpu!.pointee.pc = code68k([0x223C, 0x7FFF, 0xFFFF, 0x598F, 0xA975, 0x201F, 0xB081, 0x6DF6])
            g_cpu!.pointee.halted = false
            machine_set_realtime(true)
            defer { machine_set_realtime(false) }
            let t0 = Date(), cpu0 = threadCPU(), i0 = g_cpu!.pointee.icount
            while Date().timeIntervalSince(t0) < 2 && !g_cpu!.pointee.halted { _ = machine_run(100_000) }
            let wall = Date().timeIntervalSince(t0), cpu = threadCPU() - cpu0
            print(String(format: "tickbench 68k-wait   %5.1f%% of a core waiting on the wall clock (%llu instructions)",
                         cpu / wall * 100, g_cpu!.pointee.icount - i0))
        }

        @Test func m68kInterpreted() {
            guard Self.on else { return }
            spin68k(jit: false)
        }

        @Test func m68kJIT() {
            guard Self.on, cpu_jit_available() else { return }
            spin68k(jit: true)
        }

        func setGPR(_ n: Int, _ v: UInt32) {
            withUnsafeMutableBytes(of: &g_ppc.gpr) { $0.storeBytes(of: v, toByteOffset: n * 4, as: UInt32.self) }
        }

        func spinPPC(jit: Bool, sound: Sound = .none) {
            launchTestApp()
            let chan = soundStart(sound)
            defer { soundEnd(chan) }
            _ = cfm_ppc_cpu()
            g_cpu!.pointee.halted = false
            g_ppc.halted = false
            g_ppc_mode = true
            defer { g_ppc_mode = false }
            guard let fn = cfm_export_fn("TickCount") else {
                Issue.record("no TickCount export")
                return
            }
            let tv = cfm_native_tvector(fn, "TickCount")
            // loop: lis/ori r12,tv; lwz r0,0(r12); mtctr r0; bctrl; addi r31,r31,1; b loop
            let words: [UInt32] = [0x3D80_0000 | tv >> 16, 0x618C_0000 | (tv & 0xFFFF), 0x800C_0000, 0x7C09_03A6,
                                   0x4E80_0421, 0x3BFF_0001, 0x4BFF_FFE8]
            let p = tb_NewPtr(Int32(words.count * 4), false, false)
            for (i, w) in words.enumerated() { wr32(p + UInt32(i * 4), w) }
            g_ppc.pc = p
            // r1 as cfm_ppc_cpu left it: the program's own stack, below
            // which each call clears what the native may use
            setGPR(31, 0)
            ppc_jit_enable(jit, nil, nil)
            defer { ppc_jit_enable(false, nil, nil) }
            let n = Self.calls
            let t0 = Date()
            _ = machine_run(n * 7)
            let ran = withUnsafeBytes(of: g_ppc.gpr) { $0.load(fromByteOffset: 31 * 4, as: UInt32.self) }
            report((jit ? "ppc-jit" : "ppc-interp") + sound.rawValue, Date().timeIntervalSince(t0), UInt64(max(ran, 1)))
        }

        @Test func ppcInterpreted() {
            guard Self.on else { return }
            spinPPC(jit: false)
        }

        @Test func ppcJIT() {
            guard Self.on, ppc_jit_available() else { return }
            spinPPC(jit: true)
        }

        @Test func m68kJITChannelOpen() {
            guard Self.on, cpu_jit_available() else { return }
            spin68k(jit: true, sound: .open)
        }

        @Test func ppcJITChannelOpen() {
            guard Self.on, ppc_jit_available() else { return }
            spinPPC(jit: true, sound: .open)
        }

        @Test func m68kInterpretedSoundPlaying() {
            guard Self.on else { return }
            spin68k(jit: false, sound: .playing)
        }

        @Test func m68kJITSoundPlaying() {
            guard Self.on, cpu_jit_available() else { return }
            spin68k(jit: true, sound: .playing)
        }

        @Test func ppcInterpretedSoundPlaying() {
            guard Self.on else { return }
            spinPPC(jit: false, sound: .playing)
        }

        @Test func ppcJITSoundPlaying() {
            guard Self.on, ppc_jit_available() else { return }
            spinPPC(jit: true, sound: .playing)
        }
    }
}
