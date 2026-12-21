import BlueBoxHost
import FFDecoders
import ForkStore
import Foundation
import Testing
import Toolbox

/// Sorenson Video 3 frames written here: 32 by 32 pictures, four
/// macroblocks.  The values each frame decodes to are FFmpeg 7.1's (its
/// svq3 decoder on the same frames in a movie: Blue Box's decoder is that
/// one, through the FFDecoders target).
enum SVQ3Frames {
    static let svq3: UInt32 = 0x5356_5133

    /// Interleaved exp-Golomb codes, as SVQ3 reads its numbers.
    static func ue(_ w: inout BitWriter, _ v: Int) {
        let x = v + 1, n = Int.bitWidth - x.leadingZeroBitCount - 1
        for i in stride(from: n - 1, through: 0, by: -1) {
            w.put(0, 1)
            w.put((x >> i) & 1, 1)
        }
        w.put(1, 1)
    }

    /// The ImageDescription, its 'SMI ' atom holding the sequence header:
    /// size code 7 (12 bits each), half- and third-pel motion, low delay
    /// (no picture held back) or not, no watermark.
    static func description(lowDelay: Bool = true) -> [UInt8] {
        var h = BitWriter()
        for (v, n) in [(7, 3), (32, 12), (32, 12), (1, 1), (1, 1), (0, 4), (lowDelay ? 1 : 0, 1), (0, 1), (0, 1), (0, 1)] {
            h.put(v, n)
        }
        let seqh = Array("SEQH".utf8) + be32(h.bytes.count) + h.bytes
        var d = [UInt8](repeating: 0, count: 86)
        d[4..<8] = ArraySlice(Array("SVQ3".utf8))
        d[33] = 32
        d[35] = 32
        d[83] = 24
        d[84] = 0xFF
        d[85] = 0xFF
        d += be32(8 + seqh.count) + Array("SMI ".utf8) + seqh
        d[0..<4] = ArraySlice(be32(d.count))
        return d
    }

    static func be32(_ v: Int) -> [UInt8] { [UInt8((v >> 24) & 255), UInt8((v >> 16) & 255), UInt8((v >> 8) & 255), UInt8(v & 255)] }

    /// One slice: its header (type, frame number, quantizer 20), then each
    /// macroblock's codes, in a frame header with a one-byte length.
    static func frame(key: Bool, number: Int, _ macroblocks: [[Int]]) -> [UInt8] {
        var w = BitWriter()
        ue(&w, key ? 2 : 0)
        for (v, n) in [(0, 1), (number, 8), (20, 5), (0, 1), (0, 1), (0, 1), (0, 2), (0, 1)] { w.put(v, n) }
        for codes in macroblocks { for c in codes { ue(&w, c) } }
        let p = w.padded(4)
        return [0x21, UInt8(p.count)] + p
    }

    /// A key frame: the first macroblock 16x16 DC-predicted with a luma DC
    /// of +4 and chroma DCs of +2 (U) and -2 (V), the others predicted from
    /// it; all of it Y 134, U 134, V 122 (FFmpeg's).
    static let key = frame(key: true, number: 0, [[5, 0, 29, 0, 3, 0, 4, 0]] + Array(repeating: [1, 0, 0], count: 3))
    /// A predicted frame: the first macroblock intra, its luma DC -4 (Y 122,
    /// U and V 128, FFmpeg's), the others skipped.
    static let darker = frame(key: false, number: 2, [[9, 0, 30, 0]] + Array(repeating: [0], count: 3))
    /// Every macroblock skipped.
    static let skipped = frame(key: false, number: 4, Array(repeating: [0], count: 4))

    /// JPEG's (full range) YUV to RGB.
    static func rgb(_ y: Int, _ u: Int, _ v: Int) -> [Int] {
        let cb = Double(u - 128), cr = Double(v - 128), l = Double(y)
        return [l + 1.402 * cr, l - 0.344136 * cb - 0.714136 * cr, l + 1.772 * cb].map { max(0, min(255, Int($0.rounded()))) }
    }

    static func close(_ a: [Int], _ b: [Int], within: Int = 1) -> Bool { zip(a, b).allSatisfy { abs($0 - $1) <= within } }
}

/// Sorenson Video 3 through our video decoders (qt_codec_ff.c over the
/// FFDecoders target).
@Suite(.trackedBlocks) struct QTSorensonVideo3 {
    init() { ClassicImages.install() }

    final class Decoder {
        let dec: OpaquePointer
        let desc: UnsafeMutableBufferPointer<UInt8>
        var frame = [UInt8](repeating: 0, count: 32 * 32 * 4)

