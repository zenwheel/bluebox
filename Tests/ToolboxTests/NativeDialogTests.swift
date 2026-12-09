import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

private func pstr(_ s: String) -> [UInt8] { Array(s.utf8) }

private func guestPString(_ s: String) -> UInt32 {
    let p = tb_NewPtr(256, false, true)
    wr8(p, UInt8(s.utf8.count))
    for (i, b) in s.utf8.enumerated() { wr8(p + 1 + UInt32(i), b) }
    return p
}

/// A version 1 'PICT' of nothing much: its frame, the version, the end.
private let tinyPicture = cat(be16(14), be16(0), be16(0), be16(32), be16(32), [0x11, 0x01, 0xFF, 0])

extension BlueBox {
    /// A program's own modal dialogs that only say something, shown as the
    /// host's alerts (the native-dialogs setting): which qualify, and what
    /// ModalDialog returns.
    @Suite struct NativeDialogs {
        /// OK (1), Cancel (2), text with ^0 (3), the caution icon (4).
        static let alertish = [
            ditlItem(4, (160, 220, 180, 290), pstr("OK")),
            ditlItem(4, (160, 130, 180, 200), pstr("Cancel")),
            ditlItem(8 | 128, (20, 60, 60, 290), pstr("Cannot open \"^0\".")),
            ditlItem(32 | 128, (20, 20, 52, 52), be16(2)),
        ]

        func open(_ items: [[UInt8]], extra: [TestResource] = []) -> UInt32 {
            launchTestApp([TestResource(type: "DLOG", id: 200, data: dlog(items: 200)),
                           TestResource(type: "DITL", id: 200, data: ditl(items))] + extra)
            _ = initToolbox()
            machine_set_native_dialogs(true)
            let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            #expect(d != 0)
            return d
        }

        /// 68k code in a block of its own; a stack for the calls into it.
        func code(_ words: [UInt16]) -> UInt32 {
            let p = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(p + UInt32(i * 2), w) }
            g_cpu!.pointee.a.7 = tb_NewPtr(8192, false, true) + 8000
            return p
        }

        func native(_ d: UInt32, _ filter: UInt32 = 0) -> machine_alert? {
            var a = machine_alert()
            return dialog_native_alert(d, filter, &a) ? a : nil
        }

        func qualifies(_ d: UInt32, _ filter: UInt32 = 0) -> Bool { native(d, filter) != nil }

        func buttons(_ a: machine_alert) -> [(item: Int16, title: String, isDefault: Bool, isCancel: Bool, key: String)] {
            withUnsafeBytes(of: a.buttons) { raw in
                let list = raw.bindMemory(to: machine_alert_button.self)
                return (0..<Int(a.nbuttons)).map { i in
                    let b = list[i]
                    let title = withUnsafeBytes(of: b.title) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
                    let key = b.key == 0 ? "" : (b.key_command ? "cmd-" : "") + String(UnicodeScalar(UInt8(b.key)))
                    return (b.item, title, b.is_default, b.is_cancel, key)
                }
            }
        }

        func message(_ a: machine_alert) -> String {
            withUnsafeBytes(of: a.message) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
        }

        /// Buttons, text and the caution icon: an alert, with ParamText's
        /// string in its text, the default button first and Return's,
        /// Escape's the cancel button once SetDialogCancelItem names one
        /// (the standard filter's keys).
        @Test func aDialogThatOnlySaysSomethingQualifies() {
            let d = open(Self.alertish)
            tb_ParamText(guestPString("Report"), 0, 0, 0)
            guard let a = native(d) else { Issue.record("not shown natively"); return }
            #expect(message(a) == "Cannot open \"Report\".")
            #expect(a.from_dialog && a.default_item == 1)
            #expect(a.kind == Int32(MACHINE_ALERT_CAUTION))
            #expect(buttons(a).map(\.item) == [1, 2])
            #expect(buttons(a).map(\.isDefault) == [true, false])
            #expect(buttons(a).allSatisfy { !$0.isCancel })
            #expect(tb_SetDialogCancelItem(d, 2) == 0)
            #expect(native(d).map { buttons($0).map(\.isCancel) } == [false, true])
            // No default item: Return presses nothing, so no button has it.
            wr16(d + UInt32(DialogRecord_aDefItem_off), 0)
            #expect(native(d).map { a in a.default_item == 0 && buttons(a).allSatisfy { !$0.isDefault } } == true)
        }

