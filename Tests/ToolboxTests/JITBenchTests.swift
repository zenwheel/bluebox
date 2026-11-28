import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Tight loops through each JIT, timed: integer work with a call and a
    /// return (chained exits and an indirect one each pass), and floating
    /// point.  Run only with BLUEBOX_JIT_BENCH set (and alone:
    /// `swift test -c release --filter JITBench`); each prints its time and
    /// a checksum of the final state, which must not change between builds.
    @Suite(.serialized) struct JITBench {
        static let on = ProcessInfo.processInfo.environment["BLUEBOX_JIT_BENCH"] != nil
        static let codeAt: UInt32 = 0x5000_0000
        static let dataAt: UInt32 = 0x6000_0000
        static let outAt: UInt32 = 0x6001_0000
        static let count: UInt64 = 300_000_000

        func report(_ name: String, _ seconds: Double, _ ran: UInt64, _ sum: UInt64) {
            let mips = Double(ran) / seconds / 1e6
            print(String(format: "jitbench %-10@ %6.3f s %6.0f MIPS %llu instructions state %016llx",
                         name as NSString, seconds, mips, ran, sum))
        }

        func ppcSum(_ c: ppc_cpu) -> UInt64 {
            var h: UInt64 = 0xcbf2_9ce4_8422_2325
            withUnsafeBytes(of: c.gpr) { for b in $0 { h = (h ^ UInt64(b)) &* 0x100_0000_01b3 } }
            withUnsafeBytes(of: c.fpr) { for b in $0 { h = (h ^ UInt64(b)) &* 0x100_0000_01b3 } }
            for v in [c.cr, c.lr, c.ctr, c.xer, c.pc] { h = (h ^ UInt64(v)) &* 0x100_0000_01b3 }
            return h
        }

        func runPPC(_ name: String, _ code: [UInt32], _ setup: (inout ppc_cpu) -> Void) {
            guard ppc_jit_available() else { return }
            for (i, w) in code.enumerated() { wr32(Self.codeAt + UInt32(i * 4), w) }
            var c = ppc_cpu()
            ppc_init(&c)
            c.pc = Self.codeAt
            c.ctr = 0xFFFF_FFFF
            setup(&c)
            ppc_jit_enable(true, nil, nil)
            let t0 = Date()
            let ran = ppc_run(&c, Self.count)
            let dt = Date().timeIntervalSince(t0)
            ppc_jit_enable(false, nil, nil)
            report(name, dt, ran, ppcSum(c))
        }

        func setGPR(_ c: inout ppc_cpu, _ n: Int, _ v: UInt32) {
            withUnsafeMutableBytes(of: &c.gpr) { $0.storeBytes(of: v, toByteOffset: n * 4, as: UInt32.self) }
        }

        /// lwzx/add/addi/andi./stwx, bl to a leaf (addi, xor, blr), bdnz.
        @Test func ppcInteger() {
            guard Self.on else { return }
            bootMachine()
            for i in 0..<1024 { wr32(Self.dataAt + UInt32(i * 4), UInt32(truncatingIfNeeded: i &* 2_654_435_761 >> 7)) }
            let code: [UInt32] = [
                0x7CA4_382E, 0x7C63_2A14, 0x38E7_0004, 0x70E7_0FFC, 0x7C6A_392E, 0x4800_000D, 0x4200_FFE8,
                0x4800_0000,
                0x3863_0001, 0x7C6B_2A78, 0x4E80_0020,
            ]
            runPPC("ppc-int", code) { c in
                setGPR(&c, 4, Self.dataAt)
                setGPR(&c, 10, Self.outAt)
                setGPR(&c, 1, 0x6002_0000)
            }
        }

        /// lfdx, fmadd, fmul, fadd, stfdx over an array of doubles; bdnz.
        @Test func ppcFloat() {
            guard Self.on else { return }
            bootMachine()
            for i in 0..<512 {
                let bits = (1.0 + Double(i) / 1024.0).bitPattern
                wr32(Self.dataAt + UInt32(i * 8), UInt32(bits >> 32))
                wr32(Self.dataAt + UInt32(i * 8 + 4), UInt32(bits & 0xFFFF_FFFF))
            }
            let code: [UInt32] = [
                0x7C24_3CAE, 0xFC41_10FA, 0xFC82_0172, 0xFCC6_202A, 0x38E7_0008, 0x70E7_0FF8, 0x7CCA_3DAE,
                0x4200_FFE4, 0x4800_0000,
            ]
            runPPC("ppc-fp", code) { c in
                setGPR(&c, 4, Self.dataAt)
                setGPR(&c, 10, Self.outAt)
                withUnsafeMutableBytes(of: &c.fpr) {
                    $0.storeBytes(of: (0.999).bitPattern, toByteOffset: 3 * 8, as: UInt64.self)
                    $0.storeBytes(of: (0.5).bitPattern, toByteOffset: 5 * 8, as: UInt64.self)
                }
            }
        }

        func m68kSum(_ c: cpu68k) -> UInt64 {
            var h: UInt64 = 0xcbf2_9ce4_8422_2325
            withUnsafeBytes(of: c.d) { for b in $0 { h = (h ^ UInt64(b)) &* 0x100_0000_01b3 } }
            withUnsafeBytes(of: c.a) { for b in $0 { h = (h ^ UInt64(b)) &* 0x100_0000_01b3 } }
            withUnsafeBytes(of: c.fp) { for b in $0 { h = (h ^ UInt64(b)) &* 0x100_0000_01b3 } }
            h = (h ^ UInt64(c.pc)) &* 0x100_0000_01b3
            return h
        }

        func run68k(_ name: String, _ code: [UInt16], model: Int32 = 68040, cacr: UInt32 = 0, jit: Bool = true,
                    _ setup: (inout cpu68k) -> Void) {
            guard cpu_jit_available() else { return }
            for (i, w) in code.enumerated() { wr16(Self.codeAt + UInt32(i * 2), w) }
            var c = cpu68k()
            cpu_init(&c)
            if model == 68040 {
                c.model = 68040
            } else {
                cpu_set_model(&c, model, model == 68000 ? 0 : 68881)
                c.cacr = cacr
            }
            c.pc = Self.codeAt
            c.a.7 = 0x6002_0000
            setup(&c)
            cpu_jit_enabled = jit
            let t0 = Date()
            let ran = cpu_run(&c, jit ? Self.count : Self.count / 10)
            let dt = Date().timeIntervalSince(t0)
            cpu_jit_enabled = false
            report(name, dt, ran, m68kSum(c))
            cpu_set_model(&c, 68040, 68040) // (let the one instruction cache go)
        }

        /// MOVE.L (A0)+,D1; ADD.L D1,D0; MOVE.L D0,(A1)+; CMPA.L A2,A0;
        /// BNE; MOVEA.L A3,A0; MOVEA.L A4,A1; BSR to ADDQ, EOR, RTS; DBRA.
        @Test func m68kInteger() {
            guard Self.on else { return }
            bootMachine()
            for i in 0..<1024 { wr32(Self.dataAt + UInt32(i * 4), UInt32(truncatingIfNeeded: i &* 2_654_435_761 >> 7)) }
            let code: [UInt16] = [
                0x2218, 0xD081, 0x22C0, 0xB1CA, 0x6604, 0x204B, 0x224C, 0x6106, 0x51CA, 0xFFEE, 0x60EA,
                0x5283, 0xB183, 0x4E75,
            ]
            run68k("68k-int", code) { c in
                c.a.0 = Self.dataAt
                c.a.1 = Self.outAt
                c.a.2 = Self.dataAt + 0x1000
                c.a.3 = Self.dataAt
                c.a.4 = Self.outAt
            }
        }

        /// The same on a 68000 and on a 68020 with its cache on, through the
        /// JIT and (a tenth as long) the interpreter.
        @Test(arguments: [(68000, 0), (68020, 1)] as [(Int32, UInt32)])
        func m68kIntegerModels(model: Int32, cacr: UInt32) {
            guard Self.on else { return }
            bootMachine()
            for i in 0..<1024 { wr32(Self.dataAt + UInt32(i * 4), UInt32(truncatingIfNeeded: i &* 2_654_435_761 >> 7)) }
            let code: [UInt16] = [
                0x2218, 0xD081, 0x22C0, 0xB1CA, 0x6604, 0x204B, 0x224C, 0x6106, 0x51CA, 0xFFEE, 0x60EA,
                0x5283, 0xB183, 0x4E75,
            ]
            for jit in [true, false] {
                run68k("\(model)\(jit ? "" : "-i")", code, model: model, cacr: cacr, jit: jit) { c in
                    c.a.0 = Self.dataAt
                    c.a.1 = Self.outAt
                    c.a.2 = Self.dataAt + 0x1000
                    c.a.3 = Self.dataAt
                    c.a.4 = Self.outAt
                }
            }
        }

        /// FMOVE.D (A0)+,FP1; FMUL FP2,FP1; FADD FP1,FP3; CMPA.L A2,A0;
        /// BNE; MOVEA.L A3,A0; DBRA.
        @Test func m68kFloat() {
            guard Self.on else { return }
            bootMachine()
            for i in 0..<512 {
                let bits = (1.0 + Double(i) / 1024.0).bitPattern
                wr32(Self.dataAt + UInt32(i * 8), UInt32(bits >> 32))
                wr32(Self.dataAt + UInt32(i * 8 + 4), UInt32(bits & 0xFFFF_FFFF))
            }
            let code: [UInt16] = [
                0xF218, 0x5480, 0xF200, 0x08A3, 0xF200, 0x05A2, 0xB1CA, 0x6602, 0x204B, 0x51CA, 0xFFEC, 0x60E8,
            ]
            run68k("68k-fp", code) { c in
                c.fpu = 68040
                c.a.0 = Self.dataAt
                c.a.2 = Self.dataAt + 0x1000
                c.a.3 = Self.dataAt
                c.fp.2 = 0.999
            }
        }

        /// The random-block comparisons of both JITs over many seeds (with
        /// BLUEBOX_JIT_STRESS set: a count of seeds, or a list of them).
        @Test func randomBlocksManySeeds() {
            guard let v = ProcessInfo.processInfo.environment["BLUEBOX_JIT_STRESS"] else { return }
            let seeds = v.contains(",") ? v.split(separator: ",").compactMap { Int($0) } : Array(1...(Int(v) ?? 1))
            bootMachine()
            var why = [CChar](repeating: 0, count: 1024)
            for seed in seeds {
                if ppc_jit_available() {
                    let bad = ppc_jit_selftest(UInt32(seed) &* 2_654_435_761, 10000, 0x5000_0000, 0x6000_0000, &why,
                                               Int32(why.count))
                    #expect(bad == 0, "PowerPC seed \(seed): \(bad) mismatches; first: \(String(cString: why))")
                }
                if cpu_jit_available() {
                    let bad = cpu_jit_selftest(UInt32(seed) &* 2_246_822_519, 4000, 0x5000_0000, 0x6000_0000, &why,
                                               Int32(why.count))
                    #expect(bad == 0, "68k seed \(seed): \(bad) mismatches; first: \(String(cString: why))")
                    for (model, cacr) in [(68000, 0), (68020, 1), (68030, 0x11)] as [(Int32, UInt32)] {
                        let bad = cpu_jit_selftest_model(UInt32(seed) &* 2_246_822_519, 2000, 0x5000_0000, 0x6000_0000,
                                                         model, cacr, &why, Int32(why.count))
                        #expect(bad == 0, "\(model) seed \(seed): \(bad) mismatches; first: \(String(cString: why))")
                    }
                }
            }
        }
    }
}
