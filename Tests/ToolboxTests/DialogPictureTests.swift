import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

/// A DITL item: placeholder, rect, type, data (padded to even).
func ditlItem(_ type: UInt8, _ rect: (Int, Int, Int, Int), _ data: [UInt8]) -> [UInt8] {
    var d = cat(be32(0), be16(rect.0), be16(rect.1), be16(rect.2), be16(rect.3), [type, UInt8(data.count)], data)
    if data.count % 2 == 1 { d.append(0) }
    return d
}

func ditl(_ items: [[UInt8]]) -> [UInt8] { cat(be16(items.count - 1), items.flatMap { $0 }) }

/// DLOG: bounds, procID, visible, goAway, refCon, items ID, title.
func dlog(items: Int16, visible: Bool = true) -> [UInt8] {
    cat(be16(40), be16(40), be16(240), be16(340), be16(1), [visible ? 1 : 0, 0, 0, 0], be32(0),
        be16(Int(UInt16(bitPattern: items))), [0])
}

private func pstr(_ s: String) -> [UInt8] { Array(s.utf8) }

extension BlueBox {
    @Suite struct DialogManager {
        static let items = ditl([
            ditlItem(4, (160, 220, 180, 290), pstr("OK")),             // 1 button
            ditlItem(5, (20, 20, 36, 200), pstr("Remember me")),      // 2 checkbox
            ditlItem(8, (50, 20, 66, 280), pstr("Hello ^0")),         // 3 static text
            ditlItem(16, (80, 20, 96, 200), pstr("abc")),             // 4 edit text
            ditlItem(4 | 128, (160, 120, 180, 190), pstr("Later")),   // 5 disabled button
        ])

        func open() -> UInt32 {
            launchTestApp([TestResource(type: "DLOG", id: 200, data: dlog(items: 200)),
                           TestResource(type: "DITL", id: 200, data: Self.items)])
            _ = initToolbox()
            let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            #expect(d != 0)
            return d
        }

        func item(_ d: UInt32, _ n: Int16) -> (type: UInt16, handle: UInt32, rect: [Int16]) {
            let t = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
            tb_GetDialogItem(d, n, t, h, r)
            return (rd16(t), rd32(h), (0..<4).map { Int16(bitPattern: rd16(r + UInt32($0 * 2))) })
        }

        /// A static text item whose handle isn't one (Numerator 2.2 left a
        /// master pointer to a nonrelocatable block there) draws no text:
        /// GetHandleSize's error is no length to copy.
        @Test func staticTextWithABadHandleDrawsNothing() {
            let d = open()
            let it = item(d, 3)
            let bad = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
            wr32(bad, tb_NewPtr(16, false, true)) // its "block" is a pointer's
            for (i, v) in it.rect.enumerated() { wr16(r + UInt32(i * 2), UInt16(bitPattern: v)) }
            tb_SetDialogItem(d, 3, Int16(it.type), bad, r)
            tb_DrawDialog(d)
            #expect(item(d, 3).handle == bad)
        }

        /// A raw NewDialog is often handed a DITL resource handle straight
        /// from GetResource (Icon Collector's About box does), and the
        /// Dialog Manager disposes the item list when the dialog closes.
        /// Releasing it through the Resource Manager keeps the map entry
        /// clear, so getting the same DITL again reloads a fresh, correctly
        /// sized handle rather than returning the freed one once its master
        /// pointer and block are reused (which corrupted the heap).
        @Test func aResourceItemListReloadsAfterTheDialogCloses() {
            launchTestApp([TestResource(type: "DITL", id: 700, data: Self.items)])
            _ = initToolbox()
            let ditlType: Int32 = 0x4449_544C // 'DITL'
            let h1 = tb_GetResource(ditlType, 700)
            #expect(h1 != 0)
            let size = tb_GetHandleSize(h1)
            let bounds = tb_NewPtr(8, false, true)
            for (i, v) in [40, 40, 240, 340].enumerated() { wr16(bounds + UInt32(i * 2), UInt16(v)) }
            let title = tb_NewPtr(1, false, true) // an empty Pascal string
            let d = tb_NewDialog(0, bounds, title, 0, 1, 0xFFFF_FFFF, 0, 0, h1)
            #expect(d != 0)
            tb_CloseDialog(d)
            // Reuse the freed master pointer and block, as a later
            // allocation would; a dangling map entry would then point at it.
            let filler = tb_NewHandle(size + 16, false, true)
            #expect(filler != 0)
            let h2 = tb_GetResource(ditlType, 700)
            #expect(h2 != 0 && rd32(h2) != 0)
            #expect(tb_GetHandleSize(h2) == size)
            let count = Int(Self.items[0]) << 8 | Int(Self.items[1]) // the DITL's item-count word
            #expect(Int(rd16(rd32(h2))) == count)
        }

        /// A user item's drawing procedure written in C (it leaves the
        /// dialog and item number on the stack) returns to a DrawDialog
        /// whose stack is as it was, as the ROM's LINK frame kept it; a
        /// Pascal one that takes them off does the same, and so does one
        /// whose glue pops its return address and arguments, calls its body
        /// and returns through the long above them (Mystery Box's).
        @Test func userItemProcsLeaveTheStackAsItWas() {
            let d = open()
            let count = tb_NewPtr(4, false, true)
            let bump: [UInt16] = [0x52B9, hiWord(count), loWord(count)] // ADDQ.L #1,count
            let pascal = bump + [0x205F, 0x5C8F, 0x4ED0]                 // MOVEA.L (A7)+,A0; ADDQ.L #6,A7; JMP (A0)
            let c = bump + [0x4E75]                                       // RTS
            // MOVEA.L (A7)+,A0; MOVE.W (A7)+,D1; MOVE.L (A7)+,D0; JSR body; RTS
            let glue: [UInt16] = [0x205F, 0x321F, 0x201F, 0x4EBA, 0x0004, 0x4E75] + c
            let it = item(d, 3)
            let r = tb_NewPtr(8, false, true)
            for (i, v) in it.rect.enumerated() { wr16(r + UInt32(i * 2), UInt16(bitPattern: v)) }
            let stack = tb_NewPtr(4096, false, true)
            for (n, routine) in [pascal, c, glue].enumerated() {
                let proc = tb_NewPtr(32, false, false)
                for (i, w) in routine.enumerated() { wr16(proc + UInt32(i * 2), w) }
                tb_SetDialogItem(d, 3, 0, proc, r) // userItem
                g_cpu!.pointee.a.7 = stack + 4000
                tb_DrawDialog(d)
                #expect(rd32(count) == UInt32(n + 1))
                #expect(g_cpu!.pointee.a.7 == stack + 4000)
            }
        }

        @Test func itemsAreBuiltFromTheItemList() {
            let d = open()
            #expect(WindowRecord_windowKind(d) == 2)
            let ok = item(d, 1)
            #expect(ok.type == 4 && ok.handle != 0)
            let title = tb_NewPtr(256, false, true)
            tb_GetControlTitle(ok.handle, title)
            #expect(pstring(at: title) == "OK")
            let text = tb_NewPtr(256, false, true)
            tb_GetDialogItemText(item(d, 4).handle, text)
            #expect(pstring(at: text) == "abc")
            #expect(item(d, 5).type == 4 | 128)
            #expect(tb_FindDialogItem(d, UInt32(bitPattern: Int32(25 << 16 | 30))) == 1) // item 2, zero-based
            tb_DisposeDialog(d)
        }

        /// As the Dialog Manager made them: a plain GrafPort, whose
        /// portBits.bounds programs read (Word 5.0 centres its dialogs by
        /// it), unless the dialog has a 'dctb' or comes from NewColorDialog.
        @Test func dialogsAreColourOnlyWithAColourTable() {
            let d = open()
            func isColour(_ w: UInt32) -> Bool { rd16(w + 6) & 0xC000 == 0xC000 }
            #expect(!isColour(d))
            #expect(Int16(bitPattern: rd16(d + 8)) == -40) // portBits.bounds.top: the window's top, negated
            let dctb = cat(be32(0), be16(0), be16(0xFFFF)) // ctSize -1: the default colours
            launchTestApp([TestResource(type: "DLOG", id: 200, data: dlog(items: 200)),
                           TestResource(type: "DITL", id: 200, data: Self.items),
                           TestResource(type: "dctb", id: 200, data: dctb)])
            _ = initToolbox()
            let c = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            #expect(isColour(c) && WindowRecord_visible(c) != 0)
            let none = tb_NewHandle(2, false, true)
            wr16(rd32(none), 0xFFFF) // no items
            let n = tb_NewColorDialog(0, tb_NewPtr(8, false, true), 0, 0, 1, 0xFFFF_FFFF, 0, 0, none)
            #expect(isColour(n))
        }

        /// An 'ictb' (with a 'dctb') gives text items their font, face and
        /// size: PopChar Pro's installer sets its static texts in Geneva 9.
        @Test func itemColourTableSetsTheTextStyle() {
            func textRight(_ ictb: [UInt8]?) -> Int {
                var res = [TestResource(type: "DLOG", id: 200, data: dlog(items: 200)),
                           TestResource(type: "DITL", id: 200, data: Self.items),
                           TestResource(type: "dctb", id: 200, data: cat(be32(0), be16(0), be16(0xFFFF)))]
                if let ictb { res.append(TestResource(type: "ictb", id: 200, data: ictb)) }
                launchTestApp(res)
                _ = initToolbox()
                let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
                tb_SetPort(d)
                tb_DrawDialog(d)
                let c = tb_NewPtr(6, false, true)
                var right = 0
                for v in 50..<66 { for h in 20..<280 {
                    tb_GetCPixel(Int16(h), Int16(v), c)
                    if rd16(c) < 0x8000 { right = max(right, h) }
                } }
                tb_DisposeDialog(d)
                return right
            }
            // Items 1, 2 none; item 3 the size (bit 2) from the style at 20.
            let style = cat(be16(0), be16(0), be16(9), [UInt8](repeating: 0, count: 14))
            let ictb = cat(be32(0), be32(0), be16(0x0004), be16(20), be32(0), be32(0), style)
            let plain = textRight(nil), small = textRight(ictb)
            #expect(plain > 0 && small > 0)
            #expect(small < plain)
        }

