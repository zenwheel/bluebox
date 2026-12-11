import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Menus taller than the screen (a Font menu with a large Fonts
    /// folder) scroll, as System 7's did: the menu ends at the screen's
    /// bottom, arrows show there is more, and the mouse on an arrow
    /// scrolls it.
    @Suite struct ScrollingMenus {
        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        var screenH: Int32 { Int32(g_screen_height) }

        /// File, then Font with as many items as it takes to be twice the
        /// screen's height, then Size.
        func setUp() -> (font: UInt32, count: Int) {
            launchTestApp()
            _ = initToolbox()
            let file = tb_NewMenu(2, pstr("File"))
            tb_AppendMenu(file, pstr("New;Quit"))
            tb_InsertMenu(file, 0)
            let font = tb_NewMenu(3, pstr("Font"))
            let count = Int(screenH) * 2 / 16
            for i in 1...count { tb_AppendMenu(font, pstr(String(format: "Font %03d", i))) }
            tb_InsertMenu(font, 0)
            let size = tb_NewMenu(4, pstr("Size"))
            tb_AppendMenu(size, pstr("9;10;12"))
            tb_InsertMenu(size, 0)
            tb_DrawMenuBar()
            return (font, count)
        }

        /// A menu's title's left edge (its entry in the menu list).
        func titleLeft(_ index: Int) -> Int32 {
            Int32(Int16(bitPattern: rd16(rd32(rd32(UInt32(LM_MenuList))) + 10 + UInt32(index * 6))))
        }

        /// Mouse steps (x, y, button: 1 down, 0 up, -1 a move), each
        /// `gap` instructions after the one before, then MenuSelect from
        /// the first.
        func select(_ steps: [(Int32, Int32, Int32)], gap: UInt64 = 100_000) -> Int32 {
            defer { machine_script_clear() }
            var t = machine_instruction_count()
            machine_post_mouse(steps[0].0, steps[0].1, 1)
            tb_FlushEvents(-1, 0)
            for s in steps.dropFirst() {
                t += gap
                machine_script_add(t, 1, s.0, s.1, s.2)
            }
            return tb_MenuSelect(UInt32(steps[0].1) << 16 | UInt32(steps[0].0))
        }

        func black(_ h: Int16, _ v: Int16) -> Bool {
            let c = tb_NewPtr(6, false, true)
            defer { tb_DisposePtr(c) }
            tb_GetCPixel(h, v, c)
            return rd16(c) == 0 && rd16(c + 2) == 0 && rd16(c + 4) == 0
        }

        @Test func clickingTheTallMenusTitleOpensItAndChoosesNothing() {
            let (_, _) = setUp()
            let x = titleLeft(1) + 5
            #expect(select([(x, 5, 1), (x, 5, 0)]) == 0)
            // Let go on its first item: Font's, not Size's.
            #expect(select([(x, 5, 1), (x, 28, -1), (x, 28, 0)]) == 3 << 16 | 1)
        }

        @Test func holdingTheMouseOnTheBottomArrowScrollsTheMenu() {
            let (_, count) = setUp()
            let x = titleLeft(1) + 5
            // Down on Font, to the screen's bottom (the down arrow) and held
            // there, then up into the menu and let go: the item there is one
            // that was below the screen when the menu opened.
            var steps: [(Int32, Int32, Int32)] = [(x, 5, 1)]
            steps += Array(repeating: (x, screenH - 4, -1), count: 40)
            steps += [(x, 100, -1), (x, 100, 0)]
            let chosen = select(steps)
            let visible = Int((screenH - 20) / 16)
            #expect(chosen >> 16 == 3)
            #expect(Int(chosen & 0xFFFF) > visible && Int(chosen & 0xFFFF) <= count)
        }

        @Test func theMenuEndsAtTheScreensBottomWithAnArrow() {
            let (font, _) = setUp()
            let port = rd32(UInt32(LM_WMgrPort))
            tb_SetPort(port)
            let left = Int16(titleLeft(1)), w = Int16(Int16(bitPattern: rd16(rd32(font) + 2)))
            let top: Int16 = 20, bottom = top + (Int16(screenH) - 2 - top) / 16 * 16
            let box = tb_NewPtr(8, false, true)
            for (i, v) in [top, left, bottom, left + w].enumerated() { wr16(box + UInt32(i * 2), UInt16(bitPattern: v)) }
            // As MenuSelect sets them: the first item at the top, the last
            // far below the screen.
            let height = Int16(bitPattern: rd16(rd32(font) + 4))
            wr16(UInt32(LM_TopMenuItem), UInt16(bitPattern: top))
            wr16(UInt32(LM_AtMenuBottom), UInt16(bitPattern: top + height))
            let which = tb_NewPtr(2, false, true)
            menu_standard_mdef(0, font, box, 0, which)
            let cx = left + w / 2
            // The down arrow in the last place, nothing at the top.
            #expect((bottom - 16..<bottom).contains { black(cx, $0) })
            #expect(!(top..<top + 16).contains { black(cx, $0) })
            // The mouse on the arrow: nothing chosen, and the menu moves up.
            menu_standard_mdef(1, font, box, UInt32(bottom - 4) << 16 | UInt32(cx), which)
            #expect(rd16(which) == 0)
            #expect(Int16(bitPattern: rd16(UInt32(LM_TopMenuItem))) == top - 16)
            #expect(Int16(bitPattern: rd16(UInt32(LM_AtMenuBottom))) == top - 16 + height)
            // Scrolled: an up arrow at the top, and the item under the
            // mouse is the one that moved there.
            menu_standard_mdef(0, font, box, 0, which)
            #expect((top..<top + 16).contains { black(cx, $0) })
            menu_standard_mdef(1, font, box, UInt32(top + 20) << 16 | UInt32(cx), which)
            #expect(rd16(which) == 3)
        }

        @Test func aTallPopUpMenuPutsItsItemAtTheMouse() {
            let (font, count) = setUp()
            // PopUpMenuSelect with the middle item at 300: still under the
            // mouse (the menu scrolled), not moved down to the bar.
            let item = count / 2
            var t = machine_instruction_count()
            machine_post_mouse(60, 305, 1)
            tb_FlushEvents(-1, 0)
            t += 100_000
            machine_script_add(t, 1, 60, 305, 0)
            defer { machine_script_clear() }
            #expect(tb_PopUpMenuSelect(font, 300, 50, Int16(item)) == 3 << 16 | Int32(item))
            // The MDEF's own pop-up message says the same.
            let rect = tb_NewPtr(8, false, true)
            let which = tb_NewPtr(2, false, true)
            wr16(which, UInt16(item))
            menu_standard_mdef(3, font, rect, UInt32(300) << 16 | 50, which)
            let rtop = Int16(bitPattern: rd16(rect)), rbottom = Int16(bitPattern: rd16(rect + 4))
            #expect(rtop > Int16(rd16(UInt32(LM_MBarHeight))) && Int32(rbottom) <= screenH - 2)
            #expect(Int(Int16(bitPattern: rd16(UInt32(LM_TopMenuItem)))) == 300 - (item - 1) * 16)
        }
    }
}
