import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

/// A small Type 1 font of our own, "BBTest": StandardEncoding; A a square
/// (50,0)-(550,700), advance 600, its right side drawn by a subroutine;
/// acute a small square above; Aacute the two by seac; space.
enum SyntheticType1 {
    static func num(_ v: Int) -> [UInt8] {
        if v >= -107 && v <= 107 { return [UInt8(v + 139)] }
        if v >= 108 && v <= 1131 { let w = v - 108; return [UInt8(247 + w / 256), UInt8(w % 256)] }
        if v <= -108 && v >= -1131 { let w = -v - 108; return [UInt8(251 + w / 256), UInt8(w % 256)] }
        return [255] + be32(UInt32(bitPattern: Int32(v)))
    }

    /// The charstring from numbers and operators (an operator: a string
    /// "op:N" or "esc:N").
    static func cs(_ parts: [Any]) -> [UInt8] {
        var out: [UInt8] = []
        for p in parts {
            if let n = p as? Int { out += num(n) } else if let s = p as? String {
                let v = Int(s.split(separator: ":")[1])!
                out += s.hasPrefix("esc") ? [12, UInt8(v)] : [UInt8(v)]
            }
        }
        return out
    }

    static func encrypt(_ plain: [UInt8], key: UInt16, lead: Int) -> [UInt8] {
        var r = key
        var out: [UInt8] = []
        for p in [UInt8](repeating: 0, count: lead) + plain {
            let c = p ^ UInt8(r >> 8)
            out.append(c)
            r = (UInt16(c) &+ r) &* 52845 &+ 22719
        }
        return out
    }

    static let clear = """
    %!PS-AdobeFont-1.0: BBTest 001.000
    12 dict begin
    /FontInfo 2 dict dup begin /FullName (BB Test) readonly def end readonly def
    /FontName /BBTest def
    /PaintType 0 def
    /FontType 1 def
    /FontMatrix [0.001 0 0 0.001 0 0] readonly def
    /Encoding StandardEncoding def
    /FontBBox {0 0 1000 1000} readonly def
    currentdict end
    currentfile eexec

    """.replacingOccurrences(of: "\n", with: "\r")

    static let trailer = String(repeating: String(repeating: "0", count: 64) + "\r", count: 8) + "cleartomark\r"

    /// A font's encrypted part from its private entries, subroutines and
    /// charstrings (each a charstring's numbers and operators).
    static func binary(privateExtra: String = "", subrs: [[Any]] = [], glyphs: [(String, [Any])]) -> [UInt8] {
        func entry(_ head: String, _ c: [UInt8], _ tail: String) -> [UInt8] {
            let e = encrypt(c, key: 4330, lead: 4)
            return Array("\(head) \(e.count) RD ".utf8) + e + Array(" \(tail)\r".utf8)
        }
        var p = Array("dup /Private 8 dict dup begin\r/RD{string currentfile exch readstring pop}executeonly def\r".utf8)
        p += Array("/ND{noaccess def}executeonly def\r/NP{noaccess put}executeonly def\r/lenIV 4 def\r".utf8)
        p += Array("/password 5839 def\r/MinFeature{16 16} def\r\(privateExtra)/Subrs \(subrs.count) array\r".utf8)
        for (i, sub) in subrs.enumerated() { p += entry("dup \(i)", cs(sub), "NP") }
        p += Array("ND\r2 index /CharStrings \(glyphs.count) dict dup begin\r".utf8)
        for (name, g) in glyphs { p += entry("/\(name)", cs(g), "ND") }
        p += Array("end\rend\rreadonly put\rnoaccess put\rdup/FontName get exch definefont pop\rmark currentfile closefile\r".utf8)
        return encrypt(p, key: 55665, lead: 4)
    }

    /// An LWFN file's resource fork for a font from its parts.
    static func lwfn(clear: String, binary: [UInt8]) -> [UInt8] {
        buildFork([
            TestResource(type: "POST", id: 501, data: [1, 0] + Array(clear.utf8)),
            TestResource(type: "POST", id: 502, data: [2, 0] + binary),
            TestResource(type: "POST", id: 503, data: [1, 0] + Array(trailer.utf8)),
            TestResource(type: "POST", id: 504, data: [5, 0]),
        ])
    }

