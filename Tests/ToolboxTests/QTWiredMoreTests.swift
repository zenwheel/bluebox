import CCore
import Foundation
import Testing
import Toolbox

/// QuickTime 4 and 5's wired actions beyond sprites: strings and lists,
/// text tracks' actions and hypertext links, Flash tracks' frames and
/// variables.
extension BlueBox {
    @Suite struct QTWiredMore {
        private func b16(_ v: Int) -> [UInt8] { [UInt8(v >> 8 & 0xFF), UInt8(v & 0xFF)] }
        private func b32(_ v: Int) -> [UInt8] { (0..<4).map { UInt8(v >> (24 - 8 * $0) & 0xFF) } }
        private func t(_ s: String) -> [UInt8] { Array(s.utf8) }
        private func c(_ s: String) -> [UInt8] { Array(s.utf8) + [0] }
        private func float(_ v: Float) -> [UInt8] { b32(Int(v.bitPattern)) }
        private func qtAtom(_ type: [UInt8], _ id: Int, _ children: [[UInt8]]? = nil, data: [UInt8] = []) -> [UInt8] {
            let body = children?.flatMap { $0 } ?? data
            return b32(20 + body.count) + type + b32(id) + b16(0) + b16(children?.count ?? 0) + b32(0) + body
        }
        private func parm(_ i: Int, _ d: [UInt8]) -> [UInt8] {
            d.count > 8 && Array(d[4..<8]) == t("expr") ? qtAtom(t("parm"), i, [d]) : qtAtom(t("parm"), i, data: d)
        }
        private func action(_ id: Int, _ which: Int, _ params: [[UInt8]]) -> [UInt8] {
            qtAtom(t("actn"), id, [qtAtom(t("whic"), 1, data: b32(which))] + params.enumerated().map { parm($0.offset + 1, $0.element) })
        }
        /// An expression of one operand of a type with parameters.
        private func operand(_ type: Int, _ params: [[UInt8]]) -> [UInt8] {
            qtAtom(t("expr"), 1, [qtAtom(t("oprn"), 1, [qtAtom(b32(type), 1, params.enumerated().map { parm($0.offset + 1, $0.element) })])])
        }
        private func variable(_ id: Int) -> [UInt8] { operand(3079, [b32(id)]) }

        /// Run actions one after another on a track of a movie, its variables back.
        private func run(_ movie: Int32, track: Int32, _ actions: [[UInt8]]) -> [UInt32: Float] {
            let bytes = [UInt8](repeating: 0, count: 12) + qtAtom(t("sean"), 1, actions)
            let mv = qt_movie_model(UInt32(bitPattern: movie))
            var vars = [Float](repeating: 0, count: 32), ids = [UInt32](repeating: 0, count: 32)
            var n: Int32 = 0
            var at = 32
            for a in actions {
                _ = qt_wired_execute(mv, UInt32(bitPattern: movie), nil, track, bytes, UInt32(bytes.count), UInt32(at),
                                     &vars, &ids, &n, 32)
                at += a.count
            }
            return Dictionary(uniqueKeysWithValues: (0..<Int(n)).map { (ids[$0], vars[$0]) })
        }

        @Test func stringsAndLists() {
            qtMachine()
            let movie = tb_NewMovie(1)
            let track = tb_NewMovieTrack(movie, 100 << 16, 20 << 16, 0)
            _ = tb_NewTrackMedia(track, Int32(bitPattern: fourCC("text")), 600, 0, 0)
            let v = run(movie, track: 0, [
                action(1, 7171, [b32(1), c("abc")]),
                action(2, 7171, [b32(2), c("de")]),
                action(3, 7172, [b32(1), b32(2), b32(3)]),
                action(4, 7168, [b32(4), operand(10240, [variable(3)])]),             // StringLength("abcde")
                action(5, 7168, [b32(5), operand(10241, [variable(3), c("ABCDE"), [0]])]), // equal without case
                // a list: two items, the second's value set, XML pasted after them
                action(6, 13312, [c(""), b32(0), c("item")]),
                action(7, 13312, [c(""), b32(0), c("item")]),
                action(8, 13314, [c("item[2]"), c("42")]),
                action(9, 13315, [c("<?xml version=\"1.0\"?><a>1</a><b><c>7</c><c>8</c></b>"), c(""), b32(0)]),
                action(10, 7168, [b32(6), operand(7168, [c("")])]),                  // four elements
                action(11, 7168, [b32(7), operand(7170, [c("item[2]")])]),          // 42
                action(12, 7168, [b32(8), operand(7170, [c("b.c[2]")])]),           // 8
                action(13, 7168, [b32(9), operand(7168, [c("b")])]),                // two under b
                action(14, 13313, [c(""), b32(1), b32(2)]),                         // the items gone
                action(15, 7168, [b32(10), operand(7168, [c("")])]),
                action(16, 7171, [b32(11), operand(7171, [c("a")])]),               // the XML of a
                action(17, 7168, [b32(12), operand(10240, [variable(11)])]),        // "<a>1</a>": 8
                action(18, 7171, [b32(13), operand(10242, [c("hello"), b32(2), b32(3)])]), // "ell"
                action(19, 7168, [b32(14), operand(10240, [variable(13)])]),
            ])
            #expect(v[4] == 5 && v[5] == 1)
            #expect(v[6] == 4 && v[7] == 42 && v[8] == 8 && v[9] == 2 && v[10] == 2)
            #expect(v[12] == 8 && v[14] == 3)
            tb_DisposeMovie(UInt32(bitPattern: movie))
        }

