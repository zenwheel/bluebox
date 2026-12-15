import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// A contextual menu chosen with the mouse in a window: the host's
    /// mouse events (machine_post_mouse, as the window's views post them,
    /// and machine_post_mouse_secondary for the right button) arriving on
    /// the host's thread while ContextualMenuSelect tracks them, a person's
    /// timing.  The clicks that work the menu are the menu's: none of them
    /// reaches the program under it afterwards (Mac OS 8.1's Finder took
    /// the click that chose Touch as a click on the desktop).
    @Suite(.serialized, .timeLimit(.minutes(1))) struct ContextualClicks {
        static let mouseEvents: Int16 = 0x0006 // mDownMask | mUpMask
        static let controlKey: UInt16 = 0x1000

        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        /// The Contextual Menu Manager with a person at the mouse; `steps`
        /// are posted on another thread, each after its delay in seconds.
        func withHost(_ steps: [(Double, () -> Void)], _ body: () -> Void) {
            launchTestApp()
            _ = initToolbox()
            _ = tb_InitContextualMenus()
            tb_FlushEvents(-1, 0)
            machine_attach_host(true)
            defer { machine_attach_host(false) }
            let done = DispatchSemaphore(value: 0), returned = DispatchSemaphore(value: 0)
            nonisolated(unsafe) let timeline = steps
            nonisolated(unsafe) var stuck = false
            Thread.detachNewThread {
                for (delay, step) in timeline {
                    Thread.sleep(forTimeInterval: delay)
                    step()
                }
                // A menu still up well after the last step waits for a
                // person who is not there: a key and a release end it, so
                // the test fails rather than hangs.
                if returned.wait(timeout: .now() + 10) == .timedOut {
                    stuck = true
                    machine_post_key(0x1B, 0x35, 0, 1, 0)
                    machine_post_key(0x1B, 0x35, 0, 0, 0)
                    machine_post_mouse(400, 300, 0)
                }
                done.signal()
            }
            body()
            returned.signal()
            done.wait()
            #expect(!stuck, "the menu was still up 10 seconds after the last of the mouse's steps")
        }

        /// The press the program takes from the queue and pops its menu up
        /// for; its modifiers.
        func takePress() -> UInt16 {
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_GetOSEvent(0x0002, ev))
            #expect(tb_IsShowContextualMenuClick(ev) != 0)
            return rd16(ev + UInt32(EventRecord_modifiers_off))
        }

        func noMouseEventsLeft() -> Bool {
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            return !tb_OSEventAvail(Self.mouseEvents, ev)
        }

        func select(_ m: UInt32) -> (Int32, UInt16) {
            let type = tb_NewPtr(4, false, true), id = tb_NewPtr(2, false, true), item = tb_NewPtr(2, false, true)
            let r = tb_ContextualMenuSelect(m, 100 << 16 | 100, 0, 0, 0, 0, type, id, item)
            return (r, rd16(item))
        }

        func menu(_ id: Int16) -> UInt32 {
            let m = tb_NewMenu(id, pstr("Ctx"))
            tb_AppendMenu(m, pstr("Cut;Copy;Paste"))
            return m
        }

        /// Control-click let go of at once: the menu stays up; the next
        /// click, pressed on Copy and let go of on Paste, chooses Paste, and
        /// neither click's events are left for the program.
        @Test func aClickLeavesItOpenAndTheNextChooses() {
            var result: (Int32, UInt16) = (0, 0)
            withHost([
                (0.05, { machine_post_mouse(100, 100, 0); machine_post_key(-1, 0x3B, 0, 0, 0) }),
                (0.30, { machine_post_mouse(110, 100 + 16 + 8, -1) }),
                (0.10, { machine_post_mouse(110, 100 + 16 + 8, 1) }),
                (0.10, { machine_post_mouse(110, 100 + 32 + 8, -1) }),
                (0.10, { machine_post_mouse(110, 100 + 32 + 8, 0) }),
            ]) {
                machine_post_key(-1, 0x3B, UInt32(Self.controlKey), 1, 0)
                machine_post_mouse(100, 100, 1)
                _ = takePress()
                result = select(menu(310))
            }
            #expect(result.0 == 0 && result.1 == 3)
            #expect(noMouseEventsLeft())
        }

        /// Pressed, held still past half a second and let go of where it
        /// was pressed: nothing chosen (the menu opens a pixel below and
        /// right of the click, as Mac OS 8's did; with its corner under
        /// the mouse the first item was chosen).
        @Test func aLongPressLetGoOfWhereItWasChoosesNothing() {
            var result: (Int32, UInt16) = (0, 0)
            withHost([
                (0.70, { machine_post_mouse(100, 100, 0) }),
            ]) {
                machine_post_key(-1, 0x3B, UInt32(Self.controlKey), 1, 0)
                machine_post_mouse(100, 100, 1)
                machine_post_key(-1, 0x3B, 0, 0, 0)
                _ = takePress()
                result = select(menu(319))
            }
            #expect(result.0 == -128 && result.1 == 0)
            #expect(noMouseEventsLeft())
        }

        /// A quick click on an item of the open menu chooses it.
        @Test func aQuickClickOnAnItemChooses() {
            var result: (Int32, UInt16) = (0, 0)
            withHost([
                (0.05, { machine_post_mouse(100, 100, 0) }),
                (0.30, { machine_post_mouse(110, 100 + 16 + 8, 1); machine_post_mouse(110, 100 + 16 + 8, 0) }),
            ]) {
                machine_post_key(-1, 0x3B, UInt32(Self.controlKey), 1, 0)
                machine_post_mouse(100, 100, 1)
                machine_post_key(-1, 0x3B, 0, 0, 0)
                _ = takePress()
                result = select(menu(311))
            }
            #expect(result.0 == 0 && result.1 == 2)
            #expect(noMouseEventsLeft())
        }

        /// Pressed, dragged to an item and let go of quickly: chosen, not
        /// left open (the menu stays only for a click let go of where it was).
        @Test func aQuickDragChooses() {
            var result: (Int32, UInt16) = (0, 0)
            withHost([
                (0.05, { machine_post_mouse(110, 100 + 16 + 8, -1) }),
                (0.05, { machine_post_mouse(110, 100 + 16 + 8, 0) }),
            ]) {
                machine_post_key(-1, 0x3B, UInt32(Self.controlKey), 1, 0)
                machine_post_mouse(100, 100, 1)
                machine_post_key(-1, 0x3B, 0, 0, 0)
                _ = takePress()
                result = select(menu(312))
            }
            #expect(result.0 == 0 && result.1 == 2)
            #expect(noMouseEventsLeft())
        }

        /// The open menu cancelled by a click outside it: nothing chosen,
        /// and the click does not reach what is under it.
        @Test func aClickOutsideCancels() {
            var result: (Int32, UInt16) = (0, 0)
            withHost([
                (0.05, { machine_post_mouse(100, 100, 0) }),
                (0.30, { machine_post_mouse(400, 300, 1) }),
                (0.05, { machine_post_mouse(400, 300, 0) }),
            ]) {
                machine_post_key(-1, 0x3B, UInt32(Self.controlKey), 1, 0)
                machine_post_mouse(100, 100, 1)
                machine_post_key(-1, 0x3B, 0, 0, 0)
                _ = takePress()
                result = select(menu(313))
            }
            #expect(result.0 == -128 && result.1 == 0)
            #expect(noMouseEventsLeft())
        }

        /// The secondary button is a Control-click: its press a mouseDown
        /// with Control, the Control key down in the KeyMap while it is
        /// held; held, dragged and let go of on Copy, it chooses Copy, its
        /// release is the menu's, and Control is up again after.
        @Test func aRightClickIsAControlClick() {
            var result: (Int32, UInt16) = (0, 0)
            var mods: UInt16 = 0
            var keysHeld: UInt8 = 0
            withHost([
                (0.05, { machine_post_mouse_secondary(110, 100 + 16 + 8, -1) }),
                (0.60, { machine_post_mouse_secondary(110, 100 + 16 + 8, 0) }),
            ]) {
                machine_post_mouse_secondary(100, 100, 1)
                mods = takePress()
                let keys = tb_NewPtr(16, false, true)
                tb_GetKeys(keys)
                keysHeld = rd8(keys + 0x3B / 8)
                result = select(menu(314))
            }
            #expect(mods & Self.controlKey != 0 && mods & 0x80 == 0) // Control, the button down
            #expect(keysHeld & (1 << (0x3B % 8)) != 0)
            #expect(result.0 == 0 && result.1 == 2)
            #expect(noMouseEventsLeft())
            #expect(ev_modifiers() & Self.controlKey == 0)
            let keys = tb_NewPtr(16, false, true)
            tb_GetKeys(keys)
            #expect(rd8(keys + 0x3B / 8) & (1 << (0x3B % 8)) == 0)
        }

        /// A right-click let go of at once leaves the menu up as a
        /// Control-click does; a right-click on an item chooses it.
        @Test func aRightClickOnTheOpenMenuChooses() {
            var result: (Int32, UInt16) = (0, 0)
            withHost([
                (0.05, { machine_post_mouse_secondary(100, 100, 0) }),
                (0.30, { machine_post_mouse_secondary(110, 100 + 32 + 8, 1) }),
                (0.05, { machine_post_mouse_secondary(110, 100 + 32 + 8, 0) }),
            ]) {
                machine_post_mouse_secondary(100, 100, 1)
                _ = takePress()
                result = select(menu(315))
            }
            #expect(result.0 == 0 && result.1 == 3)
            #expect(noMouseEventsLeft())
            #expect(ev_modifiers() & Self.controlKey == 0)
        }

        /// A right-click where no contextual menu comes up (a program that
        /// has none takes it as a Control-click): its release is an
        /// ordinary mouseUp, Control in it, and nothing is left held.
        @Test func aRightClicksReleaseReachesTheProgram() {
            launchTestApp()
            _ = initToolbox()
            tb_FlushEvents(-1, 0)
            machine_attach_host(true)
            defer { machine_attach_host(false) }
            machine_post_mouse_secondary(50, 60, 1)
            machine_post_mouse_secondary(50, 60, 0)
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_GetOSEvent(0x0002, ev) && rd16(ev + UInt32(EventRecord_modifiers_off)) & Self.controlKey != 0)
            #expect(tb_GetOSEvent(0x0004, ev) && rd16(ev + UInt32(EventRecord_modifiers_off)) & Self.controlKey != 0)
            #expect(noMouseEventsLeft())
            #expect(ev_modifiers() & Self.controlKey == 0)
            // A left press while the right button is held changes nothing.
            machine_post_mouse_secondary(50, 60, 1)
            machine_post_mouse(50, 60, 1)
            machine_post_mouse_secondary(50, 60, 0)
            #expect(tb_GetOSEvent(0x0002, ev) && tb_GetOSEvent(0x0004, ev))
            #expect(noMouseEventsLeft())
        }
    }
}