        @Test func setTextAndHideItems() {
            let d = open()
            tb_SetPort(d)
            let s = tb_NewPtr(256, false, true)
            guestPString("xyz", at: s)
            tb_SetDialogItemText(item(d, 3).handle, s)
            let back = tb_NewPtr(256, false, true)
            tb_GetDialogItemText(item(d, 3).handle, back)
            #expect(pstring(at: back) == "xyz")
            tb_HideDialogItem(d, 3)
            #expect(item(d, 3).rect[1] > 8192)
            tb_ShowDialogItem(d, 3)
            #expect(item(d, 3).rect[1] == 20)
            tb_DisposeDialog(d)
        }

        @Test func modalDialogReturnsTheDefaultItemOnReturn() {
            let d = open()
            tb_SelectWindow(d)
            machine_post_key(13, 36, 0, 1, 0)
            let hit = tb_NewPtr(2, false, true)
            tb_ModalDialog(0, hit)
            #expect(rd16(hit) == 1)
            tb_DisposeDialog(d)
        }

        /// A control item from a 'CNTL' that is a push button is a button
        /// for the menu walk to press, as a button item is (FileT&C's About
        /// box has only such buttons).
        @Test func controlItemPushButtonsAreButtonsForTheWalk() {
            let cntl = cat(be16(0), be16(0), be16(20), be16(60), be16(0), be16(0x0100), be16(1), be16(0),
                           be16(0), be32(0), [2], pstr("Go"))
            let items = ditl([ditlItem(4 | 3, (10, 10, 30, 70), be16(300)),           // 1 control item
                              ditlItem(8, (40, 10, 56, 200), pstr("text"))])           // 2 static text
            launchTestApp([TestResource(type: "DLOG", id: 200, data: dlog(items: 201)),
                           TestResource(type: "DITL", id: 201, data: items),
                           TestResource(type: "CNTL", id: 300, data: cntl)])
            _ = initToolbox()
            let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            var title = [CChar](repeating: 0, count: 64)
            var x: Int32 = 0, y: Int32 = 0
            #expect(dialog_button(d, 1, &title, title.count, &x, &y) == 2)
            #expect(String(cString: title) == "Go")
            #expect(dialog_button(d, 2, &title, title.count, &x, &y) == 0)
            tb_DisposeDialog(d)
        }

        /// A disabled button item drawn active is pressed by a click all the
        /// same, the program's filter taking it (GraphicConverter's start
        /// notice): a button for the walk, not a dimmed one; one hilited
        /// 255 is dimmed.
        @Test func aDisabledButtonDrawnActiveIsForTheWalk() {
            let d = open()
            var title = [CChar](repeating: 0, count: 64)
            var x: Int32 = 0, y: Int32 = 0
            #expect(dialog_button(d, 5, &title, title.count, &x, &y) == 2)
            #expect(String(cString: title) == "Later")
            tb_HiliteControl(item(d, 5).handle, 255)
            #expect(dialog_button(d, 5, &title, title.count, &x, &y) == 1)
            tb_DisposeDialog(d)
        }

        /// The standard filter's Escape does not press a Cancel item that is
        /// dimmed (SimpleImage's Later while its nag counts down: the flash
        /// undimmed it), nor does Return a dimmed default button.
        @Test func standardFilterLeavesADimmedButton() {
            let d = open()
            let later = item(d, 1).handle
            _ = tb_SetDialogCancelItem(d, 1)
            tb_DeactivateControl(later)
            let evt = tb_NewPtr(16, false, true), hit = tb_NewPtr(2, false, true)
            wr16(evt, 3) // keyDown
            wr32(evt + 2, 0x0000_351B) // Escape
            #expect(!dialog_std_filter(d, evt, hit))
            wr32(evt + 2, 0x0000_240D) // Return
            #expect(!dialog_std_filter(d, evt, hit))
            #expect(tb_IsControlActive(later) == 0)
            tb_ActivateControl(later)
            #expect(dialog_std_filter(d, evt, hit))
            #expect(rd16(hit) == 1)
            tb_DisposeDialog(d)
        }

        /// InterfaceLib's StdFilterProc presses the default button on Return
        /// for a program running a dialog in its own event loop (Conflict
        /// Catcher's demonstration notice), and leaves other keys alone.
        @Test func powerPCStandardFilterPressesTheDefaultButton() {
            let d = open()
            let evt = tb_NewPtr(16, false, true), hit = tb_NewPtr(2, false, true)
            wr16(evt, 3) // keyDown
            wr32(evt + 2, 0x0000_2461) // 'a'
            #expect(ilCall("StdFilterProc", [d, evt, hit]) & 0xFF == 0)
            wr32(evt + 2, 0x0000_240D) // Return
            #expect(ilCall("StdFilterProc", [d, evt, hit]) & 0xFF != 0)
            #expect(rd16(hit) == 1)
            tb_DisposeDialog(d)
        }

        /// Snood 2.1's alert filter "presses" its Cancel item on Command-period
        /// with HiliteControl, which in its one-button alert is the static
        /// text: the text's handle is no control record, nothing to change
        /// in it or defproc to call.
        @Test func hilitingAnItemThatIsNoControlLeavesItAlone() {
            let d = open()
            tb_SetPort(d)
            let text = item(d, 3).handle
            let s = tb_NewPtr(256, false, true)
            guestPString("Codes are case sensitive. Please try again.", at: s)
            tb_SetDialogItemText(text, s)
            let before = (0..<tb_GetHandleSize(text)).map { rd8(rd32(text) + UInt32($0)) }
            tb_HiliteControl(text, 1)
            let after = (0..<tb_GetHandleSize(text)).map { rd8(rd32(text) + UInt32($0)) }
            #expect(after == before)
            #expect(!g_cpu!.pointee.halted)
            tb_DisposeDialog(d)
        }

        @Test func typingGoesToTheEditTextItem() {
            let d = open()
            tb_SelectWindow(d)
            let hit = tb_NewPtr(2, false, true)
            for c in "de".utf8 { machine_post_key(Int32(c), 0, 0, 1, 0) }
            tb_ModalDialog(0, hit)                      // the first key
            #expect(rd16(hit) == 4)
            tb_ModalDialog(0, hit)
            let text = tb_NewPtr(256, false, true)
            tb_GetDialogItemText(item(d, 4).handle, text)
            #expect(pstring(at: text) == "de")          // the initial text was selected
            tb_DisposeDialog(d)
        }

