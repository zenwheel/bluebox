import BlueBoxHost
import Foundation
import Testing
#if canImport(AppKit)
import AppKit
import Carbon
#endif

@Suite(.trackedBlocks) struct FinderIcons {
    /// An application bundle: BNDL maps local 0 to ICN# 128; FREF 128 is APPL, 129 is TEXT.
    static func fork() -> [UInt8] {
        let bndl = cat(Array("TEST".utf8), be16(0), be16(1),
                       Array("ICN#".utf8), be16(0), be16(0), be16(128),
                       Array("FREF".utf8), be16(1), be16(0), be16(128), be16(1), be16(129))
        let frefApp = cat(Array("APPL".utf8), be16(0), [0])
        let frefDoc = cat(Array("TEXT".utf8), be16(1), [0])
        // ICN#: black square outline icon; mask covers the top half only.
        var icon = [UInt8](repeating: 0, count: 128)
        for i in 0..<128 { icon[i] = 0xFF }
        var mask = [UInt8](repeating: 0, count: 128)
        for i in 0..<64 { mask[i] = 0xFF }
        // icl8: every pixel colour 5 (a light blue in the system palette).
        let icl8 = [UInt8](repeating: 5, count: 1024)
        return buildFork([
            TestResource(type: "BNDL", id: 128, data: bndl),
            TestResource(type: "FREF", id: 128, data: frefApp),
            TestResource(type: "FREF", id: 129, data: frefDoc),
            TestResource(type: "ICN#", id: 128, data: icon + mask),
            TestResource(type: "icl8", id: 128, data: icl8),
        ])
    }

    @Test func bundleGivesColourIconAndDocumentTypes() throws {
        let bytes = Self.fork()
        let fork = try #require(bytes.withUnsafeBufferPointer { ResourceFork(fork: $0.baseAddress, length: $0.count) })
        let bundle = finderBundle(fork: fork, creator: fourCC("TEST"))
        #expect(bundle.documentTypes == [fourCC("TEXT")])
        let icon = try #require(bundle.appIcons.first)
        #expect(icon.size == 32)
        let top = Array(icon.rgba[0..<4]), bottom = Array(icon.rgba[(31 * 32) * 4..<(31 * 32) * 4 + 4])
        let (r, g, b) = macPalette8(5)
        #expect(top == [r, g, b, 255])       // inside the mask: icl8 colour
        #expect(bottom[3] == 0)              // outside the mask: transparent
    }

    @Test func standardPalettes() {
        #expect(macPalette8(0) == (255, 255, 255))
        #expect(macPalette8(255) == (0, 0, 0))
        #expect(macPalette8(215) == (0xEE, 0, 0))
        #expect(macPalette8(254) == (0x11, 0x11, 0x11))
        #expect(macPalette4[15] == (0, 0, 0))
    }

    @Test func scalingIsNearestNeighbour() {
        var img = IconImage(size: 2, rgba: [UInt8](repeating: 0, count: 16))
        img.rgba[0..<4] = [255, 0, 0, 255]
        let big = scaled(img, to: 8)
        #expect(Array(big.rgba[0..<4]) == [255, 0, 0, 255])
        #expect(Array(big.rgba[(3 * 8 + 3) * 4..<(3 * 8 + 3) * 4 + 4]) == [255, 0, 0, 255])
        #expect(big.rgba[(4 * 8 + 4) * 4 + 3] == 0)
    }

