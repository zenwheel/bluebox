import CCore
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// AltiVec, the G4's vector unit (ppc_vec.c): every register instruction
    /// against a reference model (Tests/PPC/gen_altivec.py), and hand-checked
    /// cases for the loads and stores, the status register, saturation,
    /// NaNs and denormals, the G3/G4 choice, the disassembler and the JIT.
    @Suite struct AltiVec {
        static let data: UInt32 = 0x6000_0000
        static let codeAt: UInt32 = 0x5000_0000
        static let returnAt: UInt32 = 0x5000_F000

        // ---- Helpers

        static func bytes(_ hex: String) -> [UInt8] {
            var out = [UInt8]()
            var i = hex.startIndex
            while i < hex.endIndex {
                let j = hex.index(i, offsetBy: 2)
                out.append(UInt8(hex[i..<j], radix: 16)!)
                i = j
            }
            return out
        }

        /// A vector from its four words, element 0 first.
        static func words(_ w: [UInt32]) -> [UInt8] { w.flatMap { [UInt8($0 >> 24), UInt8($0 >> 16 & 0xFF), UInt8($0 >> 8 & 0xFF), UInt8($0 & 0xFF)] } }
        static func halves(_ h: [UInt16]) -> [UInt8] { h.flatMap { [UInt8($0 >> 8), UInt8($0 & 0xFF)] } }

        static func setV(_ c: inout ppc_cpu, _ n: Int, _ v: [UInt8]) {
            withUnsafeMutableBytes(of: &c.vr) { p in for (i, b) in v.enumerated() { p[n * 16 + i] = b } }
        }

        static func getV(_ c: ppc_cpu, _ n: Int) -> [UInt8] {
            withUnsafeBytes(of: c.vr) { Array($0[(n * 16)..<(n * 16 + 16)]) }
        }

        static func getW(_ c: ppc_cpu, _ n: Int) -> [UInt32] {
            let b = getV(c, n)
            return (0..<4).map { (i: Int) -> UInt32 in
                let hi = UInt32(b[4 * i]) << 24 | UInt32(b[4 * i + 1]) << 16
                return hi | UInt32(b[4 * i + 2]) << 8 | UInt32(b[4 * i + 3])
            }
        }

        static func setR(_ c: inout ppc_cpu, _ n: Int, _ v: UInt32) {
            withUnsafeMutableBytes(of: &c.gpr) { $0.storeBytes(of: v, toByteOffset: n * 4, as: UInt32.self) }
        }

        static func getR(_ c: ppc_cpu, _ n: Int) -> UInt32 {
            withUnsafeBytes(of: c.gpr) { $0.load(fromByteOffset: n * 4, as: UInt32.self) }
        }

        static func cpu() -> ppc_cpu {
            var c = ppc_cpu()
            ppc_init(&c)
            return c
        }

        // Encodings: VX, VA, VC (opcode 4) and X (opcode 31).
        static func vx(_ xo: UInt32, _ d: UInt32, _ a: UInt32, _ b: UInt32) -> UInt32 { 4 << 26 | d << 21 | a << 16 | b << 11 | xo }
        static func va(_ xo: UInt32, _ d: UInt32, _ a: UInt32, _ b: UInt32, _ c: UInt32) -> UInt32 {
            4 << 26 | d << 21 | a << 16 | b << 11 | c << 6 | xo
        }
        static func vc(_ xo: UInt32, _ d: UInt32, _ a: UInt32, _ b: UInt32, rc: Bool = false) -> UInt32 {
            4 << 26 | d << 21 | a << 16 | b << 11 | (rc ? 0x400 : 0) | xo
        }
        static func x31(_ xo: UInt32, _ d: UInt32, _ a: UInt32, _ b: UInt32) -> UInt32 { 31 << 26 | d << 21 | a << 16 | b << 11 | xo << 1 }

        static func run(_ c: inout ppc_cpu, _ op: UInt32) {
            ppc_execute(&c, op)
        }

        // ---- Every register instruction against the reference model

        @Test func everyInstructionMatchesTheReferenceModel() throws {
            ppc_altivec = true
            let url = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
                .appendingPathComponent("PPC/altivec_vectors.txt")
            let text = try String(contentsOf: url, encoding: .utf8)
            var cases = 0, bad: [String] = [], names = Set<String>()
            for line in text.split(separator: "\n") where !line.hasPrefix("#") {
                let f = line.split(separator: " ").map(String.init)
                // name op vA vB vC vscr -> vD vscr cr6
                guard f.count == 10 else { continue }
                var c = Self.cpu()
                c.cr = 0x1234_5678
                Self.setV(&c, 2, Self.bytes(f[2]))
                Self.setV(&c, 3, Self.bytes(f[3]))
                Self.setV(&c, 4, Self.bytes(f[4]))
                c.vscr = UInt32(f[5], radix: 16)!
                Self.run(&c, UInt32(f[1], radix: 16)!)
                cases += 1
                names.insert(f[0])
                let got = Self.getV(c, 1).map { String(format: "%02X", $0) }.joined()
                let cr6 = String(format: "%X", (c.cr >> 4) & 0xF)
                let crOK = f[9] == "-" ? c.cr == 0x1234_5678 : cr6 == f[9] && c.cr & ~0xF0 == 0x1234_5608
                if c.halted || got != f[7] || String(format: "%X", c.vscr) != f[8] || !crOK {
                    bad.append("\(f[0]) \(f[2]) \(f[3]) \(f[4]) vscr \(f[5]): got \(got) vscr \(String(format: "%X", c.vscr)) cr6 \(cr6), want \(f[7]) \(f[8]) \(f[9])")
                }
            }
            #expect(cases > 2000 && names.count == 156, "\(cases) cases of \(names.count) instructions")
            #expect(bad.isEmpty, "\(bad.count) of \(cases) differ:\n\(bad.prefix(25).joined(separator: "\n"))")
        }

        // ---- Loads and stores

        @Test func loadsAndStoresUseTheAlignedQuadword() {
            bootMachine()
            ppc_altivec = true
            for i in 0..<64 { wr8(Self.data + UInt32(i), UInt8(i)) }
            var c = Self.cpu()
            Self.setR(&c, 3, Self.data)
            Self.setR(&c, 4, 0x13) // unaligned: lvx takes the quadword at 0x10
            Self.run(&c, Self.x31(103, 1, 3, 4)) // lvx v1,r3,r4
            #expect(Self.getV(c, 1) == Array(16..<32).map(UInt8.init))
            Self.run(&c, Self.x31(359, 2, 3, 4)) // lvxl
            #expect(Self.getV(c, 2) == Self.getV(c, 1))
            // stvx to 0x2F stores at 0x20..0x2F.
            Self.setV(&c, 5, Array(repeating: 0xEE, count: 16))
            Self.setR(&c, 4, 0x2F)
            Self.run(&c, Self.x31(231, 5, 3, 4))
            let stored: [UInt8] = (0..<64).map { rd8(Self.data + UInt32($0)) }
            var expected: [UInt8] = (0..<32).map { UInt8($0) }
            expected += [UInt8](repeating: 0xEE, count: 16)
            expected += (48..<64).map { UInt8($0) }
            #expect(stored == expected)
            // rA = 0 means 0, not r0.
            Self.setR(&c, 0, 0xFFFF_0000)
            Self.setR(&c, 4, Self.data)
            Self.run(&c, Self.x31(103, 6, 0, 4))
            #expect(Self.getV(c, 6) == Array(0..<16).map(UInt8.init))
        }

        @Test func elementLoadsAndStores() {
            bootMachine()
            ppc_altivec = true
            for i in 0..<32 { wr8(Self.data + UInt32(i), UInt8(0xA0 + i)) }
            var c = Self.cpu()
            Self.setR(&c, 3, Self.data)
            Self.setR(&c, 4, 5)
            Self.run(&c, Self.x31(7, 1, 3, 4)) // lvebx: byte 5 is element 5
            #expect(Self.getV(c, 1)[5] == 0xA5)
            Self.setR(&c, 4, 7) // lvehx: the halfword at 6, element 3
            Self.run(&c, Self.x31(39, 2, 3, 4))
            #expect(Array(Self.getV(c, 2)[6..<8]) == [0xA6, 0xA7])
            Self.setR(&c, 4, 0x1B) // lvewx: the word at 0x18, element 2
            Self.run(&c, Self.x31(71, 3, 3, 4))
            #expect(Self.getW(c, 3)[2] == 0xB8B9_BABB)
            // Element stores write only the element.
            Self.setV(&c, 4, (0..<16).map { UInt8(0x10 + $0) })
            Self.setR(&c, 4, 3)
            Self.run(&c, Self.x31(135, 4, 3, 4)) // stvebx: element 3 to byte 3
            Self.setR(&c, 4, 9)
            Self.run(&c, Self.x31(167, 4, 3, 4)) // stvehx: element 4 (bytes 8, 9) to 8
            Self.setR(&c, 4, 0x1E)
            Self.run(&c, Self.x31(199, 4, 3, 4)) // stvewx: element 3 (bytes 12-15) to 0x1C
            let m = (0..<32).map { rd8(Self.data + UInt32($0)) }
            var want = (0..<32).map { UInt8(0xA0 + $0) }
            want[3] = 0x13
            want[8] = 0x18; want[9] = 0x19
            want[0x1C] = 0x1C; want[0x1D] = 0x1D; want[0x1E] = 0x1E; want[0x1F] = 0x1F
            #expect(m == want)
        }

        /// lvsl and lvsr for every alignment, and the unaligned load idiom
        /// (two lvx, lvsl, vperm) at each.
        @Test func lvslLvsrAndTheUnalignedLoad() {
            bootMachine()
            ppc_altivec = true
            for i in 0..<64 { wr8(Self.data + UInt32(i), UInt8(i * 3 & 0xFF)) }
            for sh in 0..<16 {
                var c = Self.cpu()
                Self.setR(&c, 3, Self.data + UInt32(sh))
                Self.setR(&c, 4, 0)
                Self.run(&c, Self.x31(6, 1, 0, 3)) // lvsl v1,0,r3
                Self.run(&c, Self.x31(38, 2, 0, 3)) // lvsr v2,0,r3
                #expect(Self.getV(c, 1) == (0..<16).map { UInt8(sh + $0) })
                #expect(Self.getV(c, 2) == (0..<16).map { UInt8(16 - sh + $0) })
                Self.setR(&c, 5, 15)
                Self.run(&c, Self.x31(103, 3, 0, 3)) // lvx v3,0,r3
                Self.run(&c, Self.x31(103, 4, 5, 3)) // lvx v4,r5,r3
                Self.run(&c, Self.va(43, 5, 3, 4, 1)) // vperm v5,v3,v4,v1
                #expect(Self.getV(c, 5) == (0..<16).map { UInt8((sh + $0) * 3 & 0xFF) }, "offset \(sh)")
            }
        }

        // ---- The status register, VRSAVE, the processor

        @Test func vscrSaturationIsStickyAndMovesThroughVectors() {
            ppc_altivec = true
            var c = Self.cpu()
            #expect(c.vscr == UInt32(PPC_VSCR_NJ))
            Self.setV(&c, 2, Array(repeating: 0xF0, count: 16))
            Self.setV(&c, 3, Array(repeating: 0x20, count: 16))
            Self.run(&c, Self.vx(512, 1, 2, 3)) // vaddubs: saturates
            #expect(Self.getV(c, 1) == Array(repeating: 0xFF, count: 16))
            #expect(c.vscr == 0x0001_0001)
            Self.setV(&c, 3, Array(repeating: 0x01, count: 16))
            Self.run(&c, Self.vx(512, 1, 3, 3)) // no saturation: SAT stays
            #expect(c.vscr & 1 == 1)
            Self.run(&c, Self.vx(1540, 7, 0, 0)) // mfvscr v7
            #expect(Self.getW(c, 7) == [0, 0, 0, 0x0001_0001])
            Self.setV(&c, 8, Self.words([0xFFFF_FFFF, 0xFFFF_FFFF, 0xFFFF_FFFF, 0x0000_0000]))
            Self.run(&c, Self.vx(1604, 0, 0, 8)) // mtvscr v8: only the last word counts
            #expect(c.vscr == 0)
            Self.setV(&c, 8, Self.words([0, 0, 0, 0xFFFF_FFFF]))
            Self.run(&c, Self.vx(1604, 0, 0, 8))
            #expect(c.vscr == 0x0001_0001)
        }

        @Test func vrsavePvrAndMsr() {
            var c = Self.cpu()
            ppc_altivec = true
            Self.setR(&c, 3, 0xFFFF_0000)
            Self.run(&c, 0x7C60_43A6) // mtspr 256,r3 (mtvrsave)
            Self.run(&c, 0x7C80_42A6) // mfspr r4,256
            #expect(c.vrsave == 0xFFFF_0000 && Self.getR(c, 4) == 0xFFFF_0000)
            Self.run(&c, 0x7CBF_42A6) // mfpvr r5
            #expect(Self.getR(c, 5) == 0x000C_0209)
            Self.run(&c, 0x7CC0_00A6) // mfmsr r6
            #expect(Self.getR(c, 6) & 0x0200_0000 != 0)
            ppc_altivec = false
            defer { ppc_altivec = true }
            Self.run(&c, 0x7CBF_42A6)
            Self.run(&c, 0x7CC0_00A6)
            #expect(Self.getR(c, 5) == 0x0008_0200 && Self.getR(c, 6) & 0x0200_0000 == 0)
        }

        /// The NanoKernel's back door into supervisor mode (SpeedMeter, G3
        /// Cache Profiler): r3 the MSR; any other sc stops the program.
        @Test func scBackDoor() {
            var c = Self.cpu()
            Self.setR(&c, 0, 0x5465_7279) // 'Tery'
            Self.setR(&c, 3, 0x0502_1977)
            Self.run(&c, 0x4400_0002) // sc
            #expect(!c.halted && Self.getR(c, 3) == ppc_msr())
            var d = Self.cpu()
            Self.setR(&d, 0, 1)
            Self.run(&d, 0x4400_0002)
            #expect(d.halted)
        }

        /// On a G3 the vector instructions are illegal, as there.
        @Test func aG3HasNoVectorUnit() {
            ppc_altivec = false
            defer { ppc_altivec = true }
            for op in [Self.vx(0, 1, 2, 3), Self.x31(103, 1, 0, 3), Self.x31(342, 0, 3, 4)] {
                var c = Self.cpu()
                Self.run(&c, op)
                #expect(c.halted, "\(String(op, radix: 16))")
            }
        }

        @Test func gestaltSaysWhichProcessor() {
            bootMachine()
            var r: UInt32 = 0
            for g4 in [true, false] {
                ppc_altivec = g4
                gestalt_powerpc()
                #expect(tb_Gestalt(Int32(bitPattern: fourCC("cput")), &r) == 0 && r == (g4 ? 0x010C : 0x0108))
                #expect(tb_Gestalt(Int32(bitPattern: fourCC("cpuf")), &r) == 0 && r == (g4 ? 0x010C : 0x0108))
                #expect(tb_Gestalt(Int32(bitPattern: fourCC("ppcf")), &r) == 0 && (r >> 4 & 1 == 1) == g4 && r & 3 == 3)
            }
            ppc_altivec = true
            gestalt_powerpc()
        }

        // ---- Compares and CR6

        @Test func comparesSetCR6() {
            ppc_altivec = true
            var c = Self.cpu()
            Self.setV(&c, 2, Array(0..<16).map(UInt8.init))
            Self.setV(&c, 3, Array(0..<16).map(UInt8.init))
            Self.run(&c, Self.vc(6, 1, 2, 3, rc: true)) // vcmpequb.: all equal
            #expect(c.cr >> 4 & 0xF == 0x8 && Self.getV(c, 1) == Array(repeating: 0xFF, count: 16))
            Self.run(&c, Self.vc(518, 1, 2, 3, rc: true)) // vcmpgtub.: none greater
            #expect(c.cr >> 4 & 0xF == 0x2)
            Self.setV(&c, 3, Array(repeating: 7, count: 16))
            Self.run(&c, Self.vc(518, 1, 2, 3, rc: true)) // some
            #expect(c.cr >> 4 & 0xF == 0x0)
            // Without Rc the CR stays as it was.
            c.cr = 0xFFFF_FFFF
            Self.run(&c, Self.vc(518, 1, 2, 3))
            #expect(c.cr == 0xFFFF_FFFF)
            // vcmpbfp.: in bounds, out, and a NaN (both bits).
            Self.setV(&c, 2, Self.words([0x3F00_0000, 0xBF00_0000, 0x4000_0000, 0x7FC0_0000]))
            Self.setV(&c, 3, Self.words([0x3F80_0000, 0x3F80_0000, 0x3F80_0000, 0x3F80_0000]))
            Self.run(&c, Self.vc(966, 1, 2, 3, rc: true))
            #expect(Self.getW(c, 1) == [0, 0, 0x8000_0000, 0xC000_0000] && c.cr >> 4 & 0xF == 0)
            Self.setV(&c, 2, Self.words([0x3F00_0000, 0xBF00_0000, 0x3F80_0000, 0xBF80_0000]))
            Self.run(&c, Self.vc(966, 1, 2, 3, rc: true))
            #expect(Self.getW(c, 1) == [0, 0, 0, 0] && c.cr >> 4 & 0xF == 0x2)
        }

        // ---- Floating point: NaNs, denormals, fused multiply-add, estimates, conversions

        @Test func nansAndDenormals() {
            ppc_altivec = true
            var c = Self.cpu()
            // vaddfp: an operand NaN comes back quieted (vA's first); inf - inf is the default NaN.
            Self.setV(&c, 2, Self.words([0x7F80_0001, 0x3F80_0000, 0x7F80_0000, 0xFFC0_1234]))
            Self.setV(&c, 3, Self.words([0x7FC0_0005, 0xFF80_0002, 0xFF80_0000, 0x7F80_0009]))
            Self.run(&c, Self.vx(10, 1, 2, 3))
            #expect(Self.getW(c, 1) == [0x7FC0_0001, 0xFFC0_0002, 0x7FC0_0000, 0xFFC0_1234])
            // A denormal operand and result: kept in Java mode, zero (of its sign) in non-Java mode.
            Self.setV(&c, 2, Self.words([0x0000_0001, 0x8000_0003, 0x0080_0000, 0x0000_0000]))
            Self.setV(&c, 3, Self.words([0x0000_0000, 0x0000_0000, 0x8000_0001, 0x807F_FFFF]))
            c.vscr = 0
            Self.run(&c, Self.vx(10, 1, 2, 3))
            #expect(Self.getW(c, 1) == [0x0000_0001, 0x8000_0003, 0x007F_FFFF, 0x807F_FFFF])
            c.vscr = UInt32(PPC_VSCR_NJ)
            Self.run(&c, Self.vx(10, 1, 2, 3))
            #expect(Self.getW(c, 1) == [0, 0, 0x0080_0000, 0]) // +0 + -0 is +0
            // A normal result below the normal range is flushed too: 2^-126 * 0.5 by vmaddfp.
            Self.setV(&c, 2, Self.words([0x0080_0000, 0, 0, 0]))
            Self.setV(&c, 4, Self.words([0x3F00_0000, 0, 0, 0]))
            Self.setV(&c, 3, Self.words([0x8000_0000, 0, 0, 0]))
            Self.run(&c, Self.va(46, 1, 2, 3, 4))
            #expect(Self.getW(c, 1)[0] == 0)
            c.vscr = 0
            Self.run(&c, Self.va(46, 1, 2, 3, 4))
            #expect(Self.getW(c, 1)[0] == 0x0040_0000)
        }

        @Test func multiplyAddIsFused() {
            ppc_altivec = true
            var c = Self.cpu()
            // (1 + 2^-12)^2 - (1 + 2^-11) = 2^-24 rounded once; separately it would be 0.
            Self.setV(&c, 2, Self.words(Array(repeating: 0x3F80_0800, count: 4)))
            Self.setV(&c, 4, Self.words(Array(repeating: 0x3F80_0800, count: 4)))
            Self.setV(&c, 3, Self.words(Array(repeating: 0xBF80_1000, count: 4)))
            Self.run(&c, Self.va(46, 1, 2, 3, 4)) // vmaddfp v1,v2,v4,v3
            #expect(Self.getW(c, 1) == Array(repeating: 0x3380_0000, count: 4))
            // vnmsubfp: -(a*c - b); an exact zero comes out -0.
            Self.setV(&c, 3, Self.words(Array(repeating: 0x3F80_0800, count: 4)))
            Self.setV(&c, 4, Self.words(Array(repeating: 0x3F80_0000, count: 4)))
            Self.run(&c, Self.va(47, 1, 2, 3, 4))
            #expect(Self.getW(c, 1) == Array(repeating: 0x8000_0000, count: 4))
        }

        /// The estimates are within the manual's bounds (they are exact here,
        /// rounded to single), with its special cases.
        @Test func estimates() {
            ppc_altivec = true
            var c = Self.cpu()
            var seed: UInt32 = 0x1357_9BDF
            for _ in 0..<500 {
                var w = [UInt32]()
                for _ in 0..<4 {
                    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5
                    w.append(0x3000_0000 &+ (seed % 0x1E00_0000)) // positive normals, about 2^-31 to 2^29
                }
                Self.setV(&c, 3, Self.words(w))
                Self.run(&c, Self.vx(266, 1, 0, 3)) // vrefp
                Self.run(&c, Self.vx(330, 2, 0, 3)) // vrsqrtefp
                Self.run(&c, Self.vx(458, 4, 0, 3)) // vlogefp
                let r = Self.getW(c, 1), q = Self.getW(c, 2), l = Self.getW(c, 4)
                for i in 0..<4 {
                    let x = Double(Float(bitPattern: w[i]))
                    #expect(abs(Double(Float(bitPattern: r[i])) * x - 1) <= 1.0 / 4096)
                    #expect(abs(Double(Float(bitPattern: q[i])) * x.squareRoot() - 1) <= 1.0 / 4096)
                    #expect(abs(Double(Float(bitPattern: l[i])) - log2(x)) <= 1.0 / 32)
                }
                var e = [UInt32]()
                for i in 0..<4 { e.append((Float(Int32(bitPattern: w[i]) % 200 - 100) / 3).bitPattern) }
                Self.setV(&c, 3, Self.words(e))
                Self.run(&c, Self.vx(394, 5, 0, 3)) // vexptefp
                for (i, v) in Self.getW(c, 5).enumerated() {
                    let x = Double(Float(bitPattern: e[i]))
                    #expect(abs(Double(Float(bitPattern: v)) / exp2(x) - 1) <= 1.0 / 16)
                }
            }
            // Specials: 1/±0 = ±inf, 1/±inf = ±0; 1/sqrt(-0) = -inf, of a negative a NaN;
            // log2(0) = -inf, of a negative a NaN; 2^-inf = 0.
            Self.setV(&c, 3, Self.words([0x0000_0000, 0x8000_0000, 0x7F80_0000, 0xFF80_0000]))
            Self.run(&c, Self.vx(266, 1, 0, 3))
            #expect(Self.getW(c, 1) == [0x7F80_0000, 0xFF80_0000, 0, 0x8000_0000])
            Self.setV(&c, 3, Self.words([0x0000_0000, 0x8000_0000, 0x7F80_0000, 0xBF80_0000]))
            Self.run(&c, Self.vx(330, 1, 0, 3))
            #expect(Self.getW(c, 1) == [0x7F80_0000, 0xFF80_0000, 0, 0x7FC0_0000])
            Self.run(&c, Self.vx(458, 1, 0, 3))
            #expect(Self.getW(c, 1) == [0xFF80_0000, 0xFF80_0000, 0x7F80_0000, 0x7FC0_0000])
            Self.setV(&c, 3, Self.words([0xFF80_0000, 0x7F80_0000, 0, 0x3F80_0000]))
            Self.run(&c, Self.vx(394, 1, 0, 3))
            #expect(Self.getW(c, 1) == [0, 0x7F80_0000, 0x3F80_0000, 0x4000_0000])
        }

        @Test func conversionsSaturate() {
            ppc_altivec = true
            var c = Self.cpu()
            c.vscr = 0
            // vctsxs with a scale of 2^1: 1.75 -> 3, -3e9 -> min, NaN -> 0, 2^31 -> max.
            Self.setV(&c, 3, Self.words([0x3FE0_0000, 0xCF32_D05E, 0x7FC0_0000, 0x4F00_0000]))
            Self.run(&c, Self.vx(970, 1, 1, 3))
            #expect(Self.getW(c, 1) == [3, 0x8000_0000, 0, 0x7FFF_FFFF] && c.vscr == 1)
            c.vscr = 0
            // vctuxs: negative -> 0 (saturating), -0.5 -> 0 (not), large -> max.
            Self.setV(&c, 3, Self.words([0xBF80_0000, 0xBF00_0000, 0x4F80_0000, 0x4040_0000]))
            Self.run(&c, Self.vx(906, 1, 0, 3))
            #expect(Self.getW(c, 1) == [0, 0, 0xFFFF_FFFF, 3] && c.vscr == 1)
            c.vscr = 0
            Self.setV(&c, 3, Self.words([0, 0xBF00_0000, 0x4040_0000, 0x7F80_0001]))
            Self.run(&c, Self.vx(906, 1, 0, 3))
            #expect(c.vscr == 0)
            // vcfsx and vcfux with a scale: -6 / 4 = -1.5; 0xFFFFFFFF / 2^31 rounds to 2.0.
            Self.setV(&c, 3, Self.words([0xFFFF_FFFA, 0xFFFF_FFFF, 1, 0x7FFF_FFFF]))
            Self.run(&c, Self.vx(842, 1, 2, 3))
            #expect(Self.getW(c, 1)[0] == Float(-1.5).bitPattern)
            Self.run(&c, Self.vx(778, 1, 31, 3))
            #expect(Self.getW(c, 1)[1] == Float(2).bitPattern)
            // vrfin rounds ties to even, keeping the sign of a zero.
            Self.setV(&c, 3, Self.words([Float(2.5).bitPattern, Float(-0.5).bitPattern, Float(3.5).bitPattern, Float(-1.5).bitPattern]))
            Self.run(&c, Self.vx(522, 1, 0, 3))
            #expect(Self.getW(c, 1) == [Float(2).bitPattern, 0x8000_0000, Float(4).bitPattern, Float(-2).bitPattern])
        }

        // ---- Integer odds and ends the random cases cover less

        @Test func packsMergesAndSums() {
            ppc_altivec = true
            var c = Self.cpu()
            c.vscr = 0
            Self.setV(&c, 2, Self.halves([0x0001, 0x00FF, 0x0100, 0x7FFF, 0x8000, 0xFFFF, 0xFF80, 0x007F]))
            Self.setV(&c, 3, Self.halves([0x0000, 0x0080, 0xFF7F, 0x0002, 0x1234, 0xABCD, 0x0003, 0x0004]))
            Self.run(&c, Self.vx(398, 1, 2, 3)) // vpkshss
            #expect(Self.getV(c, 1) == [0x01, 0x7F, 0x7F, 0x7F, 0x80, 0xFF, 0x80, 0x7F, 0x00, 0x7F, 0x80, 0x02, 0x7F, 0x80, 0x03, 0x04])
            #expect(c.vscr == 1)
            Self.run(&c, Self.vx(14, 1, 2, 3)) // vpkuhum
            #expect(Self.getV(c, 1) == [0x01, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x80, 0x7F, 0x00, 0x80, 0x7F, 0x02, 0x34, 0xCD, 0x03, 0x04])
            Self.run(&c, Self.vx(12, 1, 2, 3)) // vmrghb
            #expect(Self.getV(c, 1) == [0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xFF, 0x80, 0x01, 0xFF, 0x00, 0x7F, 0x7F, 0x00, 0xFF, 0x02])
            // vsumsws: the sum of vA's words and vB's last into the last, saturating.
            c.vscr = 0
            Self.setV(&c, 2, Self.words([0x7FFF_FFFF, 1, 0, 0]))
            Self.setV(&c, 3, Self.words([9, 9, 9, 0]))
            Self.run(&c, Self.vx(1928, 1, 2, 3))
            #expect(Self.getW(c, 1) == [0, 0, 0, 0x7FFF_FFFF] && c.vscr == 1)
            // vpkpx and vupkhpx: 8:8:8:8 to 1:5:5:5 and back.
            Self.setV(&c, 2, Self.words([0x01FF_8040, 0x00F8_0808, 0xFF07_0707, 0x0000_00FF]))
            Self.run(&c, Self.vx(782, 1, 2, 2))
            #expect(Array(Self.getV(c, 1)[0..<8]) == Self.halves([0xFE08, 0x7C21, 0x8000, 0x001F]))
            Self.run(&c, Self.vx(846, 4, 0, 1))
            #expect(Self.getW(c, 4) == [0xFF1F_1008, 0x001F_0101, 0xFF00_0000, 0x0000_001F])
        }

        /// The destination may be any source.
        @Test func destinationMayBeASource() {
            ppc_altivec = true
            var c = Self.cpu()
            Self.setV(&c, 2, Array(0..<16).map(UInt8.init))
            Self.setV(&c, 3, Array(16..<32).map(UInt8.init))
            Self.setV(&c, 4, Array((0..<16).reversed()).map { UInt8($0 * 2) })
            Self.run(&c, Self.va(43, 4, 2, 3, 4)) // vperm v4,v2,v3,v4
            #expect(Self.getV(c, 4) == Array((0..<16).reversed()).map { UInt8($0 * 2) })
            Self.run(&c, Self.va(44, 2, 2, 3, 3)) // vsldoi v2,v2,v3,3
            #expect(Self.getV(c, 2) == Array(3..<19).map(UInt8.init))
        }

        // ---- The disassembler

        @Test func disassembly() {
            let cases: [(UInt32, String)] = [
                (Self.va(43, 5, 3, 4, 1), "vperm     v5,v3,v4,v1"),
                (Self.va(46, 1, 2, 3, 4), "vmaddfp   v1,v2,v4,v3"),
                (Self.va(44, 2, 2, 3, 3), "vsldoi    v2,v2,v3,3"),
                (Self.vc(6, 1, 2, 3, rc: true), "vcmpequb. v1,v2,v3"),
                (Self.vc(966, 1, 2, 3), "vcmpbfp   v1,v2,v3"),
                (Self.vx(1156, 1, 2, 2), "vmr       v1,v2"),
                (Self.vx(1156, 1, 2, 3), "vor       v1,v2,v3"),
                (Self.vx(908, 3, 31, 0), "vspltisw  v3,-1"),
                (Self.vx(652, 3, 2, 4), "vspltw    v3,v4,2"),
                (Self.vx(970, 1, 1, 3), "vctsxs    v1,v3,1"),
                (Self.vx(266, 1, 0, 3), "vrefp     v1,v3"),
                (Self.vx(1540, 7, 0, 0), "mfvscr    v7"),
                (Self.vx(1604, 0, 0, 8), "mtvscr    v8"),
                (Self.x31(103, 1, 3, 4), "lvx       v1,r3,r4"),
                (Self.x31(231, 5, 0, 4), "stvx      v5,0,r4"),
                (0x7C60_43A6, "mtvrsave  r3"),
                (0x7C80_42A6, "mfvrsave  r4"),
                (Self.x31(342, 1, 3, 4) | 0x0200_0000, "dstt      r3,r4,1"),
                (Self.x31(374, 2, 3, 4), "dstst     r3,r4,2"),
                (Self.x31(822, 0, 0, 0) | 0x0200_0000, "dssall"),
            ]
            for (op, want) in cases {
                var buf = [CChar](repeating: 0, count: 128)
                ppc_disasm(0, op, &buf, Int32(buf.count))
                #expect(String(cString: buf) == want, "\(String(op, radix: 16))")
            }
            // Every instruction the interpreter knows has a name.
            let url = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
                .appendingPathComponent("PPC/altivec_vectors.txt")
            if let text = try? String(contentsOf: url, encoding: .utf8) {
                for line in text.split(separator: "\n") where !line.hasPrefix("#") {
                    let f = line.split(separator: " ")
                    let op = UInt32(f[1], radix: 16)!
                    var buf = [CChar](repeating: 0, count: 128)
                    ppc_disasm(0, op, &buf, Int32(buf.count))
                    let s = String(cString: buf)
                    let name = s.split(separator: " ").first.map(String.init) ?? ""
                    #expect(name == f[0] || (f[0] == "vor" && name == "vmr") || (f[0] == "vnor" && name == "vnot"),
                            "\(f[0]): \(s)")
                    #expect(ppc_vec_insn(op))
                }
            }
        }

        // ---- The JIT translates vector code (ppc_jit_vec.h)

        /// Every case of the reference model run as a translated block each
        /// (the instruction, then a NATIVE opcode that stops the run), the
        /// JIT on: how many, and those whose vD, VSCR or CR6 differ.
        static func referenceCasesUnderTheJIT() throws -> (cases: Int, bad: [String]) {
            let url = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
                .appendingPathComponent("PPC/altivec_vectors.txt")
            let text = try String(contentsOf: url, encoding: .utf8)
            var cases = 0, bad: [String] = []
            for line in text.split(separator: "\n") where !line.hasPrefix("#") {
                let f = line.split(separator: " ").map(String.init)
                guard f.count == 10 else { continue }
                // A fresh place for each block (no translation of an earlier one).
                let at = Self.codeAt + UInt32(cases % 4096) * 16
                wr32(at, UInt32(f[1], radix: 16)!)
                wr32(at + 4, PPC_NATIVE_OP)
                if cases % 4096 == 4095 { ppc_jit_flush() }
                var c = Self.cpu()
                c.native = { c, _ in c?.pointee.halted = true }
                c.pc = at
                c.cr = 0x1234_5678
                Self.setV(&c, 2, Self.bytes(f[2]))
                Self.setV(&c, 3, Self.bytes(f[3]))
                Self.setV(&c, 4, Self.bytes(f[4]))
                c.vscr = UInt32(f[5], radix: 16)!
                _ = ppc_run(&c, 2)
                cases += 1
                let got = Self.getV(c, 1).map { String(format: "%02X", $0) }.joined()
                let cr6 = String(format: "%X", (c.cr >> 4) & 0xF)
                let crOK = f[9] == "-" ? c.cr == 0x1234_5678 : cr6 == f[9] && c.cr & ~0xF0 == 0x1234_5608
                if c.icount != 2 || got != f[7] || String(format: "%X", c.vscr) != f[8] || !crOK {
                    bad.append("\(f[0]) \(f[2]) \(f[3]) \(f[4]) vscr \(f[5]): got \(got) vscr \(String(format: "%X", c.vscr)) cr6 \(cr6), want \(f[7]) \(f[8]) \(f[9])")
                }
            }
            return (cases, bad)
        }

        /// Every case of the reference model again under the JIT: the same
        /// vD, VSCR and CR6 as the interpreter's.
        @Test func everyInstructionMatchesTheReferenceModelUnderTheJIT() throws {
            guard ppc_jit_available() else { return }
            bootMachine()
            ppc_altivec = true
            ppc_jit_enable(true, nil, nil)
            defer { ppc_jit_enable(false, nil, nil) }
            var before = ppc_jit_stats()
            ppc_jit_get_stats(&before)
            let (cases, bad) = try Self.referenceCasesUnderTheJIT()
            var after = ppc_jit_stats()
            ppc_jit_get_stats(&after)
            #expect(cases > 2000)
            #expect(after.jitted - before.jitted >= UInt64(cases), "the blocks ran translated")
            #expect(bad.isEmpty, "\(bad.count) of \(cases) differ:\n\(bad.prefix(25).joined(separator: "\n"))")
        }

        /// Random blocks mostly of vector instructions (and the integer, load
        /// and branch ones around them), with registers often at the edges:
        /// the JIT and the interpreter end with the same registers, VSCR,
        /// CR and memory.
        @Test func jitMatchesInterpreterOnRandomVectorBlocks() {
            guard ppc_jit_available() else { return }
            bootMachine()
            var why = [CChar](repeating: 0, count: 2048)
            let bad = ppc_jit_selftest_vec(0x5EED_0A17, 20000, Self.codeAt, 0x6000_0000, &why, Int32(why.count))
            #expect(bad == 0, "\(bad) mismatches; first: \(String(cString: why))")
        }

        /// On x86-64 the translator's NEON is lowered to SSE (jit_x64_vec.h)
        /// in the forms the processor has; each level in turn (SSE4.1, SSSE3
        /// and SSE2, with FMA3 and without): the reference model's cases and
        /// random blocks as the interpreter has them, every vector
        /// instruction lowered (none left to the interpreter).
        @Test(arguments: ["", "avx2", "avx2,fma", "sse4", "sse4,fma", "ssse3", "ssse3,fma"])
        func jitOnX86_64AtEachSSELevel(_ off: String) throws {
            guard ppc_jit_available(), ppc_jit_x64_features(off) >= 0 else { return }
            defer { _ = ppc_jit_x64_features(nil) }
            bootMachine()
            ppc_altivec = true
            ppc_jit_enable(true, nil, nil)
            var before = ppc_jit_stats()
            ppc_jit_get_stats(&before)
            let (cases, bad) = try Self.referenceCasesUnderTheJIT()
            ppc_jit_enable(false, nil, nil)
            var why = [CChar](repeating: 0, count: 2048)
            let badBlocks = ppc_jit_selftest_vec(0x5EED_0A17 &+ UInt32(off.count), 5000, Self.codeAt, 0x6000_0000, &why,
                                                 Int32(why.count))
            var after = ppc_jit_stats()
            ppc_jit_get_stats(&after)
            #expect(cases > 2000)
            #expect(bad.isEmpty, "\(off): \(bad.count) of \(cases) differ:\n\(bad.prefix(25).joined(separator: "\n"))")
            #expect(badBlocks == 0, "\(off): \(badBlocks) mismatches; first: \(String(cString: why))")
            #expect(after.vec_interpreted == before.vec_interpreted, "\(off): every vector instruction lowered")
        }

        /// vmaddfp and vnmsubfp where the product is a single's halfway case
        /// and the addend far below it (where a sum rounded to double first
        /// and then to single goes wrong): the fused result, with FMA3 and,
        /// on x86-64, without it.
        @Test(arguments: ["", "fma"])
        func multiplyAddRoundsOnceUnderTheJIT(_ off: String) {
            guard ppc_jit_available() else { return }
            if !off.isEmpty && ppc_jit_x64_features(off) < 0 { return }
            defer { _ = ppc_jit_x64_features(nil) }
            bootMachine()
            ppc_altivec = true
            ppc_jit_enable(true, nil, nil)
            defer { ppc_jit_enable(false, nil, nil) }
            var s: UInt32 = 12345
            func rnd() -> UInt32 {
                s ^= s << 13
                s ^= s >> 17
                s ^= s << 5
                return s
            }
            var bad = 0
            for k in 0..<8000 {
                var c = Self.cpu()
                c.native = { c, _ in c?.pointee.halted = true }
                for v in 2...4 {
                    Self.setV(&c, v, Self.words((0..<4).map { _ in
                        if v == 3 { // the addend: tiny, of either sign
                            return rnd() & 0x8000_0000 | UInt32(60 + rnd() % 40) << 23 | rnd() & 0x7F_FFFF
                        }
                        // 13 significant bits: products often halfway between singles
                        return rnd() & 0x8000_0000 | UInt32(100 + rnd() % 50) << 23 | rnd() & 0x7F_F800
                    }))
                }
                let op = Self.va(k & 1 == 0 ? 46 : 47, 1, 2, 3, 4)
                var ci = c
                ppc_execute(&ci, op)
                let at = Self.codeAt + UInt32(k % 4096) * 16
                wr32(at, op)
                wr32(at + 4, PPC_NATIVE_OP)
                if k % 4096 == 4095 { ppc_jit_flush() }
                c.pc = at
                _ = ppc_run(&c, 2)
                if Self.getV(c, 1) != Self.getV(ci, 1) { bad += 1 }
            }
            #expect(bad == 0, "\(off): \(bad) of 8000 differ")
        }

        /// A block keeps the vector registers it uses in host registers (the
        /// q registers of pinned doubles it doesn't use): random vector
        /// blocks match the interpreter with as many as it can have, and
        /// with only one, two or three (registers given back and taken
        /// again within a block), and with none.
        @Test(arguments: [-1, 0, 1, 2, 3])
        func jitWithEachNumberOfVectorRegisters(_ n: Int32) {
            guard ppc_jit_available() else { return }
            bootMachine()
            let was = ppc_jit_vector_registers(n)
            defer { _ = ppc_jit_vector_registers(was) }
            var why = [CChar](repeating: 0, count: 2048)
            let bad = ppc_jit_selftest_vec(0x5EED_0B17 &+ UInt32(bitPattern: n), 5000, Self.codeAt, 0x6000_0000, &why,
                                           Int32(why.count))
            #expect(bad == 0, "\(n) registers: \(bad) mismatches; first: \(String(cString: why))")
        }

        /// The vector registers a block holds go back to the ppc_cpu, and the
        /// pinned doubles whose host registers held them come back, wherever
        /// anything else looks: at a chained exit to a block using those
        /// doubles, around a store's helper (the store watch) and stvx's,
        /// before an instruction the interpreter runs (mfspr VRSAVE,
        /// vexptefp), and on leaving early after a store over code ahead.
        /// A block looping to itself keeps them from round to round: the same
        /// around helpers and interpreted instructions inside the loop, when
        /// a round writes over the loop's own code or icbi drops it, when the
        /// loop uses more registers than there are host registers, and when
        /// the instruction count runs out partway.  Each program from the
        /// same state under the interpreter and the JIT, with as many vector
        /// registers as it can hold, eight, one and none.
        @Test func vectorRegistersHandedBackAtBlockEdgesAndHelperCalls() {
            guard ppc_jit_available() else { return }
            bootMachine()
            ppc_altivec = true
            let base = Self.codeAt + 0x8000, area = Self.data
            let wasLo = g_watch_lo, wasLen = g_watch_len, wasFn = g_watch_fn
            g_watch_fn = { _, _ in }
            defer {
                g_watch_lo = wasLo
                g_watch_len = wasLen
                g_watch_fn = wasFn
            }
            func fp(_ xo: UInt32, _ d: UInt32, _ a: UInt32, _ b: UInt32, _ c: UInt32 = 0) -> UInt32 {
                63 << 26 | d << 21 | a << 16 | b << 11 | c << 6 | xo << 1
            }
            let vadduwm = { (d: UInt32, a: UInt32, b: UInt32) in Self.vx(128, d, a, b) }
            let bdnz = { (back: Int32) in 0x4200_0000 | UInt32(bitPattern: -4 * back) & 0xFFFC }
            let programs: [(String, [UInt32])] = [
                ("a loop chained to itself, then a block with the doubles", [
                    0x38C0_0004, 0x7CC9_03A6,                 // li r6,4; mtctr r6
                    fp(21, 0, 0, 1),                          // fadd f0,f0,f1
                    vadduwm(1, 1, 2),
                    Self.vx(1220, 3, 3, 1),                   // vxor v3,v3,v1
                    Self.va(46, 4, 4, 6, 5),                  // vmaddfp v4,v4,v5,v6
                    fp(25, 24, 24, 0, 2),                     // fmul f24,f24,f2
                    Self.vx(588, 7, 3, 1),                    // vsplth v7,v1,3
                    Self.vx(64, 9, 7, 3),                     // vadduhm v9,v7,v3
                    0x4200_FFE4,                              // bdnz the fadd
                    vadduwm(8, 4, 7), fp(21, 3, 0, 24), fp(21, 5, 5, 3),
                    Self.vx(1028, 10, 9, 8),                  // vand v10,v9,v8
                    PPC_NATIVE_OP,
                ]),
                ("helper calls inside a block", [
                    vadduwm(1, 1, 2),
                    0x90E4_0000,                              // stw r7,0(r4): watched
                    Self.vx(1220, 3, 1, 2),
                    0x7D00_42A6,                              // mfspr r8,VRSAVE
                    Self.vx(1152, 4, 3, 1),                   // vsubuwm v4,v3,v1
                    Self.vx(394, 5, 0, 4),                    // vexptefp v5,v4
                    Self.vx(1156, 6, 5, 1),                   // vor v6,v5,v1
                    Self.x31(231, 6, 4, 9),                   // stvx v6,r4,r9: watched
                    Self.vx(1028, 11, 6, 3),
                    Self.vx(64, 12, 11, 6),
                    PPC_NATIVE_OP,
                ]),
                ("a store over the code ahead", [
                    vadduwm(1, 1, 2),
                    Self.vx(64, 13, 1, 2),
                    0x90EA_0010,                              // stw r7,16(r10): the vor below
                    Self.vx(1220, 3, 1, 13),
                    Self.vx(1156, 9, 1, 1),                   // vor v9,v1,v1 (written over)
                    vadduwm(14, 9, 3),
                    PPC_NATIVE_OP,
                ]),
                ("helper calls inside a loop of one block", [
                    0x38C0_0005, 0x7CC9_03A6,                 // li r6,5; mtctr r6
                    vadduwm(1, 1, 2),
                    0x90E4_0000,                              // stw r7,0(r4): watched
                    Self.vx(394, 5, 0, 1),                    // vexptefp v5,v1
                    0x7D00_42A6,                              // mfspr r8,VRSAVE
                    Self.vx(1156, 6, 5, 1),                   // vor v6,v5,v1
                    Self.x31(231, 6, 4, 9),                   // stvx v6,r4,r9: watched
                    Self.vx(588, 7, 3, 1),                    // vsplth v7,v1,3
                    Self.vx(1220, 3, 3, 6),                   // vxor v3,v3,v6
                    Self.vx(64, 9, 7, 3),                     // vadduhm v9,v7,v3
                    bdnz(9),
                    fp(21, 5, 0, 24), fp(21, 7, 7, 25),       // the doubles the loop's registers were in
                    Self.vx(1028, 10, 9, 8),
                    PPC_NATIVE_OP,
                ]),
                ("a loop writing over its own code", [
                    0x38C0_0004, 0x7CC9_03A6,                 // li r6,4; mtctr r6
                    vadduwm(1, 1, 2),                         // (becomes vsubuwm v9,v1,v2)
                    Self.vx(64, 13, 1, 2),
                    0x90EA_0008,                              // stw r7,8(r10): the vadduwm above
                    Self.vx(1220, 3, 1, 13),
                    bdnz(4),
                    PPC_NATIVE_OP,
                ]),
                ("a loop dropping itself with icbi", [
                    0x38C0_0003, 0x7CC9_03A6,                 // li r6,3; mtctr r6
                    vadduwm(1, 1, 2),
                    Self.x31(982, 0, 0, 10),                  // icbi r0,r10
                    Self.vx(1220, 3, 3, 1),
                    bdnz(3),
                    PPC_NATIVE_OP,
                ]),
                ("a loop of more registers than host registers, the count running out", [
                    0x38C0_00C8, 0x7CC9_03A6,                 // li r6,200; mtctr r6
                    vadduwm(1, 1, 2), vadduwm(3, 3, 4), vadduwm(5, 5, 6), vadduwm(7, 7, 8),
                    vadduwm(9, 9, 10), vadduwm(11, 11, 12),
                    Self.vx(1220, 13, 1, 3),                  // vxor v13,v1,v3
                    Self.vx(64, 14, 5, 7),                    // vadduhm v14,v5,v7
                    Self.vx(1220, 15, 9, 11),
                    Self.vx(2, 16, 13, 15),                   // vmaxub v16,v13,v15
                    Self.vx(1156, 2, 16, 14),                 // vor v2,v16,v14
                    bdnz(11),
                    PPC_NATIVE_OP,
                ]),
            ]
            var start = Self.cpu()
            start.native = { c, _ in c?.pointee.halted = true }
            var s: UInt32 = 0xC0FF_EE11
            func rnd() -> UInt32 {
                s ^= s << 13
                s ^= s >> 17
                s ^= s << 5
                return s
            }
            for v in 0..<32 { Self.setV(&start, v, Self.words((0..<4).map { _ in 0x3F80_0000 &+ (rnd() & 0x00FF_FFFF) })) }
            withUnsafeMutableBytes(of: &start.fpr) { p in
                for i in 0..<32 { p.storeBytes(of: (1.5 + Double(i) / 7).bitPattern, toByteOffset: 8 * i, as: UInt64.self) }
            }
            Self.setR(&start, 4, area)
            Self.setR(&start, 7, Self.vx(1152, 9, 1, 2)) // vsubuwm v9,v1,v2
            Self.setR(&start, 9, 0x40)
            Self.setR(&start, 10, base)
            for limit: Int32 in [-1, 8, 1, 0] {
                let was = ppc_jit_vector_registers(limit)
                defer { _ = ppc_jit_vector_registers(was) }
                for (name, code) in programs {
                    var results: [ppc_cpu] = []
                    var memory: [[UInt8]] = []
                    for jit in [false, true] {
                        ppc_jit_flush()
                        for (i, w) in code.enumerated() { wr32(base + UInt32(i * 4), w) }
                        for i in 0..<0x100 { wr8(area + UInt32(i), 0) }
                        g_watch_lo = area
                        g_watch_len = 0x100
                        ppc_jit_enable(jit, nil, nil)
                        var c = start
                        c.pc = base
                        _ = ppc_run(&c, 1000)
                        ppc_jit_enable(false, nil, nil)
                        results.append(c)
                        memory.append((0..<0x100).map { rd8(area + UInt32($0)) })
                    }
                    let (i, j) = (results[0], results[1])
                    let ends = !name.hasSuffix("running out")
                    #expect(i.halted == ends && j.halted == ends && i.pc == j.pc, "\(name), \(limit): ran to the end or not")
                    for v in 0..<32 {
                        #expect(Self.getV(i, v) == Self.getV(j, v), "\(name), \(limit): v\(v)")
                    }
                    #expect(withUnsafeBytes(of: i.fpr) { Array($0) } == withUnsafeBytes(of: j.fpr) { Array($0) },
                            "\(name), \(limit): the FPRs")
                    #expect(withUnsafeBytes(of: i.gpr) { Array($0) } == withUnsafeBytes(of: j.gpr) { Array($0) },
                            "\(name), \(limit): the GPRs")
                    #expect(i.vscr == j.vscr && i.cr == j.cr && i.icount == j.icount, "\(name), \(limit)")
                    #expect(memory[0] == memory[1], "\(name), \(limit): memory")
                }
            }
        }

        /// On a G3 the vector instructions are illegal under the JIT too, and
        /// translations made for a G4 aren't used.
        @Test func jitOnAG3LeavesThemIllegal() {
            guard ppc_jit_available() else { return }
            bootMachine()
            ppc_jit_enable(true, nil, nil)
            defer {
                ppc_jit_enable(false, nil, nil)
                ppc_altivec = true
            }
            let code: [UInt32] = [Self.vx(780, 2, 1, 0), Self.vx(0, 1, 2, 2), PPC_NATIVE_OP]
            for (i, w) in code.enumerated() { wr32(Self.codeAt + UInt32(i * 4), w) }
            for g4 in [true, false, true] {
                ppc_altivec = g4
                var c = Self.cpu()
                c.native = { c, _ in c?.pointee.halted = true }
                c.pc = Self.codeAt
                _ = ppc_run(&c, 10)
                if g4 {
                    #expect(c.halted && c.pc == Self.codeAt + 12 && Self.getV(c, 1) == Array(repeating: 2, count: 16))
                } else {
                    #expect(c.halted && c.op_pc == Self.codeAt, "illegal at the first: \(String(format: "%08X", c.op_pc))")
                }
            }
        }

        // ---- Vector code under the JIT and the interpreter

        /// A loop of vector loads, adds and stores runs the same with the JIT.
        @Test(arguments: [false, true])
        func vectorLoopUnderTheJIT(_ jit: Bool) {
            if jit {
                guard ppc_jit_available() else { return }
                ppc_jit_enable(true, nil, nil)
            }
            defer { if jit { ppc_jit_enable(false, nil, nil) } }
            bootMachine()
            ppc_altivec = true
            for i in 0..<256 { wr8(Self.data + UInt32(i), UInt8(i)) }
            // li r5,0; li r6,16; mtctr r6; vspltisb v2,1;
            // loop: lvx v1,r3,r5; vaddubm v1,v1,v2; stvx v1,r4,r5; addi r5,r5,16; bdnz loop; blr
            let code: [UInt32] = [
                0x38A0_0000, 0x38C0_0010, 0x7CC9_03A6, Self.vx(780, 2, 1, 0),
                Self.x31(103, 1, 3, 5), Self.vx(0, 1, 1, 2), Self.x31(231, 1, 4, 5), 0x38A5_0010, 0x4200_FFF0,
                0x4E80_0020,
            ]
            for (i, w) in code.enumerated() { wr32(Self.codeAt + UInt32(i * 4), w) }
            wr32(Self.returnAt, PPC_NATIVE_OP)
            var c = Self.cpu()
            c.native = { c, _ in c?.pointee.halted = true }
            c.pc = Self.codeAt
            c.lr = Self.returnAt
            Self.setR(&c, 3, Self.data)
            Self.setR(&c, 4, Self.data + 0x1000)
            _ = ppc_run(&c, 10000)
            let out: [UInt8] = (0..<256).map { rd8(Self.data + 0x1000 + UInt32($0)) }
            let want: [UInt8] = (0..<256).map { UInt8(($0 + 1) & 0xFF) }
            #expect(out == want)
            #expect(c.icount == 4 + 16 * 5 + 2, "\(c.icount)")
        }
    }
}