        /// A dialog with a windowKind of the program's own (ResEdit's
        /// editors) still takes DialogSelect's keys.
        @Test func dialogSelectTakesAnyKindOfDialog() {
            let d = open()
            tb_SelectWindow(d)
            wr16(d + UInt32(WindowRecord_windowKind_off), 135)
            let evt = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true), dp = tb_NewPtr(4, false, true)
            let hit = tb_NewPtr(2, false, true)
            wr16(evt, 3) // keyDown
            wr32(evt + UInt32(EventRecord_message_off), UInt32(UInt8(ascii: "x")))
            #expect(tb_IsDialogEvent(evt) == 0) // by windowKind, as before
            #expect(tb_DialogSelect(evt, dp, hit) != 0 && rd32(dp) == d && rd16(hit) == 4)
            let text = tb_NewPtr(256, false, true)
            tb_GetDialogItemText(item(d, 4).handle, text)
            #expect(pstring(at: text) == "x")
            tb_DisposeDialog(d)
        }
    }

    @Suite struct Pictures {
        /// An offscreen 1-bit port 64x64, cleared.
        func offscreen() -> UInt32 {
            _ = initToolbox()
            let port = tb_NewPtr(Int32(GrafPort_SIZEOF), false, true)
            tb_OpenPort(port)
            let bits = tb_NewPtr(8 * 64, false, true)
            let bm = tb_NewPtr(14, false, true)
            wr32(bm, bits)
            wr16(bm + 4, 8)
            for (i, v) in [0, 0, 64, 64].enumerated() { wr16(bm + 6 + UInt32(i * 2), UInt16(v)) }
            tb_SetPortBits(bm)
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [0, 0, 64, 64].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            tb_ClipRect(r)
            return bits
        }

        func pixel(_ bits: UInt32, _ x: Int, _ y: Int) -> Bool {
            rd8(bits + UInt32(y * 8 + x / 8)) & (0x80 >> UInt8(x % 8)) != 0
        }

        func picture(_ bytes: [UInt8]) -> UInt32 {
            let h = tb_NewHandle(Int32(bytes.count), false, false)
            for (i, b) in bytes.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            return h
        }

        func draw(_ pic: UInt32, _ dst: [Int]) {
            let r = tb_NewPtr(8, false, true)
            for (i, v) in dst.enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            tb_DrawPicture(pic, r)
        }

        @Test func versionOnePaintRect() {
            launchTestApp()
            let bits = offscreen()
            // frame 0,0,32,32; version 1; paintRect 8,8,24,24; end
            let pic = picture(cat(be16(0), be16(0), be16(0), be16(32), be16(32), [0x11, 0x01, 0x31],
                                  be16(8), be16(8), be16(24), be16(24), [0xFF]))
            draw(pic, [0, 0, 32, 32])
            #expect(pixel(bits, 10, 10))
            #expect(!pixel(bits, 4, 4))
            #expect(!pixel(bits, 30, 30))
        }

        @Test func versionTwoIsScaledToTheDestination() {
            launchTestApp()
            let bits = offscreen()
            // frame 0,0,32,32; v2 header; paintOval 0,0,32,32; end — drawn at 64x64.
            let pic = picture(cat(be16(0), be16(0), be16(0), be16(32), be16(32), be16(0x0011), be16(0x02FF),
                                  be16(0x0C00), [UInt8](repeating: 0xFF, count: 4), [UInt8](repeating: 0, count: 20),
                                  be16(0x0051), be16(0), be16(0), be16(32), be16(32), be16(0x00FF)))
            draw(pic, [0, 0, 64, 64])
            #expect(pixel(bits, 32, 32))   // centre of the scaled oval
            #expect(pixel(bits, 32, 60))
            #expect(!pixel(bits, 1, 1))    // corner outside the oval
        }

        /// An extended version 2 picture (header version -2) draws in the
        /// coordinates of its native-resolution frame.
        @Test func extendedVersionTwoUsesItsNativeFrame() {
            launchTestApp()
            let bits = offscreen()
            // frame 0,0,32,32 at 72 dpi; header -2, 144 dpi, native frame 0,0,64,64;
            // paintRect 32,32,64,64 (the lower right quarter); end.
            let pic = picture(cat(be16(0), be16(0), be16(0), be16(32), be16(32), be16(0x0011), be16(0x02FF),
                                  be16(0x0C00), be16(0xFFFE), be16(0), be32(0x0090_0000), be32(0x0090_0000),
                                  be16(0), be16(0), be16(64), be16(64), be32(0),
                                  be16(0x0031), be16(32), be16(32), be16(64), be16(64), be16(0x00FF)))
            draw(pic, [0, 0, 32, 32])
            #expect(pixel(bits, 20, 20))
            #expect(!pixel(bits, 10, 10))
        }

        @Test func packedBitmapsAreDecoded() {
            launchTestApp()
            let bits = offscreen()
            // PackBitsRect: 16x8 bitmap, rowBytes 2 (< 8, so rows are unpacked): a checkerboard row pattern.
            var data: [UInt8] = []
            for y in 0..<8 { data += y % 2 == 0 ? [0xFF, 0x00] : [0x00, 0xFF] }
            let pic = picture(cat(be16(0), be16(0), be16(0), be16(8), be16(16), be16(0x0011), be16(0x02FF),
                                  be16(0x0C00), [UInt8](repeating: 0xFF, count: 4), [UInt8](repeating: 0, count: 20),
                                  be16(0x0098), be16(2), be16(0), be16(0), be16(8), be16(16),
                                  be16(0), be16(0), be16(8), be16(16), be16(0), be16(0), be16(8), be16(16), be16(0),
                                  data, be16(0x00FF)))
            draw(pic, [0, 0, 8, 16])
            #expect(pixel(bits, 2, 0))
            #expect(!pixel(bits, 10, 0))
            #expect(!pixel(bits, 2, 1))
            #expect(pixel(bits, 10, 1))
        }

        /// A colour PixMap in a picture keeps its colours in a colour port.
        @Test func colourPixMapsKeepTheirColours() {
            launchTestApp()
            _ = initToolbox()
            let gw = tb_NewPtr(4, false, true), bounds = tb_NewPtr(8, false, true)
            for (i, v) in [0, 0, 2, 2].enumerated() { wr16(bounds + UInt32(i * 2), UInt16(v)) }
            #expect(tb_NewGWorld(gw, 32, bounds, 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            // PackBitsRect: a 2x2 8-bit PixMap (rowBytes 2: rows unpacked), index 0 red, 1 blue.
            let pixmap = cat(be16(0x8002), be16(0), be16(0), be16(2), be16(2), be16(0), be16(0), be32(0),
                             be32(0x0048_0000), be32(0x0048_0000), be16(0), be16(8), be16(1), be16(8),
                             be32(0), be32(0), be32(0))
            let ctab = cat(be32(0), be16(0), be16(1), be16(0), be16(0xFFFF), be16(0), be16(0),
                           be16(1), be16(0), be16(0), be16(0xFFFF))
            let pic = picture(cat(be16(0), be16(0), be16(0), be16(2), be16(2), be16(0x0011), be16(0x02FF),
                                  be16(0x0C00), [UInt8](repeating: 0xFF, count: 4), [UInt8](repeating: 0, count: 20),
                                  be16(0x0098), pixmap, ctab,
                                  be16(0), be16(0), be16(2), be16(2), be16(0), be16(0), be16(2), be16(2), be16(0),
                                  [0, 1, 1, 0], be16(0x00FF)))
            draw(pic, [0, 0, 2, 2])
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(0, 0, c)
            #expect(rd16(c) == 0xFFFF && rd16(c + 4) == 0) // red, not dithered to black and white
            tb_GetCPixel(1, 0, c)
            #expect(rd16(c) == 0 && rd16(c + 4) == 0xFFFF) // blue
        }

        @Test func openPictureMakesAValidEmptyPicture() {
            launchTestApp()
            _ = offscreen()
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [0, 0, 20, 30].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            let pic = tb_OpenPicture(r)
            tb_ClosePicture()
            #expect(rd16(rd32(pic) + 8) == 30)            // frame right
            #expect(rd16(rd32(pic) + 10) == 0x0011)        // version opcode
            draw(pic, [0, 0, 20, 30])                     // and it plays without trouble
            tb_KillPicture(pic)
        }

        func rect(_ v: [Int]) -> UInt32 {
            let r = tb_NewPtr(8, false, true)
            for (i, x) in v.enumerated() { wr16(r + UInt32(i * 2), UInt16(bitPattern: Int16(x))) }
            return r
        }

        func currentPort() -> UInt32 {
            let p = tb_NewPtr(4, false, true)
            tb_GetPort(p)
            return rd32(p)
        }

        func clear(_ bits: UInt32) { for i in 0..<(8 * 64) { wr8(bits + UInt32(i), 0) } }

        /// Drawing between OpenPicture and ClosePicture is recorded, not shown,
        /// and the picture draws it again, scaled to where it is drawn.
        @Test func openPictureRecordsTheDrawing() {
            launchTestApp()
            let bits = offscreen()
            let pic = tb_OpenPicture(rect([0, 0, 32, 32]))
            tb_PaintRect(rect([2, 2, 10, 10]))
            tb_PenSize(2, 2)
            tb_MoveTo(0, 30)
            tb_LineTo(31, 30)
            tb_PenNormal()
            tb_FrameOval(rect([12, 12, 30, 30]))
            tb_ClosePicture()
            #expect(!pixel(bits, 5, 5))                   // nothing drawn while recording
            #expect(Int16(bitPattern: rd16(currentPort() + UInt32(GrafPort_pnVis_off))) == 0) // the pen shown again
            draw(pic, [0, 0, 64, 64])
            #expect(pixel(bits, 10, 10))                  // the painted rectangle, doubled
            #expect(!pixel(bits, 22, 22))
            #expect(pixel(bits, 40, 61))                  // the 2-pixel line, doubled
            #expect(pixel(bits, 42, 24))                  // the oval's frame...
            #expect(!pixel(bits, 42, 42))                 // ...not its inside
            tb_KillPicture(pic)
        }

        /// CopyBits into a recording port keeps the source's pixels.
        @Test func recordedCopyBitsKeepsItsPixels() {
            launchTestApp()
            let bits = offscreen()
            tb_PaintRect(rect([0, 0, 16, 16]))
            tb_FrameRect(rect([20, 20, 30, 30]))
            let src = tb_NewPtr(14, false, true)
            wr32(src, bits)
            wr16(src + 4, 8)
            for (i, v) in [0, 0, 64, 64].enumerated() { wr16(src + 6 + UInt32(i * 2), UInt16(v)) }
            // Keep the source: copy it to its own buffer first.
            let copy = tb_NewPtr(8 * 64, false, true)
            for i in 0..<(8 * 64) { wr8(copy + UInt32(i), rd8(bits + UInt32(i))) }
            wr32(src, copy)
            clear(bits)
            let pic = tb_OpenPicture(rect([0, 0, 32, 32]))
            tb_CopyBits(src, currentPort() + UInt32(GrafPort_portBits_off), rect([0, 0, 32, 32]),
                        rect([0, 0, 32, 32]), 0, 0)
            tb_ClosePicture()
            #expect(!pixel(bits, 4, 4))
            draw(pic, [0, 0, 32, 32])
            #expect(pixel(bits, 4, 4))
            #expect(pixel(bits, 20, 25))
            #expect(!pixel(bits, 25, 25))
            tb_KillPicture(pic)
        }

        /// Text is recorded with its font settings.
        @Test func recordedTextDrawsAgain() {
            launchTestApp()
            let bits = offscreen()
            let pic = tb_OpenPicture(rect([0, 0, 64, 64]))
            tb_TextFont(4)
            tb_TextSize(9)
            tb_MoveTo(2, 20)
            let s = tb_NewPtr(4, false, true)
            for (i, c) in "WWW".utf8.enumerated() { wr8(s + UInt32(i), c) }
            tb_DrawText(s, 0, 3)
            tb_ClosePicture()
            var before = 0
            for y in 0..<64 { for x in 0..<64 where pixel(bits, x, y) { before += 1 } }
            #expect(before == 0)
            tb_TextFont(0)
            tb_TextSize(0)
            draw(pic, [0, 0, 64, 64])
            var after = 0
            for y in 10..<22 { for x in 0..<30 where pixel(bits, x, y) { after += 1 } }
            #expect(after > 10)
            tb_KillPicture(pic)
        }
    }

    /// Items an app adds to its Standard File dialog run through its hook.
    @Suite struct StandardFileExtras {
        nonisolated(unsafe) static var hookItems: [Int16] = []
        nonisolated(unsafe) static var offeredItems: [Int16] = []

        /// The hook: DlgHookYD(item, dialog, data): INTEGER.  Toggles checkbox 13.
        static let hook: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)                               // data
            let dialog = cpu_pop32(c)
            let item = Int16(bitPattern: cpu_pop16(c))
            StandardFileExtras.hookItems.append(item)
            if item == 13 {
                let t = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
                tb_GetDialogItem(dialog, 13, t, h, r)
                tb_SetControlValue(rd32(h), 1 - tb_GetControlValue(rd32(h)))
            }
            wr16(c.pointee.a.7, UInt16(bitPattern: item))  // result
            cpu_push32(c, ret)
        }

        @Test func extraItemsAreOfferedAndClicksRunTheHook() {
            // Twelve standard put items, then a checkbox.
            var items = (1...12).map { _ in ditlItem(0, (0, 0, 10, 10), []) }
            items.append(ditlItem(5, (200, 20, 216, 180), pstr("Stationery")))
            launchTestApp([TestResource(type: "DLOG", id: 300, data: dlog(items: 300, visible: false)),
                           TestResource(type: "DITL", id: 300, data: ditl(items))])
            _ = initToolbox()
            Self.hookItems = []
            Self.offeredItems = []
            let hook = native_register(Self.hook, "test hook", 0)
            // The host's panel with the hook (stdfile native); the classic
            // dialog is StandardFileClassic's.
            machine_set_stdfile_mode(Int32(MACHINE_STDFILE_NATIVE))
            defer { machine_set_stdfile_mode(Int32(MACHINE_STDFILE_AUTO)) }
            machine_set_file_handler({ rq, _, _, _ in
                guard let rq = rq?.pointee else { return false }
                withUnsafeBytes(of: rq.items) { raw in
                    let items = raw.bindMemory(to: machine_file_item.self)
                    StandardFileExtras.offeredItems = (0..<Int(rq.nitems)).map { items[$0].item }
                }
                // The user clicks the checkbox twice, then cancels.
                _ = machine_file_item_hit(13, nil)
                var states = [machine_file_item](repeating: machine_file_item(), count: 4)
                _ = machine_file_items(&states, 4)
                #expect(states[0].value == 1)
                _ = machine_file_item_hit(13, nil)
                _ = machine_file_items(&states, 4)
                #expect(states[0].value == 0)
                return false
            }, nil)
            defer { machine_set_file_handler(nil, nil) }
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            let name = tb_NewPtr(256, false, true)
            guestPString("Untitled", at: name)
            tb_CustomPutFile(0, name, reply, 300, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(Self.offeredItems == [13])
            #expect(Self.hookItems == [-1, 13, 13, 2, -2])   // first call, two clicks, Cancel, last call
            #expect(rd8(reply) == 0)
        }

        nonisolated(unsafe) static var filterEvents: [Int16] = []

        /// The filter: ModalFilterYD(dialog, event, itemHit, data): BOOLEAN.
        /// Records the event's kind and answers item 10.
        static let filter: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)                               // data
            let item = cpu_pop32(c)
            let event = cpu_pop32(c)
            _ = cpu_pop32(c)                               // dialog
            StandardFileExtras.filterEvents.append(Int16(bitPattern: rd16(event)))
            wr16(item, 10)
            wr16(c.pointee.a.7, 0x0100)                    // true
            cpu_push32(c, ret)
        }

        /// CustomGetFile's dialog filter gets null events while the panel is
        /// up, and an item it answers reaches the hook.
        @Test func dialogFiltersGetNullEvents() {
            var items = (1...9).map { _ in ditlItem(0, (0, 0, 10, 10), []) }
            items.append(ditlItem(5, (200, 20, 216, 180), pstr("Show all")))
            launchTestApp([TestResource(type: "DLOG", id: 301, data: dlog(items: 301, visible: false)),
                           TestResource(type: "DITL", id: 301, data: ditl(items))])
            _ = initToolbox()
            Self.hookItems = []
            Self.filterEvents = []
            let hook = native_register(Self.hook, "test hook", 0)
            let filter = native_register(Self.filter, "test filter", 0)
            machine_set_stdfile_mode(Int32(MACHINE_STDFILE_NATIVE))
            defer { machine_set_stdfile_mode(Int32(MACHINE_STDFILE_AUTO)) }
            machine_set_file_handler({ _, _, _, _ in
                machine_file_idle()
                return false
            }, nil)
            defer { machine_set_file_handler(nil, nil) }
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            tb_CustomGetFile(0, -1, 0, reply, 301, 0xFFFF_FFFF, hook, filter, 0, 0, 0)
            #expect(Self.filterEvents == [0])                 // a null event
            #expect(Self.hookItems == [-1, 10, 2, -2])        // first call, the filter's item, Cancel, last call
        }

        nonisolated(unsafe) static var listProc: UInt32 = 0

        /// A hook that keeps the file list's user item procedure on its first call.
        static let listHook: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)                               // data
            let dialog = cpu_pop32(c)
            let item = Int16(bitPattern: cpu_pop16(c))
            if item == -1 {
                let t = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
                tb_GetDialogItem(dialog, 7, t, h, r)
                StandardFileExtras.listProc = rd32(h)
            }
            wr16(c.pointee.a.7, UInt16(bitPattern: item))
            cpu_push32(c, ret)
        }

        /// The package's own user items (the file list, item 7) have a
        /// drawing procedure that programs wrapping it call: PrettyC's.
        @Test func standardUserItemsHaveProcedures() {
            var items = (1...9).map { _ in ditlItem(0, (0, 0, 10, 10), []) }
            items.append(ditlItem(5, (200, 20, 216, 180), pstr("Show all")))
            launchTestApp([TestResource(type: "DLOG", id: 302, data: dlog(items: 302, visible: false)),
                           TestResource(type: "DITL", id: 302, data: ditl(items))])
            _ = initToolbox()
            guestStack()
            Self.listProc = 0
            let hook = native_register(Self.listHook, "test hook", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            tb_CustomGetFile(0, -1, 0, reply, 302, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            let index = native_index_for(Self.listProc)
            #expect(index >= 0)
            // Called as userItem procedures are, it removes its arguments.
            guard index >= 0, let c = g_cpu, let fn = native_fn_at(index) else { return }
            let sp = c.pointee.a.7
            cpu_push32(c, 0x1234)                          // the dialog
            cpu_push16(c, 7)
            cpu_push32(c, 0x5678)                          // return address
            fn(c, 0)
            #expect(cpu_pop32(c) == 0x5678)
            #expect(c.pointee.a.7 == sp)
        }

        func writeFile(_ dir: URL, _ name: String, type: String) -> String {
            let path = dir.appendingPathComponent(name).path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            var info = [UInt8](repeating: 0, count: 32)
            for (i, b) in type.utf8.enumerated() { info[i] = b }
            withUnsafeMutableBytes(of: &f.finder_info) { raw in for i in 0..<32 { raw[i] = info[i] } }
            f.has_finder_info = true
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))
            return path
        }

        /// The application's file filter decides what an open panel offers:
        /// here it hides TEXT files.
        @Test func fileFiltersHideFiles() {
            let dir = launchTestApp()
            _ = initToolbox()
            let text = writeFile(dir, "Notes", type: "TEXT"), pict = writeFile(dir, "Drawing", type: "PICT")
            // FileFilter(pb): BOOLEAN, true for ioFlFndrInfo.fdType 'TEXT'.
            let words: [UInt16] = [
                0x225F,                                  // MOVEA.L (SP)+,A1   return address
                0x205F,                                  // MOVEA.L (SP)+,A0   pb
                0x0CA8, 0x5445, 0x5854, 0x0020,          // CMPI.L #'TEXT',32(A0)
                0x57C0,                                  // SEQ D0
                0x1E80,                                  // MOVE.B D0,(SP)
                0x4ED1,                                  // JMP (A1)
            ]
            let code = tb_NewPtr(Int32(words.count * 2), false, true)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            g_cpu!.pointee.a.7 = tb_NewPtr(65536, false, true) + 65536 - 16
            defer { machine_set_file_handler(nil, nil) }
            var paths = [text, pict]
            withUnsafeMutablePointer(to: &paths) { ptr in
                machine_set_file_handler({ _, _, _, ctx in
                    let paths = ctx!.assumingMemoryBound(to: [String].self).pointee
                    FilterResults.values = paths.map { machine_file_filtered($0) }
                    FilterResults.hasFilter.append(machine_file_has_filter())
                    return false
                }, ptr)
                let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
                FilterResults.hasFilter = []
                tb_StandardGetFile(code, -1, 0, reply)
                tb_StandardGetFile(0, -1, 0, reply)
            }
            #expect(FilterResults.values == [false, false])  // the second, without a filter
            // The host is told which has a filter (GTK's portal can't ask it).
            #expect(FilterResults.hasFilter == [true, false])
            #expect(!machine_file_filtered(text))           // only while the panel is up
            #expect(!machine_file_has_filter())
        }

        /// The extensions that give a host file each type, for a host panel
        /// that filters only by names (the GTK host's portal).
        @Test func typesExtensions() {
            func exts(_ t: String) -> [String] {
                var out = [UnsafePointer<CChar>?](repeating: nil, count: 16)
                let n = machine_file_type_extensions(fourCC(t), &out, 16)
                return out.prefix(Int(n)).map { String(cString: $0!) }
            }
            #expect(exts("TEXT").contains("txt") && exts("TEXT").contains("md"))
            #expect(exts("PICT") == ["pict", "pct"])
            #expect(exts("JPEG") == ["jpg", "jpeg"])
            #expect(exts("APPL").isEmpty)
            var one = [UnsafePointer<CChar>?](repeating: nil, count: 1)
            #expect(machine_file_type_extensions(fourCC("TEXT"), &one, 1) == 1)
        }
    }
}

