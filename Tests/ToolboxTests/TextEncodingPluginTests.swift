import CCore
import Testing
import Toolbox

/// A TEC plug-in of native routines: ROT13 text (an encoding of its own,
/// 0x0BEE) to and from Mac OS Roman, a sniffer that counts n's, and an
/// Internet name.
private let rot13: UInt32 = 0x0BEE
nonisolated(unsafe) private var pluginCalls: [String] = []

private func pArg(_ c: UnsafeMutablePointer<ppc_cpu>, _ n: Int) -> UInt32 {
    withUnsafeBytes(of: c.pointee.gpr) { $0.load(fromByteOffset: (3 + n) * 4, as: UInt32.self) }
}

private func pReturn(_ c: UnsafeMutablePointer<ppc_cpu>, _ v: Int32) {
    c.pointee.gpr.3 = UInt32(bitPattern: v)
    c.pointee.pc = c.pointee.lr
}

/// A counting routine's list: (buffer, max, *count).
private func list(_ c: UnsafeMutablePointer<ppc_cpu>, _ items: [UInt32], stride: UInt32 = 4) {
    let buf = pArg(c, 0), max = pArg(c, 1)
    for (i, e) in items.prefix(Int(max)).enumerated() {
        wr32(buf + UInt32(i) * stride, e)
        if stride == 12 { wr32(buf + UInt32(i) * stride + 4, e == rot13 ? 0 : rot13) }
    }
    wr32(pArg(c, 2), UInt32(items.count))
    pReturn(c, 0)
}

private let routines: [(String, @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void)] = [
    ("NewEncodingConverter", { c in
        guard let c else { return }
        pluginCalls.append("new \(String(pArg(c, 2), radix: 16))>\(String(pArg(c, 3), radix: 16))")
        pReturn(c, 0)
    }),
    ("ClearContextInfo", { c in
        guard let c else { return }
        pluginCalls.append("clear")
        pReturn(c, 0)
    }),
    ("ConvertTextEncoding", { c in
        guard let c else { return }
        let ctx = pArg(c, 1)
        var i = rd32(ctx + 20), o = rd32(ctx + 28)
        let iEnd = rd32(ctx + 24), oEnd = rd32(ctx + 32)
        while i < iEnd && o < oEnd {
            var b = rd8(i)
            if (b | 0x20) >= 0x61 && (b | 0x20) <= 0x7A { b = (b & 0xE0) | ((b & 0x1F) - 1 + 13) % 26 + 1 }
            wr8(o, b)
            i += 1
            o += 1
        }
        wr32(ctx + 20, i)
        wr32(ctx + 28, o)
        pReturn(c, i < iEnd ? -8785 : 0) // kTECOutputBufferFullStatus
    }),
    ("FlushConversion", { c in
        guard let c else { return }
        let ctx = pArg(c, 1), o = rd32(ctx + 28)
        if o < rd32(ctx + 32) {
            wr8(o, 0x2E)
            wr32(ctx + 28, o + 1)
        }
        pReturn(c, 0)
    }),
    ("DisposeEncodingConverter", { c in
        guard let c else { return }
        pluginCalls.append("dispose")
        pReturn(c, 0)
    }),
    ("NewEncodingSniffer", { c in
        guard let c else { return }
        wr32(pArg(c, 0), 0x5151)
        pReturn(c, 0)
    }),
    ("ClearSnifferContextInfo", { c in if let c { pReturn(c, 0) } }),
    ("SniffTextEncoding", { c in
        guard let c else { return }
        let ctx = pArg(c, 1)
        var n: UInt32 = 0
        for a in rd32(ctx + 16)..<rd32(ctx + 20) where rd8(a) == 0x6E { n += 1 }
        wr32(ctx + 24, n)
        wr32(ctx + 28, 0)
        pReturn(c, pArg(c, 0) == 0x5151 ? 0 : -50)
    }),
    ("DisposeEncodingSniffer", { c in if let c { pReturn(c, 0) } }),
    ("GetCountAvailableTextEncodings", { c in if let c { list(c, [rot13]) } }),
    ("GetCountAvailableTextEncodingPairs", { c in if let c { list(c, [rot13, 0], stride: 12) } }),
    ("GetCountDestinationTextEncodings", { c in
        guard let c else { return }
        wr32(pArg(c, 3), 0)
        pReturn(c, 0)
    }),
    ("GetCountSubTextEncodings", { c in
        guard let c else { return }
        wr32(pArg(c, 3), 0)
        pReturn(c, 0)
    }),
    ("GetCountAvailableSniffers", { c in if let c { list(c, [rot13]) } }),
    ("GetCountWebTextEncodings", { c in if let c { list(c, [rot13]) } }),
    ("GetCountMailTextEncodings", { c in if let c { list(c, []) } }),
    ("GetTextEncodingInternetName", { c in
        guard let c else { return }
        if pArg(c, 0) == rot13 { guestPString("x-rot13", at: pArg(c, 1)) }
        pReturn(c, pArg(c, 0) == rot13 ? 0 : -8738)
    }),
    ("GetTextEncodingFromInternetName", { c in
        guard let c else { return }
        let ok = pstring(at: pArg(c, 1)) == "x-rot13"
        if ok { wr32(pArg(c, 0), rot13) }
        pReturn(c, ok ? 0 : -8738)
    }),
]

