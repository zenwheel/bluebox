import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Submenus in the menus Blue Box draws itself (headless, or the whole
    /// screen in a window), and WaitNextEvent's mouse-moved events.
    @Suite struct Submenus {
        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        /// File's first item opens submenu 10 (Photoshop's Filter menu has
        /// its Blur, Distort and the rest so).
        func setUp() -> (file: UInt32, sub: UInt32) {
            launchTestApp()
            _ = initToolbox()
            let file = tb_NewMenu(2, pstr("File"))
            tb_AppendMenu(file, pstr("Blur;New;Quit"))
            tb_InsertMenu(file, 0)
            let sub = tb_NewMenu(10, pstr("Blur"))
            tb_AppendMenu(sub, pstr("Blur;Blur More;Gaussian Blur"))
            tb_InsertMenu(sub, -1)
            #expect(tb_SetMenuItemHierarchicalID(file, 1, 10) == 0)
            tb_DrawMenuBar()
            return (file, sub)
        }

        /// File's title: its left edge from the menu list (the first entry).
        func titleRect() -> [Int16] {
            [0, Int16(bitPattern: rd16(rd32(rd32(UInt32(LM_MenuList))) + 10)), 0, 0]
        }

        func width(_ mh: UInt32) -> Int32 { Int32(Int16(bitPattern: rd16(rd32(mh) + 2))) }

        /// Mouse steps (x, y, button: 1 down, 0 up, -1 a move) from now on,
        /// 100,000 instructions apart, then MenuSelect from the first.
        func select(_ steps: [(Int32, Int32, Int32)]) -> Int32 {
            defer { machine_script_clear() }
            var t = machine_instruction_count()
            machine_post_mouse(steps[0].0, steps[0].1, 1)
            tb_FlushEvents(-1, 0)
            for s in steps.dropFirst() {
                t += 100_000
                machine_script_add(t, 1, s.0, s.1, s.2)
            }
            return tb_MenuSelect(UInt32(steps[0].1) << 16 | UInt32(steps[0].0))
        }

        @Test func anItemOfASubmenuIsChosen() {
            let (file, _) = setUp()
            let r = titleRect()
            let x = Int32(r[1]) + 5, right = Int32(r[1]) + width(file)
            // Down on File, onto Blur (its submenu opens beside it), right
            // into the submenu and down to its third item, let go.
            let chosen = select([(x, 5, 1), (x + 5, 28, -1), (right + 10, 28, -1), (right + 10, 60, -1),
                                 (right + 10, 60, 0)])
            #expect(chosen == 10 << 16 | 3)
        }

        @Test func lettingGoOnTheSubmenusItemChoosesNothing() {
            let (file, _) = setUp()
            let r = titleRect()
            let x = Int32(r[1]) + 5
            #expect(select([(x, 5, 1), (x + 5, 28, -1), (x + 5, 28, 0)]) == 0)
            // An ordinary item of the same menu still is.
            #expect(select([(x, 5, 1), (x + 5, 44, -1), (x + 5, 44, 0)]) == 2 << 16 | 2)
            _ = file
        }

        @Test func theSubmenusItemHasAnArrowNotItsIDAsAMark() {
            let (file, _) = setUp()
            // The mark byte holds the submenu's ID; the item isn't checked.
            let mark = tb_NewPtr(2, false, true)
            tb_GetItemMark(file, 1, mark)
            #expect(rd16(mark) == 10)
            let r = titleRect()
            // The menu drawn: the arrow (black) at the item's right, where a
            // command key would be.
            let port = rd32(UInt32(LM_WMgrPort))
            tb_SetPort(port)
            let box = tb_NewPtr(8, false, true)
            let top = Int16(rd16(UInt32(LM_MBarHeight)))
            let left = r[1], w = Int16(width(file))
            for (i, v) in [top, left, top + 48, left + w].enumerated() { wr16(box + UInt32(i * 2), UInt16(bitPattern: v)) }
            let which = tb_NewPtr(2, false, true)
            menu_standard_mdef(0, file, box, 0, which)
            func black(_ h: Int16, _ v: Int16) -> Bool {
                let c = tb_NewPtr(6, false, true)
                defer { tb_DisposePtr(c) }
                tb_GetCPixel(h, v, c)
                return rd16(c) == 0 && rd16(c + 2) == 0 && rd16(c + 4) == 0
            }
            #expect(black(left + w - 12, top + 8))
            // and nothing in the mark column.
            #expect(!(left + 1..<left + 14).contains { h in (top + 2..<top + 14).contains { black(h, $0) } })
        }

        @Test func keyEquivalentsOfSubmenuItemsAreFound() {
            let (file, sub) = setUp()
            tb_SetItemCmd(sub, 3, Int16(UInt8(ascii: "G")))
            tb_SetItemCmd(file, 2, Int16(UInt8(ascii: "N")))
            #expect(tb_MenuKey(Int16(UInt8(ascii: "g"))) == 10 << 16 | 3)
            #expect(tb_MenuKey(Int16(UInt8(ascii: "n"))) == 2 << 16 | 2)
            // The submenu's ID is in the mark, not a key: $1B finds nothing.
            #expect(tb_MenuKey(0x1B) == 0)
            let ev = tb_NewPtr(16, false, true)
            wr16(ev, 3)
            wr32(ev + 2, 0x0567) // G's key code and character
            wr16(ev + 14, 0x0100)
            #expect(tb_MenuEvent(ev) == 10 << 16 | 3)
            tb_HiliteMenu(0)
        }

        @Test func waitNextEventReportsTheMouseLeavingTheRegion() {
            _ = setUp()
            tb_FlushEvents(-1, 0)
            machine_post_mouse(100, 100, 0)
            tb_FlushEvents(-1, 0)
            let rgn = tb_NewRgn()
            let rect = tb_NewPtr(8, false, true)
            for (i, v) in [100, 100, 101, 101].enumerated() { wr16(rect + UInt32(i * 2), UInt16(v)) }
            tb_RectRgn(rgn, rect)
            let ev = tb_NewPtr(16, false, true)
            // Inside it: a null event.
            #expect(tb_WaitNextEvent(-1, ev, 0, rgn) == 0)
            // Outside: an osEvt with mouseMovedMessage, where the mouse is.
            machine_post_mouse(120, 90, -1)
            #expect(tb_WaitNextEvent(-1, ev, 0, rgn) != 0)
            #expect(rd16(ev) == 15 && rd32(ev + 2) >> 24 == 0xFA)
            #expect(rd32(ev + 10) == 90 << 16 | 120)
            // Not asked for: no osEvt in the mask, no region, or an empty one.
            #expect(tb_WaitNextEvent(0x7FFF, ev, 0, rgn) == 0)
            #expect(tb_WaitNextEvent(-1, ev, 0, 0) == 0)
            tb_SetEmptyRgn(rgn)
            #expect(tb_WaitNextEvent(-1, ev, 0, rgn) == 0)
        }
    }
}