enum FilterResults {
    nonisolated(unsafe) static var values: [Bool] = []
    nonisolated(unsafe) static var hasFilter: [Bool] = []
}

extension BlueBox {
    /// The 8-bit screen and the colour appearances.
    @Suite struct ColourScreen {
        func rgba(_ x: Int32, _ y: Int32) -> [UInt8] {
            var px = [UInt8](repeating: 0, count: 4)
            machine_screen_rgba(x, y, 1, 1, &px)
            return Array(px[0..<3])
        }

        @Test func oldPortsDrawAtTheScreensDepth() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            _ = initToolbox()
            #expect(PixMap_pixelSize(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice())))) == 8)
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [100, 100, 120, 140].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            tb_PaintRect(r)
            #expect(rgba(110, 110) == [0, 0, 0])
            tb_EraseRect(r)
            #expect(rgba(110, 110) == [255, 255, 255])
            tb_ForeColor(205) // redColor
            tb_PaintRect(r)
            let red = rgba(110, 110)
            #expect(red[0] > 150 && red[1] < 80 && red[2] < 80)
        }

        /// Colours written into the screen's table (for an inverse table to
        /// draw with) are not shown until SetEntries puts them on the screen.
        @Test func theScreenShowsColoursSetEntriesGaveIt() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            _ = initToolbox()
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [100, 100, 120, 140].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            tb_PaintRect(r)
            let ct = rd32(PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice())))))
            let black = ct + 8 + 255 * 8
            wr16(black + 2, 0xFFFF)
            tb_MakeITable(0, 0, 0)
            wr32(ct, UInt32(bitPattern: tb_GetCTSeed()))
            #expect(rgba(110, 110) == [0, 0, 0])
            let spec = tb_NewPtr(8, false, true)
            wr16(spec + 2, 0xFFFF)
            tb_SetEntries(255, 0, spec)
            #expect(rgba(110, 110) == [255, 0, 0])
        }

        /// An inverse table made again for the same colours is the same
        /// table (FarOut! makes one at every idle, and it is kept rather
        /// than searched for again), and one for other colours is theirs.
        @Test func inverseTablesFollowTheColours() {
            launchTestApp()
            _ = initToolbox()
            let a = tb_GetCTable(8), b = tb_GetCTable(8)
            // b's entry 0 (white) made red.
            wr16(rd32(b) + 8 + 4, 0)
            wr16(rd32(b) + 8 + 6, 0)
            wr32(rd32(b), rd32(rd32(b)) &+ 1)
            let itab = tb_NewHandle(6, false, true)
            func table() -> [UInt8] { (0..<32768).map { rd8(rd32(itab) + 6 + UInt32($0)) } }
            tb_MakeITable(a, itab, 5)
            let first = table()
            #expect(first[32767] == 0) // white is entry 0
            tb_MakeITable(b, itab, 5)
            let other = table()
            #expect(other[32767] != 0)       // white is no longer entry 0's
            #expect(other[0x7C00] == 0)      // red is
            tb_MakeITable(a, itab, 5)
            #expect(table() == first)
        }

        /// ScrollRect moves what stays in the rectangle and erases what it
        /// uncovers, reporting that as the update region, at 8 bits and
        /// at 1 (a row at a time), and takes the machine's time headless.
        @Test func scrollRectMovesAndErases() {
            for depth: Int32 in [8, 1] {
                machine_set_screen_depth(depth)
                defer { machine_set_screen_depth(1) }
                launchTestApp()
                _ = initToolbox()
                let r = tb_NewPtr(8, false, true), box = tb_NewPtr(8, false, true)
                func set(_ p: UInt32, _ v: [Int]) { for (i, x) in v.enumerated() { wr16(p + UInt32(i * 2), UInt16(x)) } }
                set(box, [100, 100, 200, 300])
                tb_EraseRect(box)
                set(r, [110, 110, 120, 130]) // a black block in the box
                tb_PaintRect(r)
                let update = tb_NewRgn()
                let before = machine_time_ns()
                tb_ScrollRect(box, 50, 20, update)
                #expect(machine_time_ns() - before >= 100 * 80 * 10) // the moved area's pixels
                #expect(rgba(165, 135) == [0, 0, 0])       // moved by (50, 20)
                #expect(rgba(115, 115) == [255, 255, 255]) // uncovered, erased
                #expect(rgba(185, 145) == [255, 255, 255]) // beside the block, still white
                let ub = (0..<4).map { Int16(bitPattern: rd16(rd32(update) + 2 + UInt32($0 * 2))) }
                #expect(ub == [100, 100, 200, 300]) // the uncovered L's bounds
            }
        }

        /// Making an inverse table takes the machine's time headless, as
        /// searching its cells did on a Mac, kept table or not: FarOut!'s
        /// About box makes one at every frame.
        @Test func anInverseTableTakesItsTime() {
            launchTestApp()
            _ = initToolbox()
            let a = tb_GetCTable(8)
            let itab = tb_NewHandle(6, false, true)
            for res: Int16 in [4, 4, 5] {
                let before = machine_time_ns()
                tb_MakeITable(a, itab, res)
                #expect(machine_time_ns() - before >= UInt64(1 << (3 * Int(res))) * 1000)
            }
        }

        /// A tolerant palette's colours go where the Palette Manager's
        /// arbitration put them: with none near enough, the indexes come
        /// from black down to white with their nibbles swapped, once one
        /// has missed in a palette of 33 or more.  S.C.OUT clears the
        /// screen's table to black and activates its 'pltt' 128 so, and its
        /// sprites hold the indexes that gives.
        @Test func tolerantColoursTakeTheArbitratedIndexes() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            let w = initToolbox()
            let ct = rd32(PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice())))))
            func color(_ k: Int) -> [UInt16] { (0..<3).map { rd16(ct + 8 + UInt32(k * 8 + 2 + $0 * 2)) } }
            for k in 1..<256 { for c in 0..<3 { wr16(ct + 8 + UInt32(k * 8 + 2 + c * 2), 0) } }
            func rgb(_ r: UInt16, _ g: UInt16, _ b: UInt16) -> UInt32 {
                let p = tb_NewPtr(6, false, true)
                wr16(p, r); wr16(p + 2, g); wr16(p + 4, b)
                return p
            }
            let pal = tb_NewPalette(256, 0, 2, 0) // pmTolerant, tolerance 0
            func rgbOf(_ i: Int) -> [UInt16] { i == 0 ? [0xFFFF, 0xFFFF, 0xFFFF] : i == 1 ? [0, 0, 0] : [UInt16(i) << 8, 0x1234, UInt16(i)] }
            for i in 0..<256 { tb_SetEntryColor(pal, Int16(i), rgb(rgbOf(i)[0], rgbOf(i)[1], rgbOf(i)[2])) }
            tb_SetPalette(w, pal, 1)
            tb_ActivatePalette(w)
            #expect(color(0) == [0xFFFF, 0xFFFF, 0xFFFF] && color(255) == [0, 0, 0])
            #expect(color(0xEF) == rgbOf(2) && color(0xDF) == rgbOf(3) && color(0x0F) == rgbOf(16))
            #expect(color(0xFE) == rgbOf(17) && color(0x1E) == rgbOf(31))
            tb_DisposePalette(pal)
            // A small palette's colour takes the index of its nearest.
            tb_RestoreDeviceClut(0)
            let small = tb_NewPalette(4, 0, 2, 0)
            tb_SetEntryColor(small, 2, rgb(0xFFFF, 0xFFFF, 0xC000)) // nearest: 1, FFFF FFFF CCCC
            tb_SetPalette(w, small, 1)
            tb_ActivatePalette(w)
            #expect(color(1) == [0xFFFF, 0xFFFF, 0xC000])
            tb_DisposePalette(small)
            tb_RestoreDeviceClut(0)
        }

        /// An entry made explicit takes its own index, whatever slot an
        /// earlier usage got it, and an animated explicit one is animated
        /// there.  Lemmings activates its palette tolerant, then makes the
        /// entries explicit and writes their numbers into the screen; the
        /// old slots showed other colours.
        @Test func explicitEntriesTakeTheirOwnIndexAfterAUsageChange() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            let w = initToolbox()
            let ct = rd32(PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice())))))
            func color(_ k: Int) -> [UInt16] { (0..<3).map { rd16(ct + 8 + UInt32(k * 8 + 2 + $0 * 2)) } }
            func rgb(_ c: [UInt16]) -> UInt32 {
                let p = tb_NewPtr(6, false, true)
                wr16(p, c[0]); wr16(p + 2, c[1]); wr16(p + 4, c[2])
                return p
            }
            func rgbOf(_ i: Int) -> [UInt16] { [UInt16(i) << 8 | 0x11, 0x1234, UInt16(i)] }
            let pal = tb_NewPalette(16, 0, 2, 0) // pmTolerant: arbitrated slots
            for i in 0..<16 { tb_SetEntryColor(pal, Int16(i), rgb(rgbOf(i))) }
            tb_SetPalette(w, pal, 1)
            tb_ActivatePalette(w)
            #expect(color(5) != rgbOf(5))
            for i in 0..<16 { tb_SetEntryUsage(pal, Int16(i), 0x000A, 0) } // pmExplicit + pmTolerant
            tb_ActivatePalette(w)
            #expect((1..<16).allSatisfy { color($0) == rgbOf($0) })
            #expect(color(0) == [0xFFFF, 0xFFFF, 0xFFFF]) // never white's index
            // Animated and explicit: AnimateEntry changes index i itself.
            for i in 0..<16 { tb_SetEntryUsage(pal, Int16(i), 0x000C, 0) }
            tb_ActivatePalette(w)
            tb_AnimateEntry(w, 7, rgb([0x0102, 0x0304, 0x0506]))
            #expect(color(7) == [0x0102, 0x0304, 0x0506])
            tb_DisposePalette(pal)
            tb_RestoreDeviceClut(0)
        }

        /// The window in front takes its palette's colours as it comes
        /// forward, the application's default palette for a window without
        /// one: the Window Manager calls ActivatePalette.  Ultimate Pool
        /// sets its palette with SetPalette((WindowPtr)-1, ...) before it
        /// makes its windows and never activates it itself.
        @Test func aWindowShownInFrontTakesTheDefaultPalette() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            _ = initToolbox()
            let ct = rd32(PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice())))))
            func color(_ k: Int) -> [UInt16] { (0..<3).map { rd16(ct + 8 + UInt32(k * 8 + 2 + $0 * 2)) } }
            let pal = tb_NewPalette(8, 0, 0x000A, 0) // pmExplicit + pmTolerant
            let c = tb_NewPtr(6, false, true)
            wr16(c, 0x1357); wr16(c + 2, 0x2468); wr16(c + 4, 0x369C)
            tb_SetEntryColor(pal, 3, c)
            tb_SetPalette(0xFFFF_FFFF, pal, 0)
            #expect(color(3) != [0x1357, 0x2468, 0x369C])
            let r = tb_NewPtr(8, false, true)
            wr16(r, 40); wr16(r + 2, 40); wr16(r + 4, 100); wr16(r + 6, 100)
            let win = tb_NewCWindow(0, r, tb_NewPtr(1, false, true), 0, 0, 0xFFFF_FFFF, 0, 0)
            tb_ShowWindow(win)
            #expect(color(3) == [0x1357, 0x2468, 0x369C])
            tb_DisposeWindow(win)
            tb_SetPalette(0xFFFF_FFFF, 0, 0)
            tb_DisposePalette(pal)
            tb_RestoreDeviceClut(0)
        }

        /// Palette entries keep the screen's indexes while a GWorld is the
        /// current port: Missile Command draws its explosions with
        /// PmForeColor and animates them between copies from its worlds.
        @Test func paletteSlotsStayTheScreensWithAWorldSet() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            let w = initToolbox()
            let dt = PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice()))))
            let pal = tb_NewPalette(8, 0, 0x0004, 0) // pmAnimated: a slot from the top
            tb_SetPalette(w, pal, 1)
            tb_ActivatePalette(w)
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 0); wr16(r + 2, 0); wr16(r + 4, 4); wr16(r + 6, 4)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 8, r, 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            let c = tb_NewPtr(6, false, true)
            wr16(c, 0x7777); wr16(c + 2, 0x0101); wr16(c + 4, 0x2323)
            tb_AnimateEntry(w, 2, c)
            tb_SetGWorld(rd32(screen), rd32(dev))
            let slot = (1..<255).first { rd16(rd32(dt) + 8 + UInt32($0 * 8 + 2)) == 0x7777 }
            #expect(slot != nil)
            tb_DisposeGWorld(rd32(gw))
            tb_DisposePalette(pal)
            tb_RestoreDeviceClut(0)
        }

        /// A world of depth 0 takes the screen's colour table, whatever
        /// table it is given, with the screen's seed: CopyBits puts its
        /// indexes on the screen as they are.  Prince of Persia 2 draws its
        /// frames in one under its animated palette.
        @Test func aDepthZeroWorldTakesTheScreensTable() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            _ = initToolbox()
            let dt = PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice()))))
            let spec = tb_NewPtr(8, false, true)
            wr16(spec, 5); wr16(spec + 2, 0x1111); wr16(spec + 4, 0x2222); wr16(spec + 6, 0x3333)
            tb_SetEntries(5, 0, spec)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 0); wr16(r + 2, 0); wr16(r + 4, 4); wr16(r + 6, 4)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 0, r, tb_GetCTable(8), 0, 0) == 0)
            let wt = PixMap_pmTable(rd32(tb_GetGWorldPixMap(rd32(gw))))
            #expect(wt != dt) // a copy of its own
            #expect(rd32(rd32(wt)) == rd32(rd32(dt))) // the screen's seed
            #expect((0..<3).map { rd16(rd32(wt) + 8 + 5 * 8 + 2 + UInt32($0 * 2)) } == [0x1111, 0x2222, 0x3333])
            // A depth of its own keeps the table it is given.
            let gw8 = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw8, 8, r, tb_GetCTable(8), 0, 0) == 0)
            let t8 = PixMap_pmTable(rd32(tb_GetGWorldPixMap(rd32(gw8))))
            #expect(rd16(rd32(t8) + 8 + 5 * 8 + 2) != 0x1111)
            tb_DisposeGWorld(rd32(gw))
            tb_DisposeGWorld(rd32(gw8))
            tb_RestoreDeviceClut(0)
        }

        /// Animating entries changes the screen's colours but not its
        /// table's seed, and activating a palette whose colours are there
        /// already changes neither: worlds copied from the screen's table
        /// stay the screen's (Prince of Persia 2's fades came out black).
        @Test func animationKeepsTheScreensSeed() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            let w = initToolbox()
            let dt = PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice()))))
            func seed() -> UInt32 { rd32(rd32(dt)) }
            let pal = tb_NewPalette(16, 0, 0x000C, 0) // pmAnimated + pmExplicit
            tb_SetPalette(w, pal, 1)
            tb_ActivatePalette(w)
            let s = seed()
            let c = tb_NewPtr(6, false, true)
            wr16(c, 0x4444); wr16(c + 2, 0x5555); wr16(c + 4, 0x6666)
            tb_AnimateEntry(w, 4, c)
            #expect(rd16(rd32(dt) + 8 + 4 * 8 + 2) == 0x4444)
            #expect(seed() == s)
            tb_ActivatePalette(w)
            #expect(seed() == s)
            tb_DisposePalette(pal)
            tb_RestoreDeviceClut(0)
        }

        /// ReserveEntry flags an entry of the device's table (bit 14 of its
        /// value, the client in the low byte), and colour matching leaves it
        /// out: Color2Index, the device's inverse table, RGBForeColor and
        /// CopyBits' mapping.  The seed stays.  Clearing it puts it back.
        @Test func reservedEntriesAreLeftOutOfColourMatching() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            _ = initToolbox()
            let gdh = tb_GetMainDevice()
            let dt = PixMap_pmTable(rd32(GDevice_gdPMap(rd32(gdh))))
            func value(_ k: Int) -> UInt16 { rd16(rd32(dt) + 8 + UInt32(k * 8)) }
            let x = tb_NewPtr(6, false, true)
            wr16(x, 0x1234); wr16(x + 2, 0x5678); wr16(x + 4, 0x9ABC)
            let spec = tb_NewPtr(8, false, true)
            wr16(spec, 10); gmemcpy(spec + 2, x, 6)
            tb_SetEntries(10, 0, spec)
            #expect(tb_Color2Index(x) == 10)
            let seed = rd32(rd32(dt))
            tb_ReserveEntry(10, 1)
            #expect(tb_QDError() == 0)
            #expect(value(10) & 0x4000 != 0)
            #expect(rd32(rd32(dt)) == seed)
            #expect(tb_Color2Index(x) != 10)
            // The device's inverse table: the cell for the colour.
            let itab = rd32(rd32(gdh) + UInt32(GDevice_gdITable_off))
            let res = Int(rd16(rd32(itab) + 4))
            let cell = (Int(0x1234) >> (16 - res)) << (2 * res) | (Int(0x5678) >> (16 - res)) << res | Int(0x9ABC) >> (16 - res)
            #expect(rd8(rd32(itab) + 6 + UInt32(cell)) != 10)
            // RGBForeColor in a colour port on the screen.
            let saved = tb_NewPtr(4, false, true)
            tb_GetPort(saved)
            let port = tb_NewPtr(108, true, true)
            tb_OpenCPort(port)
            tb_RGBForeColor(x)
            #expect(GrafPort_fgColor(port) != 10)
            // CopyBits into a world whose device table has the entry reserved.
            let r = tb_NewPtr(8, false, true)
            wr16(r, 0); wr16(r + 2, 0); wr16(r + 4, 1); wr16(r + 6, 1)
            let src = tb_NewPtr(4, false, true), dst = tb_NewPtr(4, false, true)
            let sct = tb_GetCTable(8)
            gmemcpy(rd32(sct) + 8 + 3 * 8 + 2, x, 6)
            #expect(tb_NewGWorld(src, 8, r, sct, 0, 0) == 0)
            let dct = tb_GetCTable(8)
            wr16(rd32(dct) + 4, 0x8000) // a device table
            gmemcpy(rd32(dct) + 8 + 10 * 8 + 2, x, 6)
            wr16(rd32(dct) + 8 + 10 * 8, 0x4000)
            #expect(tb_NewGWorld(dst, 8, r, dct, 0, 0) == 0)
            let dwt = PixMap_pmTable(rd32(tb_GetGWorldPixMap(rd32(dst))))
            wr16(rd32(dwt) + 8 + 10 * 8, 0x4000) // the world's copy came without it
            tb_CTabChanged(dwt)
            let spm = tb_GetGWorldPixMap(rd32(src)), dpm = tb_GetGWorldPixMap(rd32(dst))
            wr8(tb_GetPixBaseAddr(spm), 3)
            tb_SetGWorld(rd32(dst), 0)
            tb_CopyBits(rd32(spm), rd32(dpm), r, r, 0, 0)
            tb_SetPort(rd32(saved))
            #expect(rd8(tb_GetPixBaseAddr(dpm)) != 10)
            wr16(rd32(dwt) + 8 + 10 * 8, 10)
            tb_CTabChanged(dwt)
            tb_CopyBits(rd32(spm), rd32(dpm), r, r, 0, 0)
            #expect(rd8(tb_GetPixBaseAddr(dpm)) == 10)
            tb_SetGWorld(rd32(saved), gdh)
            // Reservation cleared: matched again.
            tb_ReserveEntry(10, 0)
            #expect(value(10) == 10)
            #expect(tb_Color2Index(x) == 10)
            #expect(rd8(rd32(itab) + 6 + UInt32(cell)) == 10)
            tb_DisposeGWorld(rd32(src))
            tb_DisposeGWorld(rd32(dst))
            tb_CloseCPort(port)
            tb_RestoreDeviceClut(0)
        }

        /// A palette's animated slots are the Palette Manager's own record:
        /// the table's values stay as they were and colours drawn by RGB
        /// still find them.  ChaosCastle writes its text in colours its
        /// animated palette holds, Flashback maps its worlds' pictures onto
        /// its animated palette and Royal Flush copies the screen's table
        /// for its world; flagged and left out of matching, their screens
        /// came out white, grey and black.  A world copied from the
        /// screen's table has none of the program's own flags.
        @Test func animatedSlotsLeaveTheTableAsItIs() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            let w = initToolbox()
            let dt = PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice()))))
            func value(_ k: Int) -> UInt16 { rd16(rd32(dt) + 8 + UInt32(k * 8)) }
            let pal = tb_NewPalette(4, 0, 0x000C, 0) // pmAnimated + pmExplicit
            let c = tb_NewPtr(6, false, true)
            wr16(c, 0x2468); wr16(c + 2, 0x1357); wr16(c + 4, 0xFEDC)
            tb_SetEntryColor(pal, 2, c)
            tb_SetPalette(w, pal, 1)
            tb_ActivatePalette(w)
            #expect(rd16(rd32(dt) + 8 + 2 * 8 + 2) == 0x2468)
            #expect((0..<256).allSatisfy { value($0) == UInt16($0) })
            #expect(tb_Color2Index(c) == 2)
            tb_ReserveEntry(7, 1)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 0); wr16(r + 2, 0); wr16(r + 4, 4); wr16(r + 6, 4)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 0, r, 0, 0, 0) == 0)
            let wt = PixMap_pmTable(rd32(tb_GetGWorldPixMap(rd32(gw))))
            #expect(value(7) == 0x4000)
            #expect(rd16(rd32(wt) + 8 + 7 * 8) == 7 && rd32(rd32(wt)) == rd32(rd32(dt)))
            tb_DisposeGWorld(rd32(gw))
            tb_ReserveEntry(7, 0)
            tb_DisposePalette(pal)
            tb_RestoreDeviceClut(0)
        }

        /// ProtectEntry keeps SetEntries from changing an entry (none of the
        /// call's entries change, and QDError says cProtectErr); a reserved
        /// entry only its client may change.  Flags another client set are
        /// not set again, but anyone may clear them.  The Palette Manager
        /// gives out neither kind of entry.
        @Test func protectedAndReservedEntriesAndSetEntries() {
            machine_set_screen_depth(8)
            defer { machine_set_screen_depth(1) }
            launchTestApp()
            let w = initToolbox()
            let dt = PixMap_pmTable(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice()))))
            func color(_ k: Int) -> UInt16 { rd16(rd32(dt) + 8 + UInt32(k * 8 + 2)) }
            func value(_ k: Int) -> UInt16 { rd16(rd32(dt) + 8 + UInt32(k * 8)) }
            let specs = tb_NewPtr(24, true, true)
            for i in 0..<3 { wr16(specs + UInt32(i * 8 + 2), 0x1111 * UInt16(i + 1)) }
            let before = (19...21).map { color($0) }
            tb_ProtectEntry(20, 1)
            #expect(tb_QDError() == 0 && value(20) == 0x8000)
            tb_SetEntries(19, 2, specs)
            #expect(tb_QDError() == -154)
            #expect((19...21).map { color($0) } == before)
            tb_SetClientID(5)
            tb_ProtectEntry(20, 1)
            #expect(tb_QDError() == -154)
            tb_ProtectEntry(20, 0)
            #expect(tb_QDError() == 0 && value(20) == 20)
            tb_SetEntries(19, 2, specs)
            #expect(tb_QDError() == 0 && color(20) == 0x2222)
            // Reserved by client 5: its own SetEntries may, another's not.
            tb_ReserveEntry(30, 1)
            #expect(value(30) == 0x4005)
            tb_SetEntries(30, 0, specs)
            #expect(tb_QDError() == 0 && color(30) == 0x1111)
            tb_SetClientID(0)
            tb_SetEntries(30, 0, specs + 8)
            #expect(tb_QDError() == -154 && color(30) == 0x1111)
            tb_ReserveEntry(30, 0)
            #expect(value(30) == 30)
            tb_ReserveEntry(300, 1)
            #expect(tb_QDError() == -153)
            // The Palette Manager leaves them alone: an explicit entry on a
            // protected index keeps its colour, and slots from the top pass
            // over a reserved one.
            tb_ProtectEntry(3, 1)
            tb_ReserveEntry(254, 1)
            let keep = color(3)
            let pal = tb_NewPalette(8, 0, 0x000A, 0) // pmExplicit + pmTolerant
            let c = tb_NewPtr(6, false, true)
            wr16(c, 0x0F0F); wr16(c + 2, 0x0F0F); wr16(c + 4, 0x0F0F)
            for i in 0..<8 { tb_SetEntryColor(pal, Int16(i), c) }
            let anim = tb_NewPalette(1, 0, 0x0004, 0) // pmAnimated: a slot from the top
            wr16(c, 0x7070)
            tb_SetEntryColor(anim, 0, c)
            tb_SetPalette(w, pal, 1)
            tb_ActivatePalette(w)
            #expect(color(3) == keep && color(4) == 0x0F0F)
            tb_SetPalette(w, anim, 1)
            tb_ActivatePalette(w)
            #expect(color(254) != 0x7070 && color(253) == 0x7070)
            tb_DisposePalette(pal)
            tb_DisposePalette(anim)
            tb_ProtectEntry(3, 0)
            tb_ReserveEntry(254, 0)
            tb_RestoreDeviceClut(0)
        }

        /// A table whose values number its entries out of order is matched
        /// by position, as an inverse table holds it: Ultimate Pool numbers
        /// its table from 1, draws its pictures in worlds with it and puts
        /// their pixels on the screen as they are, under a palette made
        /// from the same table by position; its green felt came out grey.
        @Test func aTableNumberedOutOfOrderIsMatchedByPosition() {
            launchTestApp()
            _ = initToolbox()
            let ct = tb_GetCTable(8)
            for i in 0..<255 { wr16(rd32(ct) + 8 + UInt32(i * 8), UInt16(i + 1)) }
            wr16(rd32(ct) + 6, 254) // 255 entries, numbered 1 to 255
            tb_CTabChanged(ct)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 0); wr16(r + 2, 0); wr16(r + 4, 1); wr16(r + 6, 1)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 8, r, ct, 0, 0) == 0)
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            tb_SetGWorld(rd32(gw), 0)
            let c = tb_NewPtr(6, false, true)
            gmemcpy(c, rd32(ct) + 8 + 100 * 8 + 2, 6)
            #expect(tb_Color2Index(c) == 100)
            tb_SetCPixel(0, 0, c)
            #expect(rd8(tb_GetPixBaseAddr(tb_GetGWorldPixMap(rd32(gw)))) == 100)
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(rd32(gw))
            tb_DisposeCTable(ct)
        }

        /// Moving or sizing a hidden window leaves the windows under it as
        /// they were (Solitaire Till Dawn sizes its game window while its
        /// splash dialog shows, and never redraws the dialog).
        @Test func hiddenWindowsChangeNothingOnScreen() {
            launchTestApp()
            _ = initToolbox()
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [60, 60, 260, 360].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            let shown = tb_NewWindow(0, r, 0, 1, 2, 0xFFFF_FFFF, 0, 0) // a plain box
            tb_SetPort(shown)
            tb_PaintRect(shown + UInt32(GrafPort_portRect_off))
            #expect(rgba(150, 150) == [0, 0, 0])
            let hidden = tb_NewWindow(0, r, 0, 0, 2, 0xFFFF_FFFF, 0, 0)
            tb_SizeWindow(hidden, 400, 300, 1)
            tb_SendBehind(hidden, 0)
            #expect(rgba(150, 150) == [0, 0, 0])
        }

        /// A window with a picture (SetWindowPic) is drawn by the Window
        /// Manager, with no update event: ACE! waits for its splash's
        /// updates to end.
        @Test func windowPicturesDrawWithoutUpdateEvents() {
            launchTestApp()
            _ = initToolbox()
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [60, 60, 260, 360].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            let w = tb_NewWindow(0, r, 0, 0, 2, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            let pic = tb_OpenPicture(w + UInt32(GrafPort_portRect_off))
            tb_PaintRect(w + UInt32(GrafPort_portRect_off))
            tb_ClosePicture()
            tb_SetWindowPic(w, pic)
            tb_ShowWindow(w)
            let ev = tb_NewPtr(16, false, true)
            #expect(tb_CheckUpdate(ev) == 0)
            #expect(tb_EmptyRgn(WindowRecord_updateRgn(w)) != 0)
            #expect(rgba(150, 150) == [0, 0, 0])
        }

        @Test func blackAndWhiteStaysOneBit() {
            launchTestApp()
            #expect(PixMap_pixelSize(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice())))) == 1)
        }
    }
}