        @Test func textTrackActions() {
            qtMachine()
            let movie = tb_NewMovie(1)
            let track = tb_NewMovieTrack(movie, 100 << 16, 20 << 16, 0)
            let media = tb_NewTrackMedia(track, Int32(bitPattern: fourCC("text")), 600, 0, 0)
            let mh = UInt32(bitPattern: tb_GetMediaHandler(media))
            let text = tb_NewPtr(16, false, true)
            gput(text, t("Hello world"), 11)
            #expect(qtCall("TextMediaAddTextSample", [mh, text, 11, 0, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 600, 0]) == 0)
            #expect(tb_InsertMediaIntoTrack(track, 0, 0, 600, 0x10000) == 0)
            let v = run(movie, track: 0, [
                action(1, 12288, [c("big "), b32(6), b32(6)]),        // PasteText
                action(2, 7168, [b32(1), operand(6152, [])]),         // its length
                action(3, 12293, [b32(2), b32(5)]),                  // SetSelection
                action(4, 7168, [b32(2), operand(6147, [])]),
                action(5, 12310, [b16(1)]),                           // SetEditable
                action(6, 7168, [b32(3), operand(6144, [])]),
                action(7, 12305, [b32(0), [5] + t("WORLD"), b32(0) + b16(0xFFFF) + b16(0) + b16(0)]), // FindText
                action(8, 7168, [b32(4), operand(6146, [])]),
                action(9, 7171, [b32(5), operand(6145, [])]),         // CopyText
                action(10, 7168, [b32(6), operand(10240, [variable(5)])]),
            ])
            #expect(v[1] == 15 && v[2] == 5 && v[3] == 1 && v[4] == 10 && v[6] == 15)
            let h = tb_NewHandle(0, false, false)
            #expect(qtCall("TextMediaGetTextProperty", [mh, 0, 1, h, 4]) == 0)
            var got = [UInt8](repeating: 0, count: Int(tb_GetHandleSize(h)))
            gget(&got, rd32(h), UInt32(got.count))
            #expect(String(decoding: got, as: UTF8.self) == "Hello big world")
            tb_DisposeMovie(UInt32(bitPattern: movie))
        }

