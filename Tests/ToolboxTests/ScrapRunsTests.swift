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

private func pstr(_ s: String) -> UInt32 {
    let p = tb_NewPtr(256, false, true)
    guestPString(s, at: p)
    return p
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

        /// The host's RTF comes in as styled text: 'TEXT' in MacRoman and a
        /// 'styl' run for each change of font, size, face or colour.
        @Test func hostRTFBecomesStyledText() {
            launchTestApp()
            _ = initToolbox()
            let rtf = "{\\rtf1\\ansi\\ansicpg1252{\\fonttbl\\f0\\fnil Monaco;\\f1\\fnil Times;}"
                + "{\\colortbl;\\red255\\green0\\blue0;}{\\*\\generator Test;}"
                + "\\f0\\fs18 Plain \\b bold\\b0 \\par{\\f1\\fs24\\i\\cf1 caf\\'e9 \\u8212?}}"
            let bytes = Array(rtf.utf8)
            machine_set_clipboard_rtf(bytes, bytes.count, "fallback")
            let text = get("TEXT"), styl = get("styl")
            // "café —" in MacRoman: é 0x8E, em dash 0xD1
            #expect(text == Array("Plain bold\rcaf".utf8) + [0x8E, 0x20, 0xD1])
            guard let styl, styl.count >= 2 else {
                Issue.record("no styl")
                return
            }
            let runs = Int(styl[0]) << 8 | Int(styl[1])
            #expect(runs == 4 && styl.count == 2 + runs * 20)
            func field(_ run: Int, _ off: Int) -> Int { Int(Int16(bitPattern: UInt16(styl[2 + run * 20 + off]) << 8 | UInt16(styl[3 + run * 20 + off]))) }
            func start(_ run: Int) -> Int { field(run, 0) << 16 | field(run, 2) }
            let monaco = tb_NewPtr(2, false, true), times = tb_NewPtr(2, false, true)
            tb_GetFNum(pstr("Monaco"), monaco)
            tb_GetFNum(pstr("Times"), times)
            #expect(start(0) == 0 && field(0, 8) == Int(Int16(bitPattern: rd16(monaco))) && field(0, 12) == 9)
            #expect(styl[2 + 10] == 0)                          // plain
            #expect(start(1) == 6 && styl[2 + 20 + 10] == 1)    // bold
            #expect(start(2) == 10 && styl[2 + 40 + 10] == 0)   // the return, plain
            #expect(start(3) == 11 && styl[2 + 60 + 10] == 2)   // italic, Times 12, red
            #expect(field(3, 8) == Int(Int16(bitPattern: rd16(times))) && field(3, 12) == 12)
            #expect(field(3, 14) == -1 && field(3, 16) == 0)    // red 0xFFFF, green 0
            #expect(field(0, 4) > 0 && field(0, 6) > 0)         // a line height and ascent
            // Not RTF: the plain text stands in.
            machine_set_clipboard_rtf(Array("plain".utf8), 5, "the plain text")
            #expect(get("TEXT") == Array("the plain text".utf8) && get("styl") == nil)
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
