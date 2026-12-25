import CCore
import Testing
import Toolbox

/// What the program's fallback handler saw, and the result it gives.
nonisolated(unsafe) private var fallbackSeen: [(units: [UInt16], info: UInt32, other: UInt32)] = []
nonisolated(unsafe) private var fallbackResult: Int32 = 0

/// A UnicodeToTextFallbackProc: "[" and "]" for the one character it is
/// given (its source length), or the result set instead.
private let fallbackProc: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    let a = withUnsafeBytes(of: c.pointee.gpr) { raw in (0..<8).map { raw.load(fromByteOffset: (3 + $0) * 4, as: UInt32.self) } }
    let units = (0..<min(a[1] / 2, 4)).map { rd16(a[0] + 2 * $0) }
    fallbackSeen.append((units, a[6], rd32(a[7] + 4)))
    if fallbackResult == 0 {
        wr8(a[3], 0x5B); wr8(a[3] + 1, 0x5D)
        wr32(a[2], 2)
        wr32(a[5], 2)
    }
    c.pointee.gpr.3 = UInt32(bitPattern: fallbackResult)
    c.pointee.pc = c.pointee.lr
}

extension BlueBox {
    /// The Text Encoding Converter's stateful encodings kept across calls,
    /// a program's own fallback handler, and the sniffer.
    @Suite(.serialized) struct TextEncodingConverterState {
        let macRoman: UInt32 = 0, utf16: UInt32 = 0x100, utf8: UInt32 = 0x0800_0100, utf7: UInt32 = 0x0400_0100
        let iso2022jp: UInt32 = 0x0820, iso2022kr: UInt32 = 0x0840, hz: UInt32 = 0x0A05, shiftJIS: UInt32 = 0x0A01
        let eucJP: UInt32 = 0x0920, latin1: UInt32 = 0x0201

        init() {
            launchTestApp()
        }

        func status(_ v: Int32) -> UInt32 { UInt32(bitPattern: v) }

