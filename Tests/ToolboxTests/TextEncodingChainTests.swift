import CCore
import Testing
import Toolbox

/// A TEC plug-in that converts an encoding of its own (ROT13 text through
/// Unicode, 0x0BEF) to and from Unicode only.  Blue Box reaches any other
/// encoding by chaining a conversion through Unicode: our half and the
/// plug-in's half, one after the other.
private let up13: UInt32 = 0x0BEF
private let unicode: UInt32 = 0x0100

private func cArg(_ c: UnsafeMutablePointer<ppc_cpu>, _ n: Int) -> UInt32 {
    withUnsafeBytes(of: c.pointee.gpr) { $0.load(fromByteOffset: (3 + n) * 4, as: UInt32.self) }
}

private func cReturn(_ c: UnsafeMutablePointer<ppc_cpu>, _ v: Int32) {
    c.pointee.gpr.3 = UInt32(bitPattern: v)
    c.pointee.pc = c.pointee.lr
}

private func rot13(_ b: UInt8) -> UInt8 {
    (b | 0x20) >= 0x61 && (b | 0x20) <= 0x7A ? (b & 0xE0) | (((b & 0x1F) &- 1 &+ 13) % 26 &+ 1) : b
}

private let chainRoutines: [(String, @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void)] = [
    ("NewEncodingConverter", { c in if let c { cReturn(c, 0) } }),
    ("ClearContextInfo", { c in if let c { cReturn(c, 0) } }),
    ("ConvertTextEncoding", { c in
        guard let c else { return }
        let ctx = cArg(c, 1)
        let src = rd32(ctx + 4)
        var i = rd32(ctx + 20), o = rd32(ctx + 28)
        let iEnd = rd32(ctx + 24), oEnd = rd32(ctx + 32)
        if src == up13 { // bytes -> UTF-16 (big-endian, a Mac's UniChars)
            while i < iEnd && o + 1 < oEnd {
                wr8(o, 0)
                wr8(o + 1, rot13(rd8(i)))
                o += 2
                i += 1
            }
            cReturn(c, i < iEnd ? -8785 : 0) // kTECOutputBufferFullStatus
        } else { // UTF-16 -> bytes
            while i + 1 < iEnd && o < oEnd {
                wr8(o, rot13(rd8(i + 1)))
                o += 1
                i += 2
            }
            cReturn(c, i + 1 < iEnd ? -8785 : 0)
        }
        wr32(ctx + 20, i)
        wr32(ctx + 28, o)
    }),
    ("FlushConversion", { c in if let c { cReturn(c, 0) } }),
    ("DisposeEncodingConverter", { c in if let c { cReturn(c, 0) } }),
    ("NewEncodingSniffer", { c in if let c { cReturn(c, -50) } }),
    ("ClearSnifferContextInfo", { c in if let c { cReturn(c, 0) } }),
    ("SniffTextEncoding", { c in if let c { cReturn(c, -50) } }),
    ("DisposeEncodingSniffer", { c in if let c { cReturn(c, 0) } }),
    ("GetCountAvailableTextEncodings", { c in
        guard let c else { return }
        wr32(cArg(c, 0), up13)
        wr32(cArg(c, 2), 1)
        cReturn(c, 0)
    }),
    ("GetCountAvailableTextEncodingPairs", { c in
        guard let c else { return }
        let buf = cArg(c, 0) // (from, to, reserved) records of 12 bytes
        wr32(buf, up13)
        wr32(buf + 4, unicode)
        wr32(buf + 12, unicode)
        wr32(buf + 16, up13)
        wr32(cArg(c, 2), 2)
        cReturn(c, 0)
    }),
]

