import BlueBoxHost
import Foundation
import Testing
import Toolbox

/// Motion JPEG B: fields of marker-less JPEG put back together for the host's
/// JPEG decoder, one field or two interleaved, in the order the 'fiel' atom
/// says, with JPEG's standard Huffman tables when a field has none; and the
/// compressor's fields read back.
@Suite(.trackedBlocks) struct QTMotionJPEGB {
    static let mjpb: UInt32 = 0x6D6A_7062
    static let width = 64, height = 32

    init() { ClassicImages.install() }

    /// A frame of 0x00RRGGBB: a gradient, or the same with rows of its own.
    func picture(_ w: Int, _ h: Int, seed: Int) -> [UInt32] {
        (0..<w * h).map { i in
            let x = i % w, y = i / w
            let r = UInt32((x * 4 + seed * 60) & 255), g = UInt32((y * 8 + seed * 30) & 255), b = UInt32(seed == 0 ? 40 : 200)
            return r << 16 | g << 8 | b
        }
    }

    /// One field from the compressor (a frame of w by h).
    func field(_ px: [UInt32], _ w: Int, _ h: Int) throws -> [UInt8] {
        var f = qt_venc_format(format: Self.mjpb, width: Int32(w), height: Int32(h), depth: 24, quality: 0x3FF)
        var out: UnsafeMutablePointer<UInt8>?
        let n = px.withUnsafeBufferPointer { qt_venc_encode(&f, $0.baseAddress, nil, &out) }
        let p = try #require(out)
        defer { bb_free(p) }
        return Array(UnsafeBufferPointer(start: p, count: n))
    }

    /// An ImageDescription for the frame, with a 'fiel' atom (count, detail) when given.
    func description(fiel: (UInt8, UInt8)? = nil) -> [UInt8] {
        var d = [UInt8](repeating: 0, count: 86)
        let size = 86 + (fiel == nil ? 0 : 10)
        d[3] = UInt8(size)
        d[4] = 0x6D; d[5] = 0x6A; d[6] = 0x70; d[7] = 0x62
        d[32] = UInt8(Self.width >> 8); d[33] = UInt8(Self.width & 255)
        d[34] = UInt8(Self.height >> 8); d[35] = UInt8(Self.height & 255)
        d[83] = 24
        d[84] = 0xFF; d[85] = 0xFF
        if let (count, detail) = fiel { d += [0, 0, 0, 10] + Array("fiel".utf8) + [count, detail] }
        return d
    }

    func decode(_ sample: [UInt8], desc: [UInt8]) throws -> [UInt8] {
        #expect(qt_vdec_supported(Self.mjpb, 24))
        var frame = [UInt8](repeating: 0, count: Self.width * Self.height * 4)
        try desc.withUnsafeBufferPointer { d in
            var format = qt_video_format(format: Self.mjpb, width: Int32(Self.width), height: Int32(Self.height),
                                         depth: 24, palette: nil, desc: d.baseAddress, desc_len: UInt32(d.count))
            let dec = try #require(qt_vdec_new(&format))
            defer { qt_vdec_free(dec) }
            let ok = sample.withUnsafeBufferPointer { s in
                frame.withUnsafeMutableBufferPointer { qt_vdec_decode(dec, s.baseAddress, s.count, $0.baseAddress) }
            }
            #expect(ok)
        }
        return frame
    }

    /// The peak signal-to-noise ratio of RGBA rows (every step-th from first) against a picture.
    func psnr(_ rgba: [UInt8], _ px: [UInt32], first: Int = 0, step: Int = 1) -> Double {
        var err = 0.0, n = 0
        for (k, y) in stride(from: first, to: Self.height, by: step).enumerated() {
            for x in 0..<Self.width {
                let v = px[k * Self.width + x], o = (y * Self.width + x) * 4
                for (c, s) in [16, 8, 0].enumerated() {
                    let d = Double(rgba[o + c]) - Double((v >> UInt32(s)) & 255)
                    err += d * d
                    n += 1
                }
            }
        }
        return err == 0 ? 99 : 10 * log10(255 * 255 / (err / Double(n)))
    }

