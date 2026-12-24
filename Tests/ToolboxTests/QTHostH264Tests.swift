import Testing
import Toolbox

/// The host's H.264 decoder reached through hostvideo.h directly:
/// VideoToolbox on macOS, GStreamer on Linux (hostvideo_gst.c).  One 16x16
/// Constrained Baseline key frame, made with ffmpeg and embedded here, so the
/// test runs wherever the host has an H.264 decoder and skips cleanly where
/// it does not (a Linux box without gstreamer1.0-libav, say), never breaking
/// the macOS run.  QTH264Tests covers reordered B-frames end to end through
/// qt_native, but only on macOS (it needs AVFoundation to write the movie).
@Suite(.trackedBlocks) struct QTHostH264 {
    private static let avc1: UInt32 = 0x6176_6331

    /// A 16x16 H.264 (Constrained Baseline) ImageDescription with its avcC, made
    /// with ffmpeg; the sole key frame's sample follows.
    private static let desc: [UInt8] = [
        0, 0, 0, 167, 97, 118, 99, 49, 0, 0, 0, 0, 0, 0, 0, 1,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 16, 0, 16, 0, 72, 0, 0, 0, 72, 0, 0, 0, 0, 0, 0,
        0, 1, 21, 76, 97, 118, 99, 54, 49, 46, 49, 57, 46, 49, 48, 48,
        32, 108, 105, 98, 120, 50, 54, 52, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 24, 255, 255, 0, 0, 0, 45, 97, 118, 99, 67, 1, 66,
        192, 10, 255, 225, 0, 21, 103, 66, 192, 10, 221, 236, 4, 64, 0, 0,
        3, 0, 64, 0, 0, 3, 2, 131, 196, 137, 224, 1, 0, 5, 104, 206,
        15, 44, 128, 0, 0, 0, 16, 112, 97, 115, 112, 0, 0, 0, 1, 0,
        0, 0, 1, 0, 0, 0, 20, 98, 116, 114, 116, 0, 0, 0, 0, 0,
        0, 35, 133, 0, 0, 35, 133,
    ]
    private static let keyFrame: [UInt8] = [
        0, 0, 2, 94, 6, 5, 255, 255, 90, 220, 69, 233, 189, 230, 217, 72,
        183, 150, 44, 216, 32, 217, 35, 238, 239, 120, 50, 54, 52, 32, 45, 32,
        99, 111, 114, 101, 32, 49, 54, 52, 32, 114, 51, 49, 48, 56, 32, 51,
        49, 101, 49, 57, 102, 57, 32, 45, 32, 72, 46, 50, 54, 52, 47, 77,
        80, 69, 71, 45, 52, 32, 65, 86, 67, 32, 99, 111, 100, 101, 99, 32,
        45, 32, 67, 111, 112, 121, 108, 101, 102, 116, 32, 50, 48, 48, 51, 45,
        50, 48, 50, 51, 32, 45, 32, 104, 116, 116, 112, 58, 47, 47, 119, 119,
        119, 46, 118, 105, 100, 101, 111, 108, 97, 110, 46, 111, 114, 103, 47, 120,
        50, 54, 52, 46, 104, 116, 109, 108, 32, 45, 32, 111, 112, 116, 105, 111,
        110, 115, 58, 32, 99, 97, 98, 97, 99, 61, 48, 32, 114, 101, 102, 61,
        49, 32, 100, 101, 98, 108, 111, 99, 107, 61, 49, 58, 48, 58, 48, 32,
        97, 110, 97, 108, 121, 115, 101, 61, 48, 120, 49, 58, 48, 120, 49, 49,
        49, 32, 109, 101, 61, 104, 101, 120, 32, 115, 117, 98, 109, 101, 61, 55,
        32, 112, 115, 121, 61, 49, 32, 112, 115, 121, 95, 114, 100, 61, 49, 46,
        48, 48, 58, 48, 46, 48, 48, 32, 109, 105, 120, 101, 100, 95, 114, 101,
        102, 61, 48, 32, 109, 101, 95, 114, 97, 110, 103, 101, 61, 49, 54, 32,
        99, 104, 114, 111, 109, 97, 95, 109, 101, 61, 49, 32, 116, 114, 101, 108,
        108, 105, 115, 61, 49, 32, 56, 120, 56, 100, 99, 116, 61, 48, 32, 99,
        113, 109, 61, 48, 32, 100, 101, 97, 100, 122, 111, 110, 101, 61, 50, 49,
        44, 49, 49, 32, 102, 97, 115, 116, 95, 112, 115, 107, 105, 112, 61, 49,
        32, 99, 104, 114, 111, 109, 97, 95, 113, 112, 95, 111, 102, 102, 115, 101,
        116, 61, 45, 50, 32, 116, 104, 114, 101, 97, 100, 115, 61, 49, 32, 108,
        111, 111, 107, 97, 104, 101, 97, 100, 95, 116, 104, 114, 101, 97, 100, 115,
        61, 49, 32, 115, 108, 105, 99, 101, 100, 95, 116, 104, 114, 101, 97, 100,
        115, 61, 48, 32, 110, 114, 61, 48, 32, 100, 101, 99, 105, 109, 97, 116,
        101, 61, 49, 32, 105, 110, 116, 101, 114, 108, 97, 99, 101, 100, 61, 48,
        32, 98, 108, 117, 114, 97, 121, 95, 99, 111, 109, 112, 97, 116, 61, 48,
        32, 99, 111, 110, 115, 116, 114, 97, 105, 110, 101, 100, 95, 105, 110, 116,
        114, 97, 61, 48, 32, 98, 102, 114, 97, 109, 101, 115, 61, 48, 32, 119,
        101, 105, 103, 104, 116, 112, 61, 48, 32, 107, 101, 121, 105, 110, 116, 61,
        49, 32, 107, 101, 121, 105, 110, 116, 95, 109, 105, 110, 61, 49, 32, 115,
        99, 101, 110, 101, 99, 117, 116, 61, 52, 48, 32, 105, 110, 116, 114, 97,
        95, 114, 101, 102, 114, 101, 115, 104, 61, 48, 32, 114, 99, 61, 99, 114,
        102, 32, 109, 98, 116, 114, 101, 101, 61, 48, 32, 99, 114, 102, 61, 50,
        51, 46, 48, 32, 113, 99, 111, 109, 112, 61, 48, 46, 54, 48, 32, 113,
        112, 109, 105, 110, 61, 48, 32, 113, 112, 109, 97, 120, 61, 54, 57, 32,
        113, 112, 115, 116, 101, 112, 61, 52, 32, 105, 112, 95, 114, 97, 116, 105,
        111, 61, 49, 46, 52, 48, 32, 97, 113, 61, 49, 58, 49, 46, 48, 48,
        0, 128, 0, 0, 0, 20, 101, 136, 132, 4, 188, 70, 40, 0, 10, 139,
        199, 0, 1, 40, 216, 224, 0, 47, 173, 128,
    ]

