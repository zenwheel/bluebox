import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

/// QuickTime 4 and 5's Flash media handler's own drawing and ActionScript
/// (qt_flash.c), Flash tracks and child movies played by our decoders, the
/// controller's services to custom action handlers, and third-party
/// effects registered from the Extensions folder.
private var openedHandlers = 0

extension BlueBox {
    @Suite(.serialized) struct QTFlash {
        // ---- SWF writing ----

        private struct Bits {
            var bytes: [UInt8] = []
            var bit = 0
            mutating func put(_ v: Int, _ n: Int) {
                for i in stride(from: n - 1, through: 0, by: -1) {
                    if bit == 0 { bytes.append(0) }
                    if (v >> i) & 1 != 0 { bytes[bytes.count - 1] |= UInt8(0x80 >> bit) }
                    bit = (bit + 1) % 8
                }
            }
            mutating func align() { bit = 0 }
        }
        private func sbits(_ vals: [Int]) -> Int {
            var n = 1
            for v in vals { while v < -(1 << (n - 1)) || v >= (1 << (n - 1)) { n += 1 } }
            return n
        }
        private func le16(_ v: Int) -> [UInt8] { [UInt8(v & 0xFF), UInt8(v >> 8 & 0xFF)] }
        private func le32(_ v: Int) -> [UInt8] { (0..<4).map { UInt8(v >> (8 * $0) & 0xFF) } }
        private func b16(_ v: Int) -> [UInt8] { [UInt8(v >> 8 & 0xFF), UInt8(v & 0xFF)] }
        private func b32(_ v: Int) -> [UInt8] { (0..<4).map { UInt8(v >> (24 - 8 * $0) & 0xFF) } }
        private func t(_ s: String) -> [UInt8] { Array(s.utf8) }
        private func c(_ s: String) -> [UInt8] { Array(s.utf8) + [0] }

        private func rect(_ x0: Int, _ x1: Int, _ y0: Int, _ y1: Int) -> [UInt8] {
            var b = Bits()
            let n = sbits([x0, x1, y0, y1])
            b.put(n, 5)
            for v in [x0, x1, y0, y1] { b.put(v, n) }
            return b.bytes
        }
        private func matrix(_ tx: Int = 0, _ ty: Int = 0) -> [UInt8] {
            var b = Bits()
            b.put(0, 1); b.put(0, 1)
            let n = tx == 0 && ty == 0 ? 0 : sbits([tx, ty])
            b.put(n, 5); b.put(tx, n); b.put(ty, n)
            return b.bytes
        }
        private func tag(_ code: Int, _ body: [UInt8]) -> [UInt8] {
            body.count < 63 ? le16(code << 6 | body.count) + body : le16(code << 6 | 63) + le32(body.count) + body
        }
        private func swf(v version: UInt8 = 5, w: Int = 100, h: Int = 100, rate: Int = 12, _ tags: [[UInt8]]) -> [UInt8] {
            var frames = 0
            for x in tags where Int(x[0]) | Int(x[1]) << 8 == 1 << 6 { frames += 1 }
            var s = t("FWS") + [version] + [0, 0, 0, 0] + rect(0, w * 20, 0, h * 20) + [0, UInt8(rate)] + le16(frames)
            s += tags.flatMap { $0 } + [0, 0]
            let n = s.count
            s[4] = UInt8(n & 0xFF); s[5] = UInt8(n >> 8 & 0xFF); s[6] = UInt8(n >> 16 & 0xFF)
            return s
        }
        private var showFrame: [UInt8] { le16(1 << 6) }
        /// zlib's format around stored (uncompressed) deflate blocks.
        private func zlibStored(_ d: [UInt8]) -> [UInt8] {
            var a: UInt32 = 1, b: UInt32 = 0
            for x in d { a = (a + UInt32(x)) % 65521; b = (b + a) % 65521 }
            return [0x78, 0x01, 0x01] + le16(d.count) + le16(~d.count & 0xFFFF) + d + b32(Int(b << 16 | a))
        }
        private func background(_ r: UInt8, _ g: UInt8, _ b: UInt8) -> [UInt8] { tag(9, [r, g, b]) }

        /// Shape records: a w x h rectangle at (x, y), fill 1 (and line 1).
        private func rectRecords(_ x: Int, _ y: Int, _ w: Int, _ h: Int, fillBits: Int = 1, lineBits: Int = 0,
                                 line: Bool = false) -> [UInt8] {
            var b = Bits()
            b.put(fillBits, 4); b.put(lineBits, 4)
            // style change: line?, fill1, move to
            b.put(0, 1); b.put((line ? 8 : 0) | 4 | 1, 5)
            let n = sbits([x, y])
            b.put(n, 5); b.put(x, n); b.put(y, n)
            b.put(1, fillBits)
            if line { b.put(1, lineBits) }
            for (dx, dy) in [(w, 0), (0, h), (-w, 0), (0, -h)] {
                let k = max(sbits([dx, dy]), 2)
                b.put(1, 1); b.put(1, 1); b.put(k - 2, 4); b.put(1, 1); b.put(dx, k); b.put(dy, k)
            }
            b.put(0, 6)
            return b.bytes
        }
        /// DefineShape: a solid rectangle (and a line around it).
        private func shape(_ id: Int, _ rgb: [UInt8], _ x: Int, _ y: Int, _ w: Int, _ h: Int,
                           line: (Int, [UInt8])? = nil) -> [UInt8] {
            var body = le16(id) + rect(x, x + w, y, y + h) + [1, 0x00] + rgb
            if let line { body += [1] + le16(line.0) + line.1 } else { body += [0] }
            body += rectRecords(x, y, w, h, lineBits: line == nil ? 0 : 1, line: line != nil)
            return tag(2, body)
        }
        private func place(_ id: Int, depth: Int, _ tx: Int = 0, _ ty: Int = 0, name: String? = nil, ratio: Int? = nil,
                           clipActions: [UInt8]? = nil) -> [UInt8] {
            var flags = 0x06
            if ratio != nil { flags |= 0x10 }
            if name != nil { flags |= 0x20 }
            if clipActions != nil { flags |= 0x80 }
            var body: [UInt8] = [UInt8(flags)] + le16(depth) + le16(id) + matrix(tx, ty)
            if let ratio { body += le16(ratio) }
            if let name { body += c(name) }
            if let clipActions { body += clipActions }
            return tag(26, body)
        }
        private func move(depth: Int, _ tx: Int, _ ty: Int, ratio: Int? = nil) -> [UInt8] {
            var body: [UInt8] = [UInt8(0x05 | (ratio != nil ? 0x10 : 0))] + le16(depth) + matrix(tx, ty)
            if let ratio { body += le16(ratio) }
            return tag(26, body)
        }

        // ---- Actions ----

