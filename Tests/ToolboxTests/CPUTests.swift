import CPU68K
import CPUTestSupport
import Foundation
import Testing

extension BlueBox {
    /// Runs the SingleStepTests 68000 vectors, if Tests/fetch-cpu-tests.sh has fetched them.
    @Suite struct CPUSingleStepTests {
        static let cacheDir: URL = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
            .appendingPathComponent(".cache/sst")

        static var files: [String] {
            let names = (try? FileManager.default.contentsOfDirectory(atPath: cacheDir.path)) ?? []
            return names.filter { $0.hasSuffix(".json") }.sorted()
        }

        @Test("68000 single-step vectors", arguments: files)
        func vectors(file: String) throws {
            var result = sst_result()
            let path = Self.cacheDir.appendingPathComponent(file).path
            #expect(sst_run_file(path, &result), "could not parse \(file)")
            let failure = withUnsafeBytes(of: &result.first_failure) { raw in
                String(decoding: raw.prefix { $0 != 0 }, as: UTF8.self)
            }
            #expect(result.failed == 0, "\(file): \(result.failed)/\(result.total) failed; first: \(failure)")
        }

        /// The same vectors through the 68k JIT, each instruction a block of
        /// its own (instructions it doesn't translate go to the interpreter).
        @Test("68000 single-step vectors through the JIT", arguments: files)
        func vectorsJIT(file: String) throws {
            guard cpu_jit_available() else { return }
            sst_jit = true
            defer { sst_jit = false }
            var result = sst_result()
            let path = Self.cacheDir.appendingPathComponent(file).path
            #expect(sst_run_file(path, &result), "could not parse \(file)")
            let failure = withUnsafeBytes(of: &result.first_failure) { raw in
                String(decoding: raw.prefix { $0 != 0 }, as: UTF8.self)
            }
            #expect(result.failed == 0, "\(file): \(result.failed)/\(result.total) failed; first: \(failure)")
        }
    }
}

extension BlueBox {
    /// The 68k JIT against the interpreter on random blocks of the
    /// instructions it translates: the same registers, SR and memory after.
    @Suite struct M68KJIT {
        /// A store into the block being run (an immediate operand ahead,
        /// patched) takes effect, as under the interpreter.
        @Test func jitSeesCodeItStoresAhead() {
            guard cpu_jit_available() else { return }
            bootMachine()
            let at: UInt32 = 0x5000_0000
            // MOVE.W #5,(at+14).L; NOP; NOP; ADDI.W #0,D1; NOP; BRA *
            let code: [UInt16] = [0x33FC, 0x0005, 0x5000, 0x000E, 0x4E71, 0x4E71, 0x0641, 0x0000, 0x4E71, 0x60FE]
            for jit in [false, true] {
                for (i, w) in code.enumerated() { wr16(at + UInt32(i * 2), w) }
                var c = cpu68k()
                cpu_init(&c)
                c.model = 68040
                c.pc = at
                cpu_jit_enabled = jit
                _ = cpu_run(&c, 6)
                cpu_jit_enabled = false
                #expect(c.d.1 == 5 && c.icount == 6, "jit \(jit): d1 \(c.d.1), \(c.icount) instructions")
            }
        }

        /// In 24-bit mode code run from a pc with flags in its top byte (a
        /// master pointer's, jumped through: Compare 0.9's segments) is
        /// translated again when the memory under it changes: a block is
        /// found by the pc, but it is the code where the bus puts it.
        @Test func jitSeesCodeChangedUnderA24BitPC() {
            guard cpu_jit_available() else { return }
            bootMachine()
            let at: UInt32 = 0x00C0_0000
            for jit in [false, true] {
                var c = cpu68k()
                cpu_init(&c)
                c.model = 68020
                c.addr_mask = 0x00FF_FFFF
                cpu_jit_enabled = jit
                var seen: [UInt32] = []
                for value: UInt16 in [1, 2] {
                    wr16(at, 0x7200 | value) // MOVEQ #value,D1
                    wr16(at + 2, 0x60FE)     // BRA *
                    c.pc = 0xE000_0000 | at
                    c.halted = false
                    _ = cpu_run(&c, 2)
                    seen.append(c.d.1)
                }
                cpu_jit_enabled = false
                #expect(seen == [1, 2], "jit \(jit): \(seen)")
            }
        }