        init(lowDelay: Bool = true) throws {
            let d = SVQ3Frames.description(lowDelay: lowDelay)
            desc = .allocate(capacity: d.count)
            _ = desc.initialize(from: d)
            var format = qt_video_format()
            var palette = [UInt32](repeating: 0, count: 256)
            #expect(qt_video_format_of_desc(desc.baseAddress, UInt32(d.count), &format, &palette))
            dec = try #require(qt_vdec_new(&format))
        }
        deinit {
            qt_vdec_free(dec)
            desc.deallocate()
        }

        func decode(_ sample: [UInt8]) -> Bool {
            sample.withUnsafeBufferPointer { s in
                frame.withUnsafeMutableBufferPointer { qt_vdec_decode(dec, s.baseAddress, s.count, $0.baseAddress) }
            }
        }

        func drain() -> Bool {
            frame.withUnsafeMutableBufferPointer { qt_vdec_drain(dec, $0.baseAddress) }
        }

        func pixel(_ x: Int, _ y: Int) -> [Int] { (0..<3).map { Int(frame[(y * 32 + x) * 4 + $0]) } }
    }

    @Test func decodersAreOurs() {
        #expect(qt_vdec_supported(SVQ3Frames.svq3, 24))
        #expect(qt_codec_decodes(SVQ3Frames.svq3))
        #expect(qt_codec_type_name(SVQ3Frames.svq3).map { String(cString: $0) } == "Sorenson Video 3")
    }

    @Test func aKeyFrameThenPredictedOnes() throws {
        let d = try Decoder()
        #expect(d.decode(SVQ3Frames.key))
        let colour = SVQ3Frames.rgb(134, 134, 122)
        for (x, y) in [(0, 0), (31, 0), (16, 16), (31, 31)] { #expect(SVQ3Frames.close(d.pixel(x, y), colour)) }
        #expect(d.frame[3] == 255)
        #expect(d.decode(SVQ3Frames.darker))
        #expect(SVQ3Frames.close(d.pixel(4, 4), SVQ3Frames.rgb(122, 128, 128)))
        #expect(SVQ3Frames.close(d.pixel(20, 20), colour))
        let before = d.frame
        #expect(d.decode(SVQ3Frames.skipped))
        #expect(d.frame == before)
    }

    /// Without low delay FFmpeg holds each picture back a frame (for
    /// B-frames): a frame shows the reference picture before it, the first
    /// after a key frame its own.
    @Test func picturesHeldBackForBFrames() throws {
        let d = try Decoder(lowDelay: false)
        #expect(d.decode(SVQ3Frames.key))
        let colour = SVQ3Frames.rgb(134, 134, 122)
        #expect(SVQ3Frames.close(d.pixel(4, 4), colour))
        #expect(d.decode(SVQ3Frames.darker))
        #expect(SVQ3Frames.close(d.pixel(4, 4), colour)) // the key frame still
        #expect(d.decode(SVQ3Frames.skipped))
        #expect(SVQ3Frames.close(d.pixel(4, 4), SVQ3Frames.rgb(122, 128, 128)))
    }

    /// At end of stream the decoder still holds the last picture back for
    /// B-frame reordering; a drain emits it, so the final frame isn't lost.
    @Test func endOfStreamDrainsTheHeldBackPicture() throws {
        let d = try Decoder(lowDelay: false)
        let key = SVQ3Frames.rgb(134, 134, 122)
        #expect(d.decode(SVQ3Frames.key))
        #expect(SVQ3Frames.close(d.pixel(4, 4), key))
        #expect(d.decode(SVQ3Frames.darker))
        #expect(SVQ3Frames.close(d.pixel(4, 4), key)) // still the key frame: darker held back
        // Without the drain the darker frame (the last decoded) would never show.
        #expect(d.drain())
        #expect(SVQ3Frames.close(d.pixel(4, 4), SVQ3Frames.rgb(122, 128, 128)))
        #expect(SVQ3Frames.close(d.pixel(20, 20), key))
        #expect(!d.drain()) // only the one picture is held back
    }

    /// A low-delay stream shows each picture as it decodes, so a drain at the
    /// end gives nothing.
    @Test func aLowDelayStreamHoldsNothingBackToDrain() throws {
        let d = try Decoder() // low delay
        #expect(d.decode(SVQ3Frames.key))
        #expect(d.decode(SVQ3Frames.darker))
        #expect(!d.drain())
    }

    @Test func damagedFramesFail() throws {
        let d = try Decoder()
        var bad = SVQ3Frames.key
        bad[0] = 0x00 // not a slice header
        #expect(!d.decode(bad))
        #expect(!d.decode([]))
        #expect(!d.decode(Array(SVQ3Frames.key.prefix(4))))
        #expect(d.decode(SVQ3Frames.key))
    }

    /// A description without the sequence header's atom is still one the
    /// decoder opens (FFmpeg's defaults, the description's size); one whose
    /// header says it is longer than its atom is refused.
    @Test func theSequenceHeader() throws {
        var plain = [UInt8](SVQ3Frames.description().prefix(86))
        plain[3] = 86
        var format = qt_video_format()
        var palette = [UInt32](repeating: 0, count: 256)
        try plain.withUnsafeMutableBufferPointer { p in
            #expect(qt_video_format_of_desc(p.baseAddress, 86, &format, &palette))
            let dec = try #require(qt_vdec_new(&format))
            qt_vdec_free(dec)
        }
        var bad = SVQ3Frames.description()
        bad[86 + 12] = 0x7F // SEQH's length
        bad.withUnsafeMutableBufferPointer { p in
            #expect(qt_video_format_of_desc(p.baseAddress, UInt32(p.count), &format, &palette))
            #expect(qt_vdec_new(&format) == nil)
        }
    }
}

/// Sloppy Sokoban 1.7's "Controls" picture (PICT 10004), a QuickTime
/// picture compressed with Sorenson Video 3, the corpus's one (skipped
/// without the corpus): its YUV is FFmpeg 7.1's to the byte, and it draws.
@Suite(.trackedBlocks) struct QTSorensonVideo3Corpus {
    static let game = NSHomeDirectory() + "/VAM/corpus/batch-0030/sloppy-sokoban-17/Sloppy Sokoban 1.7 \u{192}/Sloppy Sokoban 1.7"

