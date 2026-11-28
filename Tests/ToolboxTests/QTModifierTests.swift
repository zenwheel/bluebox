import CCore
import Foundation
import Testing
import Toolbox

/// Tracks that feed others: a tween track's values moving a track (its
/// matrix through the receiving track's input map), and an effects track
/// drawing a transition between two tracks it takes as its sources.
extension BlueBox {
    @Suite struct QTModifiers {
        private func b16(_ v: Int) -> [UInt8] { [UInt8(v >> 8 & 0xFF), UInt8(v & 0xFF)] }
        private func b32(_ v: Int) -> [UInt8] { (0..<4).map { UInt8(v >> (24 - 8 * $0) & 0xFF) } }
        private func atom(_ type: String, _ body: [UInt8]) -> [UInt8] { b32(body.count + 8) + Array(type.utf8) + body }
        private func full(_ type: String, _ body: [UInt8]) -> [UInt8] { atom(type, [0, 0, 0, 0] + body) }
        private func t(_ s: String) -> [UInt8] { Array(s.utf8) }
        private func matrix(tx: Int = 0, ty: Int = 0) -> [UInt8] {
            b32(0x10000) + b32(0) + b32(0) + b32(0) + b32(0x10000) + b32(0) + b32(tx << 16) + b32(ty << 16) + b32(0x4000_0000)
        }
        private func qtAtom(_ type: [UInt8], _ id: Int, _ children: [[UInt8]]? = nil, data: [UInt8] = []) -> [UInt8] {
            let body = children?.flatMap { $0 } ?? data
            return b32(20 + body.count) + type + b32(id) + b16(0) + b16(children?.count ?? 0) + b32(0) + body
        }
        private func container(_ kids: [[UInt8]]) -> [UInt8] { [UInt8](repeating: 0, count: 12) + qtAtom(t("sean"), 1, kids) }

        /// A track of one sample at a file offset, lasting a second (600).
        private func trak(id: Int, handler: String, width: Int, height: Int, desc: [UInt8], size: Int, offset: Int,
                          sources: [Int] = [], imap: [UInt8]? = nil) -> [UInt8] {
            var tkhd = full("tkhd", b32(0) + b32(0) + b32(id) + [UInt8](repeating: 0, count: 16) + b16(0) + b16(0) + b16(0)
                + b16(0) + matrix() + b32(width << 16) + b32(height << 16))
            tkhd[11] = 1 // enabled
            let mdhd = full("mdhd", b32(0) + b32(0) + b32(600) + b32(600) + b32(0))
            let hdlr = full("hdlr", t("mhlr") + t(handler) + [UInt8](repeating: 0, count: 13))
            let stbl = full("stsd", b32(1) + desc) + full("stts", b32(1) + b32(1) + b32(600))
                + full("stsc", b32(1) + b32(1) + b32(1) + b32(1)) + full("stsz", b32(0) + b32(1) + b32(size))
                + full("stco", b32(1) + b32(offset))
            let tref = sources.isEmpty ? [] : atom("tref", atom("ssrc", sources.flatMap { b32($0) }))
            return atom("trak", tkhd + tref + atom("mdia", mdhd + hdlr + atom("minf", atom("stbl", stbl))
                + (imap.map { atom("imap", $0) } ?? [])))
        }

        /// A sprite track's key frame: one sprite of a 4 x 4 colour at (x, y).
        private func sprites(_ rgb: (UInt8, UInt8, UInt8), x: Int, y: Int) -> [UInt8] {
            let image = (0..<16).flatMap { _ in [255, rgb.0, rgb.1, rgb.2] as [UInt8] }
            let idesc = b32(86) + t("raw ") + b32(0) + b16(0) + b16(0) + b16(0) + b16(0) + t("appl")
                + b32(0) + b32(0) + b16(4) + b16(4) + b32(72 << 16) + b32(72 << 16) + b32(image.count) + b16(1)
                + [UInt8](repeating: 0, count: 32) + b16(32) + b16(0xFFFF)
            return container([
                qtAtom(t("sprt"), 1, [qtAtom(b32(1), 1, data: matrix(tx: x, ty: y)), qtAtom(b32(4), 1, data: b16(1)),
                                      qtAtom(b32(100), 1, data: b16(1))]),
                qtAtom(t("dflt"), 1, [qtAtom(t("imct"), 1, [qtAtom(t("imag"), 1, [qtAtom(t("imda"), 1, data: idesc + image)])])]),
            ])
        }
        private var spriteDesc: [UInt8] { b32(16) + t("sprt") + [UInt8](repeating: 0, count: 6) + b16(1) }
        private func input(_ index: Int, _ kids: [[UInt8]]) -> [UInt8] { qtAtom([0, 0, 0x69, 0x6E], index, kids) }
        private func ty(_ v: Int) -> [UInt8] { qtAtom([0, 0, 0x74, 0x79], 1, data: b32(v)) }