    #if canImport(AppKit)
    @Test func icnsHoldsEveryFinderSize() throws {
        let bytes = Self.fork()
        let fork = try #require(bytes.withUnsafeBufferPointer { ResourceFork(fork: $0.baseAddress, length: $0.count) })
        let data = try #require(icnsData(finderBundle(fork: fork, creator: fourCC("TEST")).appIcons))
        let b = [UInt8](data)
        #expect(Array(b[0..<4]) == Array("icns".utf8))
        #expect(Int(UInt32(b[4]) << 24 | UInt32(b[5]) << 16 | UInt32(b[6]) << 8 | UInt32(b[7])) == b.count)
        var types: [String] = []
        var o = 8
        while o + 8 <= b.count {
            types.append(String(decoding: b[o..<o + 4], as: UTF8.self))
            o += Int(UInt32(b[o + 4]) << 24 | UInt32(b[o + 5]) << 16 | UInt32(b[o + 6]) << 8 | UInt32(b[o + 7]))
        }
        #expect(o == b.count)
        for t in ["ic04", "ic05", "ic07", "ic08", "ic09", "ic10", "ic11", "ic12", "ic13", "ic14"] { #expect(types.contains(t)) }
        // 16 and 32 pixels as ARGB planes: "ARGB", then runs of the alpha plane.
        let at = try #require(b.firstRange(of: Array("ic05".utf8))).lowerBound
        #expect(Array(b[at + 8..<at + 12]) == Array("ARGB".utf8))
    }
    #endif

    /// A desk accessory file with no bundle (a Font/DA Mover suitcase): the
    /// icons its DRVR owns, else a known desk accessory's picture of itself,
    /// else the System's: a suitcase with the desk accessory's mark; a lone
    /// desk accessory ('dfil') and a font suitcase have theirs.
    @Test func deskAccessoryFilesHaveIcons() throws {
        func icons(_ resources: [TestResource], type: String) -> [IconImage] {
            let bytes = buildFork(resources)
            return bytes.withUnsafeBufferPointer {
                fileIcons(fork: ResourceFork(fork: $0.baseAddress, length: $0.count), rsrc: $0.baseAddress,
                          length: $0.count, type: fourCC(type), flags: 0)
            }
        }
        let drvr = TestResource(type: "DRVR", id: 12, name: "\u{0}Calc", data: [UInt8](repeating: 0, count: 64))
        // ICN# owned by DRVR 12: bits 15-14 set, 12 in bits 13-5, sub-ID 1.
        let owned = Int16(bitPattern: 0xC000 | 12 << 5 | 1)
        let own = icons([drvr, TestResource(type: "ICN#", id: owned, data: [UInt8](repeating: 0xFF, count: 256))],
                        type: "DFIL")
        #expect(own.count == 1 && own[0].size == 32 && Array(own[0].rgba[0..<4]) == [0, 0, 0, 255])

        let suitcase = icons([drvr], type: "DFIL")
        #expect(Set(suitcase.map(\.size)) == [16, 32])
        let fonts = icons([TestResource(type: "FOND", id: 128, data: [0])], type: "FFIL")
        #expect(Set(fonts.map(\.size)) == [16, 32])
        let big = try #require(suitcase.first { $0.size == 32 }), plain = try #require(fonts.first { $0.size == 32 })
        #expect(big.rgba != plain.rgba)                  // the desk accessory's mark on it
        #expect(Set(icons([drvr], type: "dfil").map(\.size)) == [16, 32])
        #expect(icons([TestResource(type: "FOND", id: 128, data: [0])], type: "TEXT").isEmpty)

        // The Talking Moose draws itself from a bitmap in its DRVR: its box.
        var moose = [UInt8](repeating: 0, count: 11656)
        for i in 0..<10 { moose[0x2756 + i] = 0xFF }      // the box's top
        let picture = icons([TestResource(type: "DRVR", id: 29, name: "\u{0}Talking Moose", data: moose)], type: "DFIL")
        #expect(picture.count == 1 && picture[0].size == 77)
        let p = picture[0]
        let mid = ((p.size / 2) * p.size + p.size / 2) * 4
        #expect(Array(p.rgba[mid..<mid + 4]) == [255, 255, 255, 255]) // white inside its box
        #expect(Array(p.rgba[(15 * p.size + 0) * 4..<(15 * p.size + 0) * 4 + 4]) == [0, 0, 0, 255])
    }

    /// Smaller sizes average the pixels: a one-pixel line goes grey, not missing.
    @Test func shrinkingAverages() {
        var img = IconImage(size: 4, rgba: [UInt8](repeating: 255, count: 64))
        for x in 0..<4 { img.rgba[(1 * 4 + x) * 4..<(1 * 4 + x) * 4 + 3] = [0, 0, 0] }
        let small = resampled(img, to: 2)
        #expect(Array(small.rgba[0..<4]) == [127, 127, 127, 255])
        #expect(icon([img], at: 4)?.rgba == img.rgba)
    }
}

#if canImport(AppKit)
/// Dead keys compose through the keyboard layout (needs the US or ABC layout).
@MainActor @Suite struct Keyboard {
    nonisolated static var usLayout: Bool {
        guard let src = TISCopyCurrentKeyboardLayoutInputSource()?.takeRetainedValue(),
              let ptr = TISGetInputSourceProperty(src, kTISPropertyInputSourceID) else { return false }
        let id = Unmanaged<CFString>.fromOpaque(ptr).takeUnretainedValue() as String
        return id.hasSuffix(".US") || id.hasSuffix(".ABC")
    }