    /// The font's text part for another name (and more entries).
    static func clear(named name: String, extra: String = "") -> String {
        clear.replacingOccurrences(of: "BBTest", with: name)
            .replacingOccurrences(of: "/PaintType 0 def", with: "/PaintType 0 def\r" + extra)
    }

    /// A family (FOND id, its name) whose style-mapping table names the
    /// PostScript font for every style, with the glyph-encoding subtable's
    /// names for some characters, and its strikes (size, NFNT id; none:
    /// no strike at all); ascent 3/4 em, descent 1/4.
    static func fond(_ id: Int16, _ name: String, ps: String, encoding: [(UInt8, String)] = [],
                     strikes: [(Int, Int)] = []) -> TestResource {
        var d = be16(0) + be16(Int(id)) + be16(0) + be16(255) + be16(3072) + be16(-1024) + be16(0) + be16(1000)
        let assoc = be16(max(strikes.count, 1) - 1) + (strikes.isEmpty ? be16(0) + be16(0) + be16(0) // (a size-0 entry: no strike)
            : strikes.flatMap { be16($0.0) + be16(0) + be16($0.1) })
        let styl = 52 + assoc.count
        var table = be16(0) + be32(0) + be32(0) + [UInt8](repeating: 1, count: 48) + be16(1) + [UInt8(ps.utf8.count)] + Array(ps.utf8)
        if !encoding.isEmpty {
            let off = table.count
            table.replaceSubrange(2..<6, with: be32(UInt32(off)))
            table += be16(encoding.count)
            for (c, n) in encoding { table += [c, UInt8(n.utf8.count)] + Array(n.utf8) }
        }
        d += be32(0) + be32(0) + be32(UInt32(styl)) // widths, kerning, style mapping
        d += [UInt8](repeating: 0, count: 18 + 4) + be16(2)
        d += assoc + table
        return TestResource(type: "FOND", id: id, name: name, data: d)
    }

    /// The encrypted part, as it is in a font file.
    static var binary: [UInt8] {
        let notdef = cs([0, 500, "op:13", "op:14"])
        let a = cs([50, 600, "op:13", 0, 0, "op:21", 500, "op:6", 0, "op:10", -500, "op:6", "op:9", "op:14"])
        let subr0 = cs([700, "op:7", "op:11"]) // the right side, up
        let acute = cs([0, 300, "op:13", 200, 800, "op:21", 100, "op:6", 100, "op:7", -100, "op:6", "op:9", "op:14"])
        let aacute = cs([50, 600, "op:13", 0, 100, 0, 65, 194, "esc:6"])
        let space = cs([0, 250, "op:13", "op:14"])
        func entry(_ head: String, _ c: [UInt8], _ tail: String) -> [UInt8] {
            let e = encrypt(c, key: 4330, lead: 4)
            return Array("\(head) \(e.count) RD ".utf8) + e + Array(" \(tail)\r".utf8)
        }
        var p = Array("dup /Private 8 dict dup begin\r/RD{string currentfile exch readstring pop}executeonly def\r".utf8)
        p += Array("/ND{noaccess def}executeonly def\r/NP{noaccess put}executeonly def\r/lenIV 4 def\r".utf8)
        p += Array("/password 5839 def\r/MinFeature{16 16} def\r/Subrs 1 array\r".utf8)
        p += entry("dup 0", subr0, "NP")
        p += Array("ND\r2 index /CharStrings 6 dict dup begin\r".utf8)
        p += entry("/.notdef", notdef, "ND") + entry("/A", a, "ND") + entry("/acute", acute, "ND")
        p += entry("/Aacute", aacute, "ND") + entry("/space", space, "ND")
        p += Array("end\rend\rreadonly put\rnoaccess put\rdup/FontName get exch definefont pop\rmark currentfile closefile\r".utf8)
        return encrypt(p, key: 55665, lead: 4)
    }