extension BlueBox {
    @Suite struct Clipboard {
        nonisolated(unsafe) static var exported: String?

        @Test func hostTextBecomesTheDeskScrapAndBack() {
            launchTestApp()
            Self.exported = nil
            machine_set_clipboard_handler({ utf8, _ in Clipboard.exported = utf8.map { String(cString: $0) } }, nil)
            defer { machine_set_clipboard_handler(nil, nil) }
            machine_set_clipboard_text("café\nline")
            let h = tb_NewHandle(0, false, false)
            let off = tb_NewPtr(4, false, true)
            let n = tb_GetScrap(h, Int32(bitPattern: fourCC("TEXT")), off)
            #expect(n == 9)                                          // MacRoman é is one byte
            #expect(rd8(rd32(h) + 3) == 0x8E)                        // é
            #expect(rd8(rd32(h) + 4) == 0x0D)                        // CR
            #expect(Self.exported == nil)                            // importing is not exporting
            #expect(tb_TEFromScrap() == 0)
            #expect(tb_TEGetScrapLength() == 9)
            #expect(tb_TEToScrap() == 0)
            #expect(Self.exported == "café\nline")
        }
    }
}

/// A cicn (8-bit, two colours) from a pixel function: 0 white, 1 red; mask everything.
func cicnData(w: Int, h: Int, _ pixel: (Int, Int) -> UInt8) -> [UInt8] {
    let rb = w, mrb = (w + 15) / 16 * 2
    var d = cat(be32(0), be16(0x8000 | rb), be16(0), be16(0), be16(h), be16(w), be16(0), be16(0), be32(0),
                be32(0x480000), be32(0x480000), be16(0), be16(8), be16(1), be16(8), be32(0), be32(0), be32(0))
    d += cat(be32(0), be16(mrb), be16(0), be16(0), be16(h), be16(w))   // mask BitMap
    d += cat(be32(0), be16(0), be16(0), be16(0), be16(h), be16(w))     // icon BitMap (no data)
    d += be32(0)                                                         // iconData
    d += [UInt8](repeating: 0xFF, count: mrb * h)                        // mask: all opaque
    d += cat(be32(0), be16(0), be16(1),                                  // ctab: 2 entries
             be16(0), be16(0xFFFF), be16(0xFFFF), be16(0xFFFF),
             be16(1), be16(0xFFFF), be16(0), be16(0))
    for y in 0..<h { for x in 0..<w { d.append(pixel(x, y)) } }
    return d
}