    func key(_ code: UInt16, _ flags: NSEvent.ModifierFlags = []) -> NSEvent {
        NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: flags, timestamp: 0, windowNumber: 0,
                         context: nil, characters: "", charactersIgnoringModifiers: "", isARepeat: false,
                         keyCode: code)!
    }

    @Test(.enabled(if: usLayout)) func optionEThenEMakesEAcute() {
        let t = KeyTranslator()
        #expect(t.translate(key(14, .option)) == nil)       // Option-E waits
        #expect(t.translate(key(14)) == "é")
        #expect(t.translate(key(32, .option)) == nil)       // Option-U
        #expect(t.translate(key(34)) == "ï")                // I
        #expect(t.translate(key(14)) == "e")                // plain again
    }

    @Test(.enabled(if: usLayout)) func deadKeyThenSpaceGivesTheAccent() {
        let t = KeyTranslator()
        #expect(t.translate(key(14, .option)) == nil)
        #expect(t.translate(key(49)) == "´")
    }
}
#endif

import Toolbox

/// The Printing Manager records a page; the host renders it as PDF
/// (CoreGraphics on macOS, cairo on Linux).
extension BlueBox {
    @Suite struct Printing {
        nonisolated(unsafe) static var ops: [(kind: Int32, verb: Int32, text: String, font: Int16, rect: mprect,
                                               angle: Double, centre: (h: Double, v: Double))] = []
        nonisolated(unsafe) static var pdf = Data()
        nonisolated(unsafe) static var pages = 0
        nonisolated(unsafe) static var paper = mprect()
        nonisolated(unsafe) static var widths: [String: Int16] = [:]

        /// A page printed; its PDF kept where BLUEBOX_TEST_PDF says, named
        /// for the test (to compare the hosts' renderers by hand).
        func printPage(name: String = #function, setup: (UInt32) -> Void = { _ in }, _ draw: () -> Void) {
            defer {
                if let to = ProcessInfo.processInfo.environment["BLUEBOX_TEST_PDF"] {
                    try? Self.pdf.write(to: URL(fileURLWithPath: to + "/" + name.prefix { $0 != "(" } + ".pdf"))
                }
            }
            Self.ops = []
            Self.pdf = Data()
            Self.pages = 0
            Self.widths = [:]
            machine_set_print_handlers({ job, _ in
                guard let job else { return false }
                Printing.pages = Int(job.pointee.npages)
                Printing.paper = job.pointee.paper
                let page = job.pointee.pages[0]
                for i in 0..<Int(page.nops) {
                    let op = page.ops[i]
                    let text = op.len > 0 ? String(decoding: UnsafeBufferPointer(start: op.text, count: Int(op.len)), as: UTF8.self) : ""
                    Printing.ops.append((op.kind, op.verb, text, op.font_id, op.r, op.angle, (op.rot_h, op.rot_v)))
                    if !text.isEmpty { Printing.widths[text] = op.width }
                }
                Printing.pdf = ClassicPrint.pdf(job)
                return true
            }, nil, nil)
            defer { machine_set_print_handlers(nil, nil, nil) }
            let h = tb_NewHandle(120, false, true)
            tb_PrOpen()
            tb_PrintDefault(h)
            setup(h)
            let port = tb_PrOpenDoc(h, 0, 0)
            #expect(port != 0)
            tb_SetPort(port)
            tb_PrOpenPage(port, 0)
            draw()
            tb_PrClosePage(port)
            tb_PrCloseDoc(port)
            #expect(tb_PrError() == 0)
        }