        private func push(_ items: [Any]) -> [UInt8] {
            var d: [UInt8] = []
            for i in items {
                if let s = i as? String { d += [0] + c(s) }
                else if let n = i as? Int { d += [7] + le32(n) }
                else if let x = i as? Double {
                    let w = x.bitPattern
                    d += [6] + le32(Int(w >> 32 & 0xFFFF_FFFF)) + le32(Int(w & 0xFFFF_FFFF))
                } else if let b = i as? Bool { d += [5, b ? 1 : 0] }
            }
            return [0x96] + le16(d.count) + d
        }
        private func op(_ code: UInt8) -> [UInt8] { [code] }
        private func setVar(_ name: String, _ value: [UInt8]) -> [UInt8] { push([name]) + value + op(0x1D) }
        private func getVar(_ name: String) -> [UInt8] { push([name]) + op(0x1C) }
        private func doAction(_ code: [UInt8]) -> [UInt8] { tag(12, code + [0]) }

        private func draw(_ f: OpaquePointer, _ w: Int32 = 100, _ h: Int32 = 100) -> [UInt8] {
            var px = [UInt8](repeating: 0, count: Int(w * h * 4))
            qt_flash_draw(f, &px, w, h, nil, true)
            return px
        }
        private func at(_ px: [UInt8], _ x: Int, _ y: Int, w: Int = 100) -> [UInt8] {
            Array(px[(y * w + x) * 4..<(y * w + x) * 4 + 3])
        }
        private func variable(_ f: OpaquePointer, _ path: String, _ name: String) -> String? {
            guard let v = qt_flash_get_variable(f, path, name) else { return nil }
            defer { bb_free(v) }
            return String(cString: v)
        }
        private func open(_ bytes: [UInt8]) throws -> OpaquePointer {
            try #require(bytes.withUnsafeBufferPointer { qt_flash_new($0.baseAddress, UInt32($0.count)) })
        }

        // ---- Drawing ----

        @Test func shapesLinesAndTheBackground() throws {
            qtMachine()
            let f = try open(swf([
                background(255, 255, 255),
                shape(1, [255, 0, 0], 0, 0, 1000, 1000),
                shape(2, [0, 0, 255], 0, 0, 600, 600, line: (60, [0, 0, 0])),
                place(1, depth: 1, 500, 500), place(2, depth: 2, 1200, 1200), showFrame,
            ]))
            defer { qt_flash_free(f) }
            var w: Int32 = 0, h: Int32 = 0
            qt_flash_stage(f, &w, &h)
            #expect(w == 100 && h == 100 && qt_flash_frames(f) == 1 && qt_flash_rate(f) == 12)
            let px = draw(f)
            #expect(at(px, 50, 50) == [255, 0, 0])   // the red square, 25 to 75
            #expect(at(px, 10, 10) == [255, 255, 255])
            #expect(at(px, 75, 75) == [0, 0, 255])   // the blue one in front, 60 to 90
            #expect(at(px, 60, 75) == [0, 0, 0])     // its black line along the left
            // half the size: the same picture scaled
            var small = [UInt8](repeating: 0, count: 50 * 50 * 4)
            qt_flash_draw(f, &small, 50, 50, nil, true)
            #expect(at(small, 25, 25, w: 50) == [255, 0, 0])
            // a zoomed view: twips 500 to 1500 across the whole picture
            var view: [Double] = [500, 500, 1500, 1500]
            var zoomed = [UInt8](repeating: 0, count: 100 * 100 * 4)
            qt_flash_draw(f, &zoomed, 100, 100, &view, true)
            #expect(at(zoomed, 5, 5) == [255, 0, 0] && at(zoomed, 95, 5) == [255, 0, 0] && at(zoomed, 95, 95) == [0, 0, 255])
        }

        @Test func gradientsBitmapsAndMorphs() throws {
            qtMachine()
            // a 2 x 1 bitmap (green, then blue) filling a square through a matrix of 20 twips a pixel
            let pixels: [UInt8] = [0xFF, 0, 255, 0, 0xFF, 0, 0, 255]
            let bits = tag(20, le16(3) + [5] + le16(2) + le16(1) + zlibStored(pixels))
            var bm = Bits()
            let k = sbits([1000 << 16])
            bm.put(1, 1); bm.put(k, 5); bm.put(1000 << 16, k); bm.put(1000 << 16, k) // a pixel 1000 twips (16.16)
            bm.put(0, 1); bm.put(0, 5)
            let bmatrix = bm.bytes
            let bitmapShape = tag(2, le16(4) + rect(0, 2000, 0, 2000) + [1, 0x43] + le16(3) + bmatrix + [0]
                + rectRecords(0, 0, 2000, 2000))
            // a linear gradient, black to white across a 2000-twip square
            var gm = Bits()
            let gs = Int(2000.0 / 32768 * 65536), gk = sbits([gs]), tk = sbits([1000])
            gm.put(1, 1); gm.put(gk, 5); gm.put(gs, gk); gm.put(gs, gk)
            gm.put(0, 1); gm.put(tk, 5); gm.put(1000, tk); gm.put(1000, tk)
            let gradShape = tag(2, le16(5) + rect(0, 2000, 0, 2000) + [1, 0x10] + gm.bytes + [2, 0, 0, 0, 0, 255, 255, 255, 255]
                + [0] + rectRecords(0, 0, 2000, 2000))
            let f = try open(swf(w: 200, [background(255, 255, 255), bits, bitmapShape, gradShape,
                                         place(4, depth: 1), place(5, depth: 2, 2000, 0), showFrame]))
            defer { qt_flash_free(f) }
            var px = [UInt8](repeating: 0, count: 200 * 100 * 4)
            qt_flash_draw(f, &px, 200, 100, nil, true)
            #expect(at(px, 20, 50, w: 200) == [0, 255, 0] && at(px, 70, 50, w: 200) == [0, 0, 255])
            let dark = at(px, 105, 50, w: 200), light = at(px, 195, 50, w: 200)
            #expect(dark[0] < 40 && light[0] > 215)

            // a morph: red at the left to blue at the right
            let start = rectRecords(0, 0, 1000, 1000)
            let end = rectRecords(2000, 0, 1000, 1000)
            let styles: [UInt8] = [1, 0x00, 255, 0, 0, 255, 0, 0, 255, 255] + [0]
            let morphBody = le16(1) + rect(0, 1000, 0, 1000) + rect(2000, 3000, 0, 1000)
            let afterOffset = styles + start
            let morph = tag(46, morphBody + le32(afterOffset.count) + afterOffset + end)
            let g = try open(swf(w: 200, [background(255, 255, 255), morph, place(1, depth: 1, ratio: 0), showFrame,
                                         move(depth: 1, 0, 0, ratio: 65535), showFrame]))
            defer { qt_flash_free(g) }
            qt_flash_seek(g, 1)
            qt_flash_draw(g, &px, 200, 100, nil, true)
            #expect(at(px, 25, 25, w: 200) == [255, 0, 0] && at(px, 125, 25, w: 200) == [255, 255, 255])
            qt_flash_seek(g, 2)
            qt_flash_draw(g, &px, 200, 100, nil, true)
            #expect(at(px, 125, 25, w: 200) == [0, 0, 255] && at(px, 25, 25, w: 200) == [255, 255, 255])
        }