extension BlueBox {
    @Suite struct Themes {
        /// A tiny scheme: a 40x30 sample document window, red frame, content (10,5)-(25,35).
        static func scheme() -> URL {
            let sample = cicnData(w: 40, h: 30) { x, y in (y >= 10 && y < 25 && x >= 5 && x < 35) ? 0 : 1 }
            let wnd = cat(be16(0), be16(0), be16(10), be16(5), be16(25), be16(35),   // content rect
                          be16(1), be16(0), be16(0), be16(8), be16(40),             // top: start 0, stretch to 40
                          be16(1), be16(0), be16(0), be16(8), be16(40),             // bottom
                          be16(1), be16(0), be16(10), be16(8), be16(25),            // left
                          be16(1), be16(0), be16(10), be16(8), be16(25))            // right
            var fork = buildFork([
                TestResource(type: "wnd#", id: -14336, data: wnd),
                TestResource(type: "cicn", id: -14335, data: sample),
                TestResource(type: "cicn", id: -14336, data: sample),
            ])
            let url = tempDir().appendingPathComponent("Tiny Scheme")
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(url.path, &f, &err, err.count))
            return url
        }

        @Test func schemeFramesDocumentWindows() {
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_load_theme(Self.scheme().path, &err, err.count))
            defer { machine_set_appearance(Int32(MACHINE_APPEARANCE_BW)) }
            launchTestApp()
            _ = initToolbox()
            #expect(PixMap_pixelSize(rd32(GDevice_gdPMap(rd32(tb_GetMainDevice())))) == 32)
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [100, 100, 200, 300].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            let w = tb_NewWindow(0, r, 0, 1, 0, 0xFFFF_FFFF, 1, 0)
            tb_SelectWindow(w)
            var px = [UInt8](repeating: 0, count: 4)
            machine_screen_rgba(150, 95, 1, 1, &px)                 // in the top band, 5 above the content
            #expect(Array(px[0..<3]) == [255, 0, 0])
            machine_screen_rgba(97, 150, 1, 1, &px)                 // left side band
            #expect(Array(px[0..<3]) == [255, 0, 0])
            // The structure extends by the sample's margins: 10 top, 5 sides, 5 bottom.
            let s = rd32(WindowRecord_strucRgn(w))
            #expect(Int16(bitPattern: rd16(s + 2)) == 90 && Int16(bitPattern: rd16(s + 4)) == 95)
            #expect(Int16(bitPattern: rd16(s + 6)) == 205 && Int16(bitPattern: rd16(s + 8)) == 305)
        }
    }
}