extension BlueBox {
    /// The Text Encoding Converter's plug-in interface, with a plug-in of
    /// native routines in the dispatch table's order.
    @Suite(.serialized) struct TextEncodingPlugins {
        init() {
            launchTestApp()
            cfm_reset()
            _ = cfm_ppc_cpu()
            g_ppc_mode = true
            pluginCalls = []
            let table = tb_NewPtr(84, false, true)
            wr32(table, 0x0001_0002)     // version
            wr32(table + 4, 0x0001_0002) // compatible version
            wr32(table + 8, fourCC("r13 "))
            for (i, (name, fn)) in routines.enumerated() {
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

        @Test func convertersGoThroughThePlugin() {
            let ref = word()
            #expect(call("TECCreateConverter", ref, rot13, 0) == 0)
            #expect(pluginCalls == ["new bee>0"])
            let tec = rd32(ref)
            let input = Array("Uryyb, jbeyq".utf8)
            let inLen = word(), outLen = word(), out = tb_NewPtr(64, false, true)
            #expect(call("TECConvertText", tec, buffer(input), UInt32(input.count), inLen, out, 5, outLen)
                    == UInt32(bitPattern: -8785))
            #expect(rd32(inLen) == 5 && bytes(out, rd32(outLen)) == Array("Hello".utf8))
            #expect(call("TECConvertText", tec, buffer(Array(input[5...])), UInt32(input.count - 5), inLen, out, 64,
                         outLen) == 0)
            #expect(bytes(out, rd32(outLen)) == Array(", world".utf8))
            #expect(call("TECFlushText", tec, out, 64, outLen) == 0)
            #expect(bytes(out, rd32(outLen)) == [0x2E])
            #expect(call("TECClearConverterContextInfo", tec) == 0)
            #expect(call("TECDisposeConverter", tec) == 0)
            #expect(pluginCalls == ["new bee>0", "clear", "dispose"])
            // A pair it hasn't got: no path.
            #expect(call("TECCreateConverter", ref, rot13, 0x0100) == UInt32(bitPattern: -8749))
        }

        @Test func itsEncodingsNamesAndSniffersAreListed() {
            let count = word()
            #expect(call("TECCountAvailableTextEncodings", count) == 0)
            let n = rd32(count), list = tb_NewPtr(Int32(4 * n), false, true), actual = word()
            #expect(call("TECGetAvailableTextEncodings", list, n, actual) == 0)
            #expect((0..<rd32(actual)).map { rd32(list + 4 * $0) }.contains(rot13))
            // On its web list, not its mail list.
            func listed(_ get: String, _ count: String) -> [UInt32] {
                #expect(call(count, 0, actual) == 0)
                let k = rd32(actual), l = tb_NewPtr(Int32(4 * k + 4), false, true)
                #expect(call(get, 0, l, k, actual) == 0)
                return (0..<rd32(actual)).map { rd32(l + 4 * $0) }
            }
            #expect(listed("TECGetWebTextEncodings", "TECCountWebTextEncodings").contains(rot13))
            #expect(!listed("TECGetMailTextEncodings", "TECCountMailTextEncodings").contains(rot13))
            let name = tb_NewPtr(256, false, true)
            #expect(call("TECGetTextEncodingInternetName", rot13, name) == 0)
            #expect(pstring(at: name) == "x-rot13")
            let e = word()
            guestPString("x-rot13", at: name)
            #expect(call("TECGetTextEncodingFromInternetName", e, name) == 0 && rd32(e) == rot13)
            // Its sniffer, beside ours.
            let sref = word(), encs = buffer(be32(0) + be32(rot13))
            #expect(call("TECCreateSniffer", sref, encs, 2) == 0)
            let text = Array("nnnn".utf8), errs = tb_NewPtr(8, false, true), feats = tb_NewPtr(8, false, true)
            #expect(call("TECSniffTextEncoding", rd32(sref), buffer(text), 4, encs, 2, errs, 10, feats, 10) == 0)
            #expect(rd32(encs) == rot13 && rd32(feats) == 4)
            // Direct conversions include its two.
            #expect(call("TECCountDirectTextEncodingConversions", count) == 0)
            let direct = rd32(count), pairs = tb_NewPtr(Int32(12 * direct), false, true)
            #expect(call("TECGetDirectTextEncodingConversions", pairs, direct, actual) == 0)
            let found = (0..<rd32(actual)).map { (rd32(pairs + 12 * $0), rd32(pairs + 12 * $0 + 4)) }
            #expect(found.contains { $0 == (rot13, 0) } && found.contains { $0 == (0, rot13) })
        }

        @Test func iso2022SubEncodings() {
            let subs = tb_NewPtr(64, false, true), n = word()
            #expect(call("TECGetSubTextEncodings", 0x0820, subs, 16, n) == 0)
            #expect((0..<rd32(n)).map { rd32(subs + 4 * $0) } == [0x0600, 0x0620, 0x0622])
            #expect(call("TECCountSubTextEncodings", 0x0840, n) == 0 && rd32(n) == 2)
        }
    }
}