    /// The font as an LWFN file's resource fork: 'POST' 501 the text, 502
    /// the encrypted part, 503 the zeros, 504 the end.
    static var post: [UInt8] {
        buildFork([
            TestResource(type: "POST", id: 501, data: [1, 0] + Array(clear.utf8)),
            TestResource(type: "POST", id: 502, data: [2, 0] + binary),
            TestResource(type: "POST", id: 503, data: [1, 0] + Array(trailer.utf8)),
            TestResource(type: "POST", id: 504, data: [5, 0]),
        ])
    }

    /// A family "BB Test" (FOND 400) whose style-mapping table names
    /// BBTest for every style.
    static var fond: TestResource {
        var d = be16(0) + be16(400) + be16(0) + be16(255) + be16(800) + be16(200) + be16(0) + be16(1000)
        d += be32(0) + be32(0) + be32(60) // widths, kerning, style mapping
        d += [UInt8](repeating: 0, count: 18 + 4) + be16(2)
        d += be16(0) + be16(12) + be16(0) + be16(400) // one font: 12 point plain, NFNT 400 (not there)
        d += be16(0) + be32(0) + be32(0) + [UInt8](repeating: 1, count: 48) + be16(1) + [6] + Array("BBTest".utf8)
        return TestResource(type: "FOND", id: 400, name: "BB Test", data: d)
    }

    /// The Fonts folder of the test machine's System Folder.
    static func fontsFolder() -> String {
        var dir = [CChar](repeating: 0, count: 1024)
        #expect(lw_ppd_folder(&dir, dir.count))
        let system = URL(fileURLWithPath: String(cString: dir)).deletingLastPathComponent().deletingLastPathComponent()
        let fonts = system.appendingPathComponent("Fonts").path
        try? FileManager.default.createDirectory(atPath: fonts, withIntermediateDirectories: true)
        return fonts
    }

    /// An LWFN file with this fork in the Fonts folder, named by the 5-3-3
    /// rule for the PostScript name (or as given).
    @discardableResult
    static func install(_ fork: [UInt8], psName: String, as given: String? = nil) -> String {
        var file = [CChar](repeating: 0, count: 64)
        t1_file_name(psName, &file, file.count)
        let path = fontsFolder() + "/" + (given ?? String(cString: file))
        var f = mac_file()
        var rsrc = fork
        var empty: [UInt8] = []
        withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: Array("LWFNASPF".utf8)) }
        f.has_finder_info = true
        var err = [CChar](repeating: 0, count: 256)
        empty.withUnsafeMutableBufferPointer { e in
            rsrc.withUnsafeMutableBufferPointer { r in
                f.data = e.baseAddress; f.data_len = 0
                f.rsrc = r.baseAddress; f.rsrc_len = r.count
                #expect(appledouble_write(path, &f, &err, err.count))
            }
        }
        return path
    }
}

extension BlueBox.LaserWriterSetup {
    nonisolated(unsafe) static var outlines: [(segs: Int, advance: Double, firstX: Double)] = []

    /// Save as File's Font Inclusion: all but the standard 13.
    func includeFonts() {
        var o = lw_options()
        o.font_inclusion = Int32(LW_FONTS_ALL_BUT_13)
        lw_job_set_options(&o)
    }

    /// The outline of a run, in ems.
    func outline(_ f: OpaquePointer, _ text: [UInt8]) -> (segs: [machine_path_seg], advance: Double) {
        var p = t1_path()
        var adv = 0.0
        _ = t1_text_path(f, text, Int32(text.count), &p, &adv)
        let segs = (0..<Int(p.n)).map { p.segs[$0] }
        machine_print_outline_free(p.segs)
        return (segs, adv)
    }