extension BlueBox {
    /// Conversions with no direct path chained through Unicode: a plug-in's
    /// half (to or from Unicode) and ours.
    @Suite(.serialized) struct TextEncodingChain {
        init() {
            launchTestApp()
            cfm_reset()
            _ = cfm_ppc_cpu()
            g_ppc_mode = true
            let table = tb_NewPtr(84, false, true)
            wr32(table, 0x0001_0002)
            wr32(table + 4, 0x0001_0002)
            wr32(table + 8, fourCC("u13 "))
            for (i, (name, fn)) in chainRoutines.enumerated() {
                wr32(table + 12 + UInt32(4 * i), cfm_native_tvector(fn, name))
            }
            tec_add_plugin(table)
        }

        @discardableResult
        func call(_ name: String, _ args: UInt32...) -> UInt32 {
            let sp = tb_NewPtr(8192, false, true) + 8000
            withUnsafeMutableBytes(of: &g_ppc.gpr) { raw in
                for (i, a) in args.prefix(8).enumerated() { raw.storeBytes(of: a, toByteOffset: (3 + i) * 4, as: UInt32.self) }
                raw.storeBytes(of: sp, toByteOffset: 4, as: UInt32.self)
            }
            for (i, a) in args.enumerated() where i >= 8 { wr32(sp + 24 + UInt32(4 * i), a) }
            guard let fn = cfm_export_fn(name) else {
                Issue.record("\(name) is not exported")
                return 0xFFFF_FFFF
            }
            fn(&g_ppc)
            return g_ppc.gpr.3
        }

        func buffer(_ b: [UInt8]) -> UInt32 {
            let p = tb_NewPtr(Int32(max(b.count, 1)), false, true)
            for (i, x) in b.enumerated() { wr8(p + UInt32(i), x) }
            return p
        }

        func word() -> UInt32 { tb_NewPtr(4, false, true) }
        func bytes(_ p: UInt32, _ n: UInt32) -> [UInt8] { (0..<n).map { rd8(p + $0) } }

        func converter(_ from: UInt32, _ to: UInt32) -> UInt32 {
            let ref = word()
            #expect(call("TECCreateConverter", ref, from, to) == 0)
            return rd32(ref)
        }

        func convert(_ tec: UInt32, _ input: [UInt8], cap: UInt32 = 256) -> (UInt32, UInt32, [UInt8]) {
            let inLen = word(), outLen = word(), out = tb_NewPtr(Int32(cap), false, true)
            let st = call("TECConvertText", tec, buffer(input), UInt32(input.count), inLen, out, cap, outLen)
            return (st, rd32(inLen), bytes(out, rd32(outLen)))
        }

        /// up13 -> Mac OS Roman: the plug-in turns the ROT13 bytes into
        /// Unicode, and our half turns the Unicode into Mac OS Roman.
        @Test func pluginToOursThroughUnicode() {
            let tec = converter(up13, 0) // 0 = Mac OS Roman, ours
            let (s, used, o) = convert(tec, Array("Uryyb".utf8))
            #expect(s == 0 && used == 5 && o == Array("Hello".utf8))
            #expect(call("TECDisposeConverter", tec) == 0)
        }

        /// Mac OS Roman -> up13: our half makes Unicode, the plug-in makes
        /// the ROT13 bytes.
        @Test func oursToPluginThroughUnicode() {
            let (s, _, o) = convert(converter(0, up13), Array("Hello".utf8))
            #expect(s == 0 && o == Array("Uryyb".utf8))
        }

        /// A full output buffer leaves the intermediate Unicode to be drained
        /// on the next call, with no bytes lost.
        @Test func chainBuffersAFullOutput() {
            let tec = converter(up13, 0)
            let (s1, _, o1) = convert(tec, Array("Uryyb, jbeyq".utf8), cap: 3)
            #expect(s1 == UInt32(bitPattern: -8785) && o1 == Array("Hel".utf8))
            let (s2, _, o2) = convert(tec, [], cap: 64)
            #expect(s2 == 0 && o2 == Array("lo, world".utf8))
        }

        /// No path at all (the destination is unknown to us and the
        /// plug-in, even through Unicode) is still refused.
        @Test func noPathIsRefused() {
            let ref = word()
            #expect(call("TECCreateConverter", ref, up13, 0x0BAD) == UInt32(bitPattern: -8749))
        }
    }
}
