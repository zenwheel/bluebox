// The desk scrap on the host's pasteboard (PLAN.md M21 phase 2): what a
// program put in its scrap goes out whole, so another run takes it back as
// it was (private types too), with text, RTF and the picture beside it for
// the host's own programs; what comes back is that whole scrap when the
// pasteboard holds one, else the host's styled text (RTF, made 'TEXT' and
// 'styl'), else its text, else its picture made a 'PICT'.

#if canImport(AppKit)
import AppKit
import CCore
import Toolbox

public enum ScrapPasteboard {
    /// The whole desk scrap, as the Scrap Manager keeps it.
    public static let scrapType = NSPasteboard.PasteboardType("com.bluebox.scrap")
    /// QuickDraw's pictures, as the classic Mac OS put them on the pasteboard.
    public static let pictType = NSPasteboard.PasteboardType("com.apple.pict")

    /// What a program's scrap gives the host, copied off the emulator thread.
    public struct Export: Sendable {
        public var scrap: Data
        public var text: String?
        public var rtf: Data?
        public var pict: Data?
        public var png: Data?

        public init(scrap: Data, text: String? = nil, rtf: Data? = nil, pict: Data? = nil, png: Data? = nil) {
            self.scrap = scrap
            self.text = text
            self.rtf = rtf
            self.pict = pict
            self.png = png
        }

        /// From the machine's export (machine_set_scrap_handler).
        public init(_ x: machine_scrap_export) {
            scrap = x.scrap.map { Data(bytes: $0, count: Int(x.scrap_len)) } ?? Data()
            text = x.text.map { String(cString: $0) }
            rtf = x.rtf.map { Data(bytes: $0, count: x.rtf_len) }
            pict = x.pict.map { Data(bytes: $0, count: Int(x.pict_len)) }
            if let rgba = x.rgba, x.width > 0, x.height > 0 {
                png = ScrapPasteboard.png(rgba: rgba, width: Int(x.width), height: Int(x.height))
            }
        }
    }

    /// Write a program's scrap to a pasteboard; its change count after.
    @discardableResult
    public static func write(_ x: Export, to pb: NSPasteboard) -> Int {
        pb.clearContents()
        let item = NSPasteboardItem()
        item.setData(x.scrap, forType: scrapType)
        if let rtf = x.rtf { item.setData(rtf, forType: .rtf) }
        if let text = x.text { item.setString(text, forType: .string) }
        if let png = x.png { item.setData(png, forType: .png) }
        if let pict = x.pict { item.setData(pict, forType: pictType) }
        pb.writeObjects([item])
        return pb.changeCount
    }

    /// What the host's pasteboard gives a program.
    public enum Import: Equatable {
        /// A whole scrap (another run's).
        case scrap(Data)
        case text(String)
        /// Styled text (RTF), with its plain text: 'TEXT' and 'styl'.
        case styled(Data, String?)
        /// A picture, as a 'PICT'.
        case picture(Data)
    }

    public static func read(_ pb: NSPasteboard) -> Import? {
        if let scrap = pb.data(forType: scrapType), !scrap.isEmpty { return .scrap(scrap) }
        if let rtf = pb.data(forType: .rtf), !rtf.isEmpty { return .styled(rtf, pb.string(forType: .string)) }
        if let text = pb.string(forType: .string) { return .text(text) }
        if let pict = pb.data(forType: pictType), !pict.isEmpty { return .picture(pict) }
        guard let data = pb.data(forType: .png) ?? pb.data(forType: .tiff),
              let rep = NSBitmapImageRep(data: data), let pict = pict(from: rep) else { return nil }
        return .picture(pict)
    }

    /// Hand it to the machine: it becomes the program's scrap at its next
    /// look at it.
    public static func give(_ i: Import) {
        switch i {
        case .scrap(let d):
            d.withUnsafeBytes { machine_set_scrap($0.bindMemory(to: UInt8.self).baseAddress, UInt32(d.count)) }
        case .text(let t):
            t.withCString { machine_set_clipboard_text($0) }
        case .styled(let rtf, let plain):
            rtf.withUnsafeBytes { raw in
                let p = raw.bindMemory(to: UInt8.self).baseAddress
                if let plain {
                    plain.withCString { machine_set_clipboard_rtf(p, rtf.count, $0) }
                } else {
                    machine_set_clipboard_rtf(p, rtf.count, nil)
                }
            }
        case .picture(let p):
            let scrap = entry("PICT", p)
            scrap.withUnsafeBytes { machine_set_scrap($0.bindMemory(to: UInt8.self).baseAddress, UInt32(scrap.count)) }
        }
    }

    /// One entry of a scrap: its type, length and data padded to even.
    public static func entry(_ type: String, _ data: Data) -> Data {
        var out = Data(type.utf8.prefix(4))
        let n = UInt32(data.count)
        out += [UInt8(n >> 24), UInt8((n >> 16) & 0xFF), UInt8((n >> 8) & 0xFF), UInt8(n & 0xFF)]
        out += data
        if data.count % 2 == 1 { out.append(0) }
        return out
    }

    static func png(rgba: UnsafePointer<UInt8>, width: Int, height: Int) -> Data? {
        guard let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: width, pixelsHigh: height, bitsPerSample: 8,
                                         samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
                                         bytesPerRow: width * 4, bitsPerPixel: 32),
              let dest = rep.bitmapData else { return nil }
        memcpy(dest, rgba, width * height * 4)
        return rep.representation(using: .png, properties: [:])
    }

    /// The host's image as a 'PICT' (its pixels, drawn on white).
    public static func pict(from rep: NSBitmapImageRep) -> Data? {
        let w = rep.pixelsWide, h = rep.pixelsHigh
        guard w > 0, h > 0, w <= 8192, h <= 8192,
              let flat = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: w, pixelsHigh: h, bitsPerSample: 8,
                                          samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                                          colorSpaceName: .deviceRGB, bytesPerRow: w * 4, bitsPerPixel: 32),
              let pixels = flat.bitmapData else { return nil }
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: flat)
        NSColor.white.setFill()
        NSRect(x: 0, y: 0, width: w, height: h).fill()
        rep.draw(in: NSRect(x: 0, y: 0, width: w, height: h))
        NSGraphicsContext.restoreGraphicsState()
        var out: UnsafeMutablePointer<UInt8>?
        var len = 0
        guard machine_pict_from_rgba(pixels, Int32(w), Int32(h), &out, &len), let out else { return nil }
        defer { bb_host_free(out) }
        return Data(bytes: out, count: len)
    }
}
#endif