    /// A Type 1 font's parts read back: its name, StandardEncoding, the
    /// charstrings run (lines, a subroutine, seac's accent placed), the
    /// PostScript text with the binary part as hex; the 5-3-3 file names.
    @Test func type1FontsRead() throws {
        let clear = Array(SyntheticType1.clear.utf8), bin = SyntheticType1.binary, tr = Array(SyntheticType1.trailer.utf8)
        let f = try #require(t1_parse(clear, clear.count, bin, bin.count, tr, tr.count))
        defer { t1_free(f) }
        #expect(String(cString: t1_name(f)) == "BBTest" && t1_standard_encoding(f))
        let a = outline(f, Array("A".utf8))
        #expect(a.advance == 0.6)
        #expect(a.segs.map { Int($0.op) } == [Int(MACHINE_PATH_MOVE), 1, 1, 1, Int(MACHINE_PATH_CLOSE)])
        let xs = a.segs.map { $0.x }, ys = a.segs.map { $0.y }
        #expect(abs(xs.min()! - 0.05) < 1e-9 && abs(xs.max()! - 0.55) < 1e-9 && abs(ys.max()! - 0.7) < 1e-9)
        // Aacute (MacRoman 0xE7) by seac: A, and the acute at 300..400 across, 800..900 up
        let aa = outline(f, [0xE7])
        #expect(aa.advance == 0.6 && aa.segs.count == 10)
        #expect(aa.segs.contains { abs($0.x - 0.3) < 1e-9 && abs($0.y - 0.8) < 1e-9 })
        #expect(abs(outline(f, Array("A A".utf8)).advance - 1.45) < 1e-9)
        var len = 0
        let ps = String(cString: t1_postscript(f, &len))
        #expect(ps.hasPrefix("%!PS-AdobeFont-1.0: BBTest") && ps.contains("currentfile eexec\n") && ps.hasSuffix("cleartomark\n"))
        #expect(ps.contains(bin.prefix(8).map { String(format: "%02x", $0) }.joined()))
        func file(_ s: String) -> String {
            var o = [CChar](repeating: 0, count: 64)
            t1_file_name(s, &o, o.count)
            return String(cString: o)
        }
        #expect(file("Helvetica-BoldOblique") == "HelveBolObl" && file("BlackChancery-Bold") == "BlackChaBol")
        #expect(file("Times-Roman") == "TimesRom")
    }

    /// A family whose style is a Type 1 font in the Fonts folder: the
    /// LaserWriter's job carries the font (its 'POST' text, the encrypted
    /// part as hex), re-encoded for the Mac's characters and used by that
    /// name; the host draws the text in its outlines.
    @Test func type1FontsDownloadedAndDrawn() throws {
        #expect(machine_set_appletalk("local"))
        defer { machine_set_printer("panel"); var o = lw_options(); lw_job_set_options(&o); machine_set_print_handlers(nil, nil, nil) }
        launchTestApp([SyntheticType1.fond])
        _ = initToolbox()
        guestStack()
        let lwfn = SyntheticType1.install(SyntheticType1.post, psName: "BBTest")
        defer { try? FileManager.default.removeItem(atPath: lwfn); try? FileManager.default.removeItem(atPath: appledouble_sidecar_path(lwfn).map { String(cString: $0) } ?? "") }
        let folder = colorLaserWriter()
        defer { try? FileManager.default.removeItem(atPath: folder + "/Color LW PPD") }
        includeFonts()
        let dir = tempDir().path
        let h = tb_NewHandle(120, false, true)
        tb_PrintDefault(h)
        func draw(_ r: UInt32) {
            tb_TextFont(400)
            tb_TextSize(24)
            tb_MoveTo(20, 300)
            let s = tb_NewPtr(16, false, true)
            guestPString("A A", at: s)
            tb_DrawString(s)
        }
        lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/t1.ps")
        page({ draw($0) }, record: h)
        keep(dir + "/t1.ps")
        let ps = try String(contentsOfFile: dir + "/t1.ps", encoding: .isoLatin1)
        #expect(ps.contains("%%BeginResource: font BBTest\n%!PS-AdobeFont-1.0: BBTest"))
        #expect(ps.contains("/BBTest-Mac /BBTest RF") && ps.contains("/BBTest-Mac 24 F"))
        #expect(!ps.contains("FontType 42"))
        // drawn by the host: the run's outline, 24 points, A's square twice
        BlueBox.LaserWriterSetup.outlines = []
        machine_set_print_handlers({ job, _ in
            guard let j = job?.pointee else { return false }
            for p in 0..<Int(j.npages) {
                for k in 0..<Int(j.pages[p].nops) where j.pages[p].ops[k].kind == Int32(MACHINE_PRINT_TEXT) {
                    var op = j.pages[p].ops[k]
                    var segs: UnsafeMutablePointer<machine_path_seg>?
                    var adv = 0.0
                    let n = machine_print_text_outline(&op, &segs, &adv)
                    BlueBox.LaserWriterSetup.outlines.append((Int(n), adv, n > 0 ? segs!.pointee.x : 0))
                    machine_print_outline_free(segs)
                }
            }
            return true
        }, nil, nil)
        #expect(machine_set_printer("panel"))
        page({ draw($0) })
        #expect(BlueBox.LaserWriterSetup.outlines.count == 1)
        if let o = BlueBox.LaserWriterSetup.outlines.first {
            #expect(o.segs == 10 && abs(o.advance - 24 * 1.45) < 1e-6 && abs(o.firstX - 24 * 0.05) < 1e-6, "\(o)")
        }
    }