        @Test func textInGlyphsAndADeviceFont() throws {
            qtMachine()
            // a font of one glyph, a square of the em, and a text of it in green
            let glyph = rectRecords(0, -1024, 1024, 1024)
            let font = tag(10, le16(1) + le16(2) + glyph)
            var tr = Bits()
            tr.put(0, 1); tr.put(12, 12)
            let text = tag(11, le16(2) + rect(0, 2000, 0, 2000) + matrix() + [1, 12]
                + [0x8F] + le16(1) + [0, 160, 0] + le16(200) + le16(1200) + le16(800) + [1] + tr.bytes + [0])
            // an edit text in a device font, bound to a variable
            let font2 = tag(48, le16(3) + [0, 0, 5] + t("_sans") + le16(0) + le16(0))
            let edit = tag(37, le16(4) + rect(0, 1600, 0, 600) + [0x85, 0x00] + le16(3) + le16(240)
                + [0, 0, 0, 255] + c("msg") + c("Hi"))
            let f = try open(swf(w: 100, h: 100, [background(255, 255, 255), font, text, font2, edit,
                                                  place(2, depth: 1), place(4, depth: 2, 0, 1400), showFrame]))
            defer { qt_flash_free(f) }
            let px = draw(f)
            #expect(at(px, 20, 30) == [0, 160, 0])   // the glyph: 200 to 1000 twips across, 400 to 1200 down
            #expect(at(px, 5, 30) == [255, 255, 255])
            func ink(_ px: [UInt8]) -> Int {
                var n = 0
                for y in 70..<100 { for x in 0..<80 where at(px, x, y)[0] < 128 { n += 1 } }
                return n
            }
            let before = ink(px)
            #expect(before > 0)
            #expect(qt_flash_set_variable(f, "/", "msg", "Hello there"))
            #expect(ink(draw(f)) > before)
        }

        // ---- ActionScript ----

        @Test func flash4ActionsAndTheMovie() throws {
            qtMachine()
            let frame1 = doAction(
                setVar("a", push([5]))
                + setVar("b", getVar("a") + push([3]) + op(0x0C))
                + setVar("s", push(["foo", "bar"]) + op(0x21))
                + setVar("len", getVar("s") + op(0x14))
                + push(["traced"]) + op(0x26))
            let frame2 = doAction(op(0x07)) // stop
            let f = try open(swf(v: 4, [frame1, showFrame, frame2, showFrame, tag(43, c("end")), showFrame]))
            defer { qt_flash_free(f) }
            #expect(qt_flash_label(f, "END") == 3)
            qt_flash_seek(f, 1)
            #expect(variable(f, "/", "a") == "5" && variable(f, "", "b") == "15")
            #expect(variable(f, "/", "s") == "foobar" && variable(f, "/", "len") == "6")
            var tr = [CChar](repeating: 0, count: 256)
            qt_flash_trace(f, &tr, 256)
            #expect(String(cString: tr) == "traced\n")
            // played on: the stop in frame 2 stops the movie there, frame 3's not reached
            qt_flash_seek(f, 3)
            #expect(qt_flash_current(f) == 2)
            var r = qt_flash_request()
            var kinds: [Int32] = []
            while qt_flash_request_next(f, &r) { kinds.append(r.kind) }
            #expect(kinds == [Int32(QT_FLASH_STOP)])
        }

        @Test func flash5Functions() throws {
            qtMachine()
            // function mul(x, y) { return x * y; }
            let body = getVar("x") + getVar("y") + op(0x0C) + op(0x3E)
            let def: [UInt8] = [0x9B] + le16(4 + 2 + 2 + 2 + 2) + c("mul") + le16(2) + c("x") + c("y") + le16(body.count) + body
            // c = 0; while (c < 5) c++;
            let cond = getVar("c") + push([5]) + op(0x48) + op(0x12)
            let loopBody = push(["c"]) + getVar("c") + op(0x50) + op(0x1D)
            let jumpBack: [UInt8] = [0x99] + le16(2) + le16((-(cond.count + 5 + loopBody.count + 5)) & 0xFFFF)
            let loop = setVar("c", push([0])) + cond + [0x9D] + le16(2) + le16(loopBody.count + 5) + loopBody + jumpBack
            let code = def
                + setVar("r", push([6, 7, 2, "mul"]) + op(0x3D))
                + setVar("o", push(["k", 9, 1]) + op(0x43))
                + setVar("v", getVar("o") + push(["k"]) + op(0x4E))
                + setVar("u", push([0, "hey", "toUpperCase"]) + op(0x52))
                + setVar("m", push([2.7, 1]) + getVar("Math") + push(["floor"]) + op(0x52))
                + setVar("n", push([30, 20, 10, 3]) + op(0x42) + push(["length"]) + op(0x4E))
                + loop
                + setVar("t", push(["a"]) + push([1]) + op(0x47))           // "a" + 1
                + setVar("q", push([1]) + push([2]) + op(0x47))             // 3
                + setVar("ty", getVar("o") + op(0x44))                      // "object"
                + [0x88] + le16(2 + 5) + le16(1) + c("pool")                // ConstantPool ["pool"]
                + setVar("p", [0x96, 2, 0, 8, 0])                           // push constant 0
            let f = try open(swf(v: 5, [doAction(code), showFrame]))
            defer { qt_flash_free(f) }
            qt_flash_seek(f, 1)
            #expect(variable(f, "/", "r") == "42")
            #expect(variable(f, "/", "v") == "9")
            #expect(variable(f, "/", "u") == "HEY")
            #expect(variable(f, "/", "m") == "2")
            #expect(variable(f, "/", "n") == "3")
            #expect(variable(f, "/", "c") == "5")
            #expect(variable(f, "/", "t") == "a1" && variable(f, "/", "q") == "3")
            #expect(variable(f, "/", "ty") == "object" && variable(f, "/", "p") == "pool")
        }

        @Test func buttonsTakeTheMouse() throws {
            qtMachine()
            let records: [UInt8] =
                [0x09] + le16(1) + le16(1) + matrix() + [0x00]       // up and hit: red
                + [0x06] + le16(2) + le16(1) + matrix() + [0x00]     // over and down: blue
                + [0]
            let actions = [0, 0, 0x08, 0x00] + push(["clicked", 1]) + op(0x1D) + [0]
            let button = tag(34, le16(3) + [0] + le16(2 + records.count) + records + actions)
            let f = try open(swf(w: 200, h: 200, [background(255, 255, 255), shape(1, [255, 0, 0], 0, 0, 2000, 2000),
                                                  shape(2, [0, 0, 255], 0, 0, 2000, 2000), button,
                                                  place(3, depth: 1, 1000, 1000), showFrame]))
            defer { qt_flash_free(f) }
            #expect(at(draw(f, 200, 200), 100, 100, w: 200) == [255, 0, 0])
            #expect(!qt_flash_mouse(f, 10, 10, false))
            #expect(qt_flash_mouse(f, 100, 100, false))
            #expect(at(draw(f, 200, 200), 100, 100, w: 200) == [0, 0, 255])
            #expect(variable(f, "/", "clicked") == "")
            _ = qt_flash_mouse(f, 100, 100, true)
            _ = qt_flash_mouse(f, 100, 100, false)
            #expect(variable(f, "/", "clicked") == "1")
            // pressed, dragged off and let go: no release
            #expect(qt_flash_set_variable(f, "/", "clicked", "0"))
            _ = qt_flash_mouse(f, 100, 100, true)
            _ = qt_flash_mouse(f, 10, 10, true)
            _ = qt_flash_mouse(f, 10, 10, false)
            #expect(variable(f, "/", "clicked") == "0")
            // the media handler's DoButtonActions: button 3, the release
            #expect(qt_flash_button_actions(f, "/", 3, 0x08))
            #expect(variable(f, "/", "clicked") == "1")
        }