        /// What the host's alert would leave out keeps the dialog: edit
        /// text, a check box, a dimmed button, a picture to click, text
        /// items side by side (a table), or no text at all.
        @Test func itemsTheHostWouldLeaveOutKeepTheDialog() {
            let picture = TestResource(type: "PICT", id: 300, data: tinyPicture)
            let cases: [(String, [[UInt8]], Bool)] = [
                ("edit text", Self.alertish + [ditlItem(16, (70, 60, 86, 200), pstr("abc"))], false),
                ("check box", Self.alertish + [ditlItem(5, (70, 60, 86, 200), pstr("Again"))], false),
                ("picture to click", Self.alertish + [ditlItem(64, (70, 60, 102, 92), be16(300))], false),
                ("picture", Self.alertish + [ditlItem(64 | 128, (70, 60, 102, 92), be16(300))], true),
                ("table", Self.alertish + [ditlItem(8 | 128, (70, 60, 86, 120), pstr("Score:")),
                                           ditlItem(8 | 128, (70, 130, 86, 200), pstr("1200"))], false),
                ("no text", [Self.alertish[0], ditlItem(8 | 128, (20, 60, 60, 290), pstr("  "))], false),
            ]
            for (name, items, qualifies) in cases {
                let d = open(items, extra: [picture])
                #expect(dialog_alert_like(d) == qualifies, "\(name)")
                tb_DisposeDialog(d)
            }
            let d = open(Self.alertish)
            let h = tb_NewPtr(4, false, true), t = tb_NewPtr(2, false, true), r = tb_NewPtr(8, false, true)
            tb_GetDialogItem(d, 2, t, h, r)
            tb_HiliteControl(rd32(h), 255)
            #expect(!dialog_alert_like(d), "dimmed button")
        }

        /// The picture and an icon of the program's own go to the host as
        /// images of the dialog's drawing.
        @Test func aPictureGoesToTheHost() {
            let picture = TestResource(type: "PICT", id: 300, data: tinyPicture)
            _ = open(Self.alertish + [ditlItem(64 | 128, (70, 60, 102, 92), be16(300))], extra: [picture])
            Self.images = nil
            machine_set_alert_handler({ a, _ in
                guard let a = a?.pointee else { return 0 }
                NativeDialogs.images = (a.picture != nil, Int(a.picture_width), Int(a.picture_height))
                return 1
            }, nil)
            defer { machine_set_alert_handler(nil, nil) }
            let item = tb_NewPtr(2, false, true)
            tb_ModalDialog(0, item)
            #expect(rd16(item) == 1)
            #expect(Self.images?.0 == true && Self.images?.1 == 32 && Self.images?.2 == 32)
        }

        nonisolated(unsafe) static var images: (Bool, Int, Int)?

        /// A filter is tried out first: the keys it answers with buttons
        /// become theirs (here Escape the cancel button's, D the third
        /// button's, and no default, as it takes no Return); one that
        /// draws, ends the dialog by itself or answers a key with an item
        /// that is not a button keeps the dialog.
        @Test func theFilterIsTriedOut() {
            // keyDown: 'd' -> item 3, Escape -> item 2; anything else no.
            let keys: [UInt16] = [0x206F, 0x0008, 0x0C50, 0x0003, 0x6624, 0x1028, 0x0005, 0x0C00, 0x0064, 0x670A,
                                  0x0C00, 0x001B, 0x6614, 0x7202, 0x6002, 0x7203, 0x226F, 0x0004, 0x3281, 0x1F7C,
                                  0x0001, 0x0010, 0x6004, 0x422F, 0x0010, 0x205F, 0x4FEF, 0x000C, 0x4ED0]
            var d = open([ditlItem(4, (160, 220, 180, 290), pstr("OK")),
                          ditlItem(4, (160, 130, 180, 200), pstr("Cancel")),
                          ditlItem(4, (160, 20, 180, 120), pstr("Don't Save")),
                          ditlItem(8 | 128, (20, 60, 60, 290), pstr("Save changes?"))])
            guard let a = native(d, code(keys)) else { Issue.record("not shown natively"); return }
            let b = buttons(a)
            #expect(a.default_item == 0 && b.allSatisfy { !$0.isDefault })
            #expect(b.first { $0.item == 2 }?.isCancel == true)
            #expect(b.first { $0.item == 3 }?.key == "d")
            #expect(b.first { $0.item == 1 }?.key == "")
            // Escape answered with a static text item.
            d = open([Self.alertish[0], ditlItem(8 | 128, (20, 60, 60, 290), pstr("Hello")),
                      ditlItem(4, (160, 130, 180, 200), pstr("Cancel"))])
            #expect(!qualifies(d, code(keys)))
            // updateEvt: PaintRect(&dialog->portRect).
            d = open(Self.alertish)
            let draws = code([0x206F, 0x0008, 0x0C50, 0x0006, 0x660A, 0x206F, 0x000C, 0x4868, 0x0010, 0xA8A2,
                              0x422F, 0x0010, 0x205F, 0x4FEF, 0x000C, 0x4ED0])
            #expect(!qualifies(d, draws))
            #expect(qualifies(d))
            // A null event: item 1 (the dialog ends by itself).
            let ends = code([0x206F, 0x0008, 0x4A50, 0x6610, 0x226F, 0x0004, 0x32BC, 0x0001, 0x1F7C, 0x0001,
                             0x0010, 0x6004, 0x422F, 0x0010, 0x205F, 0x4FEF, 0x000C, 0x4ED0])
            #expect(!qualifies(d, ends))
        }

