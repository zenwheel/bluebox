import BlueBoxHost
import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Rootless or the whole screen, as every rootless host decides it
    /// (wholescreen.c): macOS's and Linux's GTK host both ask
    /// machine_rootless_whole_screen, and the GTK host on Wayland also
    /// machine_windows_together.
    @Suite(.serialized) struct RootlessWholeScreen {
        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(bitPattern: Int16(v))) }
            return p
        }

        func setUp() {
            machine_set_screen(1024, 768)
            launchTestApp()
            _ = initToolbox()
        }

        func newWindow(_ t: Int, _ l: Int, _ b: Int, _ r: Int, proc: Int16) -> UInt32 {
            tb_NewWindow(0, rect(t, l, b, r), tb_NewPtr(2, false, true), 1, proc, 0xFFFF_FFFF, 0, 0)
        }

        /// The windows as a host is given them.
        func published() -> [machine_window] {
            display_trap_done()
            var list = [machine_window](repeating: machine_window(), count: 64)
            let n = Int(machine_windows(&list, 64))
            return Array(list[0..<n])
        }

        func flags(_ w: UInt32, in list: [machine_window]) -> UInt8? { list.first { $0.id == w }?.flags }

        func whole(_ list: [machine_window]) -> String? {
            machine_rootless_whole_screen(list, Int32(list.count)).map { String(cString: $0) }
        }

        func together(_ list: [machine_window]) -> String? {
            machine_windows_together(list, Int32(list.count)).map { String(cString: $0) }
        }

        /// A window covering the screen (Pararena's, sized to the screen)
        /// gives the whole screen on every rootless host; a smaller one
        /// leaves the program rootless.
        @Test func coveringWindowWantsTheWholeScreen() {
            setUp()
            defer { machine_set_screen(1024, 768) }
            _ = newWindow(40, 10, 400, 500, proc: 2)
            #expect(whole(published()) == nil)
            _ = newWindow(0, 0, 768, 1024, proc: 2)
            #expect(whole(published()) == "it opens a window covering the screen")
        }

        /// Windows without title bars (plainDBox, dBoxProc, altDBoxProc) are
        /// the program's to place; document windows, floating windows and
        /// modal dialogs are not.
        @Test func placedWindowsAreTheTitleless() {
            setUp()
            let plain = newWindow(25, 5, 47, 130, proc: 2)
            let box = newWindow(58, 13, 330, 500, proc: 1)
            let alt = newWindow(400, 10, 450, 200, proc: 3)
            let doc = newWindow(500, 10, 600, 300, proc: 0)
            let movable = newWindow(500, 400, 600, 700, proc: 5)
            let floating = newWindow(650, 10, 700, 200, proc: 1985)
            let items = tb_NewHandle(2, false, true)
            wr16(rd32(items), 0xFFFF) // no items
            let modal = tb_NewDialog(0, rect(100, 600, 200, 900), 0, 1, 1, 0xFFFF_FFFF, 0, 0, items)
            let items2 = tb_NewHandle(2, false, true)
            wr16(rd32(items2), 0xFFFF)
            let panel = tb_NewDialog(0, rect(220, 600, 300, 900), 0, 1, 2, 0xFFFF_FFFF, 0, 0, items2)
            let list = published()
            let placed = UInt8(MACHINE_WINDOW_PLACED)
            for w in [plain, box, alt, panel] { #expect(flags(w, in: list).map { $0 & placed != 0 } == true) }
            for w in [doc, movable, floating, modal] { #expect(flags(w, in: list).map { $0 & placed == 0 } == true) }
        }

        /// Brickles' four windows without title bars, side by side, belong
        /// together; one such window (a game's field alone), a document
        /// with a modal dialog over it, or one with a floating palette, do
        /// not.
        @Test func windowsTogether() {
            setUp()
            let field = newWindow(58, 13, 330, 500, proc: 1)
            #expect(together(published()) == nil, "a game's one window stays rootless")
            for l in [5, 135, 260] { _ = newWindow(25, l, 47, l + 120, proc: 2) }
            #expect(together(published()) == "its windows belong together at the places it gives them")
            #expect(whole(published()) == nil, "not on a host that can place them")
            tb_DisposeWindow(field)

            setUp()
            _ = newWindow(40, 10, 500, 600, proc: 0)
            _ = newWindow(60, 620, 300, 700, proc: 1985)
            let items = tb_NewHandle(2, false, true)
            wr16(rd32(items), 0xFFFF)
            _ = tb_NewDialog(0, rect(100, 100, 200, 400), 0, 1, 1, 0xFFFF_FFFF, 0, 0, items)
            #expect(together(published()) == nil, "a document, a palette and a modal dialog stay rootless")
        }

        /// A window that windows in front cover all of on the Mac screen is
        /// flagged so (StuntCopter's two dialogs, shown behind its game
        /// window, which a host placing windows apart showed as blank
        /// windows of their own); one partly showing is not, and a covered
        /// window without a title bar does not count as one placed.
        @Test func windowsCoveredAllOver() {
            setUp()
            let game = newWindow(20, 0, 346, 514, proc: 2)
            let behind = tb_NewWindow(0, rect(60, 40, 300, 400), tb_NewPtr(2, false, true), 1, 1, 0, 0, 0)
            let peeking = tb_NewWindow(0, rect(300, 300, 400, 600), tb_NewPtr(2, false, true), 1, 0, 0, 0, 0)
            let list = published()
            let covered = UInt8(MACHINE_WINDOW_COVERED)
            #expect(flags(behind, in: list).map { $0 & covered != 0 } == true)
            #expect(flags(game, in: list).map { $0 & covered == 0 } == true)
            #expect(flags(peeking, in: list).map { $0 & covered == 0 } == true)
            #expect(together(list) == nil, "the game's window and one no one sees")
            tb_MoveWindow(behind, 600, 400, 0)
            #expect(flags(behind, in: published()).map { $0 & covered == 0 } == true, "moved out from under it")
            #expect(together(published()) != nil)
        }

        /// Modal dialogs, alerts, movable modals and floating windows are
        /// marked to be kept in front of the window behind them (the GTK
        /// host makes them transient for it, so the desktop cannot put
        /// Greg's Browser's About box behind its browser window); document
        /// windows and windows without title bars are not.  The dialogs are
        /// modal too (the GTK host's modal hint on Wayland, so that mutter
        /// gives the About box the focus); a palette is not.
        @Test func dialogsAndFloatingWindowsAreKeptInFront() {
            setUp()
            let inFront = UInt8(MACHINE_WINDOW_IN_FRONT)
            let modalFlag = UInt8(MACHINE_WINDOW_MODAL)
            let doc = newWindow(40, 10, 500, 600, proc: 0)
            let plain = newWindow(40, 610, 100, 700, proc: 2)
            let palette = newWindow(60, 620, 300, 700, proc: 1985)
            let items = tb_NewHandle(2, false, true)
            wr16(rd32(items), 0xFFFF)
            let modal = tb_NewDialog(0, rect(100, 100, 200, 400), 0, 1, 1, 0xFFFF_FFFF, 0, 0, items)
            let items2 = tb_NewHandle(2, false, true)
            wr16(rd32(items2), 0xFFFF)
            let movable = tb_NewDialog(0, rect(220, 100, 300, 400), tb_NewPtr(2, false, true), 1, 5, 0xFFFF_FFFF, 0, 0,
                                       items2)
            let list = published()
            #expect(flags(doc, in: list).map { $0 & inFront } == 0)
            #expect(flags(plain, in: list).map { $0 & inFront } == 0)
            #expect(flags(palette, in: list).map { $0 & inFront } == inFront)
            #expect(flags(modal, in: list).map { $0 & inFront } == inFront)
            #expect(flags(movable, in: list).map { $0 & inFront } == inFront)
            #expect(flags(modal, in: list).map { $0 & modalFlag } == modalFlag)
            #expect(flags(movable, in: list).map { $0 & modalFlag } == modalFlag)
            #expect(flags(palette, in: list).map { $0 & modalFlag } == 0)
            #expect(flags(doc, in: list).map { $0 & modalFlag } == 0)
        }

        /// The decisions from lists a host might be given, without a machine.
        @Test func decisionsFromLists() {
            setUp()
            func w(_ t: Int16, _ l: Int16, _ b: Int16, _ r: Int16, _ f: Int32 = 0) -> machine_window {
                var m = machine_window()
                (m.top, m.left, m.bottom, m.right, m.flags) = (t, l, b, r, UInt8(f))
                return m
            }
            #expect(whole([w(0, 0, 768, 1024)]) == "it opens a window covering the screen")
            #expect(whole([w(-20, -1, 800, 1100)]) == "it opens a window covering the screen")
            #expect(whole([w(20, 0, 768, 1024), w(0, 0, 700, 1024)]) == nil)
            #expect(whole([]) == nil)
            let placed = Int32(MACHINE_WINDOW_PLACED)
            #expect(together([w(10, 10, 50, 50, placed)]) == nil)
            #expect(together([w(10, 10, 50, 50, placed), w(10, 60, 50, 90, placed)]) != nil)
            #expect(together([w(10, 10, 50, 50, placed), w(10, 60, 50, 90, Int32(MACHINE_WINDOW_NATIVE))]) == nil)
        }
    }
}