        @Test func pagesAreRecordedAsShapesAndText() throws {
            launchTestApp()
            _ = initToolbox()
            let r = tb_NewPtr(8, false, true)
            printPage {
                tb_TextFont(3)
                tb_TextSize(12)
                tb_MoveTo(72, 100)
                tb_DrawString(guestString("Hello, printer"))
                qrectPut(r, 120, 72, 200, 300)
                tb_FrameRect(r)
                tb_MoveTo(72, 220)
                tb_LineTo(300, 220)
            }
            #expect(Self.pages == 1)
            let text = try #require(Self.ops.first { $0.kind == Int32(MACHINE_PRINT_TEXT) })
            #expect(text.text == "Hello, printer")
            #expect(text.font == 3)
            let rect = try #require(Self.ops.first { $0.kind == Int32(MACHINE_PRINT_RECT) })
            #expect(rect.verb == Int32(MACHINE_VERB_FRAME))
            #expect(rect.rect.top == 120 && rect.rect.left == 72 && rect.rect.bottom == 200 && rect.rect.right == 300)
            #expect(Self.ops.contains { $0.kind == Int32(MACHINE_PRINT_LINE) })

            let doc = try #require(PrintedPDF(data: Self.pdf))
            #expect(doc.pageCount == 1)
            #expect(doc.text(0)?.contains("Hello, printer") == true) // real text, not pixels
        }