    /// A Type 1 font from the corpus (Black Chancery, its bitmap suitcase's
    /// FOND and its LWFN; skipped without them): sent with the job, its
    /// glyphs drawn from its outlines.
    @Test func type1FontFromTheCorpus() throws {
        let base = NSHomeDirectory() + "/VAM/corpus/shareware_apps_r.zip/shareware_apps_r.zip/shareware_apps_r/"
            + "Rick's Free Fonts.sit ƒ/Rick's Free Fonts ƒ/Rick's Free Fonts/Black Chancery '95 TT & T1/Black Chancery '95/"
            + "Black Chancery (T1)/"
        func fork(_ path: String) -> [UInt8]? {
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            guard appledouble_read(path, &f, &err, err.count), let r = f.rsrc else { return nil }
            defer { mac_file_free(&f) }
            return Array(UnsafeBufferPointer(start: r, count: f.rsrc_len))
        }
        guard let lwfn = fork(base + "BlackCha"), let bmap = fork(base + "Black Chancery.bmap") else { return }
        // the suitcase's FOND, for the family's name and its style map
        var idx = rsrc_index()
        var err = [CChar](repeating: 0, count: 256)
        #expect(rsrc_parse(bmap, bmap.count, &idx, &err, err.count))
        defer { rsrc_index_free(&idx) }
        var fond: TestResource?
        for i in 0..<idx.count where idx.entries[i].type == fourCC("FOND") {
            let e = idx.entries[i], ep = idx.entries + i
            let d = bmap.withUnsafeBufferPointer { b in rsrc_data(b.baseAddress, &idx, ep) }!
            fond = TestResource(type: "FOND", id: e.id, name: "Black Chancery",
                                data: Array(UnsafeBufferPointer(start: d, count: Int(e.data_len))))
        }
        let family = try #require(fond)
        #expect(machine_set_appletalk("local"))
        defer { machine_set_printer("panel"); var o = lw_options(); lw_job_set_options(&o) }
        launchTestApp([family])
        _ = initToolbox()
        guestStack()
        let path = SyntheticType1.install(lwfn, psName: "BlackChancery")
        defer { try? FileManager.default.removeItem(atPath: path) }
        let folder = colorLaserWriter()
        defer { try? FileManager.default.removeItem(atPath: folder + "/Color LW PPD") }
        includeFonts()
        let dir = tempDir().path
        let h = tb_NewHandle(120, false, true)
        tb_PrintDefault(h)
        lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/bc.ps")
        page({ _ in
            tb_TextFont(Int16(family.id))
            tb_TextSize(18)
            tb_MoveTo(20, 300)
            let s = tb_NewPtr(32, false, true)
            guestPString("Black Chancery", at: s)
            tb_DrawString(s)
        }, record: h)
        keep(dir + "/bc.ps")
        let ps = try String(contentsOfFile: dir + "/bc.ps", encoding: .isoLatin1)
        #expect(ps.contains("%%BeginResource: font BlackChancery\n%!PS-AdobeFont-1.0: BlackChancery"))
        #expect(ps.contains("/BlackChancery 18 F"))
        let f = try #require(t1_find("BlackChancery"))
        let run = outline(f, Array("Black".utf8))
        #expect(run.segs.count > 40 && run.advance > 1 && run.advance < 5, "\(run.segs.count) \(run.advance)")
    }

