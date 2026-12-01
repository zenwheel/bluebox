import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The built-in families' TrueType outlines (Generators/outlines.py),
    /// and the Font Manager drawing outline fonts (ttscaler.c).
    @Suite struct OutlineFonts {
        /// The built-in 'sfnt' resources, by family (the one its FOND lists at size 0).
        func builtinSfnts() -> [(Int16, [UInt8])] {
            var fonds = [(Int16, [UInt8])](), sfnts = [Int16: [UInt8]]()
            for i in 0..<Int(sysfont_count) {
                let r = sysfonts_at(Int32(i))!.pointee
                let bytes = Array(UnsafeBufferPointer(start: r.data, count: Int(r.len)))
                if r.type == fourCC("FOND") { fonds.append((r.id, bytes)) }
                if r.type == fourCC("sfnt") { sfnts[r.id] = bytes }
            }
            var out = [(Int16, [UInt8])]()
            let assoc = Int(FamRec_SIZEOF)
            for (family, fond) in fonds where fond[assoc + 2] == 0 && fond[assoc + 3] == 0 {
                let id = Int16(bitPattern: UInt16(fond[assoc + 6]) << 8 | UInt16(fond[assoc + 7]))
                if let d = sfnts[id] { out.append((family, d)) }
            }
            return out
        }

        /// The built-in strikes of a family, from its FOND: (size, NFNT bytes).
        func builtinStrikes(_ family: Int16) -> [(Int, [UInt8])] {
            var fond: [UInt8] = []
            var nfnts = [Int16: [UInt8]]()
            for i in 0..<Int(sysfont_count) {
                let r = sysfonts_at(Int32(i))!.pointee
                let bytes = Array(UnsafeBufferPointer(start: r.data, count: Int(r.len)))
                if r.type == fourCC("FOND") && r.id == family { fond = bytes }
                if r.type == fourCC("NFNT") { nfnts[r.id] = bytes }
            }
            let assoc = Int(FamRec_SIZEOF)
            let n = Int(Int16(bitPattern: UInt16(fond[assoc]) << 8 | UInt16(fond[assoc + 1]))) + 1
            var out = [(Int, [UInt8])]()
            for k in 0..<n {
                let e = assoc + 2 + k * 6
                let size = Int(fond[e]) << 8 | Int(fond[e + 1])
                let id = Int16(bitPattern: UInt16(fond[e + 4]) << 8 | UInt16(fond[e + 5]))
                if size != 0, let s = nfnts[id] { out.append((size, s)) }
            }
            return out
        }

        func u16(_ d: [UInt8], _ at: Int) -> Int { Int(d[at]) << 8 | Int(d[at + 1]) }
        func u32(_ d: [UInt8], _ at: Int) -> UInt32 { UInt32(u16(d, at)) << 16 | UInt32(u16(d, at + 2)) }

        func checksum(_ d: ArraySlice<UInt8>) -> UInt32 {
            var sum: UInt32 = 0
            var i = d.startIndex
            while i < d.endIndex {
                var w: UInt32 = 0
                for k in 0..<4 { w = w << 8 | UInt32(i + k < d.endIndex ? d[i + k] : 0) }
                sum = sum &+ w
                i += 4
            }
            return sum
        }

        /// Every table a Mac TrueType font needs is there, at a 4-byte
        /// boundary, with its checksum right, and the whole font's adds up
        /// to B1B0AFBA; the glyphs' locations run forward inside glyf; the
        /// scaler reads it.
        @Test func theOutlinesAreCompleteAndValid() {
            let fonts = builtinSfnts()
            #expect(fonts.map { $0.0 }.sorted() == [0, 2, 3, 4, 2002])
            for (family, d) in fonts {
                #expect(u32(d, 0) == 0x0001_0000)
                let n = u16(d, 4)
                var tables = [String: (Int, Int)]()
                for i in 0..<n {
                    let e = 12 + i * 16
                    let tag = String(decoding: d[e..<e + 4], as: UTF8.self)
                    let off = Int(u32(d, e + 8)), len = Int(u32(d, e + 12))
                    tables[tag] = (off, len)
                    #expect(off % 4 == 0 && off + len <= d.count, "\(family) \(tag)")
                    var body = Array(d[off..<off + len])
                    if tag == "head" { body.replaceSubrange(8..<12, with: [0, 0, 0, 0]) }
                    #expect(checksum(body[...]) == u32(d, e + 4), "\(family) \(tag) checksum")
                }
                for tag in ["head", "hhea", "maxp", "loca", "glyf", "cmap", "hmtx", "name", "post", "OS/2", "hdmx"] {
                    #expect(tables[tag] != nil, "\(family) has \(tag)")
                }
                #expect(checksum(d[...]) == 0xB1B0_AFBA)
                let head = tables["head"]!.0
                #expect(u32(d, head + 12) == 0x5F0F_3CF5)
                #expect(u16(d, head + 18) == 2048)
                let glyphs = u16(d, tables["maxp"]!.0 + 4)
                #expect(u16(d, tables["hhea"]!.0 + 34) == glyphs)
                #expect(tables["hmtx"]!.1 == glyphs * 4)
                let (loca, locaLen) = tables["loca"]!
                #expect(locaLen == (glyphs + 1) * 4)
                var last: UInt32 = 0
                for g in 0...glyphs {
                    let at = u32(d, loca + g * 4)
                    #expect(at >= last && Int(at) <= tables["glyf"]!.1)
                    last = at
                }
                // cmap: Unicode (0, 3), Macintosh Roman (1, 0) and Windows (3, 1).
                let cmap = tables["cmap"]!.0
                #expect(u16(d, cmap + 2) == 3)
                #expect(u16(d, cmap + 4) == 0 && u16(d, cmap + 6) == 3)
                #expect(u16(d, cmap + 12) == 1 && u16(d, cmap + 14) == 0)
                #expect(u16(d, cmap + 20) == 3 && u16(d, cmap + 22) == 1)
                #expect(u16(d, tables["post"]!.0) == 2)
                #expect(tables["OS/2"]!.1 == 96)
                var f = tt_font()
                d.withUnsafeBufferPointer { #expect(tt_open(&f, $0.baseAddress, UInt32(d.count))) }
            }
        }

        /// At each strike's size the outline's advances are the strike's
        /// widths (hmtx where one width rounds to all of them, hdmx where
        /// not), so text set at those sizes measures the same either way.
        @Test func theAdvancesAreTheStrikesWidths() {
            for (family, d) in builtinSfnts() {
                d.withUnsafeBufferPointer { buf in
                    var f = tt_font()
                    #expect(tt_open(&f, buf.baseAddress, UInt32(d.count)))
                    for (size, s) in builtinStrikes(family) {
                        let first = u16(s, 2), last = u16(s, 4)
                        let owtloc = u16(s, 16) | (Int(Int16(bitPattern: UInt16(u16(s, 10)))) > 0 ? u16(s, 10) << 16 : 0)
                        let ow = 16 + owtloc * 2
                        for c in first...last {
                            let entry = u16(s, ow + (c - first) * 2)
                            if entry == 0xFFFF { continue }
                            let g = tt_glyph(&f, UInt8(c))
                            #expect(g != 0, "family \(family) has \(c)")
                            #expect(Int(tt_device_advance(&f, g, Int32(size))) == entry & 0xFF,
                                    "family \(family) size \(size) char \(c)")
                        }
                    }
                }
            }
        }

        /// The families list their outline at size 0 before the strikes, as
        /// a Mac OS 8.6 System's did.
        @Test func theFamiliesListTheirOutline() {
            launchTestApp()
            _ = initToolbox()
            for family: Int16 in [0, 2, 3, 4, 2002] {
                let fond = tb_GetResource(Int32(bitPattern: fourCC("FOND")), family)
                #expect(fond != 0)
                let assoc = rd32(fond) + UInt32(FamRec_SIZEOF)
                #expect(rd16(assoc + 2) == 0 && rd16(assoc + 4) == 0) // size 0, plain
                #expect(tb_GetResource(Int32(bitPattern: fourCC("sfnt")), Int16(bitPattern: rd16(assoc + 6))) != 0)
                #expect(tb_RealFont(family, 13) != 0) // an outline font is real at any size
            }
        }

        /// IsOutline answers for the built-in families: not at a strike's
        /// size (unless outlines are preferred) nor below 13 points, yes at
        /// any other.
        @Test func isOutlineAnswersForTheBuiltInFamilies() {
            launchTestApp()
            _ = initToolbox()
            let one: UInt32 = 0x0001_0001
            tb_SetOutlinePreferred(0)
            for (family, strike, other): (Int16, Int16, Int16) in [(0, 12, 13), (3, 14, 16), (2, 24, 36), (4, 12, 20)] {
                tb_TextFont(family)
                tb_TextSize(strike)
                #expect(tb_IsOutline(one, one) == 0)
                tb_TextSize(other)
                #expect(tb_IsOutline(one, one) != 0)
                let text = tb_NewPtr(2, false, true)
                wr8(text, 0x48)
                let aw = tb_NewPtr(4, false, true)
                #expect(tb_OutlineMetrics(1, text, one, one, 0, 0, aw, 0, 0) == 0)
                #expect(rd32(aw) > 0)
                tb_TextSize(strike)
                tb_SetOutlinePreferred(1)
                #expect(tb_IsOutline(one, one) == (strike >= 13 ? 1 : 0))
                tb_TextSize(11) // below 13 points the strike is scaled, outlines preferred or not
                #expect(tb_IsOutline(one, one) == 0)
                tb_SetOutlinePreferred(0)
            }
            tb_TextFont(21) // Helvetica: drawn as Classic Sans
            tb_TextSize(30)
            #expect(tb_IsOutline(one, one) != 0)
        }

        func fontHandle(_ family: Int16, _ size: Int16) -> UInt32 {
            let input = tb_NewPtr(Int32(FMInput_SIZEOF), false, true)
            wr16(input + UInt32(FMInput_family_off), UInt16(bitPattern: family))
            wr16(input + UInt32(FMInput_size_off), UInt16(bitPattern: size))
            wr32(input + UInt32(FMInput_numer_off), 0x0001_0001)
            wr32(input + UInt32(FMInput_denom_off), 0x0001_0001)
            let out = tb_FMSwapFont(input)
            return rd32(out + UInt32(FMOutput_fontHandle_off))
        }

        /// At a strike's size the strike itself is drawn, as before the
        /// outlines: the System file's NFNT; at another size a strike made
        /// from the outline, whose widths are the outline's advances.
        @Test func strikeSizesUseTheStrikes() {
            launchTestApp()
            _ = initToolbox()
            tb_SetOutlinePreferred(0)
            for (family, size) in [(Int16(0), Int16(12)), (3, 9), (3, 12), (2, 18), (4, 9), (2002, 12)] {
                let id = family < 256 ? family * 128 + size : 32000 + size
                let nfnt = tb_GetResource(Int32(bitPattern: fourCC("NFNT")), id)
                #expect(nfnt != 0 && fontHandle(family, size) == nfnt, "family \(family) size \(size)")
            }
            let outline = fontHandle(3, 30)
            #expect(outline != 0 && rd16(rd32(outline)) == 0x9000)
            #expect(Int16(bitPattern: rd16(rd32(outline) + 18)) >= 28) // ascent of a 30-point strike
            tb_SetOutlinePreferred(1)
            #expect(fontHandle(3, 14) != tb_GetResource(Int32(bitPattern: fourCC("NFNT")), 3 * 128 + 14))
            #expect(fontHandle(3, 12) == tb_GetResource(Int32(bitPattern: fourCC("NFNT")), 3 * 128 + 12))
            tb_SetOutlinePreferred(0)
            // Below 13 points a size with no strike is the nearest strike scaled.
            #expect(fontHandle(3, 11) == tb_GetResource(Int32(bitPattern: fourCC("NFNT")), 3 * 128 + 10))
        }

        /// A suitcase of the user's with an outline alone (Mac OS 8's Chicago
        /// and Charcoal: a FOND listing only its 'sfnt'), opened as the Fonts
        /// folder's files are, keeps its outline: its family draws at any
        /// size (it drew nothing when only FOND, NFNT and FONT were kept).
        @Test func aSuitcaseOfOutlinesAloneDraws() {
            launchTestApp()
            _ = initToolbox()
            guard let (_, sfnt) = builtinSfnts().first(where: { $0.0 == 3 }) else {
                Issue.record("no built-in outline")
                return
            }
            var fond = [UInt8](repeating: 0, count: Int(FamRec_SIZEOF))
            fond[2] = 0x03; fond[3] = 0x84 // family 900
            fond += [0, 0] + [0, 0, 0, 0, 0x24, 0x01] // one entry: size 0, plain, 'sfnt' 9217
            let dir = tempDir()
            let path = writeResourceFile([TestResource(type: "FOND", id: 900, name: "Probe Outline", data: fond),
                                          TestResource(type: "sfnt", id: 9217, data: sfnt)],
                                         name: "Probe Outline", in: dir)
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_add_resource_file(path, &err, err.count))
            for size: Int16 in [9, 12, 24] {
                let h = fontHandle(900, size)
                #expect(h != 0 && rd16(rd32(h)) == 0x9000, "size \(size)")
            }
            tb_TextFont(900)
            tb_TextSize(12)
            let s = tb_NewPtr(8, false, true)
            guestPString("Hamburg", at: s)
            #expect(tb_StringWidth(s) > 20)
        }

        /// Text at a size with no strike is drawn from the outline: its
        /// width is the outline's advances, and it is not the scaled strike.
        @Test func otherSizesAreDrawnFromTheOutline() {
            launchTestApp()
            _ = initToolbox()
            tb_TextFont(3)
            tb_TextSize(48)
            let s = tb_NewPtr(8, false, true)
            guestPString("Hamburg", at: s)
            let w = Int(tb_StringWidth(s))
            var expected = 0
            for (family, d) in builtinSfnts() where family == 3 {
                d.withUnsafeBufferPointer { buf in
                    var f = tt_font()
                    _ = tt_open(&f, buf.baseAddress, UInt32(d.count))
                    for c in "Hamburg".utf8 { expected += Int(tt_device_advance(&f, tt_glyph(&f, c), 48)) }
                }
            }
            #expect(w == expected)
        }

        /// The scaler fills a glyph by its outline: the "O" of Classic Sans
        /// at 100 pixels is a ring, ink around a hole.
        @Test func theScalerFillsAGlyph() {
            for (family, d) in builtinSfnts() where family == 3 {
                d.withUnsafeBufferPointer { buf in
                    var f = tt_font()
                    _ = tt_open(&f, buf.baseAddress, UInt32(d.count))
                    var bits: UnsafeMutablePointer<UInt8>? = nil
                    var w: Int32 = 0, h: Int32 = 0, left: Int32 = 0, top: Int32 = 0
                    #expect(tt_render(&f, tt_glyph(&f, 0x4F), 100, &bits, &w, &h, &left, &top))
                    #expect(w > 50 && h > 60 && top < -60)
                    let mid = Int(h) / 2
                    let row = (0..<Int(w)).map { bits![mid * Int(w) + $0] }
                    let ink = row.indices.filter { row[$0] != 0 }
                    #expect(ink.first! < Int(w) / 5 && ink.last! > Int(w) * 4 / 5 && row[Int(w) / 2] == 0)
                    bb_free(bits)
                    // A space has no outline.
                    #expect(!tt_render(&f, tt_glyph(&f, 0x20), 100, &bits, &w, &h, &left, &top))
                }
            }
        }
    }
}