        @Test func movieClipsKeepTheirOwnTime() throws {
            qtMachine()
            let sprite = tag(39, le16(5) + le16(2) + place(1, depth: 1) + showFrame + move(depth: 1, 2000, 0) + showFrame + [0, 0])
            let enter = push(["n"]) + getVar("n") + op(0x50) + op(0x1D) + [0]
            let clipActions = le16(0) + le16(0x0002) + le16(0x0002) + le32(enter.count) + enter + le16(0)
            let f = try open(swf(w: 200, [background(255, 255, 255), shape(1, [255, 0, 0], 0, 0, 1000, 1000), sprite,
                                         place(5, depth: 1, name: "clip", clipActions: clipActions),
                                         doAction(op(0x07)), showFrame]))
            defer { qt_flash_free(f) }
            var px = [UInt8](repeating: 0, count: 200 * 100 * 4)
            qt_flash_seek(f, 1)
            qt_flash_draw(f, &px, 200, 100, nil, true)
            #expect(at(px, 25, 25, w: 200) == [255, 0, 0])
            qt_flash_tick(f)
            qt_flash_draw(f, &px, 200, 100, nil, true)
            #expect(at(px, 25, 25, w: 200) == [255, 255, 255] && at(px, 125, 25, w: 200) == [255, 0, 0])
            #expect(variable(f, "/clip", "n") == "1" && variable(f, "_root.clip", "n") == "1")
            qt_flash_tick(f) // back to its first frame
            qt_flash_draw(f, &px, 200, 100, nil, true)
            #expect(at(px, 25, 25, w: 200) == [255, 0, 0])
            #expect(variable(f, "/clip", "n") == "2")
            #expect(variable(f, "/nothing", "n") == nil)
        }

        // ---- Through the movie ----

        private func atom(_ type: String, _ body: [UInt8]) -> [UInt8] { b32(body.count + 8) + Array(type.utf8) + body }
        private func full(_ type: String, _ body: [UInt8]) -> [UInt8] { atom(type, [0, 0, 0, 0] + body) }
        private func qtAtom(_ type: [UInt8], _ id: Int, _ children: [[UInt8]]? = nil, data: [UInt8] = []) -> [UInt8] {
            let body = children?.flatMap { $0 } ?? data
            return b32(20 + body.count) + type + b32(id) + b16(0) + b16(children?.count ?? 0) + b32(0) + body
        }
        private func identity() -> [UInt8] {
            b32(0x10000) + b32(0) + b32(0) + b32(0) + b32(0x10000) + b32(0) + b32(0) + b32(0) + b32(0x4000_0000)
        }
        /// A movie of one track of one sample at offset 8 (after 'mdat''s header), a second long.
        private func movie(handler: String, desc: [UInt8], sample: [UInt8], width: Int = 100, height: Int = 100) -> [UInt8] {
            var tkhd = full("tkhd", b32(0) + b32(0) + b32(1) + [UInt8](repeating: 0, count: 16) + b16(0) + b16(0) + b16(0)
                + b16(0) + identity() + b32(width << 16) + b32(height << 16))
            tkhd[11] = 1
            let mdhd = full("mdhd", b32(0) + b32(0) + b32(600) + b32(600) + b32(0))
            let hdlr = full("hdlr", t("mhlr") + t(handler) + [UInt8](repeating: 0, count: 13))
            let stbl = full("stsd", b32(1) + desc) + full("stts", b32(1) + b32(1) + b32(600))
                + full("stsc", b32(1) + b32(1) + b32(1) + b32(1)) + full("stsz", b32(0) + b32(1) + b32(sample.count))
                + full("stco", b32(1) + b32(8))
            let trak = atom("trak", tkhd + atom("mdia", mdhd + hdlr + atom("minf", atom("stbl", stbl))))
            let mvhd = full("mvhd", b32(0) + b32(0) + b32(600) + b32(600) + [UInt8](repeating: 0, count: 80))
            return atom("mdat", sample) + atom("moov", mvhd + trak)
        }
        private func moovOf(_ file: [UInt8]) -> [UInt8] {
            let n = Int(file[0]) << 24 | Int(file[1]) << 16 | Int(file[2]) << 8 | Int(file[3])
            return Array(file[n...])
        }
        private func frame(_ path: String, _ file: [UInt8], at ms: Int64) throws -> [UInt8] {
            let moov = moovOf(file)
            let p = try #require(moov.withUnsafeBufferPointer { qt_native_open($0.baseAddress, UInt32($0.count), path, 600, nil, 0) })
            defer { qt_native_close(p) }
            var serial: UInt32 = 0, w: Int32 = 0, h: Int32 = 0
            var rgba: UnsafeMutablePointer<UInt8>?
            defer { bb_free(rgba) }
            #expect(qt_native_frame(p, ms, &serial, &rgba, &w, &h))
            #expect(w == 100 && h == 100)
            return Array(UnsafeBufferPointer(start: rgba, count: Int(w * h * 4)))
        }
        private var flashDesc: [UInt8] { b32(28) + t("flsh") + [UInt8](repeating: 0, count: 6) + b16(1) + [UInt8](repeating: 0, count: 12) }

        @Test func aFlashTrackAndAChildMovie() throws {
            qtMachine()
            let dir = testTempRoot.appendingPathComponent("bluebox-flash-\(UUID().uuidString)")
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: dir) }
            // two frames: a red square, then it moved right
            let movieSWF = swf([background(255, 255, 255), shape(1, [255, 0, 0], 0, 0, 1000, 1000), place(1, depth: 1),
                                showFrame, move(depth: 1, 1000, 0), showFrame])
            let child = movie(handler: "flsh", desc: flashDesc, sample: movieSWF)
            let childPath = dir.appendingPathComponent("child.mov").path
            try Data(child).write(to: URL(fileURLWithPath: childPath))
            let first = try frame(childPath, child, at: 0)
            #expect(at(first, 25, 25) == [255, 0, 0] && at(first, 75, 25) == [255, 255, 255])
            let second = try frame(childPath, child, at: 100) // 1/12 s on: frame 2
            #expect(at(second, 75, 25) == [255, 0, 0] && at(second, 25, 25) == [255, 255, 255])