        /// Something the program drew in the dialog besides its items
        /// would be left out: the dialog stays.
        @Test func drawingOfTheProgramsOwnKeepsTheDialog() {
            let d = open(Self.alertish)
            tb_SetPort(d)
            tb_DrawDialog(d)
            #expect(qualifies(d))
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [100, 60, 140, 120].enumerated() { wr16(r + UInt32(i * 2), UInt16(v)) }
            tb_PaintRect(r)
            #expect(!qualifies(d))
        }

        nonisolated(unsafe) static var asked = 0
        nonisolated(unsafe) static var answer: Int32 = 2

        /// ModalDialog: the button chosen is the item hit, the dialog out
        /// of sight; called again it shows the host's alert again; once
        /// the program reads or changes it, it is shown and stays a
        /// dialog.  With native-dialogs off it is a dialog from the start.
        @Test func modalDialogReturnsTheButtonChosen() {
            let d = open(Self.alertish)
            Self.asked = 0
            Self.answer = 2
            machine_set_alert_handler({ a, _ in
                guard let a = a?.pointee, a.from_dialog else { return 0 }
                NativeDialogs.asked += 1
                return NativeDialogs.answer
            }, nil)
            defer { machine_set_alert_handler(nil, nil) }
            let item = tb_NewPtr(2, false, true)
            tb_ModalDialog(0, item)
            #expect(rd16(item) == 2 && Self.asked == 1)
            #expect(WindowRecord_visible(d) == 0)
            Self.answer = 1
            tb_ModalDialog(0, item) // hidden, nothing else in front: the same dialog
            #expect(rd16(item) == 1 && Self.asked == 2)
            let t = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
            tb_GetDialogItem(d, 3, t, h, r)
            #expect(WindowRecord_visible(d) != 0 && dialog_native_kept(d))
            tb_DisposeDialog(d)

            for on in [true, false] {
                let d = open(Self.alertish)
                // Return -> item 1, as the filter says.
                let returns = code([0x206F, 0x0008, 0x0C50, 0x0003, 0x6618, 0x0C28, 0x000D, 0x0005, 0x6610,
                                    0x226F, 0x0004, 0x32BC, 0x0001, 0x1F7C, 0x0001, 0x0010, 0x6004, 0x422F,
                                    0x0010, 0x205F, 0x4FEF, 0x000C, 0x4ED0])
                machine_set_native_dialogs(on)
                Self.asked = 0
                Self.answer = 2
                #expect(tb_PostEvent(3, 0x240D) == 0) // Return, for the dialog that stays
                wr16(item, 0)
                tb_ModalDialog(returns, item)
                #expect(rd16(item) == (on ? 2 : 1) && Self.asked == (on ? 1 : 0), "native-dialogs \(on)")
                tb_DisposeDialog(d)
            }
            machine_set_native_dialogs(true)
        }

        /// A program that comes straight back to the dialog, with no other
        /// alert between, doesn't take the host's answer (Disk Charmer's
        /// About box): the third time it is a dialog, and stays one.
        @Test func aDialogTheProgramComesStraightBackToStays() {
            let d = open(Self.alertish)
            Self.asked = 0
            Self.answer = 2
            machine_set_alert_handler({ a, _ in
                guard let a = a?.pointee, a.from_dialog else { return 0 }
                NativeDialogs.asked += 1
                return NativeDialogs.answer
            }, nil)
            defer { machine_set_alert_handler(nil, nil) }
            let item = tb_NewPtr(2, false, true)
            tb_ModalDialog(0, item)
            tb_ModalDialog(0, item)
            #expect(Self.asked == 2 && !dialog_native_kept(d))
            #expect(tb_PostEvent(3, 0x240D) == 0) // Return, for the dialog it is now
            wr16(item, 0)
            tb_ModalDialog(0, item)
            #expect(rd16(item) == 1 && Self.asked == 2)
            #expect(dialog_native_kept(d) && WindowRecord_visible(d) != 0)
        }

        nonisolated(unsafe) static var whenAsked: (hold: Bool, listed: Bool, screen: [UInt8])?