    /// The picture's bytes, or nil without the corpus.
    static func picture() throws -> [UInt8]? {
        guard FileManager.default.fileExists(atPath: game) else { return nil }
        var f = mac_file()
        #expect(appledouble_read_meta(game, &f))
        defer { mac_file_free(&f) }
        let all = try inspectResources(fork: UnsafePointer(f.rsrc), length: f.rsrc_len)
        return try #require(all.first { $0.type == 0x5049_4354 && $0.id == 10004 }).data
    }

    /// Its ImageDescription and image data ($8200's, after the description).
    static func image(_ pict: [UInt8]) throws -> ([UInt8], [UInt8]) {
        let i = try #require(pict.indices.first { pict[$0..<min($0 + 4, pict.count)].elementsEqual("SVQ3".utf8) }) - 4
        func be32(_ o: Int) -> Int { Int(pict[o]) << 24 | Int(pict[o + 1]) << 16 | Int(pict[o + 2]) << 8 | Int(pict[o + 3]) }
        let size = be32(i), data = be32(i + 44)
        return (Array(pict[i..<i + size]), Array(pict[i + size..<i + size + data]))
    }

    init() { ClassicImages.install() }

    @Test func sameAsFFmpeg() throws {
        guard let pict = try Self.picture() else { return }
        let (desc, data) = try Self.image(pict)
        #expect(desc.count == 111 && data.count == 49072)
        let d = try #require(desc.withUnsafeBufferPointer { svq3_open($0.baseAddress, $0.count, 352, 287) })
        defer { svq3_close(d) }
        var pic = svq3_picture()
        #expect(data.withUnsafeBufferPointer { svq3_decode(d, $0.baseAddress, $0.count, nil, nil, &pic) } == 0)
        #expect(pic.width == 352 && pic.height == 287 && pic.key)
        // FNV-1a over the planes as FFmpeg writes yuvj420p: Y, then U and V.
        var hash: UInt64 = 0xCBF2_9CE4_8422_2325
        let planes = [pic.plane.0, pic.plane.1, pic.plane.2], strides = [pic.stride.0, pic.stride.1, pic.stride.2]
        for c in 0..<3 {
            let w = c == 0 ? 352 : 176, h = c == 0 ? 287 : 144
            for y in 0..<h { for x in 0..<w { hash = (hash ^ UInt64(planes[c]![y * Int(strides[c]) + x])) &* 0x100_0000_01B3 } }
        }
        #expect(hash == 7_848_753_021_111_972_966) // FFmpeg 7.1's
    }
}

extension BlueBox {
    /// Sorenson Video 3 through the Image Compression Manager: a sequence
    /// decompressed into a GWorld, and Sloppy Sokoban's picture drawn; and
    /// its decoder at a restore (alone: that closes every host decoder).
    @Suite(.snapshots) struct SorensonVideo3Drawing {
        /// Its decoder is the host's: closed at a restore (as a save point
        /// is put back) and made again at the next sample, which predicts
        /// from the frame shown (whatever the restore left in it), not
        /// from black.
        @Test func madeAgainAfterARestore() throws {
            let d = try QTSorensonVideo3.Decoder()
            #expect(d.decode(SVQ3Frames.key))
            qt_vdecs_before_restore()
            for i in 0..<(32 * 32) { d.frame[i * 4] = 200; d.frame[i * 4 + 1] = 60; d.frame[i * 4 + 2] = 90 }
            #expect(d.decode(SVQ3Frames.skipped))
            for (x, y) in [(0, 0), (17, 9), (31, 31)] { #expect(SVQ3Frames.close(d.pixel(x, y), [200, 60, 90], within: 3)) }
            #expect(d.decode(SVQ3Frames.darker)) // and goes on from there
            #expect(SVQ3Frames.close(d.pixel(4, 4), SVQ3Frames.rgb(122, 128, 128)))
            #expect(SVQ3Frames.close(d.pixel(20, 20), [200, 60, 90], within: 3))
        }

        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(v)) }
            return p
        }