    func be32(_ b: [UInt8], _ o: Int) -> Int { Int(b[o]) << 24 | Int(b[o + 1]) << 16 | Int(b[o + 2]) << 8 | Int(b[o + 3]) }
    func put32(_ b: inout [UInt8], _ o: Int, _ v: Int) {
        for i in 0..<4 { b[o + i] = UInt8((v >> (24 - 8 * i)) & 255) }
    }

    @Test func oneFieldIsTheWholeFrame() throws {
        let px = picture(Self.width, Self.height, seed: 0)
        let f = try field(px, Self.width, Self.height)
        #expect(Array(f[4..<8]) == Array("mjpg".utf8))
        #expect(!(f[0] == 0xFF && f[1] == 0xD8)) // no markers
        #expect(be32(f, 8) == f.count && be32(f, 16) == 0)
        #expect(psnr(try decode(f, desc: description()), px) > 30)
    }

    @Test func twoFieldsInterleaveInTheirOrder() throws {
        let top = picture(Self.width, Self.height / 2, seed: 0), bottom = picture(Self.width, Self.height / 2, seed: 1)
        var a = try field(top, Self.width, Self.height / 2)
        let b = try field(bottom, Self.width, Self.height / 2)
        put32(&a, 16, a.count) // the next field follows
        let frame = try decode(a + b, desc: description(fiel: (2, 1)))
        #expect(psnr(frame, top, first: 0, step: 2) > 30)
        #expect(psnr(frame, bottom, first: 1, step: 2) > 30)
        // detail 6: the bottom field first
        let swapped = try decode(a + b, desc: description(fiel: (2, 6)))
        #expect(psnr(swapped, top, first: 1, step: 2) > 30)
        #expect(psnr(swapped, bottom, first: 0, step: 2) > 30)
    }

    @Test func oneOfTwoFieldsIsLineDoubled() throws {
        let px = picture(Self.width, Self.height / 2, seed: 0)
        let frame = try decode(try field(px, Self.width, Self.height / 2), desc: description(fiel: (2, 1)))
        #expect(psnr(frame, px, first: 0, step: 2) > 30)
        #expect(psnr(frame, px, first: 1, step: 2) > 30)
    }

    /// A field without Huffman tables of its own decodes with JPEG's
    /// standard ones (annex K), which the host's encoder writes: the same
    /// picture with the field's tables taken out.
    @Test func standardHuffmanTables() throws {
        let px = picture(Self.width, Self.height, seed: 1)
        var f = try field(px, Self.width, Self.height)
        let dht = be32(f, 24)
        #expect(dht > 0 && Int(f[dht]) << 8 | Int(f[dht + 1]) == 2 + 2 * (17 + 12) + 2 * (17 + 162))
        let own = try decode(f, desc: description())
        #expect(psnr(own, px) > 30)
        put32(&f, 24, 0)
        #expect(try decode(f, desc: description()) == own)
    }

    /// A JPEG without restart markers becomes a field with its stuffed
    /// 0xFF bytes kept and their 0s dropped (libjpeg's JPEGs, on Linux).
    @Test func stuffedBytesStay() throws {
        let sof: [UInt8] = [0xFF, 0xC0, 0, 11, 8, 0, 8, 0, 8, 1, 1, 0x11, 0]
        let sos: [UInt8] = [0xFF, 0xDA, 0, 8, 1, 1, 0, 0, 63, 0]
        let jpeg: [UInt8] = [0xFF, 0xD8] + sof + sos + [0x12, 0xFF, 0x00, 0x34, 0xFF, 0x00] + [0xFF, 0xD9]
        var n = 0
        let p = try #require(jpeg.withUnsafeBufferPointer { qt_mjpb_from_jpeg($0.baseAddress, $0.count, &n) })
        defer { bb_free(p) }
        let f = Array(UnsafeBufferPointer(start: p, count: n))
        let sod = be32(f, 36)
        #expect(Array(f[sod...]) == [0x12, 0xFF, 0x34, 0xFF])
    }

