#if canImport(AVFoundation)
import AVFoundation
import CCore
import Foundation
import Testing
import Toolbox

/// An H.264 movie with B-frames (frames reordered, a ctts table), as
/// AVFoundation writes one, played by our decoders through VideoToolbox:
/// every frame in display order the one written for that time, each
/// sample given the decoder once, faster than the movie plays.
@Suite(.trackedBlocks) struct QTH264 {
    static let frames = 90, width = 320, height = 240

    /// Frame i a flat grey of 20 + 2i.
    func writeMovie(_ url: URL) throws {
        try? FileManager.default.removeItem(at: url)
        let writer = try AVAssetWriter(outputURL: url, fileType: .mov)
        let settings: [String: Any] = [
            AVVideoCodecKey: AVVideoCodecType.h264, AVVideoWidthKey: Self.width, AVVideoHeightKey: Self.height,
            AVVideoCompressionPropertiesKey: [AVVideoProfileLevelKey: AVVideoProfileLevelH264HighAutoLevel,
                                              AVVideoAllowFrameReorderingKey: true, AVVideoMaxKeyFrameIntervalKey: 30],
        ]
        let input = AVAssetWriterInput(mediaType: .video, outputSettings: settings)
        let adaptor = AVAssetWriterInputPixelBufferAdaptor(assetWriterInput: input, sourcePixelBufferAttributes: [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
            kCVPixelBufferWidthKey as String: Self.width, kCVPixelBufferHeightKey as String: Self.height,
        ])
        writer.add(input)
        #expect(writer.startWriting())
        writer.startSession(atSourceTime: .zero)
        for i in 0..<Self.frames {
            while !input.isReadyForMoreMediaData { usleep(1000) }
            var pb: CVPixelBuffer?
            CVPixelBufferPoolCreatePixelBuffer(nil, try #require(adaptor.pixelBufferPool), &pb)
            let b = try #require(pb)
            CVPixelBufferLockBaseAddress(b, [])
            let base = CVPixelBufferGetBaseAddress(b)!.assumingMemoryBound(to: UInt8.self)
            let rb = CVPixelBufferGetBytesPerRow(b), v = UInt8(20 + 2 * i)
            for y in 0..<Self.height {
                for x in 0..<Self.width {
                    let o = y * rb + x * 4
                    base[o] = v
                    base[o + 1] = v
                    base[o + 2] = v
                    base[o + 3] = 255
                }
            }
            CVPixelBufferUnlockBaseAddress(b, [])
            #expect(adaptor.append(b, withPresentationTime: CMTime(value: CMTimeValue(i), timescale: 30)))
        }
        input.markAsFinished()
        let done = DispatchSemaphore(value: 0)
        writer.finishWriting { done.signal() }
        done.wait()
        #expect(writer.status == .completed)
    }

    /// The moov atom and the movie's time scale.
    func moov(_ data: [UInt8]) -> ([UInt8], Int32)? {
        func be32(_ o: Int) -> Int { Int(data[o]) << 24 | Int(data[o + 1]) << 16 | Int(data[o + 2]) << 8 | Int(data[o + 3]) }
        var o = 0
        while o + 8 <= data.count {
            let size = be32(o)
            guard size >= 8, o + size <= data.count else { return nil }
            if String(decoding: data[o + 4..<o + 8], as: UTF8.self) == "moov" {
                let m = Array(data[o..<o + size])
                // mvhd's time scale: version 0, after its header, flags and two dates
                if let r = m.indices.first(where: { $0 + 4 <= m.count && String(decoding: m[$0..<$0 + 4], as: UTF8.self) == "mvhd" }) {
                    let s = Int(m[r + 16]) << 24 | Int(m[r + 17]) << 16 | Int(m[r + 18]) << 8 | Int(m[r + 19])
                    return (m, Int32(s))
                }
            }
            o += size
        }
        return nil
    }

    @Test func bFramesPlayInOrderAtFullRate() throws {
        let url = testTempRoot.appendingPathComponent("bluebox-h264-\(getpid()).mov")
        try writeMovie(url)
        defer { try? FileManager.default.removeItem(at: url) }
        let data = [UInt8](try Data(contentsOf: url))
        let (m, scale) = try #require(moov(data))
        #expect(m.indices.contains { $0 + 4 <= m.count && String(decoding: m[$0..<$0 + 4], as: UTF8.self) == "ctts" },
                "the movie should have its frames reordered")
        let p = try #require(m.withUnsafeBufferPointer { qt_native_open($0.baseAddress, UInt32($0.count), url.path, scale, nil, 0) })
        defer { qt_native_close(p) }
        var serial: UInt32 = 0, w: Int32 = 0, h: Int32 = 0
        var rgba: UnsafeMutablePointer<UInt8>?
        defer { bb_free(rgba) }
        let start = Date()
        var wrong: [Int] = []
        for i in 0..<Self.frames {
            let ms = Int64(i) * 1000 / 30 + 5 // a little into each frame's time
            #expect(qt_native_frame(p, ms, &serial, &rgba, &w, &h), "frame \(i)")
            let px = rgba.map { Int($0[(Int(h) / 2 * Int(w) + Int(w) / 2) * 4]) } ?? -1
            if abs(px - (20 + 2 * i)) > 4 { wrong.append(i) }
        }
        let seconds = Date().timeIntervalSince(start)
        #expect(wrong.isEmpty, "frames shown wrong: \(wrong)")
        #expect(w == Int32(Self.width) && h == Int32(Self.height))
        // Three seconds of movie decoded in well under three seconds.
        #expect(seconds < 1.5, "\(seconds) s")
        #expect(qt_native_decoder_calls(p) == UInt32(Self.frames), "each sample decoded once")
    }
}
#endif