    /// "BBTestMM": a Multiple Master font of two masters on one axis
    /// (design 100 to 900): A's advance 600 and 800 at the ends, its square
    /// 550 and 650 across, blended by OtherSubrs 15 and 14; the default
    /// instance half way.
    static let multipleMaster: [UInt8] = SyntheticType1.lwfn(
        clear: SyntheticType1.clear(named: "BBTestMM", extra: "/WeightVector [0.5 0.5] def\r"
            + "/FontInfo 3 dict dup begin /BlendDesignPositions [[0] [1]] def /BlendDesignMap [[[100 0] [900 1]]] def "
            + "/BlendAxisTypes [/Weight] def end def\r"),
        binary: SyntheticType1.binary(glyphs: [
            (".notdef", [0, 500, "op:13", "op:14"]),
            ("A", [50, 600, 0, 200, 4, 15, "esc:16", "esc:17", "esc:17", "op:13", 0, 0, "op:21",
                   550, 100, 2, 14, "esc:16", "esc:17", "op:6", 700, "op:7", -550, -100, 2, 14, "esc:16", "esc:17", "op:6",
                   "op:9", "op:14"]),
        ]))

    func blackPixels(_ w: Int, _ h: Int) -> Set<Int> {
        let c = tb_NewPtr(6, false, true)
        var on = Set<Int>()
        for v in 0..<h {
            for x in 0..<w {
                tb_GetCPixel(Int16(x), Int16(v), c)
                if rd16(c) == 0 && rd16(c + 2) == 0 { on.insert(v * w + x) }
            }
        }
        return on
    }

    /// Adobe Type Manager's sizes: a family whose only outline is a Type 1
    /// font is drawn at a size it has no strike of from the outline (an
    /// 'NFNT' made from it, widths from its charstrings), seac's accented
    /// letter too; a size it has a strike of stays the strike.
    @Test func type1OnTheScreen() throws {
        launchTestApp([SyntheticType1.fond(401, "BB Screen", ps: "BBTest", strikes: [(12, 401)]),
                       TestResource(type: "NFNT", id: 401, data: tinyStrike())])
        _ = initToolbox()
        guestStack()
        let lwfn = SyntheticType1.install(SyntheticType1.post, psName: "BBTest")
        defer { try? FileManager.default.removeItem(atPath: lwfn) }
        let gw = tb_NewPtr(4, false, true)
        let r = tb_NewPtr(8, false, true)
        wr16(r, 0); wr16(r + 2, 0); wr16(r + 4, 40); wr16(r + 6, 40)
        #expect(tb_NewGWorld(gw, 32, r, 0, 0, 0) == 0)
        tb_SetGWorld(rd32(gw), 0)
        tb_EraseRect(r)
        tb_TextFont(401)
        tb_TextSize(24)
        let s = tb_NewPtr(8, false, true)
        guestPString("A", at: s)
        #expect(tb_StringWidth(s) == 14) // 0.6 em of 24, rounded
        wr8(s + 1, 0xE7) // Á, seac's
        #expect(tb_StringWidth(s) == 14)
        wr8(s + 1, 0x41)
        tb_MoveTo(0, 30)
        tb_DrawString(s)
        // the square, 50 to 550 across and 700 up: pixel centres inside it
        let ink = blackPixels(40, 40)
        let expected = Set((13..<30).flatMap { v in (1..<13).map { v * 40 + $0 } })
        #expect(ink == expected, "\(ink.count) pixels")
        // the strike's own size: the strike (its A one pixel across)
        tb_TextSize(12)
        #expect(tb_StringWidth(s) == 3)
    }

    /// A strike of one glyph: A, one pixel wide, two high, advance 3.
    func tinyStrike() -> [UInt8] {
        // characters 0x41 to 0x41 and the missing glyph
        var d = be16(0x9000) + be16(0x41) + be16(0x41) + be16(3) + be16(0) + be16(-2) + be16(1) + be16(2)
        let rowWords = 1
        let owtloc = (26 + rowWords * 2 * 2 + 3 * 2 - 16) / 2
        d += be16(owtloc) + be16(2) + be16(0) + be16(0) + be16(rowWords)
        d += [0x80, 0, 0x80, 0] // the image: one column set
        d += be16(0) + be16(1) + be16(1) // locations
        d += be16(3) + be16(3) + be16(0xFFFF) // offset/width: A, the missing glyph, the end
        return d
    }