        /// Text lands where QuickDraw put it, as wide as the classic metrics
        /// made it, in each style; text turned by TextBegin stands on end;
        /// the page is the paper's size (the same on macOS and Linux).
        @Test func textIsPlacedAndSizedAsOnScreen() throws {
            launchTestApp()
            _ = initToolbox()
            let textBegin = tb_NewHandle(10, false, true)              // tAngle 90
            for (i, b) in [0, 0, 0, 90, 0, 0, 0, 0, 0, 0].enumerated() { wr8(rd32(textBegin) + UInt32(i), UInt8(b)) }
            printPage {
                tb_TextFont(2)                                      // New York: Times
                tb_TextSize(12)
                tb_MoveTo(72, 100)
                tb_DrawString(guestString("Placed"))
                tb_TextFont(4)                                      // Monaco: Courier
                tb_TextFace(1)                                      // bold
                tb_MoveTo(200, 160)
                tb_DrawString(guestString("Monospaced"))
                tb_TextFont(3)                                      // Geneva: Helvetica
                tb_TextFace(2)                                      // italic
                tb_TextSize(24)
                tb_MoveTo(72, 300)
                tb_DrawString(guestString("Sloping"))
                tb_TextFace(0)
                tb_TextSize(12)
                tb_PicComment(150, 10, textBegin)
                tb_MoveTo(300, 400)
                tb_DrawString(guestString("Upright"))
                tb_PicComment(151, 0, 0)
            }
            let doc = try #require(PrintedPDF(data: Self.pdf))
            let box = try #require(doc.mediaBox(0))
            let paper = Self.paper
            #expect(abs(box.width - Double(paper.right - paper.left)) < 1)
            #expect(abs(box.height - Double(paper.bottom - paper.top)) < 1)
            let left = -Double(paper.left), top = -Double(paper.top)  // the printable area on the sheet
            for (word, h, v) in [("Placed", 72.0, 100.0), ("Monospaced", 200, 160), ("Sloping", 72, 300)] {
                let b = try #require(doc.wordBox(word), "\(word) is not in the PDF")
                let width = Double(try #require(Self.widths[word]))
                #expect(abs(b.minX - (left + h)) < 3, "\(word) starts at \(b.minX), not \(left + h)")
                #expect(abs(b.width - width) < 3, "\(word) is \(b.width) wide, not \(width)")
                #expect(b.minY < top + v && b.maxY > top + v - 6, "\(word) is not on its baseline: \(b)")
            }
            let up = try #require(doc.wordBox("Upright"))
            #expect(up.height > up.width)                           // turned a quarter
        }

        /// Every kind of operation reaches the PDF: shapes framed, painted,
        /// filled and inverted, a line, a region, a bitmap, and text in the
        /// Outline and Underline styles, which stays text.
        @Test func everyKindOfOperationPrints() throws {
            launchTestApp()
            _ = initToolbox()
            let r = tb_NewPtr(8, false, true)
            let bits = tb_NewPtr(14 + 16, false, true)                  // a BitMap and its 8x8 bits
            printPage {
                qrectPut(r, 72, 72, 144, 216)
                tb_FrameRect(r)
                qrectPut(r, 72, 250, 144, 394)
                tb_PaintOval(r)
                qrectPut(r, 72, 420, 144, 540)
                tb_FrameRoundRect(r, 20, 20)
                qrectPut(r, 180, 72, 300, 192)
                tb_PaintArc(r, 45, 90)
                tb_InvertRect(r)
                tb_PenSize(3, 3)
                tb_MoveTo(250, 180)
                tb_LineTo(500, 300)
                tb_PenNormal()
                let rgn = tb_NewRgn()
                tb_OpenRgn()
                qrectPut(r, 330, 72, 400, 142)
                tb_FrameRect(r)
                qrectPut(r, 360, 102, 430, 172)
                tb_FrameRect(r)
                tb_CloseRgn(rgn)
                tb_PaintRgn(rgn)
                let base = bits + 14
                for i in 0..<16 { wr8(base + UInt32(i), i % 2 == 0 ? 0xAA : 0x55) }
                wr32(bits, base)
                wr16(bits + 4, 2)                                        // rowBytes
                qrectPut(bits + 6, 0, 0, 8, 8)
                qrectPut(r, 330, 250, 394, 314)
                tb_CopyBits(bits, qd_port() + UInt32(GrafPort_portBits_off), bits + 6, r, 0, 0)
                tb_TextFont(2)
                tb_TextSize(18)
                tb_TextFace(8)                                           // outline
                tb_MoveTo(72, 500)
                tb_DrawString(guestString("Outlined"))
                tb_TextFace(4)                                           // underline
                tb_MoveTo(300, 500)
                tb_DrawString(guestString("Underlined"))
                tb_TextFace(0)
            }
            for kind in [MACHINE_PRINT_RECT, MACHINE_PRINT_OVAL, MACHINE_PRINT_RRECT, MACHINE_PRINT_ARC, MACHINE_PRINT_LINE,
                         MACHINE_PRINT_REGION, MACHINE_PRINT_IMAGE, MACHINE_PRINT_TEXT] {
                #expect(Self.ops.contains { $0.kind == Int32(kind) }, "no operation of kind \(kind)")
            }
            let doc = try #require(PrintedPDF(data: Self.pdf))
            #expect(doc.pageCount == 1)
            #expect(doc.text(0)?.contains("Outlined") == true)
            #expect(doc.text(0)?.contains("Underlined") == true)
            let outlined = try #require(doc.wordBox("Outlined")), underlined = try #require(doc.wordBox("Underlined"))
            #expect(abs(outlined.minX - (-Double(Self.paper.left) + 72)) < 3)
            #expect(abs(underlined.minX - (-Double(Self.paper.left) + 300)) < 3)
        }

        /// PrOpenPage makes the printing port current: a program that opened
        /// and closed a port of its own after PrOpenDoc draws the page there
        /// (El Verbo Simple's Print Form drew into its closed colour port).
        @Test func openPageMakesThePrintingPortCurrent() throws {
            launchTestApp()
            _ = initToolbox()
            let h = tb_NewHandle(120, false, true)
            tb_PrOpen()
            tb_PrintDefault(h)
            let port = tb_PrOpenDoc(h, 0, 0)
            #expect(port != 0)
            let other = tb_NewPtr(Int32(CGrafPort_SIZEOF), false, true)
            tb_OpenCPort(other)
            #expect(qd_port() == other)
            tb_CloseCPort(other)
            tb_PrOpenPage(port, 0)
            #expect(qd_port() == port)
            tb_PrClosePage(port)
            tb_PrCloseDoc(port)
            tb_DisposePtr(other)
        }

        /// A print record whose page is too big for a bitmap in the heap (a
        /// typesetter's resolution) gets a strip to draw in, and PrOpenPage
        /// clears only that, not memory from address 0 on (PostCard's
        /// documents' Print wiped the program's code and stack).
        @Test func aHugePageClearsOnlyItsBitmap() throws {
            launchTestApp()
            _ = initToolbox()
            let h = tb_NewHandle(120, false, true)
            tb_PrOpen()
            tb_PrintDefault(h)
            let p = rd32(h)
            wr16(p + 8, 0); wr16(p + 10, 0); wr16(p + 12, 0x6300); wr16(p + 14, 0x4C80) // rPage
            let canary = tb_NewPtr(16, false, true)
            wr32(canary, 0x1234_5678)
            let port = tb_PrOpenDoc(h, 0, 0)
            #expect(port != 0)
            let bits = rd32(port + UInt32(GrafPort_portBits_off))
            #expect(bits != 0)
            #expect(tb_GetPtrSize(bits) >= Int32(rd16(port + UInt32(GrafPort_portBits_off) + 4)))
            tb_PrOpenPage(port, 0)
            #expect(rd32(canary) == 0x1234_5678)
            tb_MoveTo(100, 100)
            tb_LineTo(5000, 5000)
            #expect(rd32(canary) == 0x1234_5678)
            tb_PrClosePage(port)
            tb_PrCloseDoc(port)
            tb_DisposePtr(canary)
        }

        /// DrawText with a negative count draws nothing, on the page too
        /// (SIOW programs' Print did so, and the recording copied -127 bytes).
        @Test func negativeTextCountDrawsNothing() throws {
            launchTestApp()
            _ = initToolbox()
            let s = guestString("abc")
            printPage {
                tb_MoveTo(72, 100)
                tb_DrawText(s + 1, 0, -127)
                tb_DrawString(s)
            }
            #expect(!Self.ops.contains { $0.kind == Int32(MACHINE_PRINT_TEXT) && $0.text.isEmpty == false && $0.text != "abc" })
            #expect(Self.ops.contains { $0.text == "abc" })
        }

        /// Text between TextBegin and TextEnd comments is turned about the
        /// centre TextCenter gives, also from a picture drawn on the page;
        /// text that is PostScript is left out.
        @Test func textCommentsRotateTextAndPostScriptIsLeftOut() throws {
            launchTestApp()
            _ = initToolbox()
            func handle(_ bytes: [UInt8]) -> UInt32 {
                let h = tb_NewHandle(Int32(bytes.count), false, true)
                for (i, b) in bytes.enumerated() { wr8(rd32(h) + UInt32(i), b) }
                return h
            }
            let textBegin = handle([0, 0, 0, 90, 0, 0, 0, 0, 0, 0])        // tAngle 90
            let textCenter = handle([0, 10, 0, 0, 0, 20, 0, 0])            // y 10, x 20
            let r = tb_NewPtr(8, false, true)
            qrectPut(r, 0, 0, 100, 100)
            let pic = tb_OpenPicture(r)
            tb_PicComment(150, 10, handle([0, 0, 0, 45, 0, 0, 0, 0, 0, 0]))
            tb_MoveTo(10, 50)
            tb_DrawString(guestString("Pictured"))
            tb_PicComment(151, 0, 0)
            tb_ClosePicture()
            printPage {
                tb_TextFont(3)
                tb_TextSize(12)
                tb_PicComment(150, 10, textBegin)
                tb_PicComment(154, 8, textCenter)
                tb_MoveTo(100, 100)
                tb_DrawString(guestString("Turned"))
                tb_MoveTo(100, 115)
                tb_DrawString(guestString("Also"))
                tb_PicComment(151, 0, 0)
                tb_MoveTo(100, 200)
                tb_DrawString(guestString("Level"))
                tb_PicComment(190, 0, 0)                                   // PostScriptBegin
                tb_PicComment(194, 0, 0)                                   // TextIsPostScript
                tb_DrawString(guestString("0 0 moveto"))
                tb_PicComment(191, 0, 0)                                   // PostScriptEnd
                qrectPut(r, 300, 0, 400, 100)
                tb_DrawPicture(pic, r)
            }
            let turned = try #require(Self.ops.first { $0.text == "Turned" })
            #expect(turned.angle == 90)
            #expect(turned.centre.h == 120 && turned.centre.v == 110)      // the pen, plus the offset
            let also = try #require(Self.ops.first { $0.text == "Also" })
            #expect(also.angle == 90 && also.centre.h == 120 && also.centre.v == 110)
            #expect(Self.ops.first { $0.text == "Level" }?.angle == 0)
            #expect(!Self.ops.contains { $0.text.contains("moveto") })
            #expect(Self.ops.first { $0.text == "Pictured" }?.angle == 45)
            let doc = try #require(PrintedPDF(data: Self.pdf))
            #expect(doc.text(0)?.contains("Turned") == true)
        }

        @Test func prGeneralSetsTheResolution() throws {
            launchTestApp()
            _ = initToolbox()
            let blk = tb_NewPtr(128, false, true)
            wr16(blk, 4)                                          // getRslDataOp
            tb_PrGeneral(blk)
            #expect(rd16(blk + 2) == 0)
            #expect(rd16(blk + 18) >= 1 && rd16(blk + 12) >= 300) // records; x range up to 300 dpi or more
            var page = (h: 0, w: 0)
            printPage(setup: { h in
                wr16(blk, 5)                                      // setRslOp
                wr32(blk + 8, h)
                wr16(blk + 12, 300)
                wr16(blk + 14, 300)
                tb_PrGeneral(blk)
                #expect(rd16(blk + 2) == 0)
                let p = rd32(h)
                #expect(rd16(p + 4) == 300 && rd16(p + 6) == 300)
                page = (Int(rd16(p + 12)) - Int(rd16(p + 8)), Int(rd16(p + 14)) - Int(rd16(p + 10)))
            }) {
                tb_TextFont(3)
                tb_TextSize(50)                                   // 12 points at 300 dpi
                tb_MoveTo(300, 400)
                tb_DrawString(guestString("Fine print"))
            }
            #expect(page.w > 2000 && page.h > 2800)               // US Letter less margins, in dots
            let doc = try #require(PrintedPDF(data: Self.pdf))
            let box = try #require(doc.mediaBox(0))
            #expect(abs(box.width - 612) < 2 && abs(box.height - 792) < 2) // back in points
            #expect(doc.text(0)?.contains("Fine print") == true)

            wr16(blk, 5)
            wr16(blk + 12, 1000)
            tb_PrGeneral(blk)
            #expect(rd16(blk + 2) == 1)                           // noSuchRsl
            wr16(blk, 99)
            tb_PrGeneral(blk)
            #expect(rd16(blk + 2) == 2)                           // opNotImpl
        }

        @Test func jobDialogCanBeExtended() {
            launchTestApp()
            _ = initToolbox()
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            let d = tb_PrJobInit(h)
            #expect(d != 0)
            #expect(tb_CountDITL(d) == 4)                         // Print, Cancel, Save as PDF, the note
            #expect(rd32(d + 178) == h)                           // hPrintUsr
            let itemProc = rd32(d + 174)
            #expect(itemProc != 0)
            // The filter procedure (pFltrProc) is the standard one, which a program
            // that replaces it calls on: it answers false for an event it ignores.
            let filter = rd32(d + 170)
            #expect(filter != 0)
            let evt = tb_NewPtr(16, false, true), hit = tb_NewPtr(2, false, true)
            wr16(evt, 0)                                          // nullEvent
            cpu_push16(g_cpu, 0xFFFF)                             // the Boolean result
            cpu_push32(g_cpu, d)
            cpu_push32(g_cpu, evt)
            cpu_push32(g_cpu, hit)
            guest_call(filter)
            #expect(cpu_pop16(g_cpu) >> 8 == 0)
            wr16(evt, 3)                                          // keyDown
            wr32(evt + 2, 27)                                     // Escape: no cancel button is set
            cpu_push16(g_cpu, 0xFFFF)
            cpu_push32(g_cpu, d)
            cpu_push32(g_cpu, evt)
            cpu_push32(g_cpu, hit)
            guest_call(filter)
            #expect(cpu_pop16(g_cpu) >> 8 == 0)
            cpu_push32(g_cpu, d)                                  // the program's item procedure calls ours
            cpu_push16(g_cpu, 2)                                  // Cancel
            guest_call(itemProc)
            #expect(rd8(d + 183) == 1 && rd8(d + 182) == 0)       // fDone, not fDoIt
            wr8(d + 183, 0)
            cpu_push32(g_cpu, d)
            cpu_push16(g_cpu, 1)                                  // Print
            guest_call(itemProc)
            #expect(rd8(d + 183) == 1 && rd8(d + 182) == 1)
            tb_CloseDialog(d)
        }

        /// Text in the Symbol font prints as its own characters: the Greek
        /// letters and signs at the bytes the Symbol encoding gives them, as
        /// glyphs and as the PDF's text (Linux's Standard Symbols PS is
        /// found by those characters, not by the Mac's bytes).
        @Test func symbolTextIsGreek() throws {
            launchTestApp()
            _ = initToolbox()
            printPage {
                tb_TextFont(23)                                     // Symbol
                tb_TextSize(24)
                tb_MoveTo(72, 100)
                let p = tb_NewPtr(8, false, true)
                for (i, b) in [5, 0x61, 0x62, 0x67, 0x44, 0xA5].enumerated() { wr8(p + UInt32(i), UInt8(b)) }
                tb_DrawString(p)                                    // "abgD" and 0xA5
            }
            let doc = try #require(PrintedPDF(data: Self.pdf))
            let text = try #require(doc.text(0))
            #expect(text.contains("αβγΔ∞"), "\(text)")
        }

        @Test func pageSetupChangesThePrintRecord() {
            launchTestApp()
            machine_set_print_handlers(nil, { ps, _ in
                ps?.pointee = machine_page_setup(paper_width: 792, paper_height: 612, left: 18, top: 18,
                                                 right: 774, bottom: 594, landscape: true)
                return true
            }, nil)
            defer { machine_set_print_handlers(nil, nil, nil) }
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            #expect(tb_PrStlDialog(h) != 0)
            let p = rd32(h)
            let page = (top: Int16(bitPattern: rd16(p + 8)), left: Int16(bitPattern: rd16(p + 10)),
                        bottom: Int16(bitPattern: rd16(p + 12)), right: Int16(bitPattern: rd16(p + 14)))
            #expect(page.right - page.left == 756)                // landscape printable width
            #expect(page.bottom - page.top == 576)
            #expect(Int16(bitPattern: rd16(p + 16)) == -18)      // rPaper starts at the margin
        }
    }
}

private func guestString(_ s: String) -> UInt32 {
    let p = tb_NewPtr(256, false, true)
    guestPString(s, at: p)
    return p
}

private func qrectPut(_ r: UInt32, _ top: Int, _ left: Int, _ bottom: Int, _ right: Int) {
    for (i, v) in [top, left, bottom, right].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
}
