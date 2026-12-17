import CCore
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The PowerPC interpreter against hand-checked cases (Tests/PPC/gen_tests.py).
    @Suite struct PowerPC {
        static let codeAt: UInt32 = 0x5000_0000
        static let returnAt: UInt32 = 0x5000_F000

        func reg(_ c: ppc_cpu, _ name: String) -> UInt32? {
            switch name {
            case "cr": return c.cr
            case "xer": return c.xer
            case "ctr": return c.ctr
            case "lr": return c.lr
            default:
                if name.hasPrefix("m"), let a = UInt32(name.dropFirst(), radix: 16) { return rd32(a) }
                guard name.hasPrefix("r"), let n = Int(name.dropFirst()), n < 32 else { return nil }
                return withUnsafeBytes(of: c.gpr) { $0.load(fromByteOffset: n * 4, as: UInt32.self) }
            }
        }

        @Test(arguments: ppcCases.map(\.name))
        func instructionCase(_ name: String) {
            runCase(name)
        }

        /// A program counter with its low bits set (a transition vector's
        /// tagged code pointer, as MCL's) runs the word they are in, by the
        /// interpreter and the JIT alike.
        @Test(arguments: [false, true])
        func lowBitsOfTheProgramCounterAreIgnored(_ jit: Bool) {
            if jit {
                guard ppc_jit_available() else { return }
                ppc_jit_enable(true, nil, nil)
            }
            defer { if jit { ppc_jit_enable(false, nil, nil) } }
            bootMachine()
            wr32(Self.codeAt, 0x3860_0007)     // li r3,7
            wr32(Self.codeAt + 4, 0x4E80_0020) // blr
            wr32(Self.returnAt, PPC_NATIVE_OP)
            var c = ppc_cpu()
            ppc_init(&c)
            c.native = { c, _ in c?.pointee.halted = true }
            c.pc = Self.codeAt + 2
            c.lr = Self.returnAt
            _ = ppc_run(&c, 100)
            #expect(c.gpr.3 == 7)
            #expect(c.pc & 3 == 0)
        }

        /// The same cases through the JIT (where the host has one).
        @Test(arguments: ppcCases.map(\.name))
        func instructionCaseJIT(_ name: String) {
            guard ppc_jit_available() else { return }
            ppc_jit_enable(true, nil, nil)
            defer { ppc_jit_enable(false, nil, nil) }
            runCase(name)
        }

        /// Random blocks of translated instructions: the interpreter and the
        /// JIT from the same state end with the same registers and memory.
        @Test func jitMatchesInterpreterOnRandomBlocks() {
            guard ppc_jit_available() else { return }
            bootMachine()
            var why = [CChar](repeating: 0, count: 1024)
            var before = ppc_jit_stats()
            ppc_jit_get_stats(&before)
            let bad = ppc_jit_selftest(0x1234_5678, 10000, Self.codeAt, 0x6000_0000, &why, Int32(why.count))
            #expect(bad == 0, "\(bad) mismatches; first: \(String(cString: why))")
            var after = ppc_jit_stats()
            ppc_jit_get_stats(&after)
            #expect(after.translated - before.translated >= 10000 && after.jitted > before.jitted)
        }

        /// On x86-64 the same with each processor feature the lowering may
        /// use for the integer code (BMI2, movbe, lahf and sahf) turned off
        /// in turn, and all three.
        @Test(arguments: ["bmi2", "movbe", "lahf", "bmi2,movbe,lahf"])
        func jitOnX86_64WithoutEachFeature(_ off: String) {
            guard ppc_jit_available(), ppc_jit_x64_features(off) >= 0 else { return }
            defer { _ = ppc_jit_x64_features(nil) }
            bootMachine()
            var why = [CChar](repeating: 0, count: 1024)
            let bad = ppc_jit_selftest(0x1234_5678, 5000, Self.codeAt, 0x6000_0000, &why, Int32(why.count))
            #expect(bad == 0, "\(off): \(bad) mismatches; first: \(String(cString: why))")
        }

        /// A store into the block being run (the next instruction but one)
        /// takes effect, as under the interpreter.
        @Test func jitSeesCodeItStoresAhead() {
            guard ppc_jit_available() else { return }
            bootMachine()
            let code: [UInt32] = [0x908A_0008, 0x6000_0000, 0x3860_0000, 0x4800_0000] // stw r4,8(r10); nop; li r3,0; b .
            for jit in [false, true] {
                for (i, w) in code.enumerated() { wr32(Self.codeAt + UInt32(i * 4), w) }
                var c = ppc_cpu()
                ppc_init(&c)
                c.pc = Self.codeAt
                withUnsafeMutableBytes(of: &c.gpr) {
                    $0.storeBytes(of: 0x3860_0005 as UInt32, toByteOffset: 4 * 4, as: UInt32.self) // r4: li r3,5
                    $0.storeBytes(of: Self.codeAt, toByteOffset: 10 * 4, as: UInt32.self)
                }
                ppc_jit_enable(jit, nil, nil)
                _ = ppc_run(&c, 4)
                ppc_jit_enable(false, nil, nil)
                let r3 = withUnsafeBytes(of: c.gpr) { $0.load(fromByteOffset: 3 * 4, as: UInt32.self) }
                #expect(r3 == 5 && c.icount == 4, "jit \(jit): r3 \(r3), \(c.icount) instructions")
            }
        }

        func runCase(_ name: String) {
            bootMachine()
            let t = ppcCases.first { $0.name == name }!
            for i in 0..<0x40 { wr32(0x6000_0000 + UInt32(i * 4), 0) }
            for (i, w) in t.code.enumerated() { wr32(Self.codeAt + UInt32(i * 4), w) }
            wr32(Self.returnAt, PPC_NATIVE_OP)
            var c = ppc_cpu()
            ppc_init(&c)
            c.native = { c, _ in
                guard let c else { return }
                c.pointee.halted = true
                withUnsafeMutableBytes(of: &c.pointee.halt_reason) { $0[0] = 0x64; $0[1] = 0x6F; $0[2] = 0x6E; $0[3] = 0x65; $0[4] = 0 }
            }
            c.pc = Self.codeAt
            c.lr = Self.returnAt
            for (k, v) in t.start {
                switch k {
                case "cr": c.cr = v
                case "xer": c.xer = v
                default:
                    if k.hasPrefix("m"), let a = UInt32(k.dropFirst(), radix: 16) {
                        wr32(a, v)
                    } else if let n = Int(k.dropFirst()) {
                        withUnsafeMutableBytes(of: &c.gpr) { $0.storeBytes(of: v, toByteOffset: n * 4, as: UInt32.self) }
                    }
                }
            }
            _ = ppc_run(&c, 10000)
            let reason = withUnsafeBytes(of: c.halt_reason) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
            #expect(reason == "done", "\(name): \(reason)")
            for (k, v) in t.expect {
                let got = reg(c, k)
                #expect(got == v, "\(name) \(k): \(got.map { String($0, radix: 16) } ?? "?") != \(String(v, radix: 16))")
            }
        }
    }
}