#if canImport(AppKit)
import AppKit
import BlueBoxHost
#endif

extension BlueBox {
    /// Dialogs that change their items in place, as preference panes do.
    @Suite struct DialogPages {
        func pixel(_ h: Int, _ v: Int) -> (UInt16, UInt16, UInt16) {
            let c = tb_NewPtr(6, false, true)
            defer { tb_DisposePtr(c) }
            tb_GetCPixel(Int16(h), Int16(v), c)
            return (rd16(c), rd16(c + 2), rd16(c + 4))
        }

        func blackIn(_ top: Int, _ left: Int, _ bottom: Int, _ right: Int) -> Int {
            var n = 0
            for v in top..<bottom {
                for h in left..<right where pixel(h, v) == (0, 0, 0) { n += 1 }
            }
            return n
        }

        /// ShortenDITL erases the items it takes away: StuffIt Expander 5.5's
        /// Preferences change pages with ShortenDITL and AppendDITL and draw
        /// only the new page, so the old page's text stayed under it.
        @Test func shortenDITLErasesTheItemsItRemoves() {
            let items = ditl([ditlItem(4, (160, 220, 180, 290), Array("OK".utf8)),
                              ditlItem(8, (50, 20, 66, 280), Array("Hello there".utf8))])
            launchTestApp([TestResource(type: "DLOG", id: 200, data: dlog(items: 200)),
                           TestResource(type: "DITL", id: 200, data: items)])
            _ = initToolbox()
            let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            tb_SetPort(d)
            tb_DrawDialog(d)
            #expect(blackIn(50, 20, 66, 120) > 0)
            tb_ShortenDITL(d, 1)
            #expect(blackIn(50, 20, 66, 120) == 0)
            tb_DisposeDialog(d)
        }

