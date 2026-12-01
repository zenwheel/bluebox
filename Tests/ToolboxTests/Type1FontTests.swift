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
}
