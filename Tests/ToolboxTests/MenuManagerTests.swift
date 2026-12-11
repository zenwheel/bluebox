import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    @Suite struct MenuManager {
        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        func itemText(_ m: UInt32, _ i: Int16) -> String {
            let t = tb_NewPtr(256, false, true)
            tb_GetMenuItemText(m, i, t)
            return pstring(at: t)
        }

        nonisolated(unsafe) static var launched: [String] = []

        /// The Apple menu lists the Apple Menu Items folder, and choosing an
        /// application there launches it.
        @Test func appleMenuItems() {
            let folder = (testSystemFolder as NSString).appendingPathComponent("Apple Menu Items")
            try? FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
            let path = (folder as NSString).appendingPathComponent("Puzzle")
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            withUnsafeMutableBytes(of: &f.finder_info) { raw in for (i, b) in "APPL".utf8.enumerated() { raw[i] = b } }
            f.has_finder_info = true
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))
            defer { try? FileManager.default.removeItem(atPath: folder) }
            launchTestApp()
            _ = initToolbox()
            let m = tb_NewMenu(1, pstr("\u{14}"))
            tb_AppendResMenu(m, 0x4452_5652) // 'DRVR'
            let names = (1...max(1, Int(tb_CountMItems(m)))).map { itemText(m, Int16($0)) }
            #expect(names.contains("Puzzle"), "\(names)")
            Self.launched = []
            machine_set_launch_handler({ p, _, _, _ in
                MenuManager.launched.append(String(cString: p!))
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            _ = tb_OpenDeskAcc(pstr("Puzzle"))
            #expect(Self.launched.count == 1 && Self.launched[0].hasSuffix("Apple Menu Items/Puzzle"))
        }

        /// A control panel, a control panel application and a background
        /// application in Apple Menu Items open as runs of their own, as
        /// the Finder opened them; a document does not.
        @Test func controlPanelsInTheAppleMenuOpenAsRuns() {
            let folder = (testSystemFolder as NSString).appendingPathComponent("Apple Menu Items")
            try? FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(atPath: folder) }
            for (name, type) in [("Sound", "cdev"), ("Appearance", "APPC"), ("Helper", "appe"), ("Notes", "TEXT")] {
                var f = mac_file()
                var empty: [UInt8] = []
                empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
                withUnsafeMutableBytes(of: &f.finder_info) { raw in for (i, b) in type.utf8.enumerated() { raw[i] = b } }
                f.has_finder_info = true
                var err = [CChar](repeating: 0, count: 256)
                #expect(appledouble_write((folder as NSString).appendingPathComponent(name), &f, &err, err.count))
            }
            launchTestApp()
            _ = initToolbox()
            Self.launched = []
            machine_set_launch_handler({ p, _, _, _ in
                MenuManager.launched.append(String(cString: p!))
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            for name in ["Sound", "Appearance", "Helper", "Notes"] { _ = tb_OpenDeskAcc(pstr(name)) }
            #expect(Self.launched.map { ($0 as NSString).lastPathComponent } == ["Sound", "Appearance", "Helper"])
        }

        /// A program that never calls InitMenus (Test Drive II) gets an
        /// empty menu list from its first InsertMenu, not writes through nil.
        /// The System has MBDF 0, and MBDFHndl holds it after InitMenus:
        /// SuperPaint 3 gets it and calls it for the bar's height.
        @Test func systemMenuBarDefinitionAnswersItsHeight() {
            launchTestApp()
            _ = initToolbox()
            let h = tb_GetResource(Int32(bitPattern: 0x4D42_4446), 0) // 'MBDF'
            #expect(h != 0 && rd32(LM_MBDFHndl) == h)
            // CLR.L -(SP); CLR.W -(SP); MOVE.W #6,-(SP); CLR.W -(SP); CLR.L -(SP);
            // MOVEA.L #h,A0; MOVEA.L (A0),A0; JSR (A0); MOVE.L (SP)+,D3; _ExitToShell
            #expect(run68k([0x42A7, 0x4267, 0x3F3C, 0x0006, 0x4267, 0x42A7,
                            0x207C, hiWord(h), loWord(h), 0x2050, 0x4E90, 0x261F, 0xA9F4]) == "ExitToShell")
            #expect(g_cpu!.pointee.d.3 == UInt32(rd16(LM_MBarHeight)))
        }

        /// The standard definition procedures are in memory from boot, as
        /// the ROM's were: a master pointer a program frees and releases
        /// again is never one of theirs (RamDisk's double ReleaseResource).
        @Test func standardDefinitionsAreInMemoryFromTheStart() {
            bootMachine()
            tb_SetResLoad(0)
            defer { tb_SetResLoad(1) }
            for (type, id) in [(0x5744_4546, 0), (0x4D44_4546, 0), (0x4344_4546, 0), (0x4C44_4546, 0), (0x4D42_4446, 0)] {
                let h = tb_GetResource(Int32(bitPattern: UInt32(type)), Int16(id))
                #expect(h != 0 && rd32(h) != 0)
            }
        }

        @Test func insertMenuWithoutInitMenus() {
            launchTestApp()
            _ = initToolbox()
            wr32(UInt32(LM_MenuList), 0)
            let low = rd32(0x10)
            let m = tb_NewMenu(300, pstr("Game"))
            tb_InsertMenu(m, 0)
            #expect(rd32(UInt32(LM_MenuList)) != 0 && tb_GetMenuHandle(300) == m)
            #expect(rd32(0x10) == low)
        }

        /// InitProcMenu keeps the menus in the menu list and records the
        /// MBDF's ID in its mbResID (Excel 3.0 calls it after setting its
        /// menu bar); with no list yet it makes one, as InitMenus.
        @Test func initProcMenuKeepsTheMenus() {
            launchTestApp()
            _ = initToolbox()
            let m = tb_NewMenu(301, pstr("Sheet"))
            tb_InsertMenu(m, 0)
            tb_InitProcMenu(0x18)
            #expect(tb_GetMenuHandle(301) == m)
            #expect(rd16(rd32(rd32(UInt32(LM_MenuList))) + 4) == 0x18)
            wr32(UInt32(LM_MenuList), 0)
            tb_InitProcMenu(0)
            #expect(rd32(UInt32(LM_MenuList)) != 0 && tb_GetMenuHandle(301) == 0)
        }

        /// GetNewMBar before any InitMenus (PICTshow) saves, clears and
        /// restores a list made empty, not one read through nil.
        @Test func getNewMBarWithoutInitMenus() {
            launchTestApp()
            _ = initToolbox()
            wr32(UInt32(LM_MenuList), 0)
            #expect(tb_GetMenuBar() != 0)
            wr32(UInt32(LM_MenuList), 0)
            tb_ClearMenuBar()
            #expect(rd32(UInt32(LM_MenuList)) != 0 && tb_GetHandleSize(rd32(UInt32(LM_MenuList))) == 12)
            wr32(UInt32(LM_MenuList), 0)
            let saved = tb_NewHandle(12, false, true)
            tb_SetMenuBar(saved)
            #expect(rd32(UInt32(LM_MenuList)) != 0 && tb_GetHandleSize(rd32(UInt32(LM_MenuList))) == 12)
        }

        /// GetNewMBar and GetMenu load their resources with SetResLoad(false)
        /// (Civ Crack Editor turns loading off around its menu bar).
        @Test func getNewMBarLoadsWithResLoadOff() {
            let menu = cat(be16(128), be16(0), be16(0), be16(0), be16(0), be32(0xFFFF_FFFF),
                           [4] + Array("File".utf8), [4] + Array("Quit".utf8), [0, 0, 0, 0], [0])
            launchTestApp([TestResource(type: "MENU", id: 128, data: menu),
                           TestResource(type: "MBAR", id: 128, data: cat(be16(1), be16(128)))])
            _ = initToolbox()
            tb_SetResLoad(0)
            let bar = tb_GetNewMBar(128)
            tb_SetResLoad(1)
            #expect(bar != 0)
            tb_SetMenuBar(bar)
            let m = tb_GetMenuHandle(128)
            #expect(m != 0 && tb_CountMItems(m) == 1 && itemText(m, 1) == "Quit")
        }

        /// GetMenuHandle(kHMHelpMenuID) finds the Help menu that is in every
        /// System 7 menu bar, as HMGetHelpMenuHandle does (Creative
        /// Minesweeper makes an object for it and uses it unchecked).
        @Test func getMenuHandleFindsTheHelpMenu() {
            launchTestApp()
            _ = initToolbox()
            let out = tb_NewPtr(4, false, true)
            #expect(tb_HMGetHelpMenuHandle(out) == 0)
            #expect(rd32(out) != 0 && tb_GetMenuHandle(-16490) == rd32(out))
        }

        /// CopyRgn from a disposed region (a dead port's clipRgn) gives an
        /// empty region instead of copying an error as a length.
        @Test func copyRgnFromDisposedRegion() {
            launchTestApp()
            let dead = tb_NewRgn(), out = tb_NewRgn()
            tb_DisposeRgn(dead)
            tb_CopyRgn(dead, out)
            #expect(tb_GetHandleSize(out) == 10 && tb_EmptyRgn(out) != 0)
        }

        /// Balloon help: HMBalloonRect sizes a string's balloon (Internet
        /// Explorer 5 asks for its toolbar's tips) and the help resource IDs
        /// read back as set.
        @Test func helpManagerBalloonRectAndResIDs() {
            launchTestApp()
            _ = initToolbox()
            let msg = tb_NewPtr(260, false, true), rect = tb_NewPtr(8, false, true)
            wr16(msg, 1) // khmmString
            let text = Array("Go back to the previous page".utf8)
            wr8(msg + 2, UInt8(text.count))
            for (i, b) in text.enumerated() { wr8(msg + 3 + UInt32(i), b) }
            #expect(tb_HMBalloonRect(msg, rect) == 0)
            #expect(rd16(rect + 4) > 12 && rd16(rect + 6) > 16 && rd16(rect + 6) <= 240)
            #expect(tb_HMSetMenuResID(130, 1300) == 0)
            let m = tb_NewPtr(2, false, true), r = tb_NewPtr(2, false, true)
            wr16(m, 130)
            #expect(tb_HMGetMenuResID(m, r) == 0 && rd16(r) == 1300)
            // Show Balloons is off: no balloon is shown, and the Help
            // Manager says so (Amy's Recipes tried again while told the
            // balloon was aborted).
            #expect(tb_HMGetBalloons() == 0)
            #expect(tb_HMShowBalloon(msg, 0x0064_0064, 0, 0, 0, 0, 0) == -850)       // hmHelpDisabled
            #expect(tb_HMShowMenuBalloon(1, 130, 0, 0, 0x0064_0064, 0, 0, 0, 0) == -850)
        }

        @Test func insertDeleteAndStyle() {
            launchTestApp()
            _ = initToolbox()
            let m = tb_NewMenu(200, pstr("Test"))
            tb_AppendMenu(m, pstr("One;Two;(Three"))
            tb_InsertMenuItem(m, pstr("Zero"), 0)
            #expect(tb_CountMItems(m) == 4 && itemText(m, 1) == "Zero" && itemText(m, 4) == "Three")
            tb_DeleteMenuItem(m, 2)
            #expect(tb_CountMItems(m) == 3 && itemText(m, 2) == "Two")
            // "Three" was disabled and keeps that after moving up.
            #expect(rd32(rd32(m) + UInt32(MenuInfo_enableFlags_off)) & (1 << 3) == 0)
            // GetItemStyle writes a word with the style in the low byte.
            tb_SetItemStyle(m, 2, 1)
            let s = tb_NewPtr(2, false, false)
            wr16(s, 0xFFFF)
            tb_GetItemStyle(m, 2, s)
            #expect(rd16(s) == 1)
        }

        @Test func menuColorTable() {
            launchTestApp()
            _ = initToolbox()
            #expect(tb_GetMCEntry(200, 1) == 0)
            let e = tb_NewPtr(Int32(MCEntry_SIZEOF), false, true)
            wr16(e, 200); wr16(e + 2, 1); wr16(e + 4, 0xFFFF)
            tb_SetMCEntries(1, e)
            let found = tb_GetMCEntry(200, 1)
            #expect(found != 0 && rd16(found + 4) == 0xFFFF)
            tb_DeleteMCEntries(200, -98)
            #expect(tb_GetMCEntry(200, 1) == 0)
        }
    }
}

extension BlueBox {
    @Suite struct FontMenu {
        @Test func fontMenuShowsClassicNames() {
            launchTestApp()
            _ = initToolbox()
            let p = tb_NewPtr(256, false, true)
            guestPString("Font", at: p)
            let m = tb_NewMenu(300, p)
            tb_AppendResMenu(m, Int32(bitPattern: fourCC("FONT")))
            var names: [String] = []
            for i in 1...tb_CountMItems(m) {
                let t = tb_NewPtr(256, false, true)
                tb_GetMenuItemText(m, Int16(i), t)
                names.append(pstring(at: t))
            }
            #expect(names.contains("Geneva") && names.contains("Times") && names.contains("Monaco"))
            #expect(!names.contains("Classic Sans"))
            let num = tb_NewPtr(2, false, true)
            guestPString("Helvetica", at: p)
            tb_GetFNum(p, num)
            #expect(rd16(num) == 21)
        }
    }
}
