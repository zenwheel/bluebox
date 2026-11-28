import Testing
import Toolbox

/// The rest of the Image Compression Manager (qt_icm_more.c): description
/// extensions, similarity, converting and trimming, transcoders,
/// thumbnails, effects from data sources, pixel formats and matrices.
extension BlueBox {
    @Suite struct QTICMMore {
        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(v)) }
            return p
        }

        /// A w by h 32-bit 'raw ' image of one colour (ARGB), its description handle and data.
        func raw(_ w: Int, _ h: Int, _ argb: UInt32) -> (desc: UInt32, data: UInt32) {
            let hd = tb_NewHandle(86, false, true)
            let p = rd32(hd)
            for i in 0..<86 { wr8(p + UInt32(i), 0) }
            wr32(p, 86)
            wr32(p + 4, fourCC("raw "))
            wr16(p + 32, UInt16(w))
            wr16(p + 34, UInt16(h))
            wr32(p + 44, UInt32(w * h * 4))
            wr16(p + 82, 32)
            wr16(p + 84, 0xFFFF)
            let data = tb_NewPtr(Int32(w * h * 4), false, true)
            for i in 0..<(w * h) { wr32(data + UInt32(i * 4), argb) }
            return (hd, data)
        }

        func machine() {
            launchTestApp()
            _ = initToolbox()
            _ = tb_EnterMovies()
        }

        @Test func descriptionExtensions() {
            machine()
            let img = raw(2, 2, 0xFF00_0000)
            let d = Int32(bitPattern: img.desc)
            let ext = tb_NewHandle(3, false, true)
            for i in 0..<3 { wr8(rd32(ext) + UInt32(i), UInt8(i + 1)) }
            #expect(tb_AddImageDescriptionExtension(d, Int32(bitPattern: ext), Int32(bitPattern: fourCC("abcd"))) == 0)
            #expect(tb_AddImageDescriptionExtension(d, Int32(bitPattern: ext), Int32(bitPattern: fourCC("wxyz"))) == 0)
            #expect(rd32(rd32(img.desc)) == 86 + 11 * 2)
            let n = tb_NewPtr(4, false, true)
            #expect(tb_CountImageDescriptionExtensionType(d, Int32(bitPattern: fourCC("abcd")), n) == 0 && rd32(n) == 1)
            #expect(tb_CountImageDescriptionExtensionType(d, 0, n) == 0 && rd32(n) == 2)
            let t = tb_NewPtr(4, false, true)
            #expect(tb_GetNextImageDescriptionExtensionType(d, t) == 0 && rd32(t) == fourCC("abcd"))
            #expect(tb_GetNextImageDescriptionExtensionType(d, t) == 0 && rd32(t) == fourCC("wxyz"))
            let out = tb_NewPtr(4, false, true)
            #expect(tb_GetImageDescriptionExtension(d, out, Int32(bitPattern: fourCC("wxyz")), 1) == 0)
            #expect(tb_GetHandleSize(rd32(out)) == 3 && rd8(rd32(rd32(out)) + 2) == 3)
            #expect(tb_RemoveImageDescriptionExtension(d, Int32(bitPattern: fourCC("abcd")), 1) == 0)
            #expect(tb_CountImageDescriptionExtensionType(d, 0, n) == 0 && rd32(n) == 1)
            #expect(tb_GetImageDescriptionExtension(d, out, Int32(bitPattern: fourCC("abcd")), 1) == -8971)
            // a colour table in front of the extensions, which stay
            let ct = tb_NewHandle(8 + 2 * 8, false, true)
            wr16(rd32(ct) + 6, 1)
            #expect(tb_SetImageDescriptionCTable(d, Int32(bitPattern: ct)) == 0)
            wr16(rd32(img.desc) + 82, 1)
            #expect(rd16(rd32(img.desc) + 84) == 0 && rd32(rd32(img.desc)) == 86 + 24 + 11)
            #expect(tb_GetImageDescriptionExtension(d, out, Int32(bitPattern: fourCC("wxyz")), 1) == 0)
        }

        @Test func convertTrimAndCompare() {
            machine()
            let img = raw(4, 4, 0xFF00_80FF)
            // to Animation and back
            let rleDesc = tb_NewHandle(0, false, false)
            let rleData = tb_NewPtr(1024, false, true)
            #expect(tb_ConvertImage(Int32(bitPattern: img.desc), Int32(bitPattern: img.data), 32, 0, 0, 0x200,
                                    Int32(bitPattern: fourCC("rle ")), 0, Int32(bitPattern: rleDesc),
                                    Int32(bitPattern: rleData)) == 0)
            #expect(rd32(rd32(rleDesc) + 4) == fourCC("rle "))
            // the same picture: similar through and through
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 4, 4), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            let c = tb_NewPtr(6, false, true)
            wr16(c, 0); wr16(c + 2, 0x8080); wr16(c + 4, 0xFFFF)
            tb_RGBForeColor(c)
            tb_PaintRect(rect(0, 0, 4, 4))
            let sim = tb_NewPtr(4, false, true)
            #expect(tb_GetSimilarity(Int32(bitPattern: tb_GetGWorldPixMap(rd32(gw))), 0, Int32(bitPattern: rleDesc),
                                     Int32(bitPattern: rleData), sim) == 0)
            #expect(rd32(sim) > 0xFC00)
            // trimmed to the middle 2x2
            let trim = rect(1, 1, 3, 3)
            let out = tb_NewPtr(1024, false, true)
            #expect(tb_TrimImage(Int32(bitPattern: img.desc), Int32(bitPattern: img.data), 64, 0,
                                 Int32(bitPattern: out), 1024, 0, trim, 0) == 0)
            #expect(rd16(rd32(img.desc) + 32) == 2 && rd16(rd32(img.desc) + 34) == 2)
            #expect(rd32(out) & 0xFF_FFFF == 0x0080FF)
            tb_DisposeGWorld(rd32(gw))
        }

        @Test func transcodersAndThumbnails() {
            machine()
            let img = raw(8, 4, 0xFFFF_0000)
            let its = tb_NewPtr(4, false, true), dd = tb_NewPtr(4, false, true)
            #expect(tb_ImageTranscodeSequenceBegin(its, Int32(bitPattern: img.desc), Int32(bitPattern: fourCC("rle ")),
                                                   dd, 0, 0) == 0)
            let data = tb_NewPtr(4, false, true), size = tb_NewPtr(4, false, true)
            #expect(tb_ImageTranscodeFrame(Int32(bitPattern: rd32(its)), img.data, 128, data, size) == 0)
            #expect(rd32(size) > 0 && rd32(rd32(rd32(dd)) + 4) == fourCC("rle "))
            #expect(tb_ImageTranscodeDisposeFrameData(Int32(bitPattern: rd32(its)), rd32(data)) == 0)
            #expect(tb_ImageTranscodeSequenceEnd(Int32(bitPattern: rd32(its))) == 0)
            // a thumbnail keeps the shape: 80 by 40
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 4, 8), 0, 0, 0) == 0)
            let thumb = tb_NewHandle(0, false, false)
            #expect(tb_MakeThumbnailFromPixMap(Int32(bitPattern: tb_GetGWorldPixMap(rd32(gw))), 0, 32,
                                               Int32(bitPattern: thumb), 0) == 0)
            let frame = rd32(thumb) + 2
            #expect(rd16(frame + 6) - rd16(frame + 2) == 80 && rd16(frame + 4) - rd16(frame) == 40)
            tb_DisposeGWorld(rd32(gw))
        }

        /// A cross fade half way between red and blue, from two data sources.
        @Test func crossFadeFromSources() {
            machine()
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 4, 4), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            let ed = tb_NewPtr(4, false, true)
            #expect(tb_MakeImageDescriptionForEffect(Int32(bitPattern: fourCC("dslv")), ed) == 0)
            let seq = tb_NewPtr(4, false, true)
            #expect(tb_DecompressSequenceBegin(seq, Int32(bitPattern: rd32(ed)), Int32(bitPattern: rd32(gw)), 0, 0,
                                               0, 0, 0, 0, 0, 0) == 0)
            let s = Int32(bitPattern: rd32(seq))
            let a = raw(4, 4, 0xFFFF_0000), b = raw(4, 4, 0xFF00_00FF)
            let src = tb_NewPtr(8, false, true)
            #expect(tb_CDSequenceNewDataSource(s, src, Int32(bitPattern: fourCC("srcA")), 1, Int32(bitPattern: a.desc), 0, 0) == 0)
            #expect(tb_CDSequenceNewDataSource(s, src + 4, Int32(bitPattern: fourCC("srcB")), 1, Int32(bitPattern: b.desc), 0, 0) == 0)
            #expect(tb_CDSequenceSetSourceData(Int32(bitPattern: rd32(src)), a.data, 64) == 0)
            #expect(tb_CDSequenceSetSourceData(Int32(bitPattern: rd32(src + 4)), b.data, 64) == 0)
            let found = tb_NewPtr(4, false, true)
            #expect(tb_CDSequenceGetDataSource(s, found, Int32(bitPattern: fourCC("srcB")), 1) == 0 && rd32(found) == rd32(src + 4))
            // ICMFrameTimeRecord: value 50 of a virtual 0..100
            let ft = tb_NewPtr(48, false, true)
            wr32(ft + 4, 50); wr32(ft + 8, 600); wr32(ft + 20, 48); wr32(ft + 44, 100)
            let params = tb_NewPtr(16, false, true)
            #expect(tb_DecompressSequenceFrameWhen(s, Int32(bitPattern: params), 16, 0, 0, 0, ft) == 0)
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(1, 1, c)
            #expect(abs(Int(rd16(c) >> 8) - 128) < 3 && rd16(c + 2) >> 8 == 0 && abs(Int(rd16(c + 4) >> 8) - 128) < 3)
            #expect(tb_CDSequenceEnd(s) == 0)
            #expect(tb_CDSequenceGetDataSource(s, found, Int32(bitPattern: fourCC("srcA")), 1) != 0) // gone with it
            // the list of effects
            let list = tb_NewPtr(4, false, true)
            #expect(tb_QTGetEffectsList(list, 2, 2, 0) == 0)
            let n = qtCall("QTCountChildrenOfType", [rd32(list), 0, fourCC("type")])
            #expect(n == 13)
            tb_DisposeGWorld(rd32(gw))
        }

        /// One effect frame at t of 100 into a 4 by 4 GWorld, from these sources; the pixel at (1, 1).
        func effectFrame(_ type: String, _ t: Int, _ sources: [(String, UInt32)], params: [UInt8] = []) -> (Int, Int, Int) {
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 4, 4), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            let ed = tb_NewPtr(4, false, true)
            #expect(tb_MakeImageDescriptionForEffect(Int32(bitPattern: fourCC(type)), ed) == 0)
            wr16(rd32(rd32(ed)) + 32, 4); wr16(rd32(rd32(ed)) + 34, 4)
            let seq = tb_NewPtr(4, false, true)
            #expect(tb_DecompressSequenceBegin(seq, Int32(bitPattern: rd32(ed)), Int32(bitPattern: rd32(gw)), 0, 0,
                                               0, 0, 0, 0, 0, 0) == 0)
            let s = Int32(bitPattern: rd32(seq))
            for (name, argb) in sources {
                let img = raw(4, 4, argb), src = tb_NewPtr(4, false, true)
                #expect(tb_CDSequenceNewDataSource(s, src, Int32(bitPattern: fourCC(name)), 1, Int32(bitPattern: img.desc), 0, 0) == 0)
                #expect(tb_CDSequenceSetSourceData(Int32(bitPattern: rd32(src)), img.data, 64) == 0)
            }
            let ft = tb_NewPtr(48, false, true)
            wr32(ft + 4, UInt32(t)); wr32(ft + 8, 600); wr32(ft + 20, 48); wr32(ft + 44, 100)
            let p = tb_NewPtr(Int32(max(params.count, 16)), false, true)
            for (i, b) in params.enumerated() { wr8(p + UInt32(i), b) }
            #expect(tb_DecompressSequenceFrameWhen(s, Int32(bitPattern: p), Int32(max(params.count, 16)), 0, 0, 0, ft) == 0)
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(1, 1, c)
            _ = tb_CDSequenceEnd(s)
            tb_DisposeGWorld(rd32(gw))
            return (Int(rd16(c) >> 8), Int(rd16(c + 2) >> 8), Int(rd16(c + 4) >> 8))
        }

        /// The effects QuickTime 3 added beyond the wipes and filters, and
        /// the effects as 'eff ' components.
        @Test func generatorsKeysAndWipes() {
            machine()
            let red: UInt32 = 0xFFFF_0000, blue: UInt32 = 0xFF00_00FF
            // chroma key: A's blue (the default key) shows B
            #expect(effectFrame("ckey", 50, [("srcA", blue), ("srcB", red)]) == (255, 0, 0))
            #expect(effectFrame("ckey", 50, [("srcA", red), ("srcB", blue)]) == (255, 0, 0))
            // implode: all B at the end, all A at the start
            #expect(effectFrame("mplo", 100, [("srcA", red), ("srcB", blue)]) == (0, 0, 255))
            #expect(effectFrame("mplo", 0, [("srcA", red), ("srcB", blue)]) == (255, 0, 0))
            #expect(effectFrame("xplo", 100, [("srcA", red), ("srcB", blue)]) == (0, 0, 255))
            // the gradient wipe goes left to right: half way, the left column is B
            #expect(effectFrame("matt", 50, [("srcA", red), ("srcB", blue)]) == (0, 0, 255))
            #expect(effectFrame("matt", 0, [("srcA", red), ("srcB", blue)]) == (255, 0, 0))
            // a ripple of one colour is that colour
            #expect(effectFrame("ripl", 30, [("srcA", red)]) == (255, 0, 0))
            // the generators need no source: clouds are bluish, fire warm or black
            let sky = effectFrame("clou", 10, [])
            #expect(sky.2 >= sky.0 && sky.2 > 200)
            let fire = effectFrame("fire", 10, [])
            #expect(fire.0 >= fire.1 && fire.1 >= fire.2)
            // the components
            let eff = components_find_next(0, fourCC("eff "), fourCC("fire"), 0)
            #expect(eff != 0 && components_find_next(0, fourCC("eff "), fourCC("dslv"), 0) != 0)
            let ci = components_open(eff)
            let info = tb_NewPtr(72, false, true)
            #expect(qtCall("ImageCodecGetCodecInfo", [ci, info]) == 0 && pstring(at: info) == "Fire")
            let plist = tb_NewPtr(4, false, true)
            #expect(qtCall("ImageCodecGetParameterList", [ci, plist]) == 0 && rd32(plist) != 0)
            components_close(ci)
        }

        @Test func pixelFormatsAndMatrices() {
            machine()
            let info = tb_NewPtr(40, false, true)
            wr32(info, 40)
            #expect(tb_ICMGetPixelFormatInfo(32, Int32(bitPattern: info)) == 0 && rd16(info + 8) == 32)
            #expect(tb_ICMGetPixelFormatInfo(Int32(bitPattern: fourCC("2vuy")), Int32(bitPattern: info)) == 0 && rd16(info + 8) == 16)
            #expect(tb_ICMGetPixelFormatInfo(Int32(bitPattern: fourCC("what")), Int32(bitPattern: info)) != 0)
            wr16(info + 8, 12)
            #expect(tb_ICMSetPixelFormatInfo(Int32(bitPattern: fourCC("what")), Int32(bitPattern: info)) == 0)
            wr16(info + 8, 0)
            #expect(tb_ICMGetPixelFormatInfo(Int32(bitPattern: fourCC("what")), Int32(bitPattern: info)) == 0 && rd16(info + 8) == 12)
            // the unit square to a 2x scaled, translated one
            func quad(_ pts: [(Int, Int)]) -> UInt32 {
                let p = tb_NewPtr(32, false, true)
                for (i, (x, y)) in pts.enumerated() { wr32(p + UInt32(i * 8), UInt32(x << 16)); wr32(p + UInt32(i * 8 + 4), UInt32(y << 16)) }
                return p
            }
            let m = tb_NewPtr(36, false, true)
            #expect(tb_QuadToQuadMatrix(quad([(0, 0), (1, 0), (1, 1), (0, 1)]), quad([(10, 20), (12, 20), (12, 22), (10, 22)]), m) == 0)
            #expect(rd32(m) == 2 << 16 && rd32(m + 16) == 2 << 16 && rd32(m + 24) == 10 << 16 && rd32(m + 28) == 20 << 16)
            #expect(rd32(m + 32) == 0x4000_0000 && rd32(m + 8) == 0)
            // a region moved by a matrix
            let rgn = tb_NewRgn()
            tb_RectRgn(rgn, rect(0, 0, 10, 10))
            let t = tb_NewPtr(36, false, true)
            wr32(t, 0x10000); wr32(t + 16, 0x10000); wr32(t + 24, 5 << 16); wr32(t + 28, 7 << 16); wr32(t + 32, 0x4000_0000)
            #expect(tb_TransformRgn(Int32(bitPattern: t), Int32(bitPattern: rgn)) == 0)
            #expect(rd16(rd32(rgn) + 2) == 7 && rd16(rd32(rgn) + 4) == 5)
        }

        /// The standard parameter dialog: the effects as choices, the one
        /// chosen given back in the parameters' 'what' atom.
        @Test func standardParameterDialog() {
            machine()
            let list = tb_NewPtr(4, false, true)
            #expect(tb_QTGetEffectsList(list, 2, 2, 0) == 0)
            let params = tb_NewPtr(4, false, true)
            #expect(tb_QTNewAtomContainer(params) == 0)
            let dlg = tb_NewPtr(4, false, true)
            #expect(tb_QTCreateStandardParameterDialog(Int32(bitPattern: rd32(list)), Int32(bitPattern: rd32(params)), 0, dlg) == 0)
            #expect(rd32(dlg) != 0 && tb_FrontWindow() == rd32(dlg))
            let d = Int32(bitPattern: rd32(dlg))
            #expect(tb_QTStandardParameterDialogDoAction(d, 1, 0) == 0)
            let what = tb_QTFindChildByID(Int32(bitPattern: rd32(params)), 0, Int32(bitPattern: fourCC("what")), 1, 0)
            #expect(what != 0)
            let v = tb_NewPtr(8, false, true)
            #expect(tb_QTCopyAtomDataToPtr(Int32(bitPattern: rd32(params)), what, 1, 4, v, v + 4) == 0 && rd32(v) == fourCC("dslv"))
            #expect(tb_QTDismissStandardParameterDialog(d) == 0)
            #expect(tb_QTDismissStandardParameterDialog(d) != 0)
        }

        private func atomBytes(_ type: String, _ id: Int, _ children: [[UInt8]]? = nil, data: [UInt8] = []) -> [UInt8] {
            let body = children?.flatMap { $0 } ?? data
            return be32(UInt32(20 + body.count)) + Array(type.utf8) + be32(UInt32(id)) + be16(0)
                + be16(children?.count ?? 0) + be32(0) + body
        }
        private func params(_ kids: [[UInt8]]) -> [UInt8] { [UInt8](repeating: 0, count: 12) + atomBytes("sean", 1, kids) }

        /// Effects' parameter descriptions: an 'atms' resource as an atom
        /// container (a tween in a default among them), ours as components
        /// give them, and the parameters' values, a tween's taken at the
        /// point the effect has reached.
        @Test func parameterDescriptionsAndValues() throws {
            machine()
            // an 'atms' of two atoms: 'type' with four items, 'dflt' with a tween in it
            func item(_ t: String, _ v: String) -> [UInt8] { Array(t.utf8) + [UInt8(v.utf8.count)] + Array(v.utf8) }
            let r = be32(2) + Array("type".utf8) + be32(3) + be32(0) + be32(4) + item("osty", "CtrX") + item("long", "3")
                + item("long", "0") + item("str ", "Center X")
                + Array("dflt".utf8) + be32(3) + be32(2) + be32(0)
                + Array("twnt".utf8) + be32(1) + be32(0) + be32(1) + item("long", "11")
                + Array("data".utf8) + be32(1) + be32(0) + be32(2) + item("doub", "1.0") + item("doub", "2.5")
            var n = 0
            let c = try #require(r.withUnsafeBufferPointer { qt_atms_container($0.baseAddress, $0.count, &n) })
            defer { bb_free(c) }
            let bytes = Array(UnsafeBufferPointer(start: c, count: n))
            let type = qta_find(c, n, 0, fourCC("type"), 3)
            var len: UInt32 = 0
            let td = try #require(qta_data(c, n, type, &len))
            #expect(len == 4 + 4 + 4 + 9 && td[0] == UInt8(ascii: "C") && td[12] == 8 && td[13] == UInt8(ascii: "C"))
            let dflt = qta_find(c, n, 0, fourCC("dflt"), 3)
            #expect(qta_count(c, n, dflt, 0) == 2)
            // the tween, half way: 1.75
            #expect(abs(qt_effect_number(c, n, fourCC("dflt"), 0.5, 0, false) - 1.75) < 1e-9)
            #expect(bytes.count == n)
            // fire's description, from its component
            let eff = components_find_next(0, fourCC("eff "), fourCC("fire"), 0)
            let ci = components_open(eff)
            let out = tb_NewPtr(4, false, true)
            #expect(qtCall("ImageCodecGetParameterList", [ci, out]) == 0)
            let h = rd32(out)
            let size = Int(tb_GetHandleSize(h))
            var d = [UInt8](repeating: 0, count: size)
            gget(&d, rd32(h), UInt32(size))
            let what = qta_find(d, size, 0, fourCC("what"), 1)
            #expect(Array(UnsafeBufferPointer(start: qta_data(d, size, what, &len), count: 4)) == Array("fire".utf8))
            #expect(qta_count(d, size, 0, fourCC("type")) == 5)
            #expect(qtCall("ImageCodecGetParameterListHandle", [ci, out]) == 0 && tb_GetHandleSize(rd32(out)) > 100)
            components_close(ci)
            // values: a long, a colour, and a long tweened 0 to 100
            let ps = params([atomBytes("sprd", 1, data: be32(200)), atomBytes("colr", 1, data: be16(0xFFFF) + be16(0) + be16(0)),
                             atomBytes("solr", 1, [atomBytes("twnt", 1, data: be32(2)), atomBytes("data", 1, data: be32(0) + be32(100))])])
            #expect(qt_effect_number(ps, ps.count, fourCC("sprd"), 0, 0, false) == 200)
            #expect(qt_effect_number(ps, ps.count, fourCC("solr"), 0.25, 0, false) == 25)
            #expect(qt_effect_number(ps, ps.count, fourCC("none"), 0.25, 7, false) == 7)
            var rgb: [UInt16] = [0, 0, 0]
            #expect(qt_effect_color(ps, ps.count, fourCC("colr"), 0, &rgb) && rgb == [0xFFFF, 0, 0])
            // parameters change what an effect draws: a red key shows B over A's red
            let red: UInt32 = 0xFFFF_0000, green: UInt32 = 0xFF00_FF00
            #expect(effectFrame("ckey", 50, [("srcA", red), ("srcB", green)], params: ps) == (0, 255, 0))
            #expect(effectFrame("ckey", 50, [("srcA", red), ("srcB", green)]) == (255, 0, 0))
            // a wipe from top to bottom: half way, the top rows are B
            let down = params([atomBytes("wpID", 1, data: be32(2))])
            #expect(effectFrame("smpt", 50, [("srcA", red), ("srcB", green)], params: down) == (0, 255, 0))
            // brightness down
            let dim = params([atomBytes("brig", 1, data: be32(UInt32(bitPattern: -100)))])
            #expect(effectFrame("brco", 50, [("srcA", 0xFFFF_FFFF)], params: dim) == (155, 155, 155))
        }

        /// The travelling matte: B where the matte (srcC) is white, A where it is black.
        @Test func travellingMatte() {
            machine()
            let red: UInt32 = 0xFFFF_0000, blue: UInt32 = 0xFF00_00FF
            #expect(effectFrame("trav", 50, [("srcA", red), ("srcB", blue), ("srcC", 0xFFFF_FFFF)]) == (0, 0, 255))
            #expect(effectFrame("trav", 50, [("srcA", red), ("srcB", blue), ("srcC", 0xFF00_0000)]) == (255, 0, 0))
            let grey = effectFrame("trav", 50, [("srcA", red), ("srcB", blue), ("srcC", 0xFF80_8080)])
            #expect(abs(grey.0 - 127) < 3 && abs(grey.2 - 128) < 3)
            let list = tb_NewPtr(4, false, true)
            #expect(tb_QTGetEffectsList(list, 3, 3, 0) == 0)
            #expect(qtCall("QTCountChildrenOfType", [rd32(list), 0, fourCC("type")]) == 1)
        }

        /// The dialog shows the chosen effect's parameters and gives back
        /// what was typed: fire alone, its spread rate changed.
        @Test func parameterDialogEditsParameters() {
            machine()
            let list = tb_NewPtr(4, false, true), params = tb_NewPtr(4, false, true)
            #expect(tb_QTNewAtomContainer(list) == 0 && tb_QTNewAtomContainer(params) == 0)
            let t = tb_NewPtr(4, false, true)
            wr32(t, fourCC("fire"))
            #expect(tb_QTInsertChild(Int32(bitPattern: rd32(list)), 0, Int32(bitPattern: fourCC("type")), 1, 0, 4, t, 0) == 0)
            let dlg = tb_NewPtr(4, false, true)
            #expect(tb_QTCreateStandardParameterDialog(Int32(bitPattern: rd32(list)), Int32(bitPattern: rd32(params)), 0, dlg) == 0)
            let d = rd32(dlg)
            #expect(tb_CountDITL(d) == 3 + 10) // OK, Cancel, the title; five parameters, a label and a field each
            // the first parameter's field: "Spread Rate", 128 by default; typed over with 200
            let it = tb_NewPtr(16, false, true), s = tb_NewPtr(256, false, true)
            tb_GetDialogItem(d, 5, it, it + 4, it + 8)
            tb_GetDialogItemText(rd32(it + 4), s)
            #expect(pstring(at: s) == "128")
            wr8(s, 3); wr8(s + 1, UInt8(ascii: "2")); wr8(s + 2, UInt8(ascii: "0")); wr8(s + 3, UInt8(ascii: "0"))
            tb_SetDialogItemText(rd32(it + 4), s)
            #expect(tb_QTStandardParameterDialogDoAction(Int32(bitPattern: d), 1, 0) == 0)
            let p = Int32(bitPattern: rd32(params))
            let sprd = tb_QTFindChildByID(p, 0, Int32(bitPattern: fourCC("sprd")), 1, 0)
            let v = tb_NewPtr(8, false, true)
            #expect(sprd != 0 && tb_QTCopyAtomDataToPtr(p, sprd, 1, 4, v, v + 4) == 0 && rd32(v) == 200)
            let rotc = tb_QTFindChildByID(p, 0, Int32(bitPattern: fourCC("rotc")), 5, 0)
            #expect(rotc != 0 && tb_QTCopyAtomDataToPtr(p, rotc, 1, 8, v, v + 4) == 0 && rd32(v + 4) == 8)
            #expect(tb_QTDismissStandardParameterDialog(Int32(bitPattern: d)) == 0)
        }
    }
}