    /// The stems fit the outline to the pixels: at 16 pixels an em the I's
    /// stem (1.6 pixels, 2.6 to 4.2: one pixel centre inside) is two whole
    /// pixels, and its top, in the cap-height zone of the BlueValues (690
    /// to 720), is flattened onto the zone's 690 (11 pixels) rather than
    /// its 720 (11.5).
    @Test func type1HintsFitThePixels() throws {
        let clear = Array(SyntheticType1.clear(named: "BBHint").utf8), tr = Array(SyntheticType1.trailer.utf8)
        let bin = SyntheticType1.binary(privateExtra: "/BlueValues [-10 0 690 720] def\r/BlueScale 0.039625 def\r",
                                        glyphs: [(".notdef", [0, 500, "op:13", "op:14"]),
                                                 ("I", [0, 300, "op:13", 670, 50, "op:1", 163, 100, "op:3", 163, 0, "op:21", 100,
                                                        "op:6", 720, "op:7", -100, "op:6", "op:9", "op:14"])])
        let f = try #require(t1_parse(clear, clear.count, bin, bin.count, tr, tr.count))
        defer { t1_free(f) }
        var bits: UnsafeMutablePointer<UInt8>?
        var w: Int32 = 0, h: Int32 = 0, left: Int32 = 0, top: Int32 = 0, adv: Int32 = 0
        #expect(t1_render(f, nil, "I", 16, &bits, &w, &h, &left, &top, &adv))
        defer { bb_free(bits) }
        #expect(adv == 5) // 300 units
        let on = (0..<Int(w * h)).filter { bits![$0] != 0 }.map { (Int(left) + $0 % Int(w), Int(top) + $0 / Int(w)) }
        #expect(Set(on.map { $0.0 }) == [2, 3], "\(on)")
        #expect(Set(on.map { $0.1 }) == Set(-11..<0), "\(on)")
        #expect(on.count == 22)
    }

    /// A Multiple Master font: its default instance (the WeightVector's
    /// half and half) and an instance by its design coordinates, as an
    /// instance's family is named ("BBTestMM_900"), whose PostScript name
    /// carries them; on the screen at the instance's widths.
    @Test func multipleMasterInstances() throws {
        let clear = Array(SyntheticType1.clear(named: "BBTestMM", extra: "/WeightVector [0.5 0.5] def\r"
            + "/FontInfo 3 dict dup begin /BlendDesignPositions [[0] [1]] def /BlendDesignMap [[[100 0] [900 1]]] def "
            + "/BlendAxisTypes [/Weight] def end def\r").utf8)
        let tr = Array(SyntheticType1.trailer.utf8)
        let bin = SyntheticType1.binary(glyphs: [
            (".notdef", [0, 500, "op:13", "op:14"]),
            ("A", [50, 600, 0, 200, 4, 15, "esc:16", "esc:17", "esc:17", "op:13", 0, 0, "op:21",
                   550, 100, 2, 14, "esc:16", "esc:17", "op:6", 700, "op:7", -550, -100, 2, 14, "esc:16", "esc:17", "op:6",
                   "op:9", "op:14"]),
        ])
        let f = try #require(t1_parse(clear, clear.count, bin, bin.count, tr, tr.count))
        defer { t1_free(f) }
        #expect(t1_masters(f) == 2)
        let a = outline(f, Array("A".utf8))
        #expect(abs(a.advance - 0.7) < 1e-9)
        #expect(abs(a.segs.map { $0.x }.max()! - 0.65) < 1e-9, "\(a.segs.map { $0.x })")
        // an instance: the family named for it, its FOND naming the font
        launchTestApp([SyntheticType1.fond(402, "%MBBTestMM_900", ps: "BBTestMM"),
                       SyntheticType1.fond(403, "BBTestMM", ps: "BBTestMM")])
        _ = initToolbox()
        guestStack()
        let lwfn = SyntheticType1.install(BlueBox.LaserWriterSetup.multipleMaster, psName: "BBTestMM")
        defer { try? FileManager.default.removeItem(atPath: lwfn) }
        var st = t1_style()
        #expect(t1_style_for(402, "%MBBTestMM_900", 0, &st))
        #expect(withUnsafeBytes(of: st.ps) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) } == "BBTestMM_900")
        #expect(st.instance && st.wv.0 == 0 && st.wv.1 == 1)
        t1_style_free(&st)
        #expect(t1_style_for(403, "BBTestMM", 0, &st))
        #expect(!st.instance && st.wv.0 == 0.5)
        t1_style_free(&st)
        tb_TextSize(20)
        let s = tb_NewPtr(8, false, true)
        guestPString("A", at: s)
        tb_TextFont(402)
        #expect(tb_StringWidth(s) == 16) // 800 units
        tb_TextFont(403)
        #expect(tb_StringWidth(s) == 14) // 700
    }