        /// A text sample's hypertext link: a click in its range runs its
        /// handler, one outside doesn't; its face changes through the text
        /// media's hypertext property.
        @Test func hypertextLinks() throws {
            qtMachine()
            let link = qtAtom(t("wtxt"), 1, [qtAtom(t("strt"), 1, data: b32(0)), qtAtom(t("end "), 1, data: b32(5)),
                                             qtAtom(t("evnt"), Int(fourCC("clik")), [action(1, 7168, [b32(9), float(1)])])])
            let htxt = [UInt8](repeating: 0, count: 12) + qtAtom(t("sean"), 1, [link])
            let sample = b16(16) + t("Click here, then") + b32(8 + htxt.count) + t("htxt") + htxt
            var desc = b32(59) + t("text") + [UInt8](repeating: 0, count: 6) + b16(1)
            desc += b32(0) + b32(0) + b16(0xFFFF) + b16(0xFFFF) + b16(0xFFFF) + b16(0) + b16(0) + b16(20) + b16(200)
            desc += b32(0) + b16(16) + b16(12) + b16(0) + [0, 0] + b16(12) + b16(0) + b16(0) + b16(0) + [0]
            var tkhd = [UInt8](repeating: 0, count: 4) + b32(0) + b32(0) + b32(1) + [UInt8](repeating: 0, count: 16)
                + b16(0) + b16(0) + b16(0) + b16(0)
            tkhd += b32(0x10000) + b32(0) + b32(0) + b32(0) + b32(0x10000) + b32(0) + b32(0) + b32(0) + b32(0x4000_0000)
                + b32(200 << 16) + b32(20 << 16)
            tkhd[3] = 1
            func atom(_ ty: String, _ body: [UInt8]) -> [UInt8] { b32(body.count + 8) + t(ty) + body }
            let stbl = atom("stsd", b32(0) + b32(1) + desc) + atom("stts", b32(0) + b32(1) + b32(1) + b32(600))
                + atom("stsc", b32(0) + b32(1) + b32(1) + b32(1) + b32(1)) + atom("stsz", b32(0) + b32(0) + b32(1) + b32(sample.count))
                + atom("stco", b32(0) + b32(1) + b32(0))
            let trak = atom("trak", atom("tkhd", tkhd) + atom("mdia", atom("mdhd", b32(0) + b32(0) + b32(0) + b32(600) + b32(600) + b32(0))
                + atom("hdlr", b32(0) + t("mhlr") + t("text") + [UInt8](repeating: 0, count: 13)) + atom("minf", atom("stbl", stbl))))
            let moov = atom("moov", atom("mvhd", b32(0) + b32(0) + b32(0) + b32(600) + b32(600) + [UInt8](repeating: 0, count: 80)) + trak)
            let url = testTempRoot.appendingPathComponent("bluebox-htxt-\(UUID().uuidString).mov")
            try Data(sample).write(to: url)
            defer { try? FileManager.default.removeItem(at: url) }
            let p = try #require(moov.withUnsafeBufferPointer { qt_native_open($0.baseAddress, UInt32($0.count), url.path, 600, nil, 0) })
            defer { qt_native_close(p) }
            var serial: UInt32 = 0, w: Int32 = 0, h: Int32 = 0
            var rgba: UnsafeMutablePointer<UInt8>?
            defer { bb_free(rgba) }
            #expect(qt_native_frame(p, 10, &serial, &rgba, &w, &h))
            let mv = try #require(moov.withUnsafeBufferPointer { qtm_parse($0.baseAddress, UInt32($0.count)) })
            defer { qtm_free(mv) }
            let box = qrect(top: 0, left: 0, bottom: 20, right: 200)
            #expect(qt_wired_click(mv, 0, p, box, 6, 8))     // on "Click"
            #expect(!qt_wired_click(mv, 0, p, box, 150, 8))  // past the link
        }

        /// A Flash track's frames and labels map to the movie's time, and its
        /// variables keep what wired actions set.
        @Test func flashTrackFramesAndVariables() {
            qtMachine()
            let movie = tb_NewMovie(1)
            let track = tb_NewMovieTrack(movie, 100 << 16, 100 << 16, 0)
            let media = tb_NewTrackMedia(track, Int32(bitPattern: fourCC("flsh")), 600, 0, 0)
            // an SWF of 12 frames a second, three frames, the second labelled "two"
            func tag(_ code: Int, _ body: [UInt8]) -> [UInt8] {
                let v = code << 6 | body.count
                return [UInt8(v & 0xFF), UInt8(v >> 8)] + body
            }
            var swf = t("FWS") + [5] + [0, 0, 0, 0] + [0x08, 0x00] + [0, 12] + [3, 0]
            swf += tag(1, []) + tag(43, c("two")) + tag(1, []) + tag(1, []) + tag(0, [])
            let n = swf.count
            swf[4] = UInt8(n & 0xFF); swf[5] = UInt8(n >> 8)
            let h = tb_NewHandle(Int32(n), false, false)
            gput(rd32(h), swf, UInt32(n))
            let desc = tb_NewHandle(16, false, true)
            wr32(rd32(desc), 16); wr32(rd32(desc) + 4, fourCC("flsh"))
            #expect(tb_BeginMediaEdits(media) == 0)
            #expect(tb_AddMediaSample(media, Int32(bitPattern: h), 0, Int32(n), 150, Int32(bitPattern: desc), 1, 0, 0) == 0)
            #expect(tb_EndMediaEdits(media) == 0)
            #expect(tb_InsertMediaIntoTrack(track, 0, 0, 150, 0x10000) == 0)
            let mh = UInt32(bitPattern: tb_GetMediaHandler(media))
            let out = tb_NewPtr(4, false, true)
            #expect(qtCall("FlashMediaFrameNumberToMovieTime", [mh, 3, out]) == 0 && rd32(out) == 100) // 2/12 s of 600
            let label = tb_NewPtr(8, false, true)
            gput(label, c("two"), 4)
            #expect(qtCall("FlashMediaFrameLabelToMovieTime", [mh, label, out]) == 0 && rd32(out) == 50)
            // wired: go to the label, set a variable, read it back
            let v = run(movie, track: 0, [
                action(1, 10244, [c("two")]),
                action(2, 10245, [c("/"), c("score"), c("17"), [0]]),
                action(3, 7168, [b32(1), operand(9216, [c("/"), c("score")])]),
            ])
            #expect(abs(tb_GetMovieTime(movie, 0) - 50) <= 1)
            #expect(v[1] == 17)
            tb_DisposeMovie(UInt32(bitPattern: movie))
        }
    }
}