        /// A dialog the host shows as its alert never shows itself: held
        /// off the presenters and the host's windows from the moment it is
        /// shown, and once ModalDialog has taken it, what was under it is
        /// put back on the screen before the host asks (a program that
        /// draws only what it has to finds its window as it was), the
        /// window's update still its own.  A dialog that stays one is
        /// shown at ModalDialog.
        @Test func whatWasUnderTheDialogIsPutBack() {
            launchTestApp([TestResource(type: "DLOG", id: 200, data: dlog(items: 200)),
                           TestResource(type: "DITL", id: 200, data: ditl(Self.alertish))])
            _ = initToolbox()
            machine_set_native_dialogs(true)
            defer { present_hold_end() }
            let rect = { (t: Int, l: Int, b: Int, r: Int) -> UInt32 in
                let p = tb_NewPtr(8, false, true)
                for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(v)) }
                return p
            }
            let screen = { () -> [UInt8] in // the dialog's rectangle, frame and all
                var px = [UInt8](repeating: 0, count: 310 * 210 * 4)
                machine_screen_rgba(35, 15, 310, 210, &px)
                return px
            }
            let listed = { (w: UInt32) -> Bool in
                var list = [machine_window](repeating: machine_window(), count: 64)
                let n = Int(machine_windows(&list, 64))
                return list[0..<n].contains { $0.id == w }
            }
            // A document window with a pattern of black and white stripes
            // where the dialog will be, drawn and with no update pending.
            let doc = tb_NewWindow(0, rect(30, 10, 300, 400), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(doc)
            for y in stride(from: 0, to: 270, by: 8) { tb_PaintRect(rect(y, 0, y + 4, 390)) }
            tb_ValidRect(rect(0, 0, 270, 390))
            let before = screen()
            Self.whenAsked = nil
            machine_set_alert_handler({ a, _ in
                guard a?.pointee.from_dialog == true else { return 0 }
                var list = [machine_window](repeating: machine_window(), count: 64)
                let n = Int(machine_windows(&list, 64))
                var px = [UInt8](repeating: 0, count: 310 * 210 * 4)
                machine_screen_rgba(35, 15, 310, 210, &px)
                NativeDialogs.whenAsked = (present_hold_on(), n > 1, px)
                return 1
            }, nil)
            defer { machine_set_alert_handler(nil, nil) }
            let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            display_trap_done()
            #expect(present_hold_on() && !listed(d) && listed(doc), "held off the presenters and the host")
            let item = tb_NewPtr(2, false, true)
            tb_ModalDialog(0, item)
            #expect(rd16(item) == 1)
            #expect(Self.whenAsked?.hold == false && Self.whenAsked?.listed == false)
            #expect(Self.whenAsked?.screen == before, "the screen under the dialog as it was when the host asks")
            #expect(screen() == before)
            #expect(WindowRecord_visible(d) == 0 && !present_hold_on())
            #expect(tb_EmptyRgn(WindowRecord_updateRgn(doc)) == 0, "the program's update still comes")
            tb_DisposeDialog(d)

            // One that stays a dialog (native-dialogs off) is shown.
            machine_set_native_dialogs(false)
            let d2 = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            display_trap_done()
            #expect(!present_hold_on() && listed(d2))
            tb_DisposeDialog(d2)
            machine_set_native_dialogs(true)
            // A program that goes on to its own events shows it.
            let d3 = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
            #expect(present_hold_on())
            let evt = tb_NewPtr(16, false, true)
            _ = tb_EventAvail(0, evt)
            #expect(!present_hold_on() && listed(d3))
            tb_DisposeDialog(d3)
        }

        /// In a program's own DialogSelect loop only a movable modal dialog
        /// is the host's alert: a plain box there is the main event loop's.
        @Test func dialogSelectTakesOnlyAMovableModalOne() {
            for procID in [1, 5] {
                var res = dlog(items: 200)
                res[9] = UInt8(procID)
                launchTestApp([TestResource(type: "DLOG", id: 200, data: res),
                               TestResource(type: "DITL", id: 200, data: ditl(Self.alertish))])
                _ = initToolbox()
                machine_set_native_dialogs(true)
                let d = tb_GetNewDialog(200, 0, 0xFFFF_FFFF)
                Self.asked = 0
                Self.answer = 2
                machine_set_alert_handler({ a, _ in
                    NativeDialogs.asked += 1
                    return NativeDialogs.answer
                }, nil)
                let evt = tb_NewPtr(16, false, true), dp = tb_NewPtr(4, false, true), item = tb_NewPtr(2, false, true)
                _ = tb_DialogSelect(evt, dp, item) // a null event
                #expect(Self.asked == (procID == 5 ? 1 : 0), "procID \(procID)")
                machine_set_alert_handler(nil, nil)
                tb_DisposeDialog(d)
            }
        }
    }
}