    /// The FOND's glyph-encoding subtable: its names for the Mac's
    /// characters (here A's glyph for the bullet, $A5) are used on the
    /// screen, in the host's drawing of the page and in the font
    /// LaserWriter 8 re-encodes for the job.
    @Test func fondGlyphEncoding() throws {
        #expect(machine_set_appletalk("local"))
        defer { machine_set_printer("panel"); var o = lw_options(); lw_job_set_options(&o); machine_set_print_handlers(nil, nil, nil) }
        let family = SyntheticType1.fond(404, "BB Encoded", ps: "BBTest", encoding: [(0xA5, "A")])
        launchTestApp([family])
        _ = initToolbox()
        guestStack()
        let lwfn = SyntheticType1.install(SyntheticType1.post, psName: "BBTest")
        defer { try? FileManager.default.removeItem(atPath: lwfn) }
        var st = t1_style()
        #expect(t1_style_for(404, "BB Encoded", 0, &st) && st.encoded)
        t1_style_free(&st)
        tb_TextFont(404)
        tb_TextSize(24)
        let s = tb_NewPtr(8, false, true)
        guestPString("\u{2022}", at: s)
        wr8(s, 1); wr8(s + 1, 0xA5)
        #expect(tb_StringWidth(s) == 14) // A's
        let folder = colorLaserWriter()
        defer { try? FileManager.default.removeItem(atPath: folder + "/Color LW PPD") }
        includeFonts()
        let dir = tempDir().path
        let h = tb_NewHandle(120, false, true)
        tb_PrintDefault(h)
        func draw(_ r: UInt32) {
            tb_TextFont(404)
            tb_TextSize(24)
            tb_MoveTo(20, 300)
            let t = tb_NewPtr(8, false, true)
            wr8(t, 1); wr8(t + 1, 0xA5)
            tb_DrawString(t)
        }
        lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/enc.ps")
        page({ draw($0) }, record: h)
        keep(dir + "/enc.ps")
        let ps = try String(contentsOfFile: dir + "/enc.ps", encoding: .isoLatin1)
        #expect(ps.contains("/BBTest findfont dup length dict begin") && ps.contains("/Encoding MacEncoding 256 array copy"))
        #expect(ps.contains("dup 165 /A put") && ps.contains("/BBTest-Mac404 exch definefont pop"))
        #expect(ps.contains("/BBTest-Mac404 24 F"))
        BlueBox.LaserWriterSetup.outlines = []
        machine_set_print_handlers({ job, _ in
            guard let j = job?.pointee else { return false }
            for p in 0..<Int(j.npages) {
                for k in 0..<Int(j.pages[p].nops) where j.pages[p].ops[k].kind == Int32(MACHINE_PRINT_TEXT) {
                    var op = j.pages[p].ops[k]
                    var segs: UnsafeMutablePointer<machine_path_seg>?
                    var adv = 0.0
                    let n = machine_print_text_outline(&op, &segs, &adv)
                    BlueBox.LaserWriterSetup.outlines.append((Int(n), adv, n > 0 ? segs!.pointee.x : 0))
                    machine_print_outline_free(segs)
                }
            }
            return true
        }, nil, nil)
        #expect(machine_set_printer("panel"))
        page({ draw($0) })
        #expect(BlueBox.LaserWriterSetup.outlines.count == 1)
        if let o = BlueBox.LaserWriterSetup.outlines.first {
            #expect(o.segs == 5 && abs(o.advance - 24 * 0.6) < 1e-6, "\(o)")
        }
    }
}