        @discardableResult
        func call(_ name: String, _ args: UInt32...) -> UInt32 {
            // A stack with room below it for routines the call runs.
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

        func bytes(_ p: UInt32, _ n: UInt32) -> [UInt8] { (0..<n).map { rd8(p + $0) } }
        func word() -> UInt32 { tb_NewPtr(4, false, true) }
        func utf16be(_ s: String) -> [UInt8] { s.utf16.flatMap { [UInt8($0 >> 8), UInt8($0 & 0xFF)] } }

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

        func flush(_ tec: UInt32) -> (UInt32, [UInt8]) {
            let out = tb_NewPtr(64, false, true), len = word()
            let st = call("TECFlushText", tec, out, 64, len)
            return (st, bytes(out, rd32(len)))
        }

        static let esc: UInt8 = 0x1B
        // あ is JIS X 0208 row 4 cell 2 (24 22).
        let jisA: [UInt8] = [esc, 0x24, 0x42, 0x24, 0x22, esc, 0x28, 0x42]

        @Test func iso2022jpKeepsItsShiftAcrossCalls() {
            // Out: the designation made once, back to ASCII at the flush.
            let out = converter(utf8, iso2022jp)
            let (s1, _, o1) = convert(out, Array("aあ".utf8))
            #expect(s1 == 0 && o1 == [0x61, Self.esc, 0x24, 0x42, 0x24, 0x22])
            let (_, _, o2) = convert(out, Array("い".utf8))
            #expect(o2 == [0x24, 0x24]) // still in JIS X 0208
            let (_, _, o3) = convert(out, Array("b".utf8))
            #expect(o3 == [Self.esc, 0x28, 0x42, 0x62])
            _ = convert(out, Array("う".utf8))
            #expect(flush(out) == (0, [Self.esc, 0x28, 0x42]))

            // In: an escape cut between calls, and the shift kept after it.
            let back = converter(iso2022jp, utf8)
            let (t1, in1, b1) = convert(back, [0x61, Self.esc, 0x24])
            #expect(t1 == 0 && in1 == 3 && b1 == [0x61])
            let (_, in2, b2) = convert(back, [0x42, 0x24, 0x22])
            #expect(in2 == 3 && b2 == Array("あ".utf8))
            let (_, _, b3) = convert(back, [0x24, 0x24, Self.esc, 0x28, 0x42, 0x63])
            #expect(b3 == Array("いc".utf8))
            #expect(call("TECClearConverterContextInfo", back) == 0)
            let (_, _, b4) = convert(back, [0x24, 0x22])
            #expect(b4 == [0x24, 0x22]) // ASCII again
        }

        @Test func unicodeConverterKeepInfoAndTermination() {
            let info = word()
            #expect(call("CreateUnicodeToTextInfoByEncoding", iso2022jp, info) == 0)
            let read = word(), len = word(), out = tb_NewPtr(64, false, true)
            let a = buffer(utf16be("あ"))
            // A whole text: back to ASCII at its end.
            #expect(call("ConvertFromUnicodeToText", rd32(info), 2, a, 0, 0, 0, 0, 0, 64, read, len, out) == 0)
            #expect(bytes(out, rd32(len)) == jisA)
            // kUnicodeKeepInfoMask | kUnicodeStringUnterminatedMask: more to come.
            let flags: UInt32 = 0x02 | 0x40
            #expect(call("ConvertFromUnicodeToText", rd32(info), 2, a, flags, 0, 0, 0, 0, 64, read, len, out) == 0)
            #expect(bytes(out, rd32(len)) == [Self.esc, 0x24, 0x42, 0x24, 0x22])
            #expect(call("ConvertFromUnicodeToText", rd32(info), 2, a, flags, 0, 0, 0, 0, 64, read, len, out) == 0)
            #expect(bytes(out, rd32(len)) == [0x24, 0x22])
            #expect(call("ConvertFromUnicodeToText", rd32(info), 2, buffer(utf16be("x")), 0x02, 0, 0, 0, 0, 64,
                         read, len, out) == 0)
            #expect(bytes(out, rd32(len)) == [Self.esc, 0x28, 0x42, 0x78])
            // Into Unicode, the designation kept with kUnicodeKeepInfoMask alone.
            let t2u = word()
            #expect(call("CreateTextToUnicodeInfoByEncoding", iso2022jp, t2u) == 0)
            let uni = tb_NewPtr(64, false, true)
            #expect(call("ConvertFromTextToUnicode", rd32(t2u), 3, buffer([Self.esc, 0x24, 0x42]), 0x02, 0, 0, 0, 0,
                         64, read, len, uni) == 0)
            #expect(call("ConvertFromTextToUnicode", rd32(t2u), 2, buffer([0x24, 0x22]), 0x02, 0, 0, 0, 0, 64, read,
                         len, uni) == 0)
            #expect(bytes(uni, rd32(len)) == [0x30, 0x42])
            #expect(call("ConvertFromTextToUnicode", rd32(t2u), 2, buffer([0x24, 0x22]), 0, 0, 0, 0, 0, 64, read,
                         len, uni) == 0)
            #expect(bytes(uni, rd32(len)) == [0x00, 0x24, 0x00, 0x22]) // a new text, in ASCII
        }

        @Test func koreanHZAndUTF7() {
            // ISO-2022-KR: the header once, then SO and SI.
            let kr = converter(utf8, iso2022kr)
            let (_, _, k1) = convert(kr, Array("a가".utf8))
            #expect(k1 == [Self.esc, 0x24, 0x29, 0x43, 0x61, 0x0E, 0x30, 0x21])
            let (_, _, k2) = convert(kr, Array("b".utf8))
            #expect(k2 == [0x0F, 0x62])
            // HZ: GB 2312 between ~{ and ~}, a tilde doubled.
            let h = converter(utf8, hz)
            let (_, _, h1) = convert(h, Array("~中".utf8))
            #expect(h1 == Array("~~~{".utf8) + [0x56, 0x50])
            #expect(flush(h) == (0, Array("~}".utf8)))
            let hb = converter(hz, utf8)
            let (_, _, h2) = convert(hb, Array("a~{".utf8))
            let (_, _, h3) = convert(hb, [0x56, 0x50] + Array("~}~~".utf8))
            #expect(h2 == [0x61] && h3 == Array("中~".utf8))
            // UTF-7 (RFC 2152's example), in base 64 across calls.
            let u7 = converter(utf8, utf7)
            let (_, _, u1) = convert(u7, Array("Hi Mom -\u{263A}".utf8))
            let (_, _, u2) = convert(u7, Array("-!".utf8))
            #expect(u1 + u2 == Array("Hi Mom -+Jjo--!".utf8))
            let back = converter(utf7, utf8)
            let (_, _, v1) = convert(back, Array("A+ImIDkQ".utf8))
            let (_, _, v2) = convert(back, Array(".".utf8))
            #expect(v1 + v2 == Array("A\u{2262}\u{0391}.".utf8))
            let (_, _, v3) = convert(back, Array("1 +- 1".utf8))
            #expect(v3 == Array("1 + 1".utf8))
        }

        @Test(.hostTextServices) func programsOwnFallbackHandler() {
            cfm_reset()
            _ = cfm_ppc_cpu()
            g_ppc_mode = true
            defer { g_ppc_mode = false }
            fallbackSeen = []
            fallbackResult = 0
            let info = word()
            #expect(call("CreateUnicodeToTextInfoByEncoding", macRoman, info) == 0)
            let upp = mm_new_descriptor(cfm_native_tvector(fallbackProc, "fallback"), 0x003F_FFF0, 1)
            let infoPtr: UInt32 = 0x1234_5678
            // kUnicodeFallbackCustomFirst
            #expect(call("SetFallbackUnicodeToText", rd32(info), upp, 3, infoPtr) == 0)
            let read = word(), len = word(), out = tb_NewPtr(64, false, true)
            let src = buffer(utf16be("A一B"))
            #expect(call("ConvertFromUnicodeToText", rd32(info), 6, src, 1, 0, 0, 0, 0, 64, read, len, out)
                    == status(-8783)) // kTECUsedFallbacksStatus
            #expect(bytes(out, rd32(len)) == Array("A[]B".utf8))
            #expect(fallbackSeen.count == 1 && fallbackSeen[0].units.first == 0x4E00)
            #expect(fallbackSeen[0].info == infoPtr && fallbackSeen[0].other == macRoman)
            // Without kUnicodeUseFallbacksMask the handler isn't asked.
            #expect(call("ConvertFromUnicodeToText", rd32(info), 6, src, 0, 0, 0, 0, 0, 64, read, len, out)
                    == status(-8754))
            #expect(fallbackSeen.count == 1)
            // Default first: ours approximates "ā", the handler gets the ideograph.
            #expect(call("SetFallbackUnicodeToText", rd32(info), upp, 2, infoPtr) == 0)
            #expect(call("ConvertFromUnicodeToText", rd32(info), 4, buffer(utf16be("ā一")), 1, 0, 0, 0, 0, 64, read,
                         len, out) == status(-8783))
            #expect(bytes(out, rd32(len)) == Array("a[]".utf8))
            #expect(fallbackSeen.count == 2)
            // The handler alone, and it fails: the conversion stops there.
            fallbackResult = -8754
            #expect(call("SetFallbackUnicodeToText", rd32(info), upp, 1, infoPtr) == 0)
            #expect(call("ConvertFromUnicodeToText", rd32(info), 6, src, 1, 0, 0, 0, 0, 64, read, len, out)
                    == status(-8754))
            #expect(rd32(read) == 2 && bytes(out, rd32(len)) == [0x41])
            // Default only: ours alone, "?" for what it can't approximate.
            #expect(call("SetFallbackUnicodeToText", rd32(info), 0, 0, 0) == 0)
            #expect(call("ConvertFromUnicodeToText", rd32(info), 6, src, 1, 0, 0, 0, 0, 64, read, len, out)
                    == status(-8783))
            #expect(bytes(out, rd32(len)) == Array("A?B".utf8))
            #expect(fallbackSeen.count == 3)
        }

        @Test func snifferTellsEncodingsApart() {
            func sniff(_ text: [UInt8], _ list: [UInt32]) -> [UInt32] {
                let ref = word()
                #expect(call("TECCreateSniffer", ref, buffer(list.flatMap(be32)), UInt32(list.count)) == 0)
                let encs = buffer(list.flatMap(be32)), n = UInt32(list.count)
                let errs = tb_NewPtr(Int32(4 * n), false, true), feats = tb_NewPtr(Int32(4 * n), false, true)
                #expect(call("TECSniffTextEncoding", rd32(ref), buffer(text), UInt32(text.count), encs, n, errs, 100,
                             feats, 100) == 0)
                return (0..<n).map { rd32(encs + 4 * $0) }
            }
            // Mac OS Roman's é (8E) is a control in Latin-1.
            #expect(sniff([0x63, 0x61, 0x66, 0x8E], [latin1, macRoman]).first == macRoman)
            // Latin-1's é (E9) is a letter in Mac OS Roman too (È): ties keep the order.
            #expect(sniff([0x63, 0x61, 0x66, 0xE9], [latin1, macRoman]).first == latin1)
            // Japanese text: Shift-JIS over EUC-JP and Mac OS Roman.
            let sj: [UInt8] = [0x82, 0xA0, 0x82, 0xA2, 0x82, 0xA4, 0x93, 0xFA, 0x96, 0x7B]
            #expect(sniff(sj, [macRoman, eucJP, shiftJIS]).first == shiftJIS)
            // ISO-2022-JP over plain ASCII readings, by its escapes.
            #expect(sniff([0x61] + jisA, [macRoman, iso2022jp]).first == iso2022jp)
            // UTF-16 text by its Latin letters.
            #expect(sniff(utf16be("hello"), [macRoman, utf16]).first == utf16)
        }

        /// The sniffer keeps its context between calls, so a text fed in
        /// several chunks (even one split through a character) is sniffed as
        /// a whole; TECClearSnifferContextInfo starts it over.
        @Test func snifferKeepsContextAcrossCalls() {
            // The encodings, error counts and feature counts a call returns.
            func probe(_ ref: UInt32, _ list: [UInt32], _ text: [UInt8]) -> (enc: [UInt32], errs: [UInt32], feats: [UInt32]) {
                let n = UInt32(list.count)
                let encs = buffer(list.flatMap(be32))
                let errs = tb_NewPtr(Int32(4 * n), false, true), feats = tb_NewPtr(Int32(4 * n), false, true)
                #expect(call("TECSniffTextEncoding", ref, buffer(text), UInt32(text.count), encs, n, errs, 100, feats, 100) == 0)
                return ((0..<n).map { rd32(encs + 4 * $0) }, (0..<n).map { rd32(errs + 4 * $0) },
                        (0..<n).map { rd32(feats + 4 * $0) })
            }
            let list = [macRoman, shiftJIS]
            let sj: [UInt8] = [0x82, 0xA0, 0x82, 0xA2, 0x82, 0xA4, 0x93, 0xFA, 0x96, 0x7B]
            // The whole text in one call, on a fresh sniffer.
            let whole = word()
            #expect(call("TECCreateSniffer", whole, buffer(list.flatMap(be32)), 2) == 0)
            let w = probe(rd32(whole), list, sj)
            let sjWhole = w.enc.firstIndex(of: shiftJIS)!
            // The same text in two chunks, split inside a 2-byte character.
            let parts = word()
            #expect(call("TECCreateSniffer", parts, buffer(list.flatMap(be32)), 2) == 0)
            _ = probe(rd32(parts), list, Array(sj[0..<3]))
            let p = probe(rd32(parts), list, Array(sj[3...]))
            let sjParts = p.enc.firstIndex(of: shiftJIS)!
            // Shift-JIS wins, and its running counts match the one-call sniff
            // (the character split across the chunks was not miscounted).
            #expect(p.enc.first == shiftJIS)
            #expect(p.errs[sjParts] == w.errs[sjWhole] && p.feats[sjParts] == w.feats[sjWhole])
            // Cleared, a fresh ASCII text carries none of those features over.
            #expect(call("TECClearSnifferContextInfo", rd32(parts)) == 0)
            let after = probe(rd32(parts), list, Array("abc".utf8))
            #expect(after.feats[after.enc.firstIndex(of: shiftJIS)!] == 0)
        }

        let iso2022jp3: UInt32 = 0x0823, iso2022cn: UInt32 = 0x0830, iso2022cnExt: UInt32 = 0x0831

        /// ISO-2022-JP-3 decodes JIS X 0213: plane 1 (the :2000 and :2004
        /// designations) and plane 2 (characters beyond the BMP).
        @Test func iso2022jp3DecodesJISX0213() {
            let esc = Self.esc
            // ESC $ ( O あ(row 4 cell 2) 亜(row 16 cell 1) ESC ( B
            let plane1: [UInt8] = [esc, 0x24, 0x28, 0x4F, 0x24, 0x22, 0x30, 0x21, esc, 0x28, 0x42]
            let (s1, _, o1) = convert(converter(iso2022jp3, utf8), plane1)
            #expect(s1 == 0 && o1 == Array("あ亜".utf8))
            // The :2004 plane-1 designation (ESC $ ( Q) reads the same.
            let (_, _, o2) = convert(converter(iso2022jp3, utf8), [esc, 0x24, 0x28, 0x51, 0x24, 0x22])
            #expect(o2 == Array("あ".utf8))
            // ESC $ ( P (plane 2) row 1 cell 1 is U+20089, beyond the BMP.
            let (_, _, o3) = convert(converter(iso2022jp3, utf8), [esc, 0x24, 0x28, 0x50, 0x21, 0x21])
            #expect(o3 == Array("\u{20089}".utf8))
        }

        /// ISO-2022-CN's single-shift-two character (CNS 11643 plane 2) and
        /// ISO-2022-CN-EXT's extra designations (ISO-IR-165 to G1, the CNS
        /// planes 3-7 to G3, and single-shift-three) are parsed.
        @Test func iso2022cnExtended() {
            let esc = Self.esc
            // ESC $ * H (plane 2 to G2), ESC N (SS2), row 1 cell 1 -> U+4E42.
            let (s, _, o) = convert(converter(iso2022cn, utf8), [esc, 0x24, 0x2A, 0x48, esc, 0x4E, 0x21, 0x21])
            #expect(s == 0 && o == Array("\u{4E42}".utf8))
            // The CN-EXT designations ESC $ + I (CNS plane 3 to G3) and
            // ESC $ ) E (ISO-IR-165 to G1) are consumed; the ASCII after them
            // decodes, so the stream is not broken by the new escapes.
            let ext: [UInt8] = [esc, 0x24, 0x2B, 0x49, esc, 0x24, 0x29, 0x45, 0x41, 0x42]
            let (s2, used, o2) = convert(converter(iso2022cnExt, utf8), ext)
            #expect(s2 == 0 && used == UInt32(ext.count) && o2 == Array("AB".utf8))
        }
    }
}