        func pixel(_ h: Int, _ v: Int) -> [Int] {
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(Int16(h), Int16(v), c)
            return [Int(rd16(c) >> 8), Int(rd16(c + 2) >> 8), Int(rd16(c + 4) >> 8)]
        }

        func gworld(_ w: Int, _ h: Int) -> UInt32 {
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, h, w), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            return rd32(gw)
        }

        func guest(_ bytes: [UInt8]) -> UInt32 {
            let p = tb_NewPtr(Int32(bytes.count), false, true)
            for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
            return p
        }

        @Test func aSequence() {
            launchTestApp()
            _ = initToolbox()
            let port = gworld(32, 32)
            let d = SVQ3Frames.description()
            let desc = tb_NewHandle(Int32(d.count), false, true)
            for (i, b) in d.enumerated() { wr8(rd32(desc) + UInt32(i), b) }
            let seq = tb_NewPtr(4, false, true)
            #expect(tb_DecompressSequenceBegin(seq, Int32(bitPattern: desc), Int32(bitPattern: port), 0, 0, 0, 0, 0, 0, 0,
                                               0) == 0)
            for f in [SVQ3Frames.key, SVQ3Frames.darker] {
                #expect(tb_DecompressSequenceFrameS(Int32(bitPattern: rd32(seq)), Int32(bitPattern: guest(f)),
                                                    Int32(f.count), 0, 0, 0) == 0)
            }
            #expect(SVQ3Frames.close(pixel(4, 4), SVQ3Frames.rgb(122, 128, 128)))
            #expect(SVQ3Frames.close(pixel(24, 24), SVQ3Frames.rgb(134, 134, 122)))
            #expect(tb_CDSequenceEnd(Int32(bitPattern: rd32(seq))) == 0)
            tb_DisposeGWorld(port)
        }

        /// The game's picture drawn by DrawPicture shows what the decoder
        /// gives (a few points of it).
        @Test func sokobansControls() throws {
            guard let pict = try QTSorensonVideo3Corpus.picture() else { return }
            launchTestApp()
            _ = initToolbox()
            let port = gworld(352, 287)
            let pic = tb_NewHandle(Int32(pict.count), false, true)
            for (i, b) in pict.enumerated() { wr8(rd32(pic) + UInt32(i), b) }
            tb_DrawPicture(pic, rect(0, 0, 287, 352))
            let (desc, data) = try QTSorensonVideo3Corpus.image(pict)
            var format = qt_video_format()
            var palette = [UInt32](repeating: 0, count: 256)
            var frame = [UInt8](repeating: 0, count: 352 * 287 * 4)
            desc.withUnsafeBufferPointer { p in
                #expect(qt_video_format_of_desc(p.baseAddress, UInt32(p.count), &format, &palette))
                let dec = qt_vdec_new(&format)
                #expect(dec != nil)
                #expect(data.withUnsafeBufferPointer { s in
                    frame.withUnsafeMutableBufferPointer { qt_vdec_decode(dec, s.baseAddress, s.count, $0.baseAddress) }
                })
                qt_vdec_free(dec)
            }
            for (x, y) in [(10, 10), (100, 40), (176, 143), (300, 200), (351, 286)] {
                let want = (0..<3).map { Int(frame[(y * 352 + x) * 4 + $0]) }
                #expect(pixel(x, y) == want, "at \(x),\(y)")
            }
            tb_DisposeGWorld(port)
        }
    }
}
