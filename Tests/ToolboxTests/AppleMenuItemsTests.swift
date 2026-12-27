import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Our own Apple menu items (deskacc.c, da_*.c): their files in the
    /// System Folder's Apple Menu Items, opening them from the Apple menu,
    /// and the logic each keeps apart from its window.
    @Suite struct AppleMenuItems {
        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        /// The Calculator's display after typing the keys given.
        func calc(_ keys: String) -> String {
            var s = calc_state()
            calc_reset(&s)
            for k in keys.utf8 { _ = calc_key(&s, CChar(bitPattern: k)) }
            var out = [CChar](repeating: 0, count: 40)
            calc_display(&s, &out, out.count)
            return String(cString: out)
        }

        @Test func calculatorWorksLeftToRight() {
            #expect(calc("") == "0")
            #expect(calc("12+3*4=") == "60") // no precedence
            #expect(calc("2+3") == "3")      // the number typed is shown
            #expect(calc("2+3+") == "5")     // an operator finishes the one before
            #expect(calc("2+3+4=") == "9")
            #expect(calc("10/4=") == "2.5")
            #expect(calc("7-9=") == "-2")
            #expect(calc("1.5*2=") == "3")
            #expect(calc("1..5") == "1.5")   // one point
            #expect(calc(".5") == "0.5")
            #expect(calc("007") == "7")
            #expect(calc("2*-3=") == "-1")   // 2 - 3: * was replaced by -
            #expect(calc("1234567890123") == "123456789012") // 12 digits
            #expect(calc("1/3=") == "0.3333333333")
            #expect(calc("999999*999999=") == "999998000001")
            #expect(calc("9999999*9999999=") == "9.999998e+13")
        }

        @Test func calculatorClearsAndTakesPercentages() {
            #expect(calc("5+3E4=") == "9")   // E clears the entry only
            #expect(calc("5+3C") == "0")     // C clears everything
            #expect(calc("5+3C4=") == "4")
            #expect(calc("1/0=") == "Error")
            #expect(calc("1/0=5") == "Error") // stays until cleared
            #expect(calc("1/0=C") == "0")
            #expect(calc("1/0=E7") == "7")
            #expect(calc("200+10%=") == "220") // a percentage of the number before
            #expect(calc("200-10%=") == "180")
            #expect(calc("200*10%=") == "20")  // a hundredth
            #expect(calc("50%") == "0.5")
            #expect(calc("4=") == "4")
            #expect(calc("3+4==") == "7")      // = does not repeat
            #expect(calc("3+=") == "6")        // the shown number is the second
        }

        @Test func filesGoInAppleMenuItemsOnce() throws {
            let sys = tempDir().appendingPathComponent("System Folder").path
            #expect(da_install_into(sys) == da_count())
            let dir = sys + "/Apple Menu Items"
            for i in 0..<da_count() {
                let name = String(cString: da_name(i))
                var f = mac_file()
                var err = [CChar](repeating: 0, count: 256)
                #expect(appledouble_read(dir + "/" + name, &f, &err, err.count))
                #expect(mac_file_type(&f) == 0x6466_696C) // dfil
                #expect(mac_file_creator(&f) == da_creator(i))
                #expect(f.finder_info.8 & 0x04 != 0)       // its own icon
                var idx = rsrc_index()
                #expect(rsrc_parse(f.rsrc, f.rsrc_len, &idx, &err, err.count))
                let types = (0..<Int(idx.count)).map { idx.entries[$0].type }
                #expect(types.contains(0x4452_5652)) // DRVR
                #expect(types.contains(0x4943_4E23)) // ICN#
                rsrc_index_free(&idx)
                mac_file_free(&f)
            }
            // thrown away, it stays away
            try FileManager.default.removeItem(atPath: dir + "/Calculator")
            try? FileManager.default.removeItem(atPath: dir + "/._Calculator")
            #expect(da_install_into(sys) == 0)
            #expect(!FileManager.default.fileExists(atPath: dir + "/Calculator"))
        }

        /// The Control Panels folder's alias in Apple Menu Items, as System
        /// 7.5 put it there: a link to the folder, made once, so thrown
        /// away it stays away.
        @Test func controlPanelsAliasInAppleMenuItemsOnce() throws {
            let sys = tempDir().appendingPathComponent("System Folder").path
            _ = da_install_into(sys)
            let link = sys + "/Apple Menu Items/Control Panels"
            let fm = FileManager.default
            #expect(try fm.destinationOfSymbolicLink(atPath: link) == "../Control Panels")
            var isDir: ObjCBool = false
            #expect(fm.fileExists(atPath: sys + "/Control Panels", isDirectory: &isDir) && isDir.boolValue)
            try fm.removeItem(atPath: link)
            _ = da_install_into(sys)
            #expect((try? fm.destinationOfSymbolicLink(atPath: link)) == nil)
        }

        /// A machine whose Apple menu has been made, and a program's window.
        func boot() -> UInt32 {
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let apple = tb_NewMenu(1, pstr("\u{14}"))
            tb_AppendResMenu(apple, Int32(bitPattern: 0x4452_5652))
            tb_InsertMenu(apple, 0)
            return apple
        }

        func items(_ menu: UInt32) -> [String] {
            let s = tb_NewPtr(256, false, true)
            return (1...Int(tb_CountMItems(menu))).map { i -> String in
                tb_GetMenuItemText(menu, Int16(i), s)
                return pstring(at: s)
            }
        }

        func open(_ name: String) -> (Int16, UInt32) {
            let s = tb_NewPtr(256, false, true)
            guestPString("\0" + name, at: s)
            let rn = tb_OpenDeskAcc(s)
            let w = tb_FrontWindow()
            let ev = tb_NewPtr(16, false, true)
            wr16(ev, 8)
            wr32(ev + 2, w)
            wr16(ev + 14, 1)
            _ = tb_SystemEvent(ev)
            return (rn, w)
        }

        func key(_ c: Character, code: UInt8 = 0) {
            let ev = tb_NewPtr(16, false, true)
            wr16(ev, 3)
            wr32(ev + 2, UInt32(code) << 8 | UInt32(c.asciiValue!))
            wr16(ev + 14, 0)
            _ = tb_SystemEvent(ev)
        }

        func scrapText() -> String {
            let h = tb_NewHandle(0, false, false)
            let off = tb_NewPtr(4, false, true)
            let n = tb_GetScrap(h, Int32(bitPattern: 0x5445_5854), off)
            guard n > 0 else { return "" }
            return String(decoding: (0..<Int(n)).map { rd8(rd32(h) + UInt32($0)) }, as: UTF8.self)
        }

        func putScrapText(_ s: String) {
            _ = tb_ZeroScrap()
            let p = tb_NewPtr(256, false, true)
            for (i, b) in s.utf8.enumerated() { wr8(p + UInt32(i), b) }
            _ = tb_PutScrap(Int32(s.utf8.count), Int32(bitPattern: 0x5445_5854), p)
        }

        @Test func calculatorOpensFromTheAppleMenu() {
            let apple = boot()
            #expect(items(apple).contains("Calculator"))
            let (rn, w) = open("Calculator")
            #expect(rn < 0)
            #expect(Int16(bitPattern: rd16(w + 108)) == rn) // windowKind: the driver's
            let title = tb_NewPtr(256, false, true)
            tb_GetWTitle(w, title)
            #expect(pstring(at: title) == "Calculator")
            for c in "12+3*4" { key(c) }
            key("\r")
            #expect(tb_SystemEdit(2) != 0) // Copy
            #expect(scrapText() == "60")
            putScrapText("7*6=")
            #expect(tb_SystemEdit(4) != 0) // Paste
            #expect(tb_SystemEdit(2) != 0)
            #expect(scrapText() == "42")
            key("\u{1B}", code: 0x47) // Clear
            #expect(tb_SystemEdit(2) != 0)
            #expect(scrapText() == "0")
            // opened again: the same window comes forward
            let (rn2, _) = open("Calculator")
            #expect(rn2 == rn)
            #expect(tb_FrontWindow() == w)
            tb_CloseDeskAcc(rn)
            #expect(tb_FrontWindow() != w)
        }
        /// The resources of a fork, by type and ID.
        func resources(_ fork: [UInt8]) -> [String: [UInt8]] {
            var idx = rsrc_index()
            var err = [CChar](repeating: 0, count: 128)
            guard rsrc_parse(fork, fork.count, &idx, &err, err.count) else { return [:] }
            defer { rsrc_index_free(&idx) }
            var out: [String: [UInt8]] = [:]
            fork.withUnsafeBufferPointer { f in
                for i in 0..<idx.count {
                    var e = idx.entries[i]
                    let t = String(decoding: withUnsafeBytes(of: e.type.bigEndian) { Array($0) }, as: UTF8.self)
                    let p = rsrc_data(f.baseAddress, &idx, &e)!
                    out["\(t) \(e.id)"] = Array(UnsafeBufferPointer(start: p, count: Int(e.data_len)))
                }
            }
            return out
        }

        func be16(_ b: [UInt8], _ at: Int) -> Int { Int(Int16(bitPattern: UInt16(b[at]) << 8 | UInt16(b[at + 1]))) }

        /// Note Pad File as System 7.5's Note Pad keeps it (read from one
        /// it wrote): each note a 'TEXT' resource from 1, none for an empty
        /// one, 'pref' 128 (146 bytes: 3, the font and size, the number of
        /// notes, the selection at 12, the window at 136, the note shown
        /// from 1 at 144) and eight 256-byte pages in the data fork for
        /// older Note Pads.  The older files read too.
        @Test func notePadFileIsNotePad75s() {
            let d = UnsafeMutablePointer<notepad_doc>.allocate(capacity: 1)
            defer { d.deallocate() }
            notepad_blank(d)
            #expect(d.pointee.pages == 8 && d.pointee.font == 3 && d.pointee.size == 12)
            let texts = ["First page", "", "Third\rpage"]
            for (i, t) in texts.enumerated() { notepad_set_page(d, Int32(i), t, t.utf8.count) }
            notepad_set_page(d, 9, "tenth", 5) // a tenth note: 7.5's Note Pad has as many as are made
            d.pointee.current = 2
            d.pointee.sel_start = 3
            d.pointee.sel_end = 5
            d.pointee.window = (51, 35, 321, 255)
            var data: UnsafeMutablePointer<UInt8>?, rsrc: UnsafeMutablePointer<UInt8>?
            var dlen = 0, rlen = 0
            #expect(notepad_write(d, &data, &dlen, &rsrc, &rlen))
            let dfork = Array(UnsafeBufferPointer(start: data, count: dlen))
            let rfork = Array(UnsafeBufferPointer(start: rsrc, count: rlen))
            bb_free(data)
            bb_free(rsrc)
            notepad_free(d)
            #expect(dfork.count == 2048)
            let res = resources(rfork)
            #expect(res["TEXT 1"] == Array("First page".utf8))
            #expect(res["TEXT 2"] == nil) // empty: none
            #expect(res["TEXT 3"] == Array("Third\rpage".utf8))
            #expect(res["TEXT 10"] == Array("tenth".utf8))
            let pref = res["pref 128"] ?? []
            #expect(pref.count == 146)
            if pref.count == 146 {
                #expect(be16(pref, 0) == 3 && be16(pref, 2) == 3 && be16(pref, 6) == 12)
                #expect(be16(pref, 8) == 10)                       // the notes
                #expect(be16(pref, 12) == 3 && be16(pref, 14) == 5) // the selection
                #expect((0..<4).map { be16(pref, 136 + 2 * $0) } == [51, 35, 321, 255])
                #expect(be16(pref, 144) == 3)                      // the third shown
            }
            let e = UnsafeMutablePointer<notepad_doc>.allocate(capacity: 1)
            defer { e.deallocate() }
            #expect(notepad_read(dfork, dfork.count, rfork, rfork.count, e))
            #expect(e.pointee.pages == 10 && e.pointee.current == 2)
            func page(_ i: Int32) -> String {
                var n = 0
                let p = notepad_page(e, i, &n)!
                return String(decoding: UnsafeRawBufferPointer(start: p, count: n), as: UTF8.self)
            }
            #expect(page(0) == "First page" && page(1) == "" && page(2) == "Third\rpage" && page(9) == "tenth")
            notepad_free(e)
            // System 6's and 7's: eight pages of 256 bytes
            var old = [UInt8](repeating: 0, count: 2048)
            for (i, b) in "Keep up to eight pages".utf8.enumerated() { old[i] = b }
            for (i, b) in "two".utf8.enumerated() { old[256 + i] = b }
            #expect(notepad_read(old, old.count, nil, 0, e))
            #expect(e.pointee.pages == 8 && page(0) == "Keep up to eight pages" && page(1) == "two")
            notepad_free(e)
            // Blue Box's own before: 'BBnp', the pages and the one shown
            let bbnp: [UInt8] = Array("BBnp".utf8) + [0, 2, 0, 1, 0, 2] + Array("hi".utf8) + [0, 3] + Array("you".utf8)
            #expect(notepad_read(bbnp, bbnp.count, nil, 0, e))
            #expect(e.pointee.current == 1 && page(0) == "hi" && page(1) == "you")
            notepad_free(e)
            #expect(!notepad_read(Array("TEXT....".utf8), 8, nil, 0, e))
        }

        func notePadFile() -> (data: [UInt8], rsrc: [UInt8], type: String)? {
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            guard appledouble_read(testSystemFolder + "/Note Pad File", &f, &err, err.count) else { return nil }
            defer { mac_file_free(&f) }
            let type = String(decoding: withUnsafeBytes(of: f.finder_info) { Array($0.prefix(4)) }, as: UTF8.self)
            return (Array(UnsafeBufferPointer(start: f.data, count: f.data_len)),
                    Array(UnsafeBufferPointer(start: f.rsrc, count: f.rsrc_len)), type)
        }

        @Test func notePadKeepsWhatIsTyped() {
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Note Pad File")
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/._Note Pad File")
            _ = boot()
            let (rn, w) = open("Note Pad")
            #expect(rn < 0 && w != 0)
            // 7.5's window: 220 by 270, its scroll bar at the right
            #expect(rd16(w + 16 + 4) == 270 && rd16(w + 16 + 6) == 220)
            for c in "Hi there" { key(c) }
            tb_CloseDeskAcc(rn)
            let file = notePadFile()
            #expect(file?.type == "npdt")
            #expect(resources(file?.rsrc ?? [])["TEXT 1"] == Array("Hi there".utf8))
            // opened again, the note is there, the insertion point at its start
            let (rn2, _) = open("Note Pad")
            key("!")
            tb_CloseDeskAcc(rn2)
            #expect(resources(notePadFile()?.rsrc ?? [])["TEXT 1"] == Array("!Hi there".utf8))
        }

        /// New Note puts a blank note in after the one shown and shows it,
        /// Go To Note renumbers the shown note, Delete Note takes it out (the
        /// one before it shown) but never the one note a pad always keeps.
        @Test func notePadAddsDeletesAndGoesToNotes() {
            let d = UnsafeMutablePointer<notepad_doc>.allocate(capacity: 1)
            defer { d.deallocate() }
            notepad_blank(d)
            d.pointee.pages = 3
            for (i, t) in ["one", "two", "three"].enumerated() { notepad_set_page(d, Int32(i), t, t.utf8.count) }
            d.pointee.current = 0
            func page(_ i: Int32) -> String {
                var n = 0
                let p = notepad_page(d, i, &n)!
                return String(decoding: UnsafeRawBufferPointer(start: p, count: n), as: UTF8.self)
            }
            // New Note after the shown one: a blank note at 1, now shown
            #expect(notepad_new_note(d, 0))
            #expect(d.pointee.pages == 4 && d.pointee.current == 1)
            #expect(page(0) == "one" && page(1) == "" && page(2) == "two" && page(3) == "three")
            // Go To Note (from 1), out of range refused
            #expect(notepad_goto(d, 4) && d.pointee.current == 3)
            #expect(!notepad_goto(d, 5) && !notepad_goto(d, 0))
            // Delete the shown note (the fourth): the one before it shown
            #expect(notepad_delete_note(d, 3))
            #expect(d.pointee.pages == 3 && d.pointee.current == 2)
            #expect(page(0) == "one" && page(1) == "" && page(2) == "two")
            // down to the one note a pad always keeps
            #expect(notepad_delete_note(d, 0) && d.pointee.pages == 2) // "one" out, "" and "two"
            #expect(notepad_delete_note(d, 0) && d.pointee.pages == 1 && page(0) == "two")
            #expect(!notepad_delete_note(d, 0)) // the last one stays
            notepad_free(d)
            // New Note refused when the pad is full
            notepad_blank(d)
            d.pointee.pages = Int32(NOTEPAD_MAX_PAGES)
            #expect(!notepad_new_note(d, 0))
            notepad_free(d)
        }

        /// Preferences keeps the note font and size for the whole pad in
        /// 'pref' 128, as System 7.5's Note Pad does: they survive the file.
        @Test func notePadPreferencesKeepTheFontAndSize() {
            let d = UnsafeMutablePointer<notepad_doc>.allocate(capacity: 1)
            defer { d.deallocate() }
            notepad_blank(d)
            notepad_set_page(d, 0, "note", 4)
            d.pointee.font = 20 // Times
            d.pointee.size = 18
            var data: UnsafeMutablePointer<UInt8>?, rsrc: UnsafeMutablePointer<UInt8>?
            var dlen = 0, rlen = 0
            #expect(notepad_write(d, &data, &dlen, &rsrc, &rlen))
            let rfork = Array(UnsafeBufferPointer(start: rsrc, count: rlen))
            bb_free(data)
            bb_free(rsrc)
            notepad_free(d)
            let pref = resources(rfork)["pref 128"] ?? []
            #expect(pref.count == 146 && be16(pref, 2) == 20 && be16(pref, 6) == 18)
            let e = UnsafeMutablePointer<notepad_doc>.allocate(capacity: 1)
            defer { e.deallocate() }
            #expect(notepad_read(nil, 0, rfork, rfork.count, e))
            #expect(e.pointee.font == 20 && e.pointee.size == 18)
            notepad_free(e)
        }

        /// The menu commands through the running desk accessory: New Note
        /// (its ⌘N), Go To Note… and Delete Note (with its confirmation) over
        /// the eight blank notes a fresh pad starts with, and that opening
        /// Preferences and cancelling leaves the font and size as they were.
        @Test func notePadMenuCommandsWork() {
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Note Pad File")
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/._Note Pad File")
            _ = boot()
            func postKey(_ charCode: Int32, _ keyCode: UInt8) {
                machine_post_key(charCode, Int32(keyCode), 0, 1, 0)
                machine_post_key(charCode, Int32(keyCode), 0, 0, 0)
            }
            func menu(_ item: Int32) { tb_SystemMenu(Int32(-15804) << 16 | item) } // its Note menu
            let (rn, w) = open("Note Pad")
            #expect(rn < 0 && w != 0)
            for c in "First" { key(c) }
            // New Note (its ⌘N): a blank note, now shown
            #expect(tb_MenuKey(Int16(UInt8(ascii: "n"))) == 0)
            for c in "Second" { key(c) }
            // Go To Note… 1: the number typed, Return views it
            for b in "1".utf8 { postKey(Int32(b), 0) }
            postKey(13, 0x24)
            menu(3)
            key("!") // at the start of the first note
            // Preferences… cancelled (Escape): the font and size stay
            postKey(27, 0x35)
            menu(5)
            tb_CloseDeskAcc(rn)
            var res = resources(notePadFile()?.rsrc ?? [])
            #expect(res["TEXT 1"] == Array("!First".utf8))
            #expect(res["TEXT 2"] == Array("Second".utf8))
            var pref = res["pref 128"] ?? []
            #expect(pref.count == 146 && be16(pref, 8) == 9) // eight blanks and the new note
            #expect(be16(pref, 2) == 3 && be16(pref, 6) == 12) // Geneva 12, unchanged
            // reopen: Delete Note, cancelled first (Escape), then confirmed
            let (rn2, _) = open("Note Pad")
            postKey(27, 0x35)
            menu(2)
            postKey(13, 0x24)
            menu(2)
            tb_CloseDeskAcc(rn2)
            res = resources(notePadFile()?.rsrc ?? [])
            #expect(res["TEXT 1"] == Array("Second".utf8)) // "!First" taken out
            #expect(res["TEXT 2"] == nil)
            pref = res["pref 128"] ?? []
            #expect(pref.count == 146 && be16(pref, 8) == 8)
        }

        /// A Command key, as GetNextEvent gives SystemEvent the key event:
        /// whether a desk accessory took it.
        func command(_ c: Character) -> Bool {
            let ev = tb_NewPtr(16, false, true)
            wr16(ev, 3)
            wr32(ev + 2, UInt32(c.asciiValue!))
            wr16(ev + 14, 0x0100)
            return tb_SystemEvent(ev) != 0
        }

        /// A desk accessory opened from a program with no Edit menu
        /// (StuffIt Expander: Apple and File) gets one while it is in front,
        /// as System 7's DA Handler had its own: Select All, Copy, Paste and
        /// Undo work from it and by their Command keys.
        @Test func deskAccessoryGetsAnEditMenuWhenTheProgramHasNone() {
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Note Pad File")
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/._Note Pad File")
            _ = boot()
            let file = tb_NewMenu(129, pstr("File"))
            tb_AppendMenu(file, pstr("Open…/O;Quit/Q"))
            tb_InsertMenu(file, 0)
            let (rn, w) = open("Note Pad")
            #expect(rn < 0 && w != 0)
            let edit = tb_GetMenuHandle(-15790)
            #expect(edit != 0)
            #expect(items(edit) == ["Undo", "-", "Cut", "Copy", "Paste", "Clear", "Select All"])
            // Apple, File, the added Edit menu after File, then the Note
            // Pad's own Note menu (which has no Copy/Paste, so the Edit menu
            // is still added)
            #expect(menu_bar_count() == 4)
            #expect(menu_bar_id(2) == -15790 && menu_bar_id(3) == -15804)
            for c in "Hello" { key(c) }
            #expect(command("a"))           // Select All
            _ = tb_ZeroScrap()
            #expect(command("c"))           // Copy
            #expect(scrapText() == "Hello")
            #expect(!command("q"))          // the program's own keys stay its own
            key("\u{1D}", code: 0x7C)       // right arrow: after the text
            // chosen from the menu: Paste
            #expect(tb_MenuKey(Int16(Character("v").asciiValue!)) == 0)
            #expect(command("v"))
            tb_SetPort(w)
            let all = tb_NewPtr(8, false, true)
            wr16(all + 4, 2000); wr16(all + 6, 2000)
            tb_ValidRect(all)
            #expect(tb_EmptyRgn(rd32(w + 122)) != 0)
            #expect(command("z"))           // Undo: the second Paste taken back
            #expect(tb_EmptyRgn(rd32(w + 122)) == 0) // the text drawn again
            // a program window in front: the menu goes, and with the last
            // desk accessory closed too
            tb_CloseDeskAcc(rn)
            #expect(tb_GetMenuHandle(-15790) == 0)
            #expect(resources(notePadFile()?.rsrc ?? [])["TEXT 1"] == Array("HelloHello".utf8))
            tb_DeleteMenu(129)
        }

        /// A program with an Edit menu keeps it: no second one, and its
        /// Command keys are the program's (it passes them on with SystemEdit).
        @Test func programsEditMenuStaysTheOnlyOne() {
            _ = boot()
            let edit = tb_NewMenu(130, pstr("Edit"))
            tb_AppendMenu(edit, pstr("Undo/Z;(-;Cut/X;Copy/C;Paste/V;Clear"))
            tb_InsertMenu(edit, 0)
            let (rn, _) = open("Note Pad")
            #expect(tb_GetMenuHandle(-15790) == 0)
            #expect(!command("c"))
            tb_CloseDeskAcc(rn)
            tb_DeleteMenu(130)
        }

        func fourcc(_ s: String) -> UInt32 { s.utf8.reduce(0) { $0 << 8 | UInt32($1) } }

        /// An item added to a Scrapbook fork: the new fork.
        func added(_ fork: [UInt8], at: Int32, _ kinds: [(String, [UInt8])]) -> [UInt8] {
            var types = kinds.map { fourcc($0.0) }
            var lens = kinds.map { UInt32($0.1.count) }
            let datas = kinds.map { k -> UnsafePointer<UInt8>? in
                let p = UnsafeMutablePointer<UInt8>.allocate(capacity: max(k.1.count, 1))
                p.initialize(from: k.1, count: k.1.count)
                return UnsafePointer(p)
            }
            var out: UnsafeMutablePointer<UInt8>?
            var n = 0
            let ok = datas.withUnsafeBufferPointer { d in
                scrapbook_add(fork, fork.count, at, Int32(kinds.count), &types, d.baseAddress, &lens, &out, &n)
            }
            #expect(ok)
            defer { bb_free(out) }
            return Array(UnsafeBufferPointer(start: out, count: n))
        }

        func ids(_ fork: [UInt8]) -> [Int16] {
            var m = scrapbook_map()
            #expect(scrapbook_read_map(fork, fork.count, &m))
            return withUnsafeBytes(of: m.ids) { Array($0.bindMemory(to: Int16.self).prefix(Int(m.count))) }
        }

        func kinds(_ fork: [UInt8], _ id: Int16) -> [String: [UInt8]] {
            var types = [UInt32](repeating: 0, count: 8), lens = [UInt32](repeating: 0, count: 8)
            var data = [UnsafePointer<UInt8>?](repeating: nil, count: 8)
            let n = Int(scrapbook_item(fork, fork.count, id, &types, &data, &lens))
            var out: [String: [UInt8]] = [:]
            for i in 0..<n {
                let t = String(decoding: withUnsafeBytes(of: types[i].bigEndian) { Array($0) }, as: UTF8.self)
                out[t] = Array(UnsafeBufferPointer(start: data[i], count: Int(lens[i])))
            }
            return out
        }

        /// Scrapbook File as Apple's Scrapbooks keep it (System 6 to 7.5's,
        /// read from 7.5's own): each item's kinds as resources with the
        /// item's ID, -32768 for number 1 and on, and 'SMAP' 0 their
        /// numbers in the order shown, a byte each in 256.
        @Test func scrapbookFileKeepsItemsInOrder() {
            var fork = added([], at: 0, [("TEXT", Array("one".utf8))])
            #expect(ids(fork) == [-32768])
            fork = added(fork, at: 1, [("PICT", [0, 10, 0, 0, 0, 0, 0, 8, 0, 8]), ("TEXT", Array("two".utf8))])
            fork = added(fork, at: 0, [("snd ", [0, 1])])
            #expect(ids(fork) == [-32766, -32768, -32767]) // the newest in front of the first
            #expect(kinds(fork, -32768) == ["TEXT": Array("one".utf8)])
            #expect(kinds(fork, -32767)["TEXT"] == Array("two".utf8))
            #expect(kinds(fork, -32767)["PICT"]?.count == 10)
            let smap = resources(fork)["SMAP 0"] ?? []
            #expect(smap.count == 256)
            #expect(Array(smap.prefix(4)) == [3, 1, 2, 0])
            var out: UnsafeMutablePointer<UInt8>?
            var n = 0
            #expect(scrapbook_remove(fork, fork.count, 1, &out, &n))
            let removed = Array(UnsafeBufferPointer(start: out, count: n))
            bb_free(out)
            #expect(ids(removed) == [-32766, -32767])
            #expect(kinds(removed, -32768).isEmpty)
            #expect(!scrapbook_remove(removed, removed.count, 5, &out, &n))
            // the lowest number free is the next item's
            #expect(ids(added(removed, at: 2, [("TEXT", [65])])) == [-32766, -32767, -32768])
            // a file 7.5 made: its settings and versions are no items
            var map = [UInt8](repeating: 0, count: 256)
            map[0] = 2
            map[1] = 1
            let apple = buildFork([TestResource(type: "SMAP", id: 0, data: map),
                                   TestResource(type: "PICT", id: -32768, data: [0, 10, 0, 0, 0, 0, 0, 8, 0, 8]),
                                   TestResource(type: "TEXT", id: -32767, data: Array("hi".utf8)),
                                   TestResource(type: "styl", id: -32767, data: [0, 0]),
                                   TestResource(type: "pref", id: 128, data: [0, 3, 0, 2, 0, 1, 0, 62, 0, 18, 1, 91, 1, 152]),
                                   TestResource(type: "vers", id: 1, data: [7, 0x50])])
            #expect(ids(apple) == [-32767, -32768])
            #expect(Set(kinds(apple, -32767).keys) == ["TEXT", "styl"])
            let more = added(apple, at: 0, [("TEXT", Array("new".utf8))])
            #expect(ids(more) == [-32766, -32767, -32768])
            #expect(resources(more)["pref 128"]?.count == 14) // kept
            // Blue Box's own file before: IDs from 1 as words, put into Apple's form when changed
            let own = buildFork([TestResource(type: "TEXT", id: 1, data: Array("a".utf8)),
                                 TestResource(type: "TEXT", id: 2, data: Array("b".utf8)),
                                 TestResource(type: "SMAP", id: 0, data: [0, 2, 0, 1])])
            #expect(ids(own) == [2, 1])
            let converted = added(own, at: 2, [("TEXT", Array("c".utf8))])
            #expect(ids(converted) == [-32768, -32767, -32766])
            #expect(kinds(converted, -32768)["TEXT"] == Array("b".utf8))
            #expect(kinds(converted, -32767)["TEXT"] == Array("a".utf8))
            // a file without a map: its IDs in order
            let bare = buildFork([TestResource(type: "TEXT", id: 7, data: [65]), TestResource(type: "PICT", id: 4, data: [0])])
            #expect(ids(bare) == [4, 7])
        }

        func scrapbookFile() -> [UInt8] {
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            guard appledouble_read(testSystemFolder + "/Scrapbook File", &f, &err, err.count) else { return [] }
            defer { mac_file_free(&f) }
            return Array(UnsafeBufferPointer(start: f.rsrc, count: f.rsrc_len))
        }

        @Test func scrapbookWorksThroughTheScrap() {
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Scrapbook File")
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/._Scrapbook File")
            _ = boot()
            let (rn, w) = open("Scrapbook")
            #expect(rn < 0 && w != 0)
            putScrapText("first")
            #expect(tb_SystemEdit(4) != 0) // Paste
            putScrapText("second")
            #expect(tb_SystemEdit(4) != 0) // in front of the one shown
            let fork = scrapbookFile()
            #expect(ids(fork).count == 2)
            #expect(kinds(fork, ids(fork)[0])["TEXT"] == Array("second".utf8))
            _ = tb_ZeroScrap()
            #expect(tb_SystemEdit(3) != 0) // Copy: the one shown
            #expect(scrapText() == "second")
            key("\u{1D}")                  // the next one
            #expect(tb_SystemEdit(2) != 0) // Cut
            #expect(scrapText() == "first")
            #expect(ids(scrapbookFile()).count == 1)
            #expect(tb_SystemEdit(5) != 0) // Clear
            #expect(ids(scrapbookFile()).isEmpty)
            tb_CloseDeskAcc(rn)
        }

        @Test func programEditCommandsGoToTheFrontDeskAccessory() {
            let apple = boot()
            let edit = tb_NewMenu(130, pstr("Edit"))
            tb_AppendMenu(edit, pstr("Undo/Z;(-;Cut/X;Copy/C;Paste/V;Clear"))
            tb_InsertMenu(edit, 0)
            let file = tb_NewMenu(129, pstr("File"))
            tb_AppendMenu(file, pstr("Close/W"))
            tb_InsertMenu(file, 0)
            _ = apple
            let (rn, w) = open("Calculator")
            for c in "42" { key(c) }
            _ = tb_ZeroScrap()
            #expect(tb_MenuKey(Int16(UInt8(ascii: "c"))) == 0) // Copy, given to the Calculator
            #expect(scrapText() == "42")
            #expect(tb_MenuKey(Int16(UInt8(ascii: "w"))) == 0) // Close
            #expect(tb_FrontWindow() != w)
            _ = rn
            // with a program's own window in front, its commands are its own
            #expect(tb_MenuKey(Int16(UInt8(ascii: "c"))) == 130 << 16 | 4)
        }
        @Test func keyTranslateUsesTheLayoutsOptionLayersAndDeadKeys() {
            _ = boot()
            let h = tb_GetResource(Int32(bitPattern: fourcc("KCHR")), 0)
            #expect(h != 0)
            let kchr = rd32(h)
            let state = tb_NewPtr(4, false, true)
            func tr(_ code: UInt16, _ mods: UInt16 = 0) -> UInt32 { tb_KeyTranslate(kchr, mods << 8 | code, state) }
            #expect(tr(0x00) == 0x61)              // a
            #expect(tr(0x00, 0x02) == 0x41)        // Shift: A
            #expect(tr(0x00, 0x04) == 0x41)        // Caps Lock: A
            #expect(tr(0x12, 0x04) == 0x31)        // Caps Lock leaves 1
            #expect(tr(0x00, 0x10) == 0x01)        // Control
            #expect(tr(0x05, 0x08) == 0xA9)        // Option-G: ©
            #expect(tr(0x28, 0x0A) == 0xF0)        // Shift-Option-K: the Apple
            #expect(tr(0x00, 0x0C) == 0x81)        // Caps Lock Option-A: Å
            #expect(tr(0x31, 0x08) == 0xCA)        // Option-space
            #expect(tr(0x00, 0x09) == 0x8C)        // Command does not change it
            // dead keys: Option-E waits, then E gives é
            #expect(tr(0x0E, 0x08) == 0)
            #expect(rd32(state) != 0)
            #expect(tr(0x0E) == 0x8E)
            #expect(rd32(state) == 0)
            #expect(tr(0x0E, 0x08) == 0)
            #expect(tr(0x0E, 0x02) == 0x83)        // É
            #expect(tr(0x2D, 0x08) == 0)           // Option-N, then x: ˜ and x
            #expect(tr(0x07) == 0xF7 << 16 | 0x78)
            #expect(tr(0x20, 0x08) == 0)           // Option-U, then y: ÿ
            #expect(tr(0x10) == 0xD8)
            #expect(tr(0x32, 0x08) == 0)           // Option-`, then space: ` alone
            #expect(tr(0x31) == 0x60 << 16 | 0x20)
            #expect(tr(0x0E, 0x0A) == 0xAB)        // Shift-Option-E is the accent itself
            #expect(tb_KeyTranslate(0, 0x0200 | 0x00, 0) == 0x41) // without a layout: the U.S. one
        }

        @Test func keyCapsTypesThroughTheLayout() {
            let apple = boot()
            let (rn, w) = open("Key Caps")
            #expect(rn < 0 && w != 0)
            let title = tb_NewPtr(256, false, true)
            tb_GetWTitle(w, title)
            #expect(pstring(at: title) == "Key Caps")
            // its Font menu is in the bar while it is in front
            let fontMenu = tb_GetMenuHandle(-15800)
            #expect(fontMenu != 0)
            #expect(items(fontMenu).contains("Geneva"))
            func type(_ code: UInt8, _ mods: UInt16 = 0) {
                let ev = tb_NewPtr(16, false, true)
                wr16(ev, 3)
                wr32(ev + 2, UInt32(code) << 8)
                wr16(ev + 14, mods)
                tb_SystemClick(ev, w)
            }
            type(0x04, 0x0200) // H
            type(0x0E, 0x0800) // Option-E, waiting
            type(0x0E)         // é
            type(0x05, 0x0800) // ©
            _ = tb_ZeroScrap()
            #expect(tb_SystemEdit(3) != 0)
            let h = tb_NewHandle(0, false, false)
            let off = tb_NewPtr(4, false, true)
            let n = tb_GetScrap(h, Int32(bitPattern: fourcc("TEXT")), off)
            #expect(n == 3)
            #expect((0..<3).map { rd8(rd32(h) + UInt32($0)) } == [0x48, 0x8E, 0xA9])
            // a font chosen from its menu: the menu goes to it (SystemMenu), not the program
            let geneva = items(fontMenu).firstIndex(of: "Geneva")! + 1
            tb_CheckItem(fontMenu, Int16(geneva), 0)
            _ = apple
            tb_CloseDeskAcc(rn)
            #expect(tb_GetMenuHandle(-15800) == 0)
        }
        func ourWindows() -> Int {
            var n = 0
            var w = rd32(0x9D6)
            while w != 0 {
                if Int16(bitPattern: rd16(w + 108)) < 0 { n += 1 }
                w = rd32(w + 144)
            }
            return n
        }

        @Test func stickiesKeepTheirNotes() {
            let prefs = testSystemFolder + "/Preferences/Stickies file"
            try? FileManager.default.removeItem(atPath: prefs)
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/._Stickies file")
            _ = boot()
            let (rn, w) = open("Stickies")
            #expect(rn < 0 && w != 0)
            #expect(ourWindows() == 1) // the first note, its welcome
            #expect(tb_MenuKey(Int16(UInt8(ascii: "n"))) == 0) // New Note, from its Note menu
            #expect(ourWindows() == 2)
            for c in "Buy milk" { key(c) }
            tb_SystemMenu(Int32(-15801) << 16 | 10) // Blue
            tb_CloseDeskAcc(rn)
            #expect(ourWindows() == 0)
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(prefs, &f, &err, err.count))
            let data = Array(UnsafeBufferPointer(start: f.data, count: f.data_len))
            mac_file_free(&f)
            // as System 7.5's Stickies keeps them: 3, 3, the count, then each
            // note from the front one back (its text's rectangle, another,
            // two dates, font, size, style, colour, length, text)
            #expect(Array(data.prefix(6)) == [0, 3, 0, 3, 0, 2])
            #expect(be16(data, 6 + 28) == 1)  // the front one, the new note: Blue
            #expect(be16(data, 6 + 24) == 3 && data[6 + 26] == 9) // Geneva 9
            #expect(be16(data, 6 + 30) == 8)
            #expect(String(decoding: data[(6 + 32)..<(6 + 40)], as: UTF8.self) == "Buy milk")
            let second = 6 + 32 + 8
            #expect(be16(data, second + 28) == 0) // the welcome: Yellow
            #expect(String(decoding: data.suffix(6), as: UTF8.self) == "tion).")
            // opened again, both notes come back
            let (rn2, _) = open("Stickies")
            #expect(ourWindows() == 2)
            tb_CloseDeskAcc(rn2)
        }
        /// A note with text in it asks before it is thrown away: Cancel
        /// keeps it, Don't Save throws it away; with Option it goes at once.
        @Test func stickiesAskBeforeThrowingANoteAway() {
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/Stickies file")
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/._Stickies file")
            _ = boot()
            let (rn, _) = open("Stickies")
            #expect(tb_MenuKey(Int16(UInt8(ascii: "n"))) == 0)
            for c in "Call Ada" { key(c) }
            #expect(ourWindows() == 2)
            var sw: Int32 = 0, sh: Int32 = 0
            machine_screen_size(&sw, &sh)
            let dl = (Int(sw) - 356) / 2, dt = max(40, (Int(sh) - 124) / 3)
            /// A click in the front note's close box, then what the dialog gets.
            func closeBox(_ mods: UInt16 = 0, then answer: () -> Void = {}) {
                let w = tb_FrontWindow()
                tb_SetPort(w)
                let pt = tb_NewPtr(4, false, true)
                wr16(pt, 5); wr16(pt + 2, 5)
                tb_LocalToGlobal(pt)
                let v = Int32(Int16(bitPattern: rd16(pt))), h = Int32(Int16(bitPattern: rd16(pt + 2)))
                machine_post_mouse(h, v, 1)
                machine_post_mouse(h, v, 0)
                answer()
                let ev = tb_NewPtr(16, false, true)
                wr16(ev, 1)
                wr32(ev + 2, 0)
                wr32(ev + 10, rd32(pt))
                wr16(ev + 14, mods)
                tb_SystemClick(ev, w)
                tb_FlushEvents(-1, 0)
            }
            closeBox {
                machine_post_key(27, 0x35, 0, 1, 0) // Cancel
                machine_post_key(27, 0x35, 0, 0, 0)
            }
            #expect(ourWindows() == 2)
            closeBox {
                machine_post_mouse(Int32(dl + 60), Int32(dt + 100), 1) // Don't Save
                machine_post_mouse(Int32(dl + 60), Int32(dt + 100), 0)
            }
            #expect(ourWindows() == 1)
            closeBox(0x0800) // the welcome note, with Option: no question
            #expect(ourWindows() == 0)
            tb_CloseDeskAcc(rn)
        }

        nonisolated(unsafe) static var filePath = ""

        /// Stickies' Find… (any case unless Case Sensitive), Find Again
        /// round the notes, and Import Text…/Export Text… with text files.
        @Test func stickiesFindImportAndExport() throws {
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/Stickies file")
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/._Stickies file")
            _ = boot()
            let (rn, _) = open("Stickies")
            #expect(tb_MenuKey(Int16(UInt8(ascii: "n"))) == 0)
            for c in "Buy milk" { key(c) }
            let second = tb_FrontWindow()
            #expect(tb_MenuKey(Int16(UInt8(ascii: "n"))) == 0)
            for c in "Call Ada re MILK" { key(c) }
            let third = tb_FrontWindow()
            func post(_ text: String) {
                for b in text.utf8 {
                    machine_post_key(Int32(b), b == 13 ? 0x24 : 0, 0, 1, 0)
                    machine_post_key(Int32(b), b == 13 ? 0x24 : 0, 0, 0, 0)
                }
            }
            func selection() -> String {
                _ = tb_ZeroScrap()
                _ = tb_SystemEdit(3) // Copy
                return scrapText()
            }
            func find(_ item: Int32) { tb_SystemMenu(Int32(-15801) << 16 | item) }
            post("milk\r")
            find(3) // Find…: from the front note's end, round to the second
            #expect(tb_FrontWindow() == second)
            #expect(selection() == "milk")
            find(4) // Find Again: on into the third, any case
            #expect(tb_FrontWindow() == third)
            #expect(selection() == "MILK")
            // Case Sensitive (its box clicked): "Milk" is nowhere, nothing moves
            var sw: Int32 = 0, sh: Int32 = 0
            machine_screen_size(&sw, &sh)
            let dl = (Int(sw) - 304) / 2, dt = max(40, (Int(sh) - 102) / 3)
            post("Milk")
            machine_post_mouse(Int32(dl + 70), Int32(dt + 48), 1)
            machine_post_mouse(Int32(dl + 70), Int32(dt + 48), 0)
            post("\r")
            find(3)
            #expect(tb_FrontWindow() == third)
            #expect(selection() == "MILK")
            // Export Text…: the front note as a text file
            let dir = tempDir().path
            Self.filePath = dir + "/Exported"
            machine_set_file_handler({ _, out, size, _ in
                guard let out else { return false }
                _ = AppleMenuItems.filePath.withCString { strlcpy(out, $0, size) }
                return true
            }, nil)
            defer { machine_set_file_handler(nil, nil) }
            tb_SelectWindow(second)
            find(7)
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(Self.filePath, &f, &err, err.count))
            #expect(String(decoding: UnsafeBufferPointer(start: f.data, count: f.data_len), as: UTF8.self) == "Buy milk")
            #expect(mac_file_type(&f) == 0x5445_5854)
            mac_file_free(&f)
            // Import Text…: a host text file, its line ends the Mac's
            Self.filePath = dir + "/notes.txt"
            try "Line one\nLine two\n".write(toFile: Self.filePath, atomically: true, encoding: .utf8)
            let before = ourWindows()
            find(6)
            #expect(ourWindows() == before + 1)
            tb_CloseDeskAcc(rn)
            let prefs = testSystemFolder + "/Preferences/Stickies file"
            #expect(appledouble_read(prefs, &f, &err, err.count))
            let data = String(decoding: UnsafeBufferPointer(start: f.data, count: f.data_len), as: UTF8.self)
            mac_file_free(&f)
            #expect(data.contains("Line one\rLine two\r")) // the new note, in front, is first
        }

        /// The Scripts menu: the System Folder's Scripts folder, its alias in
        /// Apple Menu Items a submenu of the Apple menu (with our own
        /// script in it); a script chosen there runs in the program's run,
        /// the program's MenuSelect answered 0.  Items have small icons.
        @Test func scriptsMenuRunsScripts() throws {
            let scripts = testSystemFolder + "/Scripts"
            try FileManager.default.createDirectory(atPath: scripts, withIntermediateDirectories: true)
            let mine = scripts + "/Clip It.applescript"
            try "set the clipboard to \"from the Scripts menu\"\n".write(toFile: mine, atomically: true, encoding: .utf8)
            defer { try? FileManager.default.removeItem(atPath: mine) }
            let apple = boot()
            let names = items(apple)
            let at = try #require(names.firstIndex(of: "Scripts")) + 1
            let cmd = tb_NewPtr(2, false, true), mark = tb_NewPtr(2, false, true)
            tb_GetItemCmd(apple, Int16(at), cmd)
            tb_GetItemMark(apple, Int16(at), mark)
            #expect(rd16(cmd) == 0x1B)
            let subID = Int16(bitPattern: rd16(mark))
            let sub = tb_GetMenuHandle(subID)
            #expect(sub != 0)
            let subItems = items(sub)
            #expect(subItems.contains("Show the Date and Time"))
            let clip = try #require(subItems.firstIndex(of: "Clip It.applescript")) + 1
            // small icons beside the items
            let kind = tb_NewPtr(2, false, true)
            for name in ["Calculator", "Chooser", "Scripts"] {
                wr8(kind, 0)
                _ = tb_GetMenuItemIconHandle(apple, Int16(names.firstIndex(of: name)! + 1), kind, 0)
                #expect(rd8(kind) == 5, "\(name)")
            }
            // the icons and submenus are the system's, as Apple Menu Options'
            // were: none of the program's heap goes to them, and another
            // Apple menu made shares the icons
            let icon = tb_NewPtr(4, false, true)
            let calc = Int16(names.firstIndex(of: "Calculator")! + 1)
            _ = tb_GetMenuItemIconHandle(apple, calc, kind, icon)
            #expect(rd32(icon) != 0 && tb_HandleZone(rd32(icon)) == rd32(0x02A6))  // SysZone
            #expect(tb_HandleZone(sub) == rd32(0x02A6))
            let free = tb_FreeMem(false)
            let title = tb_NewPtr(2, false, true)
            wr8(title, 1); wr8(title + 1, 0x14)
            let other = tb_NewMenu(3, title)
            tb_AppendResMenu(other, Int32(bitPattern: 0x4452_5652))        // 'DRVR'
            tb_DisposePtr(title)
            #expect(tb_FreeMem(false) >= free - 1024, "the program's heap: \(free) bytes free, then \(tb_FreeMem(false))")
            let icon2 = tb_NewPtr(4, false, true)
            let otherCalc = try #require(items(other).firstIndex(of: "Calculator")) + 1
            _ = tb_GetMenuItemIconHandle(other, Int16(otherCalc), kind, icon2)
            #expect(rd32(icon2) == rd32(icon))
            tb_DisposeMenu(other)
            // what the host's native menus are given: the submenu, and the icons
            display_sync()
            var subs = [machine_menu](repeating: machine_menu(), count: 64)
            let ns = Int(machine_submenus(&subs, 64))
            #expect(subs.prefix(ns).contains { $0.id == subID && $0.nitems == Int32(subItems.count) })
            var rgba = [UInt8](repeating: 0, count: 1024)
            #expect(machine_menu_icon(1, Int32(names.firstIndex(of: "Calculator")! + 1), &rgba))
            #expect(stride(from: 3, to: 1024, by: 4).contains { rgba[$0] != 0 })
            _ = tb_ZeroScrap()
            machine_choose_menu(subID, Int16(clip))
            #expect(tb_MenuSelect(0) == 0)
            #expect(scrapText() == "from the Scripts menu")
            // the Apple menu drawn with its icons and the submenu's arrow
            if let shot = ProcessInfo.processInfo.environment["BLUEBOX_TEST_SHOT"] {
                tb_InsertMenu(sub, -1)
                _ = machine_screenshot("\(shot)-apple-menu.png")
            }
        }

        /// The Control Panels alias is a submenu of the Apple menu; a
        /// control panel chosen there opens as a run of its own.
        nonisolated(unsafe) static var launched: [String] = []
        @Test func controlPanelsSubmenuOpensPanelsAsRuns() throws {
            amenu_install_control_panels(testSystemFolder)
            let panels = testSystemFolder + "/Control Panels"
            let link = testSystemFolder + "/Apple Menu Items/Control Panels"
            defer {
                try? FileManager.default.removeItem(atPath: link)
                try? FileManager.default.removeItem(atPath: panels + "/Monitors")
                try? FileManager.default.removeItem(atPath: panels + "/._Monitors")
            }
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            withUnsafeMutableBytes(of: &f.finder_info) { raw in for (i, b) in "cdev".utf8.enumerated() { raw[i] = b } }
            f.has_finder_info = true
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(panels + "/Monitors", &f, &err, err.count))
            let apple = boot()
            let names = items(apple)
            let at = try #require(names.firstIndex(of: "Control Panels")) + 1
            let cmd = tb_NewPtr(2, false, true), mark = tb_NewPtr(2, false, true)
            tb_GetItemCmd(apple, Int16(at), cmd)
            tb_GetItemMark(apple, Int16(at), mark)
            #expect(rd16(cmd) == 0x1B)
            let subID = Int16(bitPattern: rd16(mark))
            let sub = tb_GetMenuHandle(subID)
            let monitors = try #require(items(sub).firstIndex(of: "Monitors")) + 1
            Self.launched = []
            machine_set_launch_handler({ p, _, _, _ in
                AppleMenuItems.launched.append(String(cString: p!))
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            machine_choose_menu(subID, Int16(monitors))
            #expect(tb_MenuSelect(0) == 0)
            #expect(Self.launched.map { ($0 as NSString).lastPathComponent } == ["Monitors"])
        }

        /// Items' icons in the standard MDEF: the item as tall as its icon
        /// needs (a 'SICN' 18, an 'ICON' 34), the text after it.
        @Test func menuItemsShowTheirIcons() {
            _ = boot()
            let m = tb_NewMenu(140, pstr("Icons"))
            tb_AppendMenu(m, pstr("Plain;Small;Large"))
            tb_CalcMenuSize(m)
            let plainH = Int16(bitPattern: rd16(rd32(m) + 4)), plainW = Int16(bitPattern: rd16(rd32(m) + 2))
            let sicn = tb_NewHandle(32, false, true)
            for i in 0..<16 { wr16(rd32(sicn) + UInt32(i * 2), 0xFFFF) }
            let icon = tb_NewHandle(128, false, true)
            for i in 0..<32 { wr32(rd32(icon) + UInt32(i * 4), 0xFFFF_FFFF) }
            #expect(tb_SetMenuItemIconHandle(m, 2, 3, sicn) == 0) // kMenuSmallIconType
            #expect(tb_SetMenuItemIconHandle(m, 3, 1, icon) == 0) // kMenuIconType
            let h = Int16(bitPattern: rd16(rd32(m) + 4)), w = Int16(bitPattern: rd16(rd32(m) + 2))
            let ih = plainH / 3
            #expect(h == ih + max(ih, 18) + max(ih, 34))
            #expect(w >= plainW + 36)
            var rgba = [UInt8](repeating: 0, count: 1024)
            tb_InsertMenu(m, 0)
            display_sync()
            #expect(machine_menu_icon(140, 2, &rgba))
            #expect(rgba[3] == 255 && rgba[0] < 64) // black, drawn
            tb_DeleteMenu(140)
        }

        @Test func jigsawPiecesLockTogetherUntilDone() {
            _ = boot()
            let (rn, w) = open("Jigsaw Puzzle")
            #expect(rn < 0 && w != 0)
            #expect(tb_GetMenuHandle(-15802) != 0)
            var pieces: Int32 = 0
            #expect(jigsaw_groups(&pieces) == 18) // Medium: 6 by 3, each on its own
            #expect(pieces == 18)
            tb_SystemMenu(Int32(-15802) << 16 | 3) // Large Pieces
            #expect(jigsaw_groups(&pieces) == 8)
            // dropped near where it fits beside its neighbour, it locks to it
            var dh: Int32 = 0, dv: Int32 = 0
            #expect(jigsaw_offset_to_fit(1, 0, 0, &dh, &dv))
            #expect(!jigsaw_drop(1, 0, dh + 5, dv - 4))
            #expect(jigsaw_groups(&pieces) == 7)
            // and too far away, it does not
            #expect(jigsaw_offset_to_fit(2, 0, 0, &dh, &dv))
            #expect(!jigsaw_drop(2, 0, dh + 30, dv))
            #expect(jigsaw_groups(&pieces) == 7)
            // the rest put in place: done
            var done = false
            for (c, r, d) in [(2, 0, 0), (3, 0, 0), (0, 1, 1), (1, 1, 0), (2, 1, 0), (3, 1, 0)] {
                #expect(jigsaw_offset_to_fit(Int32(c), Int32(r), Int32(d), &dh, &dv))
                done = jigsaw_drop(Int32(c), Int32(r), dh, dv)
            }
            #expect(done)
            #expect(jigsaw_groups(&pieces) == 1)
            // a picture from the Clipboard: Paste starts over with it
            _ = tb_ZeroScrap()
            let pic: [UInt8] = [0, 40, 0, 0, 0, 0, 0, 100, 0, 200, 0x11, 0x01, 0xFF]
            let p = tb_NewPtr(64, false, true)
            for (i, b) in pic.enumerated() { wr8(p + UInt32(i), b) }
            _ = tb_PutScrap(Int32(pic.count), Int32(bitPattern: fourcc("PICT")), p)
            #expect(tb_SystemEdit(4) != 0)
            #expect(jigsaw_groups(&pieces) == 8)
            tb_CloseDeskAcc(rn)
        }
        /// A piece pressed in the window and dragged with the mouse follows
        /// it: DragGrayRgn takes the window's own coordinates (it took the
        /// mouse's place on the screen for the window's, so nothing moved).
        @Test func jigsawPieceFollowsTheMouse() {
            _ = boot()
            let (rn, w) = open("Jigsaw Puzzle")
            #expect(rn < 0 && w != 0)
            tb_SetPort(w)
            let origin = tb_NewPtr(4, false, true)
            tb_LocalToGlobal(origin)
            let ox = Int32(Int16(bitPattern: rd16(origin + 2))), oy = Int32(Int16(bitPattern: rd16(origin)))
            #expect(ox > 0 && oy > 20) // a window away from the screen's corner
            var h: Int32 = 0, v: Int32 = 0, cw: Int32 = 0, ch: Int32 = 0
            #expect(jigsaw_piece_place(0, 0, &h, &v, &cw, &ch))
            let x = h + cw / 2, y = v + ch / 2 // inside a piece, whichever is on top there
            var col: Int32 = 0, row: Int32 = 0
            #expect(jigsaw_piece_under(x, y, &col, &row))
            var h0: Int32 = 0, v0: Int32 = 0
            _ = jigsaw_piece_place(col, row, &h0, &v0, &cw, &ch)
            let dx: Int32 = x < 230 ? 40 : -40, dy: Int32 = y < 150 ? 30 : -30
            machine_post_mouse(ox + x, oy + y, 1)
            tb_FlushEvents(-1, 0) // the press, given to SystemClick below
            let t0 = machine_instruction_count()
            machine_script_add(t0 + 100_000, 1, ox + x + dx, oy + y + dy, -1)
            machine_script_add(t0 + 300_000, 1, ox + x + dx, oy + y + dy, 0)
            let ev = tb_NewPtr(16, false, true)
            wr16(ev, 1) // mouseDown, where it was pressed on the screen
            wr16(ev + 10, UInt16(oy + y)); wr16(ev + 12, UInt16(ox + x))
            tb_SystemClick(ev, w)
            var h1: Int32 = 0, v1: Int32 = 0
            _ = jigsaw_piece_place(col, row, &h1, &v1, &cw, &ch)
            // moved as far as the mouse (give or take locking to a neighbour)
            #expect(abs(h1 - h0 - dx) <= 8 && abs(v1 - v0 - dy) <= 8)
            // let go outside the window (DragGrayRgn's slop): it stays
            let px = ox + h1 + cw / 2, py = oy + v1 + ch / 2
            #expect(jigsaw_piece_under(px - ox, py - oy, &col, &row))
            _ = jigsaw_piece_place(col, row, &h0, &v0, &cw, &ch)
            machine_post_mouse(px, py, 1)
            tb_FlushEvents(-1, 0)
            let t1 = machine_instruction_count()
            machine_script_add(t1 + 100_000, 1, ox - 100, py, -1)
            machine_script_add(t1 + 300_000, 1, ox - 100, py, 0)
            wr16(ev + 10, UInt16(py)); wr16(ev + 12, UInt16(px))
            tb_SystemClick(ev, w)
            _ = jigsaw_piece_place(col, row, &h1, &v1, &cw, &ch)
            #expect(h1 == h0 && v1 == v0)
            tb_CloseDeskAcc(rn)
        }

        func controls(_ w: UInt32) -> [UInt32] {
            var out: [UInt32] = []
            var c = rd32(w + 140) // controlList
            while c != 0 { out.append(c); c = rd32(rd32(c)) }
            return out
        }

        @Test func simpleSoundChoosesTheAlertSound() {
            let prefs = testSystemFolder + "/Preferences/Alert Sounds"
            try? FileManager.default.removeItem(atPath: prefs)
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/._Alert Sounds")
            machine_set_sound_input_handler(nil, nil) // no microphone
            _ = boot()
            let (rn, w) = open("SimpleSound")
            #expect(rn < 0 && w != 0)
            let title = tb_NewPtr(256, false, true)
            tb_GetWTitle(w, title)
            #expect(pstring(at: title) == "Alert Sounds")
            // Add... and Remove dimmed: no microphone, and the simple beep chosen
            let ctls = controls(w)
            #expect(ctls.count == 3) // the list's scroll bar, Add..., Remove
            for c in ctls.prefix(2) { #expect(rd8(rd32(c) + 17) == 255) } // newest first
            key("\u{1F}") // down: the System's first sound
            key("\u{1F}")
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(prefs, &f, &err, err.count))
            var idx = rsrc_index()
            #expect(rsrc_parse(f.rsrc, f.rsrc_len, &idx, &err, err.count))
            let str = (0..<idx.count).map { idx.entries[$0] }.first { $0.type == fourcc("STR ") && $0.id == 128 }
            #expect(str != nil)
            if let str {
                let d = rsrc_data(f.rsrc, &idx, [str])
                #expect(String(decoding: UnsafeBufferPointer(start: d! + 1, count: Int(d![0])), as: UTF8.self) == "Chime")
            }
            rsrc_index_free(&idx)
            mac_file_free(&f)
            tb_CloseDeskAcc(rn)
            // the next run's beep finds it
            _ = boot()
            simplesound_load_alert()
        }
        /// Parameter RAM's $7C is the alert sound's 'snd ' ID, as System 6's
        /// Sound control panel reads it to show the choice and writes it to
        /// make one: written, that sound beeps and is kept as SimpleSound
        /// keeps its choice; read, it is the choice SimpleSound made.
        @Test func parameterRAMHoldsTheAlertSound() {
            let prefs = testSystemFolder + "/Preferences/Alert Sounds"
            try? FileManager.default.removeItem(atPath: prefs)
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/._Alert Sounds")
            _ = boot()
            let buf = tb_NewPtr(4, false, true)
            func xpram(_ trap: UInt16) {
                run68k([0x203C, 0x0002, 0x007C,                    // MOVE.L #$0002007C,D0
                        0x41F9, hiWord(buf), loWord(buf),          // LEA buf,A0
                        trap, 0xA9F4])
            }
            wr16(buf, 0)
            xpram(0xA052)                                          // _WriteXPRam: the simple beep
            xpram(0xA051)                                          // _ReadXPRam
            #expect(rd16(buf) == 0)
            wr16(buf, 3)
            xpram(0xA052)                                          // _WriteXPRam: Pop
            wr16(buf, 0)
            _ = boot()                                             // the next run
            xpram(0xA051)
            #expect(rd16(buf) == 3)
            wr16(buf, 99)                                          // none such: the simple beep
            xpram(0xA052)
            xpram(0xA051)
            #expect(rd16(buf) == 0)
            try? FileManager.default.removeItem(atPath: prefs)
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/._Alert Sounds")
        }

        /// The user's sounds go into the System file: kept in System
        /// Additions, given to the System file as the machine boots (ones
        /// an earlier Blue Box kept in Alert Sounds moved there).
        @Test func simpleSoundsRecordingsAreInTheSystemFile() {
            let prefs = testSystemFolder + "/Preferences/Alert Sounds"
            let adds = testSystemFolder + "/System Additions"
            for p in [prefs, adds] {
                try? FileManager.default.removeItem(atPath: p)
                let u = URL(fileURLWithPath: p)
                try? FileManager.default.removeItem(at: u.deletingLastPathComponent().appendingPathComponent("._" + u.lastPathComponent))
            }
            defer {
                try? FileManager.default.removeItem(atPath: adds)
                try? FileManager.default.removeItem(atPath: testSystemFolder + "/._System Additions")
            }
            // a format 1 'snd ': one square-wave note
            let snd: [UInt8] = [0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 1, 0x80, 0x2C, 0, 60, 0, 0, 0, 0]
            let str: [UInt8] = [4] + Array("Toot".utf8)
            let toot = strdup("Toot")
            defer { free(toot) }
            let ok = snd.withUnsafeBufferPointer { sp in str.withUnsafeBufferPointer { tp -> Bool in
                var specs = [rsrc_spec(type: fourcc("snd "), id: 8192, name: toot, attrs: 0, data: sp.baseAddress,
                                       len: UInt32(snd.count), name_len: 0),
                             rsrc_spec(type: fourcc("STR "), id: 128, name: nil, attrs: 0, data: tp.baseAddress,
                                       len: UInt32(str.count), name_len: 0)]
                var fork: UnsafeMutablePointer<UInt8>?
                var len = 0
                guard rsrc_build(&specs, 2, &fork, &len), let fork else { return false }
                defer { bb_free(fork) }
                var f = mac_file()
                f.rsrc = fork
                f.rsrc_len = len
                let info: [UInt8] = Array("prefbbSS".utf8) + [UInt8](repeating: 0, count: 24)
                withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: info) }
                f.has_finder_info = true
                var err = [CChar](repeating: 0, count: 256)
                return appledouble_write(prefs, &f, &err, err.count)
            } }
            #expect(ok)
            machine_set_sound_input_handler(nil, nil)
            _ = boot()
            let (rn, _) = open("SimpleSound")
            tb_CloseDeskAcc(rn)
            func resources(_ path: String) -> [(UInt32, Int16, String)] {
                var f = mac_file()
                var err = [CChar](repeating: 0, count: 256)
                guard appledouble_read(path, &f, &err, err.count) else { return [] }
                defer { mac_file_free(&f) }
                var idx = rsrc_index()
                guard rsrc_parse(f.rsrc, f.rsrc_len, &idx, &err, err.count) else { return [] }
                defer { rsrc_index_free(&idx) }
                return (0..<idx.count).map { i in
                    let e = idx.entries[i]
                    let name = withUnsafeBytes(of: e.name) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
                    return (e.type, e.id, name)
                }
            }
            #expect(resources(adds).contains { $0.0 == fourcc("snd ") && $0.2 == "Toot" })
            #expect(!resources(prefs).contains { $0.0 == fourcc("snd ") })
            #expect(resources(prefs).contains { $0.0 == fourcc("STR ") && $0.1 == 128 })
            // the next boot's System file has it, by name
            _ = boot()
            let cur = tb_CurResFile()
            tb_UseResFile(Int16(bitPattern: rd16(0xA58)))
            let h = tb_Get1NamedResource(Int32(bitPattern: fourcc("snd ")), pstr("Toot"))
            tb_UseResFile(cur)
            #expect(h != 0)
            if h != 0 { #expect(tb_GetHandleSize(h) == Int32(snd.count)) }
        }

        /// The alarm is the System's: parameter RAM's SPAlarm and
        /// AlarmState, put there from the kept alarm as a run starts, rung
        /// as programs wait for events without the Alarm Clock open, and
        /// one a program sets kept for the next run.
        @Test func theAlarmRingsWithoutTheAlarmClock() {
            let prefs = testSystemFolder + "/Preferences/Alarm Clock Prefs"
            try? FileManager.default.removeItem(atPath: prefs)
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/._Alarm Clock Prefs")
            // on, at 6:30 PM
            let kept: [UInt8] = Array("BBac".utf8) + [1, 0, 0, 0] + [0, 1, 4, 0x28]
            try? FileManager.default.createDirectory(atPath: testSystemFolder + "/Preferences", withIntermediateDirectories: true)
            #expect(FileManager.default.createFile(atPath: prefs, contents: Data(kept)))
            _ = boot()
            alarm_pump()
            let at = rd32(0x200)
            #expect(at % 86400 == 66600)
            #expect(rd8(0x21F) & 1 == 1)
            let p = tb_NewPtr(4, false, true)
            tb_GetDateTime(p)
            #expect(at > rd32(p) && at - rd32(p) <= 86400)
            tb_SetDateTime(at + 2) // the moment passes
            alarm_pump()
            #expect(rd8(0x21F) & 1 == 0)     // rung, and off
            #expect(rd8(0x21F) & 0x40 != 0)  // beeped
            var d = FileManager.default.contents(atPath: prefs).map { [UInt8]($0) } ?? []
            #expect(d.count == 12 && d[4] == 0)
            // a program sets it (WriteParam): kept
            wr32(0x200, at + 3600)
            wr8(0x21F, 1)
            _ = tb_WriteParam()
            tb_SetDateTime(at + 4)
            alarm_pump()
            d = FileManager.default.contents(atPath: prefs).map { [UInt8]($0) } ?? []
            #expect(d.count == 12 && d[4] == 1)
            #expect(Int(d[8]) << 24 | Int(d[9]) << 16 | Int(d[10]) << 8 | Int(d[11]) == 70200)
        }

        @Test func alarmClockShowsTheTimeAndKeepsItsAlarm() {
            let prefs = testSystemFolder + "/Preferences/Alarm Clock Prefs"
            try? FileManager.default.removeItem(atPath: prefs)
            try? FileManager.default.removeItem(atPath: testSystemFolder + "/Preferences/._Alarm Clock Prefs")
            _ = boot()
            let (rn, w) = open("Alarm Clock")
            #expect(rn < 0 && w != 0)
            let title = tb_NewPtr(256, false, true)
            tb_GetWTitle(w, title)
            #expect(pstring(at: title) == "Alarm Clock")
            tb_CloseDeskAcc(rn)
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(prefs, &f, &err, err.count))
            let data = Array(UnsafeBufferPointer(start: f.data, count: f.data_len))
            mac_file_free(&f)
            #expect(data == Array("BBac".utf8) + [0, 0, 0, 0, 0, 0, 0x62, 0x70]) // off, shut, 7:00 AM
        }

        /// The windows as measured from System 7.5's own (Mac OS 8.1's
        /// SimpleSound): their sizes, with nothing kept from before.
        @Test func windowsAreSizedAs75s() {
            for f in ["/Note Pad File", "/Scrapbook File"] {
                try? FileManager.default.removeItem(atPath: testSystemFolder + f)
                try? FileManager.default.removeItem(atPath: testSystemFolder + "/._" + f.dropFirst())
            }
            _ = boot()
            let sizes: [(String, Int, Int)] = [("Calculator", 104, 148), ("Note Pad", 220, 270), ("Scrapbook", 359, 192),
                                               ("Key Caps", 480, 200), ("Jigsaw Puzzle", 460, 301),
                                               ("SimpleSound", 244, 159)]
            for (name, w, h) in sizes {
                let (rn, win) = open(name)
                #expect(rn < 0, "\(name)")
                #expect(Int(rd16(win + 20)) == h && Int(rd16(win + 22)) == w, "\(name)")
                tb_CloseDeskAcc(rn)
            }
        }

        func wrect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(2 * i), UInt16(bitPattern: Int16(v))) }
            return p
        }

        /// What System 7.5's own desk accessories needed of the Toolbox:
        /// QuickDraw's wideOpen region below randSeed (Key Caps sets the clip
        /// back with it; CopyRgn copies a region that is no Memory Manager
        /// handle by its size), RGBBlack and RGBWhite in low memory (its line
        /// of text), and the Layer Manager's CheckWindow and
        /// AutoPositionWindow (its window put on the screen).
        @Test func whatSystem75sDeskAccessoriesNeed() {
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let thePort = rd32(rd32(0x904))
            let wideOpen = rd32(thePort - 130)
            #expect(wideOpen != 0 && rd32(wideOpen) != 0)
            let region = rd32(wideOpen)
            #expect(rd16(region) == 10)
            #expect((0..<4).map { Int16(bitPattern: rd16(region + 2 + UInt32(2 * $0))) } == [-32767, -32767, 32767, 32767])
            let copy = tb_NewRgn()
            tb_CopyRgn(wideOpen, copy)
            #expect(Int16(bitPattern: rd16(rd32(copy) + 2)) == -32767 && rd16(rd32(copy) + 6) == 32767)
            #expect((0..<3).map { rd16(0x0C10 + UInt32(2 * $0)) } == [0, 0, 0])
            #expect((0..<3).map { rd16(0x0C16 + UInt32(2 * $0)) } == [0xFFFF, 0xFFFF, 0xFFFF])
            // a window off the screen: not on it, until put there
            let w = tb_NewWindow(0, wrect(2000, 2000, 2100, 2200), pstr("Off"), 1, 4, 0xFFFF_FFFF, 0, 0)
            #expect(tb_CheckWindow(w, 0, 0) == 0)
            tb_AutoPositionWindow(w, 0, 0, 0)
            #expect(tb_CheckWindow(w, 0, 1) != 0)
            #expect(tb_CheckWindow(w, 0, 0) != 0)
            tb_DisposeWindow(w)
        }
    }
}