        /// Loads and stores in a device window (the VIA's interrupt enable
        /// register) reach the device, as the interpreter's do, not the
        /// memory under it; a load's neighbours keep their registers.
        @Test func jitReachesTheDevices() {
            guard cpu_jit_available() else { return }
            bootMachine()
            let at: UInt32 = 0x5000_0000
            let ier: UInt32 = 0x50F0_1C00
            // MOVE.B #$82,(ier).L; MOVE.B (ier).L,D1; MOVEA.L #ier,A0; MOVEQ #7,D3; ADD.B (A0),D3; BRA *
            let code: [UInt16] = [0x13FC, 0x0082, 0x50F0, 0x1C00, 0x1239, 0x50F0, 0x1C00, 0x207C, 0x50F0, 0x1C00,
                                  0x7607, 0xD610, 0x60FE]
            let under = rd8(ier)
            var seen: [UInt32] = []
            for jit in [false, true] {
                for (i, w) in code.enumerated() { wr16(at + UInt32(i * 2), w) }
                g_hw_write!(ier, 1, 0x7F) // every enable bit clear
                var c = cpu68k()
                cpu_init(&c)
                c.model = 68040
                c.pc = at
                cpu_jit_enabled = jit
                _ = cpu_run(&c, 6)
                cpu_jit_enabled = false
                #expect(c.d.1 & 0x7F == 0x02 && c.d.3 == 7 + (c.d.1 & 0xFF) && c.icount == 6,
                        "jit \(jit): d1 \(c.d.1), d3 \(c.d.3), \(c.icount) instructions")
                seen.append(c.d.1)
            }
            #expect(seen[0] == seen[1] && rd8(ier) == under)
        }

        /// FScc, translated, sets a byte of all ones where its condition
        /// holds for FPSR's codes (set here by FTST) and zero where it
        /// doesn't, in a data register (its upper bytes kept) and in memory,
        /// as the interpreter does.  FSEQ holds when the tested value was
        /// zero, FSNE when it wasn't.
        @Test func jitTranslatesFScc() {
            guard cpu_jit_available() else { return }
            bootMachine()
            let at: UInt32 = 0x5000_0000
            let dst: UInt32 = 0x5000_1000
            // FTST FP0; FSEQ D1; FSNE D2; FSEQ (A0); BRA *
            let code: [UInt16] = [0xF200, 0x003A, 0xF241, 0x0001, 0xF242, 0x000E, 0xF250, 0x0001, 0x60FE]
            for value in [0.0, -3.5] {
                var seen: [(UInt32, UInt32, UInt8)] = []
                for jit in [false, true] {
                    for (i, w) in code.enumerated() { wr16(at + UInt32(i * 2), w) }
                    wr8(dst, 0x55)
                    var c = cpu68k()
                    cpu_init(&c)
                    cpu_set_model(&c, 68040, 68881)
                    c.pc = at
                    c.fp.0 = value
                    c.d.1 = 0x1122_3344
                    c.d.2 = 0x1122_3344
                    c.a.0 = dst
                    cpu_jit_enabled = jit
                    _ = cpu_run(&c, 4)
                    cpu_jit_enabled = false
                    seen.append((c.d.1, c.d.2, rd8(dst)))
                    let eq: UInt8 = value == 0 ? 0xFF : 0x00
                    let ne: UInt8 = value == 0 ? 0x00 : 0xFF
                    #expect(c.d.1 == 0x1122_3300 | UInt32(eq) && c.d.2 == 0x1122_3300 | UInt32(ne)
                            && rd8(dst) == eq, "jit \(jit) value \(value): d1 \(c.d.1), d2 \(c.d.2), mem \(rd8(dst))")
                }
                #expect(seen[0] == seen[1], "value \(value): interpreter \(seen[0]) vs JIT \(seen[1])")
            }
        }

        @Test func jitMatchesInterpreterOnRandomBlocks() {
            guard cpu_jit_available() else { return }
            bootMachine()
            var before = cpu_jit_stats()
            cpu_jit_get_stats(&before)
            var why = [CChar](repeating: 0, count: 1024)
            let bad = cpu_jit_selftest(0x2468_ACE1, 2000, 0x5000_0000, 0x6000_0000, &why, Int32(why.count))
            #expect(bad == 0, "\(bad) mismatches; first: \(String(cString: why))")
            var after = cpu_jit_stats()
            cpu_jit_get_stats(&after)
            #expect(after.translated > before.translated && after.jitted > before.jitted)
        }

        /// The same for the other processors: a 68000 (its address errors
        /// taken from translated code as the interpreter takes them, its
        /// 68020 instructions illegal), and a 68020 and 68030 with their
        /// instruction caches on (code stored over among the stores runs
        /// what the cache held) and off.
        @Test(arguments: [(68000, 0), (68020, 1), (68030, 0x11), (68030, 1), (68020, 0)] as [(Int32, UInt32)])
        func jitMatchesInterpreterOnEachModel(model: Int32, cacr: UInt32) {
            guard cpu_jit_available() else { return }
            bootMachine()
            var why = [CChar](repeating: 0, count: 1024)
            let bad = cpu_jit_selftest_model(0x1357_9BDF, 2000, 0x5000_0000, 0x6000_0000, model, cacr, &why, Int32(why.count))
            #expect(bad == 0, "\(model) CACR \(cacr): \(bad) mismatches; first: \(String(cString: why))")
        }

        /// On x86-64 the lowering takes BMI2's shifts (which leave the flags,
        /// so the CCR's bits can be put together while a branch still wants
        /// them), movbe for the guest's big-endian loads and stores, and
        /// sahf to put the flags back, where the processor has them; the
        /// random blocks again with each turned off, and all three.
        @Test(arguments: ["bmi2", "movbe", "lahf", "bmi2,movbe,lahf"])
        func jitOnX86_64WithoutEachFeature(_ off: String) {
            guard cpu_jit_available(), cpu_jit_x64_features(off) >= 0 else { return }
            defer { _ = cpu_jit_x64_features(nil) }
            bootMachine()
            var why = [CChar](repeating: 0, count: 1024)
            var bad = cpu_jit_selftest(0x2468_ACE1, 1000, 0x5000_0000, 0x6000_0000, &why, Int32(why.count))
            #expect(bad == 0, "\(off): \(bad) mismatches; first: \(String(cString: why))")
            for (model, cacr) in [(68000, 0), (68030, 0x11)] as [(Int32, UInt32)] {
                bad = cpu_jit_selftest_model(0x1357_9BDF, 1000, 0x5000_0000, 0x6000_0000, model, cacr, &why,
                                             Int32(why.count))
                #expect(bad == 0, "\(off), \(model): \(bad) mismatches; first: \(String(cString: why))")
            }
        }
    }
}