            // a movie track showing it: 'mmdr' a relative URL
            let sample = [UInt8](repeating: 0, count: 12) + qtAtom(t("sean"), 1, [
                qtAtom(t("mmdr"), 1, data: t("url ") + c("child.mov")), qtAtom(t("loop"), 1, data: [1])])
            let parent = movie(handler: "moov", desc: b32(16) + t("moov") + [UInt8](repeating: 0, count: 6) + b16(1),
                               sample: sample)
            let parentPath = dir.appendingPathComponent("parent.mov").path
            try Data(parent).write(to: URL(fileURLWithPath: parentPath))
            let shown = try frame(parentPath, parent, at: 0)
            #expect(at(shown, 25, 25) == [255, 0, 0])
            let later = try frame(parentPath, parent, at: 100)
            #expect(at(later, 75, 25) == [255, 0, 0])
            // the reference a program asks for
            let moov = moovOf(parent)
            let p = try #require(moov.withUnsafeBufferPointer { qt_native_open($0.baseAddress, UInt32($0.count), parentPath, 600, nil, 0) })
            defer { qt_native_close(p) }
            var serial: UInt32 = 0, w: Int32 = 0, h: Int32 = 0
            var rgba: UnsafeMutablePointer<UInt8>?
            _ = qt_native_frame(p, 0, &serial, &rgba, &w, &h)
            bb_free(rgba)
            var path = [CChar](repeating: 0, count: 1024)
            var dur: Int64 = 0
            #expect(qt_native_child_info(p, -1, &path, 1024, &dur))
            #expect(String(cString: path).hasSuffix("/child.mov") && dur == 1000)
            var type: UInt32 = 0, len: UInt32 = 0, id: UInt32 = 0
            var ref: UnsafeMutablePointer<UInt8>?
            #expect(qt_native_child_ref(p, 0, 0, 0, &type, &ref, &len, &id))
            #expect(type == (fourCC("url ")) && id == 1)
            bb_free(ref)
        }

        /// A Flash track's stop() stops the QuickTime movie, at its frame.
        @Test func aFlashStopStopsTheMovie() throws {
            qtMachine()
            let movie = tb_NewMovie(1)
            defer { tb_DisposeMovie(UInt32(bitPattern: movie)) }
            let track = tb_NewMovieTrack(movie, 100 << 16, 100 << 16, 0)
            let media = tb_NewTrackMedia(track, Int32(bitPattern: fourCC("flsh")), 600, 0, 0)
            let bytes = swf([background(255, 255, 255), showFrame, doAction(op(0x07)), showFrame, showFrame])
            let h = tb_NewHandle(Int32(bytes.count), false, false)
            gput(rd32(h), bytes, UInt32(bytes.count))
            let desc = tb_NewHandle(16, false, true)
            wr32(rd32(desc), 16); wr32(rd32(desc) + 4, fourCC("flsh"))
            #expect(tb_BeginMediaEdits(media) == 0)
            #expect(tb_AddMediaSample(media, Int32(bitPattern: h), 0, Int32(bytes.count), 150, Int32(bitPattern: desc), 1, 0, 0) == 0)
            #expect(tb_EndMediaEdits(media) == 0)
            #expect(tb_InsertMediaIntoTrack(track, 0, 0, 150, 0x10000) == 0)
            tb_SetMovieTimeValue(movie, 60) // into frame 2
            tb_StartMovie(UInt32(bitPattern: movie))
            #expect(tb_GetMovieRate(movie) != 0)
            for _ in 0..<4 { tb_MoviesTask(UInt32(bitPattern: movie), 0) }
            #expect(tb_GetMovieRate(movie) == 0)
            let time = tb_GetMovieTime(movie, 0)
            #expect(time >= 49 && time <= 50) // frame 2's start (the clock keeps milliseconds)
            tb_MoviesTask(UInt32(bitPattern: movie), 0)
            let mv = qt_movie_model(UInt32(bitPattern: movie))
            let f = try #require(qt_native_flash(qt_movie_native(mv), 0))
            #expect(qt_flash_current(f) == 2)
        }

        // ---- Custom action handlers ----

        @Test func theControllersServicesToCustomHandlers() throws {
            qtMachine()
            let movie = tb_NewMovie(1)
            defer { tb_DisposeMovie(UInt32(bitPattern: movie)) }
            let mv = qt_movie_model(UInt32(bitPattern: movie))
            func spec(_ atoms: [UInt8]) -> (UInt32, UInt32) {
                let bytes = [UInt8](repeating: 0, count: 12) + qtAtom(t("sean"), 1, [atoms])
                let h = tb_NewHandle(Int32(bytes.count), false, false)
                gput(rd32(h), bytes, UInt32(bytes.count))
                return (h, 32)
            }
            // mcActionEvaluateExpression: 2 + 5
            func constant(_ v: Float) -> [UInt8] {
                qtAtom(t("oprn"), 1, [qtAtom(b32(2), 1, data: b32(Int(v.bitPattern)))])
            }
            let (eh, ea) = spec(qtAtom(t("expr"), 1, [constant(7)]))
            let rec = tb_NewPtr(12, false, true), out = tb_NewPtr(4, false, true)
            wr32(rec, eh); wr32(rec + 4, ea); wr32(rec + 8, out)
            #expect(qt_wired_controller_action(mv, UInt32(bitPattern: movie), nil, 73, rec))
            #expect(Float(bitPattern: rd32(out)) == 7)
            // mcActionFetchParameterAs: an action's parameters as a long and a C string
            let actn = qtAtom(t("actn"), 1, [qtAtom(t("whic"), 1, data: b32(99999)), qtAtom(t("parm"), 1, data: b32(42)),
                                              qtAtom(t("parm"), 2, data: c("hi"))])
            let (ah, aa) = spec(actn)
            let fetch = tb_NewPtr(32, false, true), data = tb_NewPtr(16, false, true)
            wr32(fetch, ah); wr32(fetch + 4, aa); wr32(fetch + 8, 1); wr32(fetch + 12, 3)
            wr32(fetch + 24, data); wr32(fetch + 28, 4)
            #expect(qt_wired_controller_action(mv, UInt32(bitPattern: movie), nil, 74, fetch))
            #expect(rd32(data) == 42)
            wr32(fetch + 8, 2); wr32(fetch + 12, 16); wr32(fetch + 28, 16)
            #expect(qt_wired_controller_action(mv, UInt32(bitPattern: movie), nil, 74, fetch))
            #expect(rd8(data) == 0x68 && rd8(data + 1) == 0x69 && rd8(data + 2) == 0)
            // mcActionPerformActionList: a list setting a variable on a track's own
            let track = tb_NewMovieTrack(movie, 10 << 16, 10 << 16, 0)
            _ = tb_NewTrackMedia(track, Int32(bitPattern: fourCC("text")), 600, 0, 0)
            #expect(qt_wired_controller_action(mv, UInt32(bitPattern: movie), nil, 72, tb_NewPtr(8, false, true)) == false)

            // OpenCustomActionHandler: the component described, opened
            let fn: component_c_fn = { _, params, _ in
                if Int16(bitPattern: rd16(params + 2)) == -1 { openedHandlers += 1 }
                return 0
            }
            _ = components_register_c((fourCC("cahd")), (fourCC("tst1")),
                                      (fourCC("BBox")), 0, "Test", "Test", fn, nil)
            let open = qtAtom(t("actn"), 1, [qtAtom(t("whic"), 1, data: b32(6157)), qtAtom(t("parm"), 1, data: b32(1)),
                                              qtAtom(t("parm"), 2, data: t("cahd") + t("tst1") + t("BBox") + b32(0) + b32(0))])
            let bytes = [UInt8](repeating: 0, count: 12) + qtAtom(t("sean"), 1, [open])
            var vars = [Float](repeating: 0, count: 4), ids = [UInt32](repeating: 0, count: 4)
            var n: Int32 = 0
            let before = openedHandlers
            _ = qt_wired_execute(mv, UInt32(bitPattern: movie), nil, 0, bytes, UInt32(bytes.count), 32, &vars, &ids, &n, 4)
            #expect(openedHandlers == before + 1)
            // once for a handler ID
            _ = qt_wired_execute(mv, UInt32(bitPattern: movie), nil, 0, bytes, UInt32(bytes.count), 32, &vars, &ids, &n, 4)
            #expect(openedHandlers == before + 1)
        }

        // ---- Sound ----

        /// DefineSound: 16-bit samples, little-endian (format 3), at 44.1 kHz.
        private func defineSound(_ id: Int, _ samples: [Int16], stereo: Bool = false) -> [UInt8] {
            let data = samples.flatMap { le16(Int(UInt16(bitPattern: $0))) }
            return defineSound(id, format: 3, rate: 3, stereo: stereo, count: samples.count / (stereo ? 2 : 1), data)
        }
        private func defineSound(_ id: Int, format: Int, rate: Int, stereo: Bool = false, count: Int, _ data: [UInt8]) -> [UInt8] {
            tag(14, le16(id) + [UInt8(format << 4 | rate << 2 | 2 | (stereo ? 1 : 0))] + le32(count) + data)
        }
        private func soundInfo(stop: Bool = false, noMultiple: Bool = false, inPoint: Int? = nil, outPoint: Int? = nil,
                               loops: Int? = nil, envelope: [(Int, Int, Int)] = []) -> [UInt8] {
            var flags = 0
            if stop { flags |= 0x20 }
            if noMultiple { flags |= 0x10 }
            if !envelope.isEmpty { flags |= 0x08 }
            if loops != nil { flags |= 0x04 }
            if outPoint != nil { flags |= 0x02 }
            if inPoint != nil { flags |= 0x01 }
            var d: [UInt8] = [UInt8(flags)]
            if let inPoint { d += le32(inPoint) }
            if let outPoint { d += le32(outPoint) }
            if let loops { d += le16(loops) }
            if !envelope.isEmpty {
                d += [UInt8(envelope.count)]
                for (pos, l, r) in envelope { d += le32(pos) + le16(l) + le16(r) }
            }
            return d
        }
        private func startSound(_ id: Int, _ info: [UInt8] = [0]) -> [UInt8] { tag(15, le16(id) + info) }
        /// The mix of frames (44.1 kHz stereo) and whether anything sounded.
        private func mix(_ f: OpaquePointer, _ frames: Int, lead: Int32 = 0, playing: Bool = true) -> (Bool, [Float]) {
            var out = [Float](repeating: 0, count: max(frames, 1) * 2)
            let any = qt_flash_sound(f, &out, Int32(frames), lead, playing)
            return (any, Array(out.prefix(frames * 2)))
        }
        private func near(_ x: Float, _ v: Float) -> Bool { abs(x - v) < 0.002 }

        @Test func eventSoundsAndTheirInfo() throws {
            qtMachine()
            let half = [Int16](repeating: 16384, count: 1000)
            // frame 1 starts it; the movie isn't playing yet: it waits for it
            let f = try open(swf([defineSound(1, half), startSound(1), showFrame, showFrame]))
            defer { qt_flash_free(f) }
            #expect(qt_flash_has_sound(f))
            qt_flash_seek(f, 1)
            #expect(!mix(f, 100, playing: false).0)
            var (any, out) = mix(f, 500)
            #expect(any && out.allSatisfy { near($0, 0.5) })
            (any, out) = mix(f, 1000)
            #expect(any && near(out[2 * 499], 0.5) && out[2 * 500] == 0 && out[1999] == 0)
            #expect(!mix(f, 100).0) // finished

            // in and out points (44.1 kHz frames), three times round; an
            // envelope leaving only the right
            let g = try open(swf([defineSound(1, half), startSound(1, soundInfo(inPoint: 10, outPoint: 60, loops: 3)),
                                  showFrame]))
            defer { qt_flash_free(g) }
            _ = mix(g, 0)
            qt_flash_seek(g, 1)
            (any, out) = mix(g, 200)
            #expect(near(out[2 * 149], 0.5) && out[2 * 150] == 0)
            let e = try open(swf([defineSound(1, half), startSound(1, soundInfo(envelope: [(0, 0, 32768)])), showFrame]))
            defer { qt_flash_free(e) }
            _ = mix(e, 0)
            qt_flash_seek(e, 1)
            (any, out) = mix(e, 10)
            #expect(out[0] == 0 && near(out[1], 0.5))

            // no second copy while one plays; a stop
            let n = try open(swf([defineSound(1, half), startSound(1), showFrame, startSound(1, soundInfo(noMultiple: true)),
                                  showFrame, startSound(1, soundInfo(stop: true)), showFrame]))
            defer { qt_flash_free(n) }
            _ = mix(n, 0)
            qt_flash_seek(n, 1)
            _ = mix(n, 10)
            qt_flash_seek(n, 2)
            (any, out) = mix(n, 10)
            #expect(near(out[0], 0.5))
            qt_flash_seek(n, 3)
            #expect(!mix(n, 10).0)
        }

        @Test func adpcmAndMP3() throws {
            qtMachine()
            // ADPCM, 4-bit codes: 1000, then three 7s climbing as the step grows
            var b = Bits()
            b.put(2, 2); b.put(1000, 16); b.put(0, 6)
            for _ in 0..<3 { b.put(7, 4) }
            for _ in 0..<4 { b.put(0, 4) }
            let f = try open(swf([defineSound(1, format: 1, rate: 3, count: 8, b.bytes), startSound(1), showFrame]))
            defer { qt_flash_free(f) }
            _ = mix(f, 0)
            qt_flash_seek(f, 1)
            let (any, out) = mix(f, 4)
            let got = (0..<4).map { Int((out[2 * $0] * 32768).rounded()) }
            #expect(any && got == [1000, 1011, 1041, 1104])

            // MP3 (silent MPEG-1 layer III frames, 128 kbit/s mono) through the host's decoder
            #if os(macOS)
            let frame: [UInt8] = [0xFF, 0xFB, 0x90, 0xC0] + [UInt8](repeating: 0, count: 413)
            let mp3 = le16(0) + (0..<10).flatMap { _ in frame }
            let g = try open(swf([defineSound(1, format: 2, rate: 3, count: 11520, mp3), startSound(1), showFrame]))
            defer { qt_flash_free(g) }
            _ = mix(g, 0)
            qt_flash_seek(g, 1)
            #expect(mix(g, 1000).0)
            #expect(mix(g, 5000).0)
            #endif
        }

        @Test func streamsKeepToTheirFrames() throws {
            qtMachine()
            // a stream of 4410 frames a frame (10 frames a second), frame k's all k * 1000
            var tags: [[UInt8]] = [tag(45, [0x3E, 0x3E] + le16(4410))]
            for k in 1...12 {
                tags.append(tag(19, [Int16](repeating: Int16(k * 1000), count: 4410).flatMap { le16(Int($0)) }))
                tags.append(showFrame)
            }
            let f = try open(swf(rate: 10, tags))
            defer { qt_flash_free(f) }
            #expect(qt_flash_has_sound(f))
            func level(_ x: Float) -> Int { Int((x * 32768).rounded()) }
            _ = mix(f, 0)
            qt_flash_seek(f, 1)
            var (any, out) = mix(f, 4410)
            #expect(any && level(out[0]) == 1000 && level(out[2 * 4409]) == 1000)
            qt_flash_seek(f, 2)
            (any, out) = mix(f, 4410)
            #expect(level(out[0]) == 2000 && level(out[2 * 4409]) == 2000)
            qt_flash_seek(f, 3)
            (any, out) = mix(f, 4410)
            #expect(level(out[0]) == 3000)
            // no more frames shown: a little further, then it waits
            (any, out) = mix(f, 4410)
            #expect(any && level(out[0]) == 4000)
            #expect(!mix(f, 4410).0)
            // a jump: it goes where the frame is
            qt_flash_seek(f, 10)
            (any, out) = mix(f, 100)
            #expect(any && level(out[0]) == 10000)
            // ahead by the host's queue: that far into the frame's block
            qt_flash_seek(f, 1)
            (any, out) = mix(f, 10, lead: 4410)
            #expect(level(out[0]) == 2000)
            // the movie stopped: the stream stops
            #expect(!mix(f, 10, playing: false).0)
            #expect(!mix(f, 10).0)
        }

        @Test func buttonSoundsAndSoundObjects() throws {
            qtMachine()
            let quarter = [Int16](repeating: 8192, count: 500), half = [Int16](repeating: 16384, count: 500)
            let records: [UInt8] = [0x0F] + le16(1) + le16(1) + matrix() + [0x00] + [0]
            let button = tag(34, le16(3) + [0] + le16(0) + records)
            // idle to over up: sound 2
            let buttonSound = tag(17, le16(3) + le16(0) + le16(2) + [0] + le16(0) + le16(0))
            // s = new Sound(); s.attachSound("beep"); s.setVolume(50); s.start(); v = s.getVolume()
            func call(_ method: String, _ args: [Any]) -> [UInt8] {
                push(args.reversed() + [args.count]) + getVar("s") + push([method]) + op(0x52)
            }
            let code = setVar("s", push([0, "Sound"]) + op(0x40)) + call("attachSound", ["beep"]) + op(0x17)
                + call("setVolume", [50]) + op(0x17) + call("start", []) + op(0x17) + setVar("v", call("getVolume", []))
            let f = try open(swf(w: 200, h: 200, [shape(1, [255, 0, 0], 0, 0, 2000, 2000), button, buttonSound,
                                                  defineSound(2, quarter), defineSound(4, half),
                                                  tag(56, le16(1) + le16(4) + c("beep")), place(3, depth: 1, 1000, 1000),
                                                  doAction(code), showFrame, doAction(call("stop", []) + op(0x17)), showFrame]))
            defer { qt_flash_free(f) }
            qt_flash_seek(f, 1)
            #expect(variable(f, "/", "v") == "50")
            // the mouse over the button: its sound, the movie standing still
            // (at half volume: a Sound with no clip sets every sound's)
            #expect(qt_flash_mouse(f, 100, 100, false))
            var (any, out) = mix(f, 10, playing: false)
            #expect(any && near(out[0], 0.125) && near(out[1], 0.125))
            // playing: the frame's Sound joins in
            (any, out) = mix(f, 10)
            #expect(near(out[0], 0.375))
            // the next frame stops every sound (Sound() has no clip)
            qt_flash_seek(f, 2)
            #expect(!mix(f, 10).0)

            // a transform taking the left to the right
            let swap = setVar("s", push([0, "Sound"]) + op(0x40)) + call("attachSound", ["beep"]) + op(0x17)
                + push(["ll", 0, "lr", 100, "rr", 0, "rl", 0, 4]) + op(0x43) + push([1]) + getVar("s")
                + push(["setTransform"]) + op(0x52) + op(0x17) + call("start", []) + op(0x17)
            let g = try open(swf([defineSound(4, [16384, 0, 16384, 0], stereo: true), tag(56, le16(1) + le16(4) + c("beep")),
                                  doAction(swap), showFrame]))
            defer { qt_flash_free(g) }
            _ = mix(g, 0)
            qt_flash_seek(g, 1)
            (any, out) = mix(g, 1)
            #expect(any && out[0] == 0 && near(out[1], 0.5))
        }

        nonisolated(unsafe) static var heard: [(id: Int32, peak: Int16, volume: Float)] = []

        /// Through the Movie Toolbox: a Flash track's sound reaches the host
        /// on a channel of its own, at the movie's volume.
        @Test func aFlashTracksSoundReachesTheHost() throws {
            qtMachine()
            Self.heard = []
            machine_set_sound_handler({ id, pcm, frames, nch, _, volume, _ in
                guard let pcm else { return }
                var peak: Int16 = 0
                for i in 0..<Int(frames * nch) { peak = max(peak, pcm[i]) }
                QTFlash.heard.append((id, peak, volume))
            }, nil)
            defer { machine_set_sound_handler(nil, nil) }
            let movie = tb_NewMovie(1)
            defer { tb_DisposeMovie(UInt32(bitPattern: movie)) }
            let track = tb_NewMovieTrack(movie, 100 << 16, 100 << 16, 0)
            let media = tb_NewTrackMedia(track, Int32(bitPattern: fourCC("flsh")), 600, 0, 0)
            let bytes = swf([defineSound(1, [Int16](repeating: 16384, count: 44100)), startSound(1), showFrame, showFrame])
            let h = tb_NewHandle(Int32(bytes.count), false, false)
            gput(rd32(h), bytes, UInt32(bytes.count))
            let desc = tb_NewHandle(16, false, true)
            wr32(rd32(desc), 16); wr32(rd32(desc) + 4, fourCC("flsh"))
            #expect(tb_BeginMediaEdits(media) == 0)
            #expect(tb_AddMediaSample(media, Int32(bitPattern: h), 0, Int32(bytes.count), 600, Int32(bitPattern: desc), 1, 0, 0) == 0)
            #expect(tb_EndMediaEdits(media) == 0)
            #expect(tb_InsertMediaIntoTrack(track, 0, 0, 600, 0x10000) == 0)
            tb_MoviesTask(UInt32(bitPattern: movie), 0) // frame 1 shown, stopped: nothing heard
            #expect(Self.heard.isEmpty)
            tb_SetMovieVolume(movie, 0x80)
            tb_StartMovie(UInt32(bitPattern: movie))
            for _ in 0..<3 { tb_MoviesTask(UInt32(bitPattern: movie), 0) }
            let flash = Self.heard.filter { UInt32(bitPattern: $0.id) & 0xFFFF_0000 == 0x4D46_0000 }
            #expect(!flash.isEmpty && flash.allSatisfy { $0.peak >= 16380 && $0.peak <= 16384 && near($0.volume, 0.5) })
            // muted: nothing more is sent
            tb_SetMovieVolume(movie, 0)
            let before = Self.heard.count
            usleep(200_000)
            for _ in 0..<3 { tb_MoviesTask(UInt32(bitPattern: movie), 0) }
            #expect(Self.heard.count == before)
        }

        /// iScreensaver Designer's demo-normal.mov: one event sound a later
        /// frame starts, in a movie's Flash track.  Rendered through the
        /// Movie Toolbox by the WAV backend (--sound wav:), it is heard
        /// from that frame's time (and a sixth of a second's lead at
        /// most), whole, at the movie's volume, and only once.
        @Test func aLaterFramesSoundIsHeardWholeInTheWav() throws {
            qtMachine()
            let dir = testTempRoot.appendingPathComponent("bluebox-flashwav-\(UUID().uuidString)")
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: dir) }
            let wavPath = dir.appendingPathComponent("flash.wav").path
            #expect(machine_set_sound_wav(wavPath))
            defer {
                _ = machine_set_sound_wav(nil)
                machine_set_sound_handler(nil, nil)
            }
            // 20 frames a second for two seconds; frame 11 (half a second
            // in) starts a quarter second of a 441 Hz sine
            let sine = (0..<11025).map { Int16(16384 * sin(Double($0) * 2 * .pi / 100)) }
            var tags = [defineSound(1, sine)]
            for i in 1...40 {
                if i == 11 { tags.append(startSound(1)) }
                tags.append(showFrame)
            }
            let bytes = swf(rate: 20, tags)
            let movie = tb_NewMovie(1)
            defer { tb_DisposeMovie(UInt32(bitPattern: movie)) }
            let track = tb_NewMovieTrack(movie, 100 << 16, 100 << 16, 0)
            let media = tb_NewTrackMedia(track, Int32(bitPattern: fourCC("flsh")), 600, 0, 0)
            let h = tb_NewHandle(Int32(bytes.count), false, false)
            gput(rd32(h), bytes, UInt32(bytes.count))
            let desc = tb_NewHandle(16, false, true)
            wr32(rd32(desc), 16); wr32(rd32(desc) + 4, fourCC("flsh"))
            #expect(tb_BeginMediaEdits(media) == 0)
            #expect(tb_AddMediaSample(media, Int32(bitPattern: h), 0, Int32(bytes.count), 1200, Int32(bitPattern: desc), 1, 0, 0) == 0)
            #expect(tb_EndMediaEdits(media) == 0)
            #expect(tb_InsertMediaIntoTrack(track, 0, 0, 1200, 0x10000) == 0)
            tb_SetMovieVolume(movie, 0x80)
            tb_MoviesTask(UInt32(bitPattern: movie), 0)
            let start = Double(machine_time_ns()) / 1e9
            tb_StartMovie(UInt32(bitPattern: movie))
            for _ in 0..<300 { // three seconds of the machine's clock
                tb_MoviesTask(UInt32(bitPattern: movie), 0)
                machine_skip_time(10_000_000)
            }
            #expect(machine_sound_wav_write())

            let wav = [UInt8](try Data(contentsOf: URL(fileURLWithPath: wavPath)))
            #expect(wav.count > 44 && Array(wav[0..<4]) == t("RIFF") && Array(wav[36..<40]) == t("data"))
            let left = stride(from: 44, to: wav.count - 3, by: 4).map {
                Float(Int16(bitPattern: UInt16(wav[$0]) | UInt16(wav[$0 + 1]) << 8)) / 32768
            }
            let loud = left.indices.filter { abs(left[$0]) > 0.01 }
            let first = try #require(loud.first), last = try #require(loud.last)
            let onset = Double(first) / 44100 - start
            #expect(onset >= 0.49 && onset <= 0.5 + 1.0 / 6 + 0.02, "the sound starts \(onset) s after Play")
            #expect(abs(Double(last - first) / 44100 - 0.25) < 0.005, "heard for \((last - first)) frames")
            let peak = left.map { abs($0) }.max() ?? 0
            #expect(abs(peak - 0.25) < 0.01) // half of half: the movie's volume
        }

        // ---- Effects in the Extensions folder ----

        @Test func extensionEffectsAreListed() throws {
            launchTestApp()
            _ = initToolbox()
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            g_cpu!.pointee.halted = false
            let ext = String(cString: fm_system_folder_host()) + "/Extensions"
            try FileManager.default.createDirectory(atPath: ext, withIntermediateDirectories: true)
            let path = ext + "/Test Effects"
            defer {
                try? FileManager.default.removeItem(atPath: path)
                try? FileManager.default.removeItem(atPath: ext + "/._Test Effects")
            }
            func spec(_ type: String, _ id: Int) -> [UInt8] { t(type) + b16(id) }
            let thng = t("eff ") + t("tsfx") + t("test") + b32(0) + b32(0) + spec("proc", 128) + spec("STR ", 128)
                + spec("STR ", 129) + b32(0) + b16(0)
            let code: [UInt8] = [0x20, 0x5F, 0x50, 0x8F, 0x42, 0x97, 0x4E, 0xD0] // pop the return, the args; 0; jump back
            var fork = buildFork([
                TestResource(type: "thng", id: 128, data: thng),
                TestResource(type: "proc", id: 128, data: code),
                TestResource(type: "STR ", id: 128, data: [9] + t("Test Fade")),
                TestResource(type: "STR ", id: 129, data: [4] + t("Fade")),
            ])
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            withUnsafeMutableBytes(of: &f.finder_info) { b in
                for (i, ch) in Array("thngappl".utf8).enumerated() { b[i] = ch }
            }
            f.has_finder_info = true
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))
            _ = tb_EnterMovies()
            #expect(components_find_next(0, (fourCC("eff ")), (fourCC("tsfx")), 0) != 0)
            let listp = tb_NewPtr(4, false, true)
            #expect(tb_QTGetEffectsList(listp, -1, -1, 0) == 0)
            let list = rd32(listp)
            let size = tb_GetHandleSize(list)
            var bytes = [UInt8](repeating: 0, count: Int(size))
            gget(&bytes, rd32(list), UInt32(size))
            #expect(String(decoding: bytes, as: UTF8.self).contains("Test Fade"))
        }
    }
}
