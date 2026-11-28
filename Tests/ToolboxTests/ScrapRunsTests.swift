#if canImport(AppKit)
import AppKit
import BlueBoxHost
#endif
import CCore
import Foundation
import Testing
import Toolbox

// The desk scrap between runs (PLAN.md M21 phase 2): a program's scrap
// goes to the host whole (text, RTF and the picture made from it beside
// it), and another run takes it back as it was.

private nonisolated(unsafe) var exported: [(scrap: [UInt8], text: String?, rtf: String?, pict: Int, w: Int, h: Int)] = []

private func put(_ type: String, _ bytes: [UInt8]) {
    let p = tb_NewPtr(Int32(max(bytes.count, 1)), false, true)
    for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
    #expect(tb_PutScrap(Int32(bytes.count), Int32(bitPattern: fourCC(type)), p) == 0)
}

private func get(_ type: String) -> [UInt8]? {
    let h = tb_NewHandle(0, false, false), off = tb_NewPtr(4, false, true)
    let n = tb_GetScrap(h, Int32(bitPattern: fourCC(type)), off)
    guard n >= 0 else { return nil }
    return (0..<Int(n)).map { rd8(rd32(h) + UInt32($0)) }
}

/// A small picture: a 4 by 2 image, red on the left, blue on the right.
private func picture() -> [UInt8] {
    var rgba: [UInt8] = []
    for _ in 0..<2 { for x in 0..<4 { rgba += x < 2 ? [255, 0, 0, 255] : [0, 0, 255, 255] } }
    var out: UnsafeMutablePointer<UInt8>?
    var len = 0
    #expect(machine_pict_from_rgba(rgba, 4, 2, &out, &len))
    defer { bb_free(out) }
    return Array(UnsafeBufferPointer(start: out, count: len))
}

extension BlueBox {
    @Suite struct ScrapBetweenRuns {
        /// A host image made a 'PICT' draws back as the same pixels.
        @Test func hostImagesBecomePictures() {
            launchTestApp()
            let pict = picture()
            var rgba: UnsafeMutablePointer<UInt8>?
            var w: Int32 = 0, h: Int32 = 0
            #expect(pict.withUnsafeBufferPointer { machine_picture_rgba($0.baseAddress, $0.count, &rgba, &w, &h) })
            #expect(w == 4 && h == 2)
            if let rgba {
                #expect(Array(UnsafeBufferPointer(start: rgba, count: 4)) == [255, 0, 0, 255])
                #expect(Array(UnsafeBufferPointer(start: rgba + 12, count: 4)) == [0, 0, 255, 255])
                bb_free(rgba)
            }
        }

        /// The scrap goes out whole at the program's next event call, and
        /// comes back whole in another run, private types too.
        @Test func theWholeScrapGoesOutAndComesBack() {
            launchTestApp()
            exported = []
            machine_set_scrap_handler({ x, _ in
                guard let x = x?.pointee else { return }
                exported.append((Array(UnsafeBufferPointer(start: x.scrap, count: Int(x.scrap_len))),
                                 x.text.map { String(cString: $0) },
                                 x.rtf.map { String(decoding: UnsafeBufferPointer(start: UnsafeRawPointer($0).assumingMemoryBound(to: UInt8.self), count: x.rtf_len), as: UTF8.self) },
                                 Int(x.pict_len), Int(x.width), Int(x.height)))
            }, nil)
            defer { machine_set_scrap_handler(nil, nil) }
            #expect(tb_ZeroScrap() == 0)
            put("TEXT", Array("Hello\rthere".utf8))
            // One run, Monaco 9 bold.
            put("styl", cat(be16(1), be32(0), be16(11), be16(9), be16(4), [1, 0], be16(9), be16(0), be16(0), be16(0)))
            put("PICT", picture())
            put("Mine", [1, 2, 3]) // a program's own type
            #expect(exported.isEmpty) // not until its next event call
            let e = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            _ = tb_GetNextEvent(0, e)
            #expect(exported.count == 1)
            guard let x = exported.first else { return }
            #expect(x.text == "Hello\nthere")
            #expect(x.rtf?.hasPrefix("{\\rtf1") == true && x.rtf?.contains("\\b") == true)
            #expect(x.pict > 0 && x.w == 4 && x.h == 2)
            _ = tb_GetNextEvent(0, e)
            #expect(exported.count == 1) // once per change

            // Another run: the whole scrap becomes its own.
            launchTestApp()
            machine_set_scrap(x.scrap, UInt32(x.scrap.count))
            #expect(get("Mine") == [1, 2, 3])
            #expect(get("TEXT") == Array("Hello\rthere".utf8))
            #expect(get("PICT") == picture())
            _ = tb_GetNextEvent(0, e)
            #expect(exported.count == 1) // what came in is not sent back out
            // Something that is not a scrap is left alone.
            machine_set_scrap([0, 0, 0], 3)
            #expect(get("Mine") == [1, 2, 3])
        }

        #if canImport(AppKit)
        /// On a pasteboard of its own (never the user's): the whole scrap,
        /// text, RTF and picture written; read back, the whole scrap first,
        /// then text, then a picture made a 'PICT'.
        @Test func pasteboardTypes() throws {
            launchTestApp()
            let pb = NSPasteboard(name: NSPasteboard.Name("com.bluebox.tests." + UUID().uuidString))
            defer { pb.releaseGlobally() }
            let scrap = ScrapPasteboard.entry("TEXT", Data("Hi".utf8)) + ScrapPasteboard.entry("Mine", Data([7]))
            ScrapPasteboard.write(.init(scrap: scrap, text: "Hi", rtf: Data("{\\rtf1 Hi}".utf8), pict: Data(picture())), to: pb)
            #expect(pb.string(forType: .string) == "Hi")
            #expect(pb.data(forType: .rtf) != nil)
            #expect(pb.data(forType: ScrapPasteboard.pictType) == Data(picture()))
            #expect(ScrapPasteboard.read(pb) == .scrap(scrap))
            #expect(scrap.count == 8 + 2 + 8 + 2) // padded to even

            pb.clearContents()
            pb.setString("From the host", forType: .string)
            #expect(ScrapPasteboard.read(pb) == .text("From the host"))

            pb.clearContents()
            let rep = try #require(NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: 3, pixelsHigh: 3, bitsPerSample: 8,
                                                     samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                                                     colorSpaceName: .deviceRGB, bytesPerRow: 12, bitsPerPixel: 32))
            pb.setData(rep.representation(using: .png, properties: [:]), forType: .png)
            guard case .picture(let pict)? = ScrapPasteboard.read(pb) else {
                Issue.record("no picture")
                return
            }
            ScrapPasteboard.give(.picture(pict))
            #expect(get("PICT").map { Data($0) } == pict)
        }
        #endif
    }
}