extension BlueBox {
    /// A 68000 counts its clock cycles as the User's Manual's tables give
    /// them (PLAN M22's timing): what a program timing a loop by the tick saw.
    @Suite struct M68000Timing {
        @Test func cyclesFollowTheManualsTables() {
            bootMachine()
            let at: UInt32 = 0x5000_0000
            // MOVEQ #9,D0; loop: CLR.L (A0)+; DBRA D0,loop; ADD.L D1,D0; MULU.W D1,D0; BRA *
            let code: [UInt16] = [0x7009, 0x4298, 0x51C8, 0xFFFC, 0xD081, 0xC0C1, 0x60FE]
            for (i, w) in code.enumerated() { wr16(at + UInt32(i * 2), w) }
            var c = cpu68k()
            cpu_init(&c)
            cpu_set_model(&c, 68000, 0)
            c.pc = at
            c.a.0 = at + 0x100
            var spent: [UInt64] = []
            func run(_ n: UInt64) {
                let before = c.cycles
                _ = cpu_run(&c, n)
                spent.append(c.cycles - before)
            }
            run(21) // MOVEQ 4; ten CLR.L (A0)+ at 20; nine DBRA taken at 10, the last 14
            run(1)  // ADD.L Dn,Dn: 8
            run(1)  // MULU.W: 70 (38 + 2n; Blue Box takes n as 16)
            run(1)  // BRA.B taken: 10
            #expect(spent == [308, 8, 70, 10], "cycles \(spent)")
            #expect(c.timed == c.icount)
        }

        /// Accurate timing is a compact Mac's speed whatever the processor:
        /// a 68040 (the default, where a user's `timing accurate` left
        /// Pararena 1.3 at the host's speed) or a 68030 counts the cycles
        /// a 68000 would take for the same code, on the interpreter (the
        /// JIT keeps none); without it they count none.
        @Test func laterProcessorsTakeA68000sTimeWhenTimed() {
            bootMachine()
            let at: UInt32 = 0x5000_0000
            // MOVEQ #9,D0; loop: MOVE.L D1,(A0)+; DBRA D0,loop; ADD.L D1,D0; MULU.W D1,D0; BRA *
            // (not CLR, whose read before the write is the 68000's alone)
            let code: [UInt16] = [0x7009, 0x20C1, 0x51C8, 0xFFFC, 0xD081, 0xC0C1, 0x60FE]
            for (i, w) in code.enumerated() { wr16(at + UInt32(i * 2), w) }
            let jit = cpu_jit_enabled
            defer { cpu_jit_enabled = jit }
            cpu_jit_enabled = cpu_jit_available()
            for model: Int32 in [68000, 68030, 68040] {
                for timed in [true, false] where model != 68000 || timed {
                    var c = cpu68k()
                    cpu_init(&c)
                    cpu_set_model(&c, model, model == 68000 ? 0 : 68881)
                    cpu_set_cycles_counted(&c, timed)
                    defer { cpu_set_cycles_counted(&c, false) }
                    c.pc = at
                    c.a.0 = at + 0x100
                    _ = cpu_run(&c, 24)
                    if timed {
                        // MOVEQ 4; ten MOVE.L D1,(A0)+ at 12; nine DBRA taken at 10, the last 14; 8, 70, 10
                        #expect(c.cycles == 228 + 8 + 70 + 10, "\(model): cycles \(c.cycles)")
                        #expect(c.timed == c.icount, "\(model): \(c.timed) of \(c.icount) timed")
                    } else {
                        #expect(c.timed == 0, "\(model): \(c.timed) timed")
                    }
                    cpu_set_model(&c, 68040, 68040) // (let the one instruction cache go)
                }
            }
        }
    }
}