    @Test func decodesABaselineKeyFrame() throws {
        // Skip where the host has no H.264 decoder (e.g. no GStreamer plugin).
        guard hostvideo_supported(Self.avc1) else { return }
        let d = try Self.desc.withUnsafeBufferPointer { desc -> OpaquePointer in
            try #require(hostvideo_open(Self.avc1, 16, 16, desc.baseAddress, desc.count))
        }
        // hostvideo_live counts the decoders open; ours is one of them (at
        // least one, however many other tests hold at the same time).
        #expect(hostvideo_live() >= 1)
        var frame = [UInt8](repeating: 0, count: 16 * 16 * 4)
        let ok = Self.keyFrame.withUnsafeBufferPointer { s in
            frame.withUnsafeMutableBufferPointer { hostvideo_decode(d, s.baseAddress, s.count, $0.baseAddress) }
        }
        hostvideo_close(d)
        #expect(ok, "the key frame should decode")

        // A real picture came out: every pixel opaque, and most of them red
        // (the source frame was solid red), not a cleared or grey buffer.
        var opaque = 0, reddish = 0
        for i in stride(from: 0, to: frame.count, by: 4) {
            if frame[i + 3] == 255 { opaque += 1 }
            let r = Int(frame[i]), g = Int(frame[i + 1]), b = Int(frame[i + 2])
            if r > g + 40 && r > b + 40 { reddish += 1 }
        }
        #expect(opaque == 16 * 16, "alpha should be 255 everywhere")
        #expect(reddish > 16 * 16 / 2, "the frame should be mostly red")
    }
}
