// Classic icons and pictures as CoreGraphics images and PNG (macOS), for
// Quick Look and the browser, without AppKit (which app extensions may
// use only in part).

import CCore
import Foundation
import ForkStore
#if canImport(CoreGraphics) && canImport(ImageIO)
import CoreGraphics
import ImageIO
#endif

/// A classic file's side and where its data fork is: a file with a sidecar
/// or forks of its own, or a MacBinary file (.bin) holding both.
public struct ClassicFileContents {
    public var meta: ClassicMeta
    /// The Mac name: the MacBinary header's, else the host file's.
    public var name: String
    /// The data fork's length.
    public var dataLength: Int
    private let macBinaryData: [UInt8]?
    private let path: String

    /// nil for a file with no classic side.
    public init?(path: String) {
        self.path = path
        name = (path as NSString).lastPathComponent
        if hasClassicSide(path), let meta = ClassicMeta.read(path), meta.isClassic {
            self.meta = meta
            var st = stat()
            dataLength = stat(path, &st) == 0 ? Int(st.st_size) : 0
            macBinaryData = nil
            return
        }
        // MacBinary: only the header is read to decide.
        guard let h = FileHandle(forReadingAtPath: path) else { return nil }
        let head = Array((try? h.read(upToCount: 128)) ?? Data())
        try? h.close()
        guard head.count == 128, head.withUnsafeBufferPointer({ macbinary_detect($0.baseAddress, $0.count) }),
              let whole = try? Data(contentsOf: URL(fileURLWithPath: path)) else { return nil }
        var mf = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        let bytes = Array(whole)
        bb_hold_begin() // its tracked blocks, held from a restore on the machine's thread
        defer { bb_hold_end() }
        guard bytes.withUnsafeBufferPointer({ macbinary_parse($0.baseAddress, $0.count, &mf, &err, err.count) })
        else { return nil }
        defer { mac_file_free(&mf) }
        meta = ClassicMeta(mf)
        dataLength = mf.data_len
        macBinaryData = mf.data.map { Array(UnsafeBufferPointer(start: $0, count: mf.data_len)) } ?? []
        let n = macRomanText(meta.name)
        if !n.isEmpty { name = n }
    }

    public var isMacBinary: Bool { macBinaryData != nil }

    /// The data fork, or its first max bytes.
    public func data(max: Int = Int.max) -> [UInt8] {
        if let macBinaryData { return Array(macBinaryData.prefix(max)) }
        guard let h = FileHandle(forReadingAtPath: path) else { return [] }
        defer { try? h.close() }
        return Array((try? h.read(upToCount: max)) ?? Data())
    }
}

#if canImport(CoreGraphics) && canImport(ImageIO)
/// An RGBA image (not premultiplied: alpha 0 or 255, as icons and drawn
/// pictures are) as a CGImage.
public func cgImage(rgba: [UInt8], width: Int, height: Int) -> CGImage? {
    guard width > 0, height > 0, rgba.count >= width * height * 4,
          let provider = CGDataProvider(data: Data(rgba) as CFData) else { return nil }
    return CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: width * 4,
                   space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
                   provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)
}

public func cgImage(_ icon: IconImage) -> CGImage? { cgImage(rgba: icon.rgba, width: icon.size, height: icon.size) }

/// PNG of an RGBA image.
public func pngData(rgba: [UInt8], width: Int, height: Int) -> Data? {
    guard let image = cgImage(rgba: rgba, width: width, height: height) else { return nil }
    let out = NSMutableData()
    guard let dest = CGImageDestinationCreateWithData(out as CFMutableData, "public.png" as CFString, 1, nil)
    else { return nil }
    CGImageDestinationAddImage(dest, image, nil)
    return CGImageDestinationFinalize(dest) ? out as Data : nil
}

/// Draw an icon (pixel art) as large as fits a square of side points in
/// ctx, centred, in whole multiples of its pixels where it can.
public func drawIcon(_ icons: [IconImage], in ctx: CGContext, size: CGSize) {
    guard let large = icons.max(by: { $0.size < $1.size }), let image = cgImage(large) else { return }
    let side = min(size.width, size.height)
    let whole = floor(side / CGFloat(large.size))
    let drawn = whole >= 1 ? whole * CGFloat(large.size) : side
    ctx.interpolationQuality = .none
    ctx.draw(image, in: CGRect(x: (size.width - drawn) / 2, y: (size.height - drawn) / 2, width: drawn, height: drawn))
}
#else
/// PNG of an RGBA image, without ImageIO (Linux): its rows stored, not
/// compressed, as the screen's snapshots are (qd_screen.c).
public func pngData(rgba: [UInt8], width: Int, height: Int) -> Data? {
    guard width > 0, height > 0, rgba.count >= width * height * 4 else { return nil }
    var raw = [UInt8]()
    raw.reserveCapacity((width * 4 + 1) * height)
    for y in 0..<height {
        raw.append(0) // no filter
        raw += rgba[y * width * 4 ..< (y + 1) * width * 4]
    }
    // A zlib stream of stored deflate blocks, then its Adler-32.
    var z: [UInt8] = [0x78, 0x01]
    var i = 0
    repeat {
        let n = min(65535, raw.count - i)
        z += [i + n == raw.count ? 1 : 0, UInt8(n & 0xFF), UInt8(n >> 8), UInt8(~n & 0xFF), UInt8((~n >> 8) & 0xFF)]
        z += raw[i ..< i + n]
        i += n
    } while i < raw.count
    var a: UInt32 = 1, b: UInt32 = 0
    for byte in raw {
        a = (a + UInt32(byte)) % 65521
        b = (b + a) % 65521
    }
    z += be32(b << 16 | a)
    var header = be32(UInt32(width)) + be32(UInt32(height))
    header += [8, 6, 0, 0, 0] // 8 bits, RGBA, deflate, adaptive filters, not interlaced
    var png: [UInt8] = [0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]
    png += pngChunk("IHDR", header) + pngChunk("IDAT", z) + pngChunk("IEND", [])
    return Data(png)
}

private func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8(v >> 16 & 0xFF), UInt8(v >> 8 & 0xFF), UInt8(v & 0xFF)] }

private let crcTable: [UInt32] = (0..<256).map { n -> UInt32 in
    var c = UInt32(n)
    for _ in 0..<8 { c = c & 1 != 0 ? 0xEDB8_8320 ^ (c >> 1) : c >> 1 }
    return c
}

private func pngChunk(_ type: String, _ body: [UInt8]) -> [UInt8] {
    let typed = Array(type.utf8) + body
    var crc: UInt32 = 0xFFFF_FFFF
    for byte in typed { crc = crcTable[Int((crc ^ UInt32(byte)) & 0xFF)] ^ (crc >> 8) }
    return be32(UInt32(body.count)) + typed + be32(crc ^ 0xFFFF_FFFF)
}
#endif