    @Test func damagedFieldsFail() throws {
        var f = try field(picture(Self.width, Self.height, seed: 0), Self.width, Self.height)
        f[4] = 0x58 // not 'mjpg'
        var frame = [UInt8](repeating: 0, count: Self.width * Self.height * 4)
        let desc = description()
        try desc.withUnsafeBufferPointer { d in
            var format = qt_video_format(format: Self.mjpb, width: Int32(Self.width), height: Int32(Self.height),
                                         depth: 24, palette: nil, desc: d.baseAddress, desc_len: UInt32(d.count))
            let dec = try #require(qt_vdec_new(&format))
            defer { qt_vdec_free(dec) }
            for sample in [f, Array(f.prefix(20)), []] {
                let ok = sample.withUnsafeBufferPointer { s in
                    frame.withUnsafeMutableBufferPointer { qt_vdec_decode(dec, s.baseAddress, s.count, $0.baseAddress) }
                }
                #expect(!ok)
            }
        }
    }
}

/// Opt in, for checking a decoder against another player: with
/// BLUEBOX_MOVIE_FRAMES set to "movie:dir:fps:count", the movie's frames
/// (count of them, at fps) written to dir as raw RGBA, frame-NNNN.rgba, for
/// comparing by PSNR.
@Suite(.trackedBlocks) struct QTMovieFrames {
    @Test func dumpFrames() throws {
        guard let spec = ProcessInfo.processInfo.environment["BLUEBOX_MOVIE_FRAMES"] else { return }
        ClassicImages.install()
        let parts = spec.split(separator: ":").map(String.init)
        try #require(parts.count == 4)
        let path = parts[0], dir = parts[1], fps = Double(parts[2]) ?? 10, count = Int(parts[3]) ?? 10
        let data = [UInt8](try Data(contentsOf: URL(fileURLWithPath: path)))
        func be32(_ o: Int) -> Int { Int(data[o]) << 24 | Int(data[o + 1]) << 16 | Int(data[o + 2]) << 8 | Int(data[o + 3]) }
        var o = 0, moov: [UInt8] = []
        while o + 8 <= data.count, moov.isEmpty {
            let size = be32(o)
            guard size >= 8, o + size <= data.count else { break }
            if String(decoding: data[o + 4..<o + 8], as: UTF8.self) == "moov" { moov = Array(data[o..<o + size]) }
            o += size
        }
        let r = try #require(moov.indices.first { $0 + 4 <= moov.count && String(decoding: moov[$0..<$0 + 4], as: UTF8.self) == "mvhd" })
        let scale = Int32(Int(moov[r + 16]) << 24 | Int(moov[r + 17]) << 16 | Int(moov[r + 18]) << 8 | Int(moov[r + 19]))
        let p = try #require(moov.withUnsafeBufferPointer { qt_native_open($0.baseAddress, UInt32($0.count), path, scale, nil, 0) })
        defer { qt_native_close(p) }
        var serial: UInt32 = 0, w: Int32 = 0, h: Int32 = 0
        var rgba: UnsafeMutablePointer<UInt8>?
        defer { bb_free(rgba) }
        for i in 0..<count {
            guard qt_native_frame(p, Int64(Double(i) * 1000 / fps + 1), &serial, &rgba, &w, &h), let px = rgba else { break }
            try Data(UnsafeBufferPointer(start: px, count: Int(w * h * 4)))
                .write(to: URL(fileURLWithPath: dir).appendingPathComponent(String(format: "frame-%04d.rgba", i)))
        }
        print("frames \(w)x\(h)")
    }
}