        /// A Mac OS 8 dialog with the theme's background is erased in it
        /// all over, its 'dctb' white notwithstanding: StuffIt Expander's
        /// Preferences showed white with grey bands where items had been
        /// erased in the port's (theme) background.
        @Test func aThemeBackgroundDialogIsErasedInIt() {
            let items = ditl([ditlItem(4, (160, 220, 180, 290), Array("OK".utf8))])
            let white = cat(be32(0), be16(0), be16(0), be16(0), be16(0xFFFF), be16(0xFFFF), be16(0xFFFF))
            launchTestApp([TestResource(type: "DLOG", id: 200, data: dlog(items: 200)),
                           TestResource(type: "DITL", id: 200, data: items),
                           TestResource(type: "dctb", id: 200, data: white),
                           TestResource(type: "dlgx", id: 200, data: cat(be16(0), be32(0x01)))]) // kDialogFlagsUseThemeBackground
            _ = initToolbox()
            let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            tb_SetPort(d)
            let p = pixel(100, 100)
            #expect(p == (0xDDDD, 0xDDDD, 0xDDDD), "\(p)")
            tb_DisposeDialog(d)
        }

        /// A check box or radio button draws within its rectangle: StuffIt
        /// Expander keeps a 1-by-1 radio button out of the way, and drawn
        /// whole its circle and title showed in the corner of every page.
        @Test func aRadioButtonDrawsWithinItsRectangle() {
            let items = ditl([ditlItem(4, (160, 220, 180, 290), Array("OK".utf8)),
                              ditlItem(6, (10, 150, 11, 151), Array("Always".utf8))])
            launchTestApp([TestResource(type: "DLOG", id: 200, data: dlog(items: 200)),
                           TestResource(type: "DITL", id: 200, data: items)])
            _ = initToolbox()
            let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            tb_SetPort(d)
            tb_DrawDialog(d)
            #expect(blackIn(0, 140, 30, 220) <= 1)
            tb_DisposeDialog(d)
        }

        #if canImport(AppKit)
        /// macOS's push button in a classic button's place keeps its title
        /// whole: a 59-pixel Cancel showed "Canc…" in the regular size.
        @Test @MainActor func aNativePushButtonTitleFits() {
            launchTestApp()
            for (title, w, h) in [("Cancel", 59, 20), ("OK", 58, 20), ("Don't Save", 70, 20), ("Cancel", 50, 16)] {
                let b = NativeControls.pushButton(title, NSRect(x: 0, y: 0, width: w, height: h))
                #expect((b.cell?.cellSize.width ?? 999) <= CGFloat(w), "\(title) in \(w)")
            }
        }
        #endif
    }
}
