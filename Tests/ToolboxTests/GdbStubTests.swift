import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The gdb-remote stub (gdbstub.c): its target description and the g/G
    /// register block, checked directly over the live guest state without a
    /// TCP client.  The PowerPC description now carries the AltiVec feature,
    /// and its vector registers round-trip through the g/G packets.
    @Suite struct GdbStub {
        init() { bootMachine() }

        /// The hex the g/G packet uses for a 32-bit value (8 digits).
        func hex32(_ v: UInt32) -> String { String(format: "%08x", v) }

        /// Where a register's hex begins in the g packet (two digits a
        /// byte), in gdb's regnum order: r0-r31 (32 bits), f0-f31 (64),
        /// pc/msr/cr/lr/ctr/xer (32), fpscr (32), vr0-vr31 (128), vscr,
        /// vrsave (32).
        func offset(ofReg r: Int) -> Int {
            var bits = 0
            for i in 0..<r { bits += i >= 32 && i < 64 ? 64 : i >= 71 && i < 103 ? 128 : 32 }
            return bits / 4
        }

        /// Read a register's hex out of a g-packet string.
        func field(_ g: String, reg r: Int, digits: Int) -> String {
            let start = g.index(g.startIndex, offsetBy: offset(ofReg: r))
            return String(g[start..<g.index(start, offsetBy: digits)])
        }

        @Test func theDescriptionAdvertisesTheAltiVecFeature() {
            guard let p = machine_gdb_target_description(true) else { Issue.record("no XML"); return }
            defer { free(p) }
            let xml = String(cString: p)
            #expect(xml.contains("org.gnu.gdb.power.core"))
            #expect(xml.contains("org.gnu.gdb.power.fpu"))
            #expect(xml.contains("<feature name=\"org.gnu.gdb.power.altivec\">"), "\(xml)")
            // The 32 vector registers, 128-bit, numbered straight after
            // fpscr (70), then vscr and vrsave.
            #expect(xml.contains("<union id=\"vec128\">"))
            #expect(xml.contains("<reg name=\"vr0\" bitsize=\"128\" type=\"vec128\" regnum=\"71\" group=\"vector\"/>"), "\(xml)")
            #expect(xml.contains("<reg name=\"vr31\" bitsize=\"128\" type=\"vec128\" regnum=\"102\" group=\"vector\"/>"), "\(xml)")
            #expect(xml.contains("<reg name=\"vscr\" bitsize=\"32\" type=\"uint32\" regnum=\"103\" group=\"vector\"/>"), "\(xml)")
            #expect(xml.contains("<reg name=\"vrsave\" bitsize=\"32\" type=\"uint32\" regnum=\"104\" group=\"vector\"/>"), "\(xml)")

            // The 68k description has no vector feature.
            guard let q = machine_gdb_target_description(false) else { Issue.record("no 68k XML"); return }
            defer { free(q) }
            #expect(!String(cString: q).contains("altivec"))
        }

        @Test func theVectorRegistersRoundTripThroughTheGPacket() {
            // A different 16-byte pattern in every vector register, and
            // known VSCR/VRSAVE, all in the guest's big-endian byte order.
            withUnsafeMutableBytes(of: &g_ppc.vr) { p in
                for r in 0..<32 { for b in 0..<16 { p[r * 16 + b] = UInt8((r * 16 + b) & 0xFF) } }
            }
            g_ppc.vscr = 0x0001_0001 // NJ | SAT
            g_ppc.vrsave = 0xDEAD_BEEF

            var buf = [CChar](repeating: 0, count: 8192)
            machine_gdb_registers_read(true, &buf)
            let g = String(cString: buf)

            // vr0 sits right after fpscr; vr3 and vr31 land at the regnum
            // positions the description promises, so the layout matches.
            func bytesHex(_ range: ClosedRange<Int>) -> String {
                var s = ""
                for v in range { s += String(format: "%02x", v & 0xFF) }
                return s
            }
            #expect(field(g, reg: 71, digits: 32) == bytesHex(0...15), "\(g)")
            #expect(field(g, reg: 74, digits: 32) == bytesHex(48...63), "\(g)")
            #expect(field(g, reg: 102, digits: 32) == bytesHex(496...511))
            #expect(field(g, reg: 103, digits: 8) == hex32(0x0001_0001))
            #expect(field(g, reg: 104, digits: 8) == hex32(0xDEAD_BEEF))

            // G writes the whole block back: clear the guest, write the
            // packet we read, and the vectors (and VSCR/VRSAVE) return.
            withUnsafeMutableBytes(of: &g_ppc.vr) { p in for i in 0..<p.count { p[i] = 0 } }
            g_ppc.vscr = 0
            g_ppc.vrsave = 0
            machine_gdb_registers_write(true, g)
            let back = withUnsafeBytes(of: g_ppc.vr) { p -> [UInt8] in Array(p) }
            var want = [UInt8]()
            for i in 0..<512 { want.append(UInt8(i & 0xFF)) }
            #expect(back == want)
            #expect(g_ppc.vscr == 0x0001_0001 && g_ppc.vrsave == 0xDEAD_BEEF)
        }

        /// G sets a single vector register from a fresh block, byte for
        /// byte, so a client can write vr0-vr31 as well as read them.
        @Test func theGPacketWritesAVectorRegister() {
            withUnsafeMutableBytes(of: &g_ppc.vr) { p in for i in 0..<p.count { p[i] = 0 } }
            var buf = [CChar](repeating: 0, count: 8192)
            machine_gdb_registers_read(true, &buf)
            var g = String(cString: buf)
            // Overwrite vr5's 32 hex digits with 0x11 22 33 ... in place.
            var wantBytes = [UInt8]()
            for i in 0..<16 { wantBytes.append(UInt8(0x11 * (i + 1) & 0xFF)) }
            let wantHex = wantBytes.map { String(format: "%02x", $0) }.joined()
            let lo = g.index(g.startIndex, offsetBy: offset(ofReg: 76))
            g.replaceSubrange(lo..<g.index(lo, offsetBy: 32), with: wantHex)
            machine_gdb_registers_write(true, g)
            let vr5 = withUnsafeBytes(of: g_ppc.vr) { p -> [UInt8] in Array(p[(5 * 16)..<(6 * 16)]) }
            #expect(vr5 == wantBytes)
        }
    }
}