        private func frame(_ moov: [UInt8], _ data: [UInt8], at ms: Int64) throws -> (pixels: [UInt8], w: Int) {
            let url = testTempRoot.appendingPathComponent("bluebox-qtmod-\(UUID().uuidString).mov")
            try Data(data).write(to: url)
            defer { try? FileManager.default.removeItem(at: url) }
            let p = try #require(moov.withUnsafeBufferPointer { qt_native_open($0.baseAddress, UInt32($0.count), url.path, 600, nil, 0) })
            defer { qt_native_close(p) }
            var serial: UInt32 = 0, w: Int32 = 0, h: Int32 = 0
            var rgba: UnsafeMutablePointer<UInt8>?
            defer { bb_free(rgba) }
            #expect(qt_native_frame(p, ms, &serial, &rgba, &w, &h))
            return (Array(UnsafeBufferPointer(start: rgba, count: Int(w * h * 4))), Int(w))
        }
        private func pixel(_ f: (pixels: [UInt8], w: Int), _ x: Int, _ y: Int) -> [UInt8] {
            Array(f.pixels[(y * f.w + x) * 4..<(y * f.w + x) * 4 + 3])
        }

        @Test func aTweenTrackMovesATrack() throws {
            qtMachine()
            let key = sprites((255, 0, 255), x: 2, y: 3)
            // the tween: a matrix from where the track is to 20 pixels right
            let tween = container([qtAtom(t("twen"), 1, [qtAtom(t("twnt"), 1, data: b32(7)),
                                                          qtAtom(t("data"), 1, data: matrix() + matrix(tx: 20))])])
            let imap = container([input(1, [ty(1)])])
            let head = full("mvhd", b32(0) + b32(0) + b32(600) + b32(600) + [UInt8](repeating: 0, count: 80))
            let moov = atom("moov", head
                + trak(id: 1, handler: "sprt", width: 40, height: 10, desc: spriteDesc, size: key.count, offset: 0,
                       sources: [2], imap: imap)
                + trak(id: 2, handler: "twen", width: 0, height: 0, desc: b32(16) + t("twen") + [UInt8](repeating: 0, count: 8),
                       size: tween.count, offset: key.count))
            let start = try frame(moov, key + tween, at: 0)
            #expect(pixel(start, 3, 4) == [255, 0, 255])
            let half = try frame(moov, key + tween, at: 500) // 10 pixels on
            #expect(pixel(half, 13, 4) == [255, 0, 255])
            #expect(pixel(half, 3, 4) != [255, 0, 255])
        }

        @Test func anEffectsTrackDissolvesBetweenTwoTracks() throws {
            qtMachine()
            let a = sprites((255, 0, 0), x: 0, y: 0), b = sprites((0, 0, 255), x: 0, y: 0)
            let params = container([qtAtom(t("what"), 1, data: t("dslv"))])
            let edesc = b32(86) + t("dslv") + b32(0) + b16(0) + b16(1) + b16(0) + b16(0) + t("appl") + b32(0) + b32(0)
                + b16(8) + b16(8) + b32(72 << 16) + b32(72 << 16) + b32(0) + b16(1) + [UInt8](repeating: 0, count: 32)
                + b16(24) + b16(0xFFFF)
            let imap = container([input(1, [ty(Int(fourCC("vide"))), qtAtom(t("dtst"), 1, data: t("srcA"))]),
                                  input(2, [ty(Int(fourCC("vide"))), qtAtom(t("dtst"), 1, data: t("srcB"))])])
            let head = full("mvhd", b32(0) + b32(0) + b32(600) + b32(600) + [UInt8](repeating: 0, count: 80))
            let moov = atom("moov", head
                + trak(id: 1, handler: "sprt", width: 8, height: 8, desc: spriteDesc, size: a.count, offset: 0)
                + trak(id: 2, handler: "sprt", width: 8, height: 8, desc: spriteDesc, size: b.count, offset: a.count)
                + trak(id: 3, handler: "vide", width: 8, height: 8, desc: edesc, size: params.count, offset: a.count + b.count,
                       sources: [1, 2], imap: imap))
            let data = a + b + params
            #expect(pixel(try frame(moov, data, at: 0), 1, 1) == [255, 0, 0])
            let mid = pixel(try frame(moov, data, at: 500), 1, 1)
            #expect(abs(Int(mid[0]) - 127) < 4 && mid[1] == 0 && abs(Int(mid[2]) - 127) < 4)
            #expect(pixel(try frame(moov, data, at: 999), 1, 1)[2] > 250)
        }
    }
}
