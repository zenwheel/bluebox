import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The heap watch (BLUEBOX_HEAPWATCH): the program's own stores into a
    /// heap's structure stop at the instruction, whichever processor or
    /// translator made them; the Memory Manager's own writes don't.
    @Suite struct HeapWatch {
        func hex(_ v: UInt32) -> String { String(format: "%08X", v) }

        /// A fresh machine with the watch on (off again after).
        func watching(_ body: () -> Void) {
            machine_set_heap_watch(1)
            launchTestApp()
            _ = initToolbox()
            body()
            machine_set_heap_watch(-1)
            launchTestApp()
        }

        /// The same with the grace-area trap on (BLUEBOX_HEAPWATCH_GRACE_TRAP),
        /// which turns the watch on by itself.
        func watchingGraceTrap(_ body: () -> Void) {
            machine_set_heap_grace_trap(1)
            launchTestApp()
            _ = initToolbox()
            body()
            machine_set_heap_grace_trap(-1)
            launchTestApp()
        }

        /// 68k code storing a long at `at`, then another store (the first
        /// is judged at the next), then looping.
        func overrun68k(at: UInt32, jit: Bool) -> String {
            cpu_jit_enabled = jit
            defer { cpu_jit_enabled = false }
            let scratch = tb_NewPtr(16, false, true)
            return run68k([0x207C, hiWord(at), loWord(at),           // MOVEA.L #at,A0
                           0x20BC, 0xDEAD, 0xBEEF,                   // MOVE.L #$DEADBEEF,(A0)
                           0x23C0, hiWord(scratch), loWord(scratch), // MOVE.L D0,scratch
                           0x60FE], max: 200)                        // BRA *
        }

        @Test(arguments: [false, true])
        func aStoreOverTheNextHeaderStops68k(_ jit: Bool) {
            if jit && !cpu_jit_available() { return }
            watching {
                let p = tb_NewPtr(20, false, false), q = tb_NewPtr(20, false, false)
                let next = mm_block_end(p)
                #expect(next == q - 12)
                let saved = (0..<3).map { rd32(next + UInt32(4 * $0)) }
                let reason = overrun68k(at: next + 4, jit: jit)
                #expect(reason.hasPrefix("heap damaged at \(hex(next + 4)) by 68k code at"), "\(reason)")
                #expect(reason.hasSuffix("\(next + 4 - (p + 20)) bytes past the end of the pointer \(hex(p)) (20 bytes)"), "\(reason)")
                for (i, v) in saved.enumerated() { wr32(next + UInt32(4 * i), v) }
                #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
            }
        }

        /// The bytes after a block's data and before the next header (its
        /// size correction) are no one's: written, the run goes on.
        @Test func aStoreIntoABlocksTailGoesOn() {
            watching {
                let p = tb_NewPtr(16, false, false)
                _ = tb_NewPtr(20, false, false)
                #expect(mm_block_end(p) - (p + 16) >= 4)
                let reason = overrun68k(at: p + 16, jit: false)
                #expect(!reason.contains("heap damaged"), "\(reason)")
            }
        }

        /// With the grace-area trap on, that same store into a block's tail
        /// stops at the instruction, named as an overrun into the grace area.
        @Test func aStoreIntoABlocksGraceAreaStopsWhenTrapping() {
            watchingGraceTrap {
                let p = tb_NewPtr(16, false, false)
                _ = tb_NewPtr(20, false, false)
                #expect(mm_block_end(p) - (p + 16) >= 4)
                let saved = rd32(p + 16)
                let reason = overrun68k(at: p + 16, jit: false)
                #expect(reason.hasPrefix("heap damaged at \(hex(p + 16)) by 68k code at"), "\(reason)")
                #expect(reason.contains("grace area"), "\(reason)")
                wr32(p + 16, saved)
                #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
            }
        }

        /// A master pointer pointed elsewhere stops; its flags set as a
        /// 24-bit program sets them (BSET #7) don't.
        @Test func aMasterPointerWrittenStops() {
            watching {
                let h = tb_NewHandle(32, false, false), p = rd32(h)
                let scratch = tb_NewPtr(16, false, true)
                let ok = run68k([0x207C, hiWord(h), loWord(h), 0x08D0, 0x0007, // BSET #7,(A0)
                                 0x23C0, hiWord(scratch), loWord(scratch), 0x60FE], max: 200)
                #expect(!ok.contains("heap damaged"), "\(ok)")
                wr32(h, p)
                let reason = overrun68k(at: h, jit: false)
                #expect(reason.hasSuffix("the master pointer of the handle \(hex(h)) at \(hex(p)) (32 bytes)"), "\(reason)")
                wr32(h, p)
            }
        }

        /// The zone header's bkLim.
        @Test func aZoneHeaderWrittenStops() {
            watching {
                let z = rd32(UInt32(LM_ApplZone)), lim = rd32(z)
                let reason = overrun68k(at: z, jit: false)
                #expect(reason.contains("bkLim"), "\(reason)")
                wr32(z, lim)
            }
        }

        /// The Memory Manager's own writes go on as ever: blocks made,
        /// grown, moved and disposed of, with the program's stores into
        /// their data between.
        @Test func theMemoryManagersOwnWritesDont() {
            watching {
                var hs: [UInt32] = []
                for i in 0..<40 { hs.append(tb_NewHandle(Int32(16 + i * 8), false, false)) }
                for (i, h) in hs.enumerated() where i % 3 == 0 { tb_DisposeHandle(h) }
                for (i, h) in hs.enumerated() where i % 3 == 1 { tb_SetHandleSize(h, 400) }
                _ = tb_CompactMem(0x7FFF_FFFF, false)
                let h = hs[1], p = rd32(h)
                let reason = run68k([0x207C, hiWord(p), loWord(p), 0x303C, 99,   // MOVE.W #99,D0
                                     0x20C0, 0x51C8, 0xFFFC,                     // loop: MOVE.L D0,(A0)+; DBRA D0,loop
                                     0x60FE], max: 2000)
                #expect(!reason.contains("heap damaged"), "\(reason)")
                #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
            }
        }

        /// PowerPC code, interpreted and translated: stw over the next header.
        @Test(arguments: [false, true])
        func aStoreOverTheNextHeaderStopsPowerPC(_ jit: Bool) {
            if jit && !ppc_jit_available() { return }
            watching {
                if jit { ppc_jit_enable(true, nil, nil) }
                defer { if jit { ppc_jit_enable(false, nil, nil) } }
                g_ppc_mode = true
                defer { g_ppc_mode = false }
                let p = tb_NewPtr(20, false, false)
                _ = tb_NewPtr(20, false, false)
                let next = mm_block_end(p), scratch = tb_NewPtr(16, false, true)
                let saved = rd32(next + 4)
                let code: [UInt32] = [
                    0x3C80_0000 | (next >> 16), 0x6084_0000 | (next & 0xFFFF),        // lis r4; ori r4
                    0x3CA0_0000 | (scratch >> 16), 0x60A5_0000 | (scratch & 0xFFFF), // lis r5; ori r5
                    0x3C60_DEAD, 0x9064_0004,                                        // lis r3,$DEAD; stw r3,4(r4)
                    0x9065_0000, 0x4800_0000,                                        // stw r3,0(r5); b .
                ]
                let at = tb_NewPtr(Int32(code.count * 4), false, false)
                for (i, w) in code.enumerated() { wr32(at + UInt32(i * 4), w) }
                g_ppc.pc = at
                g_ppc.halted = false
                _ = ppc_run(&g_ppc, 100)
                let reason = withUnsafeBytes(of: g_ppc.halt_reason) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
                #expect(reason.hasPrefix("heap damaged at \(hex(next + 4)) by PowerPC code at \(hex(at + 20)): \(next + 4 - (p + 20)) bytes past"),
                        "\(reason)")
                g_ppc.halted = false
                wr32(next + 4, saved)
            }
        }
    }
}
