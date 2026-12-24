import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// A menu pulled down from the menu bar is shown over the windows on a
    /// rootless host, the way a pop-up menu is: MenuSelect tells the host the
    /// open menu's area (the transient) while it is down and clears it when it
    /// closes.  Without it a window in front drew over the menu, its title bar
    /// showing through the menu's top item.  The screen under the menu is put
    /// back untouched when it closes.
    @Suite struct MenuBarTransient {
        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }
        func rect(_ t: Int16, _ l: Int16, _ b: Int16, _ r: Int16) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            wr16(p, UInt16(bitPattern: t)); wr16(p + 2, UInt16(bitPattern: l))
            wr16(p + 4, UInt16(bitPattern: b)); wr16(p + 6, UInt16(bitPattern: r))
            return p
        }
        /// The first menu's title left edge (its entry in the menu list).
        func titleLeft() -> Int32 {
            Int32(Int16(bitPattern: rd16(rd32(rd32(UInt32(LM_MenuList))) + 10)))
        }
        func transient() -> (version: UInt32, on: Bool) {
            var r = [Int16](repeating: 0, count: 4)
            var on = false
            let v = r.withUnsafeMutableBufferPointer { machine_transient($0.baseAddress!, &on) }
            return (v, on)
        }
        func pixel(_ x: Int32, _ y: Int32) -> [UInt8] {
            var px = [UInt8](repeating: 0, count: 4)
            machine_screen_rgba(x, y, 1, 1, &px)
            return px
        }

        @Test func pulledDownMenuIsMarkedTransientAndRestoresWhatWasUnderIt() {
            machine_set_screen(1024, 768)
            launchTestApp()
            _ = initToolbox()
            let file = tb_NewMenu(2, pstr("File"))
            tb_AppendMenu(file, pstr("New;Open;Quit"))
            tb_InsertMenu(file, 0)
            tb_DrawMenuBar()
            let mbar = Int16(rd16(UInt32(LM_MBarHeight)))
            // A document window with its title bar right under the menu bar and
            // its left edge at the File menu's, so the dropped menu lands over
            // the title bar.
            let left = Int16(titleLeft())
            let w = tb_NewWindow(0, rect(mbar + 20, left, mbar + 200, left + 320), pstr("A TITLE"), 1, 0,
                                 0xFFFF_FFFF, 0, 0)
            tb_ShowWindow(w)
            tb_SelectWindow(w)

            // The title bar under where the menu will drop, before it does.
            let x = titleLeft() + 5, y = Int32(mbar) + 5
            let under = pixel(x, y)
            let v0 = transient().version

            // Press on File, move onto its first item (over the title bar),
            // then off the menu and let go, choosing nothing.
            machine_script_clear()
            var t = machine_instruction_count()
            machine_post_mouse(x, 5, 1)
            tb_FlushEvents(-1, 0)
            t += 100_000; machine_script_add(t, 1, x, Int32(mbar) + 8, -1)
            t += 100_000; machine_script_add(t, 1, 900, 400, -1) // off the menu
            t += 100_000; machine_script_add(t, 1, 900, 400, 0)  // let go
            _ = tb_MenuSelect(UInt32(5) << 16 | UInt32(x))
            machine_script_clear()

            let after = transient()
            // The host was told the menu's area while it was down (as a pop-up's
            // is), and told it was gone when the menu closed.
            #expect(after.version > v0, "the pulled-down menu set the rootless transient")
            #expect(!after.on, "the transient is cleared when the menu closes")
            // The title bar under the menu is back as it was.
            #expect(pixel(x, y) == under, "the screen under the menu is restored")
        }
    }
}