extension BlueBox {
    /// A PowerPC application built by Retro68 (Tests/Probes/PPC/build.sh): its
    /// fragment loads, its InterfaceLib calls work, and its integer and
    /// floating-point results match the host's (computed from the same
    /// source with fused multiply-add, as GCC does for PowerPC).  Skipped
    /// when the probe hasn't been built.
    @Suite struct PowerPCApplication {
        /// A NumVersion result goes through r3 when it points into the
        /// caller's stack, and comes back in r3 either way.
        @Test func smallStructResultsBothWays() {
            bootMachine()
            var c = ppc_cpu()
            ppc_init(&c)
            func setGPR(_ n: Int, _ v: UInt32) {
                withUnsafeMutableBytes(of: &c.gpr) { $0.storeBytes(of: v, toByteOffset: n * 4, as: UInt32.self) }
            }
            func gpr(_ n: Int) -> UInt32 { withUnsafeBytes(of: c.gpr) { $0.load(fromByteOffset: n * 4, as: UInt32.self) } }
            setGPR(1, 0x6000_0100)
            wr32(0x6000_0140, 0)
            ppc_struct_result(&c, 0x6000_0140, 0x0321_8000, 4)
            #expect(rd32(0x6000_0140) == 0x0321_8000 && gpr(3) == 0x0321_8000)
            let low = rd32(0)
            ppc_struct_result(&c, 1, 0x0321_8000, 4) // not a pointer: r3 only
            #expect(rd32(0) == low && gpr(3) == 0x0321_8000)
        }

        /// A stack in a heap block: r3 pointing past the block's end (at the
        /// next block's data, ChunkJoiner's) is not written through.
        @Test func structResultsStayInTheStacksBlock() {
            launchTestApp()
            var c = ppc_cpu()
            ppc_init(&c)
            func setGPR(_ n: Int, _ v: UInt32) {
                withUnsafeMutableBytes(of: &c.gpr) { $0.storeBytes(of: v, toByteOffset: n * 4, as: UInt32.self) }
            }
            let stack = tb_NewPtr(0x400, false, true), next = tb_NewPtr(16, false, true)
            setGPR(1, stack + 0x300)
            wr32(next, 0x1234_5678)
            ppc_struct_result(&c, next, 0x0321_8000, 4)
            #expect(rd32(next) == 0x1234_5678)
            ppc_struct_result(&c, stack + 0x3F0, 0x0321_8000, 4)
            #expect(rd32(stack + 0x3F0) == 0x0321_8000)
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
        }

        @Test func ppcHelloRunsAndComputes() throws {
            let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
                .deletingLastPathComponent()
            let built = root.appendingPathComponent(".cache/ppc-probes/PPCHello")
            let data = built.appendingPathComponent("PPCHello.ad"), sidecar = built.appendingPathComponent("%PPCHello.ad")
            guard FileManager.default.fileExists(atPath: sidecar.path) else { return }
            // A copy of the AppleDouble pair in a folder of its own.
            let dir = tempDir()
            let app = dir.appendingPathComponent("PPCHello")
            try FileManager.default.copyItem(at: data, to: app)
            try FileManager.default.copyItem(at: sidecar, to: dir.appendingPathComponent("._PPCHello"))
            bootMachine()
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(app.path, &err, err.count), "\(String(cString: err))")
            _ = machine_run(5_000_000)
            #expect(String(cString: machine_halt_reason()).hasPrefix("ExitToShell"))
            let results = try String(contentsOf: dir.appendingPathComponent("PPC Results"), encoding: .macOSRoman)
            #expect(results == "int BBEA2171 82AFE3EB 1959EDC1\rfloat 411FBE77 8195B1A6 47284222 00000000\r")
        }
    }
}
