import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    /// The menu walker (--walk-menus) with synthesized programs that have
    /// no menu bar of their own.
    @Suite(.serialized) struct MenuWalk {
        /// A one-segment application of the given code, launched.
        func launch(_ code: [UInt8]) throws -> URL {
            bootMachine()
            let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0)) // entry 0: seg 1, offset 0
            let code0 = cat(be32(40), be32(256), be32(8), be32(32), jt)
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: cat(be16(0), be16(1), code)),
            ])
            let dir = tempDir()
            let path = dir.appendingPathComponent("NoMenus").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))
            #expect(machine_launch(path, &err, err.count))
            return dir
        }

        /// A title that waits for a click by polling Button (ANSI Vision's)
        /// sees the walk's click and goes on.
        @Test func aTitlePollingButtonSeesTheClick() throws {
            let dir = try launch(cat(
                be16(0x554F),                 // loop: SUBQ #2,SP
                be16(0xA974),                 // _Button
                be16(0x4A1F),                 // TST.B (SP)+
                be16(0x67FA),                 // BEQ loop
                be16(0xA9F4)))                // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// An animation that waits for the button in low memory, making no
        /// event call, is given a turn after half a minute of the machine's
        /// time, which its drawing moves on faster than its instructions do
        /// (FarOut!'s About box, an inverse table each frame): here 32 ms
        /// a frame of seven instructions, so the walk's turns, and its click,
        /// come long before the 300 million instructions that would give
        /// each one otherwise.
        @Test func aButtonWaitDrawingOnIsGivenATurnByTheClock() throws {
            let dir = try launch(cat(
                be16(0x2F2D), be16(0xFFC0),   // loop: MOVE.L ctab(A5),-(SP)
                be16(0x2F2D), be16(0xFFBC),   // MOVE.L itab(A5),-(SP)
                be16(0x3F3C), be16(5),        // MOVE.W #5,-(SP)
                be16(0xAA39),                 // _MakeITable
                be16(0x526D), be16(0xFFD0),   // ADDQ.W #1,frames(A5)
                be16(0x4A38), be16(0x0172),   // TST.B MBState
                be16(0x6BE8),                 // BMI loop (the button up)
                be16(0xA9F4)))                // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            let a5 = rd32(UInt32(LM_CurrentA5))
            wr32(a5 - 0x40, tb_GetCTable(8))
            wr32(a5 - 0x44, tb_NewHandle(6, false, true))
            wr16(a5 - 0x30, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            defer { machine_script_clear() } // the click's release, still to come, is not the next test's
            #expect(machine_run(200_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.icount < 10_000_000) // turns by the clock, a few hundred thousand
        }

        /// Asleep in WaitNextEvent, a program wakes at the walk's next step
        /// (input, as a user's would be) rather than at the end of a long
        /// sleep, so the walk's steps come as often whatever it asks.
        @Test func aLongSleepEndsAtTheWalksNextStep() throws {
            let dir = try launch(cat(be16(0xA9F4))) // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            tb_FlushEvents(-1, 0)
            machine_set_instruction_limit(0) // no limit left by an earlier run to stop the clock
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            for _ in 0..<3 {
                let before = g_cpu!.pointee.icount
                _ = tb_WaitNextEvent(0, ev, 300, 0) // five seconds
                let slept = g_cpu!.pointee.icount - before
                #expect(slept > 2_900_000 && slept < 3_100_000) // a step: 0.3 s at 100 ns an instruction
            }
        }

        /// The wait for a headless alert's answer (its default button) is
        /// no walk step: the window behind it (a dialog the program is
        /// between ModalDialog calls in, Moose Frazer's) is not the
        /// program's to take input from then.
        @Test func anAlertsAnswerTakesNoWalkStep() throws {
            let dir = try launch(cat(be16(0xA9F4))) // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = dialog([50, 50, 150, 250])
            tb_FlushEvents(-1, 0)
            machine_set_instruction_limit(0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            machine_idle_answered()
            #expect(tb_EventAvail(8, ev) == 0) // no key for the dialog behind
            machine_idle()
            #expect(tb_EventAvail(8, ev) != 0) // the walk's Return, its first step
        }

        /// A program peeking at the same event again and again, leaving it
        /// in the queue while it waits for others (Co-motion's start, its
        /// 'oapp' pending), gives the walk its turn as an empty poll does.
        @Test func aPeekAtAnEventLeftThereTakesAWalkStep() throws {
            let dir = try launch(cat(be16(0xA9F4))) // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = dialog([50, 50, 150, 250])
            tb_FlushEvents(-1, 0)
            machine_set_instruction_limit(0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_PostEvent(15, 0x6F61_7070) == 0) // app4Evt, left there
            #expect(tb_EventAvail(Int16(bitPattern: 0x8000), ev) != 0) // seen first
            #expect(tb_EventAvail(Int16(bitPattern: 0x8000), ev) != 0) // the same again: a step
            machine_set_menu_walk(false) // (an empty poll below would be one too)
            #expect(tb_EventAvail(8, ev) != 0) // the walk's Return
            tb_FlushEvents(-1, 0)
        }

        /// A null event a program's GetNextEvent patch gives WaitNextEvent
        /// as an event, call after call (BeSpecific's), is a turn for the
        /// walk as no event is.
        @Test func aPatchsNullEventTakesAWalkStep() throws {
            let dir = try launch(cat(be16(0xA9F4))) // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = dialog([50, 50, 150, 250])
            tb_FlushEvents(-1, 0)
            machine_set_instruction_limit(0)
            let patch: [UInt16] = [
                0x206F, 0x0004, // MOVEA.L 4(SP),A0: the event record
                0x4250,         // CLR.W (A0): a null event
                0x1F7C, 0x0001, 0x000A, // MOVE.B #1,10(SP): "an event"
                0x205F,         // MOVEA.L (SP)+,A0
                0x5C4F,         // ADDQ.W #6,SP
                0x4ED0,         // JMP (A0)
            ]
            let code = tb_NewPtr(Int32(patch.count * 2), true, false)
            for (i, w) in patch.enumerated() { wr16(code + UInt32(i * 2), w) }
            let slot = UInt32(TB_TRAP_TABLE) + 0x170 * 4
            let was = rd32(slot)
            wr32(slot, code)
            defer { wr32(slot, was) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_WaitNextEvent(-1, ev, 0, 0) != 0 && rd16(ev) == 0)
            machine_set_menu_walk(false)
            wr32(slot, was)
            #expect(tb_EventAvail(8, ev) != 0) // the walk's Return
            tb_FlushEvents(-1, 0)
        }

        /// A scripted snapshot is no input: a program asleep in
        /// WaitNextEvent sleeps on past it, its clock going no further
        /// than the sleep asked for, so the snapshot shows what the program
        /// drew by then; a key after it ends the sleep there.  A program
        /// polling (GetNextEvent, SmallTalk's one poll before it loads its
        /// Prelude) has its clock moved on by the call alone.
        @Test func aSnapshotDoesNotPullTheClock() throws {
            let dir = try launch(cat(be16(0xA9F4))) // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            machine_set_instruction_limit(0)
            let png = dir.appendingPathComponent("snap.png").path
            let now = g_cpu!.pointee.icount
            while events_script_next_at() != 0 { events_script_pump(events_script_next_at()) } // none left over
            machine_script_add_snap(now + 5_000_000, png)
            #expect(events_script_next_at() == 0)
            machine_idle_for(20) // a third of a second: 3.3 million instructions
            #expect(g_cpu!.pointee.icount < now + 5_000_000)
            #expect(!FileManager.default.fileExists(atPath: png))
            machine_script_add(now + 9_000_000, 0, 0x61, 0, 0) // "a"
            #expect(events_script_next_at() == now + 9_000_000)
            let polled = g_cpu!.pointee.icount
            machine_idle()
            #expect(g_cpu!.pointee.icount < polled + 10_000) // no sleep: the next key doesn't pull the clock
            machine_idle_for(60)
            #expect(g_cpu!.pointee.icount == now + 9_000_000)
            #expect(FileManager.default.fileExists(atPath: png)) // taken on the way
            tb_FlushEvents(-1, 0)
        }

        /// A program that only puts up alert after alert is still walked:
        /// after a hundred answers in a row the walk's steps come again
        /// (MacTools Deluxe's Secure).
        @Test func alertAfterAlertIsStillWalked() throws {
            let dir = try launch(cat(be16(0xA9F4))) // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = dialog([50, 50, 150, 250])
            tb_FlushEvents(-1, 0)
            machine_set_instruction_limit(0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            for _ in 0..<50 { machine_idle_answered() }
            #expect(walker_next_in() == 0) // a step due, not taken
            for _ in 0..<100 { machine_idle_answered() }
            #expect(walker_next_in() > 0) // taken
        }

        /// A program whose mouse region never takes in the mouse gets only
        /// mouse-moved events from WaitNextEvent, never a null one: the
        /// walk takes its steps at them all the same (Control Commander's,
        /// its arrow's region left as it was with the mouse over its text).
        @Test func mouseMovedEventsGiveTheWalkItsSteps() throws {
            let dir = try launch(cat(be16(0xA9F4))) // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_FlushEvents(-1, 0)
            machine_post_mouse(200, 150, -1)
            tb_FlushEvents(-1, 0)
            machine_set_instruction_limit(0)
            let rgn = tb_NewRgn()
            tb_RectRgn(rgn, rect([10, 10, 20, 20])) // far from the mouse
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_WaitNextEvent(0, ev, 0, 0) == 0) // no run of them left from before
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(walker_next_in() == 0) // a step due
            for _ in 0..<49 {
                #expect(tb_WaitNextEvent(-1, ev, 30, rgn) != 0)
                #expect(rd16(ev) == 15 && rd32(ev + 2) >> 24 == 0xFA) // mouse-moved
            }
            #expect(walker_next_in() == 0) // not yet: a few are no spin
            #expect(tb_WaitNextEvent(-1, ev, 30, rgn) != 0)
            #expect(walker_next_in() > 0) // the step taken
            tb_FlushEvents(-1, 0)
        }

        /// A mouse-moved event now and then, between null events, is the
        /// program's to answer: the walk takes no step at it (Black Night,
        /// whose walk a step there changed), only at the null events.
        @Test func aMouseMovedEventNowAndThenTakesNoStep() throws {
            let dir = try launch(cat(be16(0xA9F4))) // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_FlushEvents(-1, 0)
            machine_post_mouse(200, 150, -1)
            tb_FlushEvents(-1, 0)
            machine_set_instruction_limit(0)
            let away = tb_NewRgn(), under = tb_NewRgn()
            tb_RectRgn(away, rect([10, 10, 20, 20]))
            tb_RectRgn(under, rect([140, 190, 160, 210])) // the mouse in it
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_WaitNextEvent(0, ev, 0, under) == 0) // no run of them left from before
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            for _ in 0..<60 {
                #expect(walker_next_in() == 0) // a step due, not taken
                #expect(tb_WaitNextEvent(-1, ev, 0, away) != 0) // mouse-moved
                #expect(walker_next_in() == 0)
                #expect(tb_WaitNextEvent(0, ev, 0, under) == 0) // a null event
                if walker_next_in() > 0 { break } // taken there
            }
            #expect(walker_next_in() > 0)
            tb_FlushEvents(-1, 0)
        }

        /// A rect in guest memory.
        func rect(_ v: [Int]) -> UInt32 {
            let r = tb_NewPtr(8, false, true)
            for (i, x) in v.enumerated() { wr16(r + UInt32(i * 2), UInt16(x)) }
            return r
        }

        /// A dialog in front with no items.
        func dialog(_ r: [Int]) -> UInt32 {
            let items = tb_NewHandle(2, false, true)
            wr16(rd32(items), 0xFFFF) // no items
            return tb_NewDialog(0, rect(r), tb_NewPtr(2, false, true), 1, 0, 0xFFFF_FFFF, 0, 0, items)
        }

        /// A program waiting in GetNextEvent for ever.
        let waiting = cat(
            be16(0x4267),                 // loop: CLR.W -(SP)
            be16(0x3F3C), be16(0xFFFF),   // MOVE.W #everyEvent,-(SP)
            be16(0x486D), be16(0xFFE0),   // PEA event(A5)
            be16(0xA970),                 // _GetNextEvent
            be16(0x544F),                 // ADDQ #2,SP
            be16(0x60F0))                 // BRA loop

        /// A modeless dialog with no items at the start, after another
        /// walked past (a splash), is walked past too, as a program's
        /// palettes or its licence are (Fusion's, Terrain Builder's): only
        /// a modal one that stays ends the walk "stuck in a dialog".
        @Test func aModelessDialogAfterASplashIsWalkedPast() throws {
            let dir = try launch(waiting)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = dialog([50, 50, 150, 250])
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(25_000_000) != RUN_HALTED) // the splash walked past
            _ = dialog([60, 60, 200, 300])
            #expect(machine_run(1_000_000_000) == RUN_HALTED) // its screen walked too
            #expect(String(cString: machine_halt_reason()).hasPrefix("menu walk found no menu bar"))
        }

        /// A program that quits at a click on a button of its window
        /// (window(A5)), an active one.
        let untilAButton = cat(
            be16(0x4267),                 // loop: CLR.W -(SP)
            be16(0x3F3C), be16(2),        // MOVE.W #mDownMask,-(SP)
            be16(0x486D), be16(0xFFE0),   // PEA event(A5)
            be16(0xA970),                 // _GetNextEvent
            be16(0x4A1F),                 // TST.B (SP)+
            be16(0x67F0),                 // BEQ loop
            be16(0x486D), be16(0xFFEA),   // PEA event.where(A5)
            be16(0xA871),                 // _GlobalToLocal
            be16(0x554F),                 // SUBQ #2,SP
            be16(0x2F2D), be16(0xFFEA),   // MOVE.L event.where(A5),-(SP)
            be16(0x2F2D), be16(0xFFF8),   // MOVE.L window(A5),-(SP)
            be16(0x486D), be16(0xFFFC),   // PEA control(A5)
            be16(0xA96C),                 // _FindControl
            be16(0x301F),                 // MOVE.W (SP)+,D0
            be16(0x67D6),                 // BEQ loop: a click beside the button
            be16(0xA9F4))                 // _ExitToShell

        /// A Pascal string in guest memory.
        func title(_ t: String) -> UInt32 {
            let p = tb_NewPtr(32, false, true)
            wr8(p, UInt8(t.utf8.count))
            for (i, b) in t.utf8.enumerated() { wr8(p + 1 + UInt32(i), b) }
            return p
        }

        /// A program that is one window of buttons, with no menu bar
        /// (Disinfectant 1.6): the walk presses its button, which here
        /// ends the program.
        @Test func aWindowOfButtonsHasThemPressed() throws {
            let dir = try launch(untilAButton)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            let title = tb_NewPtr(8, false, true)
            for (i, b) in [3, 0x47, 0x6F, 0x21].enumerated() { wr8(title + UInt32(i), UInt8(b)) } // "Go!"
            let w = tb_NewWindow(0, rect([50, 50, 150, 250]), title, 1, 1, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            _ = tb_NewControl(w, rect([10, 10, 30, 80]), title, 1, 0, 0, 1, 0, 0)
            wr32(rd32(UInt32(LM_CurrentA5)) - 8, w)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// A button or item that reboots (Citgo's "ReBoot") is passed over
        /// as Restart is: the program here would end at it.
        @Test func aRebootIsPassedOver() throws {
            let dir = try launch(untilAButton)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            let w = tb_NewWindow(0, rect([50, 50, 150, 250]), title("Citgo"), 1, 1, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            _ = tb_NewControl(w, rect([10, 10, 30, 80]), title("ReBoot"), 1, 0, 0, 1, 0, 0)
            wr32(rd32(UInt32(LM_CurrentA5)) - 8, w)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(4_000_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) != "ExitToShell")
        }

        /// A program that quits at a click inside the rect at rect(A5) of
        /// its window, the current port.
        let untilAPicture = cat(
            be16(0x4267),                 // loop: CLR.W -(SP)
            be16(0x3F3C), be16(2),        // MOVE.W #mDownMask,-(SP)
            be16(0x486D), be16(0xFFE0),   // PEA event(A5)
            be16(0xA970),                 // _GetNextEvent
            be16(0x4A1F),                 // TST.B (SP)+
            be16(0x67F0),                 // BEQ loop
            be16(0x486D), be16(0xFFEA),   // PEA event.where(A5)
            be16(0xA871),                 // _GlobalToLocal
            be16(0x554F),                 // SUBQ #2,SP
            be16(0x2F2D), be16(0xFFEA),   // MOVE.L event.where(A5),-(SP)
            be16(0x486D), be16(0xFFD0),   // PEA rect(A5)
            be16(0xA8AD),                 // _PtInRect
            be16(0x4A1F),                 // TST.B (SP)+
            be16(0x67DA),                 // BEQ loop: a click beside it
            be16(0xA9F4))                 // _ExitToShell

        /// A window with no menu bar whose buttons are pictures it draws
        /// (copied from off screen, AutoEye's "Manual" and "Automatic"):
        /// the walk clicks them, not its background.
        @Test func aWindowOfPicturesHasThemClicked() throws {
            let dir = try launch(untilAPicture)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            let w = tb_NewWindow(0, rect([50, 50, 250, 450]), 0, 1, 1, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            let bits = tb_NewPtr(14, false, true)
            wr32(bits, tb_NewPtr(64 * 200, false, true))
            wr16(bits + 4, 64)
            gmemcpy(bits + 6, rect([0, 0, 200, 400]), 8)
            // The background, then the picture button.
            tb_CopyBits(bits, w + 2, rect([0, 0, 200, 400]), rect([0, 0, 200, 400]), 0, 0)
            let button = rect([150, 300, 180, 380])
            tb_CopyBits(bits, w + 2, rect([0, 0, 30, 80]), button, 0, 0)
            gmemcpy(rd32(UInt32(LM_CurrentA5)) - 48, button, 8)
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// A sprite moving across a window with no menu bar, round and
        /// round (Aspirin's), is one picture, not a new one at each frame
        /// clicked in turn for ever: the walk ends.
        @Test func aMovingSpriteIsOnePicture() throws {
            let dir = try launch(cat(
                be16(0x4267),                 // loop: CLR.W -(SP)
                be16(0x3F3C), be16(0xFFFF),   // MOVE.W #everyEvent,-(SP)
                be16(0x486D), be16(0xFFE0),   // PEA event(A5)
                be16(0xA970),                 // _GetNextEvent
                be16(0x548F),                 // ADDQ.L #2,SP
                be16(0x2F2D), be16(0xFFC4),   // MOVE.L srcBits(A5),-(SP)
                be16(0x2F2D), be16(0xFFC0),   // MOVE.L dstBits(A5),-(SP)
                be16(0x486D), be16(0xFFC8),   // PEA srcRect(A5)
                be16(0x486D), be16(0xFFD0),   // PEA dstRect(A5)
                be16(0x4267),                 // CLR.W -(SP): srcCopy
                be16(0x42A7),                 // CLR.L -(SP): no mask
                be16(0xA8EC),                 // _CopyBits
                be16(0x546D), be16(0xFFD2),   // ADDQ.W #2,dstRect.left(A5)
                be16(0x546D), be16(0xFFD6),   // ADDQ.W #2,dstRect.right(A5)
                be16(0x0C6D), be16(300), be16(0xFFD2), // CMPI.W #300,dstRect.left(A5)
                be16(0x6DCC),                 // BLT loop
                be16(0x046D), be16(280), be16(0xFFD2), // SUBI.W #280,dstRect.left(A5): round again
                be16(0x046D), be16(280), be16(0xFFD6), // SUBI.W #280,dstRect.right(A5)
                be16(0x60BE)))                // BRA loop
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            let w = tb_NewWindow(0, rect([50, 50, 250, 450]), 0, 1, 1, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            let bits = tb_NewPtr(14, false, true)
            wr32(bits, tb_NewPtr(64 * 200, false, true))
            wr16(bits + 4, 64)
            gmemcpy(bits + 6, rect([0, 0, 200, 400]), 8)
            let a5 = rd32(UInt32(LM_CurrentA5))
            wr32(a5 - 60, bits)
            wr32(a5 - 64, w + 2)
            gmemcpy(a5 - 56, rect([0, 0, 30, 40]), 8)
            gmemcpy(a5 - 48, rect([100, 20, 130, 60]), 8)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(3_000_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()).contains("menu walk finished"))
        }

        /// At the start a window's Cancel is passed over, as it may quit,
        /// but not when the window has a Quit button of its own, dimmed or
        /// not (HDBackup's while it asks for a disk): Cancel is pressed.
        @Test func cancelBesideAQuitIsPressed() throws {
            let dir = try launch(untilAButton)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            let w = tb_NewWindow(0, rect([50, 50, 150, 250]), title("Backup"), 1, 1, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            _ = tb_NewControl(w, rect([10, 10, 30, 80]), title("Cancel"), 1, 0, 0, 1, 0, 0)
            let quit = tb_NewControl(w, rect([40, 10, 60, 80]), title("Quit"), 1, 0, 0, 1, 0, 0)
            tb_HiliteControl(quit, 255) // dimmed
            wr32(rd32(UInt32(LM_CurrentA5)) - 8, w)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// A program with nothing on the screen yet is given half a
        /// minute from its start (MegaSeg's launch takes more than its
        /// nudging) before the walk ends "no menu bar or window".
        @Test func aSlowStartIsWaitedFor() throws {
            let dir = try launch(waiting)
            defer { try? FileManager.default.removeItem(at: dir) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(200_000_000) != RUN_HALTED) // 20 s
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()).hasPrefix("menu walk found no menu bar or window"))
        }

        /// While a program is given time to start it is nudged again: one
        /// that wants more keys than a round of nudging gives (a game's
        /// title screens one after another, Nanosaur 1.1.7's) gets them.
        @Test func moreKeysComeWhileWaiting() throws {
            let dir = try launch(cat(
                be16(0x7E14),                 // MOVEQ #20,D7
                be16(0x4267),                 // loop: CLR.W -(SP)
                be16(0x3F3C), be16(8),        // MOVE.W #keyDownMask,-(SP)
                be16(0x486D), be16(0xFFE0),   // PEA event(A5)
                be16(0xA970),                 // _GetNextEvent
                be16(0x4A1F),                 // TST.B (SP)+
                be16(0x67F0),                 // BEQ loop
                be16(0x5347),                 // SUBQ.W #1,D7
                be16(0x66EC),                 // BNE loop
                be16(0xA9F4)))                // _ExitToShell after 20 keys
            defer { try? FileManager.default.removeItem(at: dir) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// A modal dialog the program stays in is not a game drawing on,
        /// whatever changes on the screen (MediaPresenter's, put up again
        /// and again as it asks for a name).
        @Test func aModalDialogIsNotAGameDrawingOn() throws {
            let dir = try launch(cat(
                be16(0x487A), be16(0x000A),   // loop: PEA filter(PC)
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0x60F4),                 // BRA loop
                be16(0x0838), be16(5), be16(0x016D), // filter: BTST #5,Ticks+3
                be16(0x6708),                 // BEQ erase
                be16(0x486D), be16(0xFFD0),   // PEA box(A5)
                be16(0xA8A2),                 // _PaintRect
                be16(0x6006),                 // BRA done
                be16(0x486D), be16(0xFFD0),   // erase: PEA box(A5)
                be16(0xA8A3),                 // _EraseRect
                be16(0x205F),                 // done: MOVE.L (SP)+,A0
                be16(0x4FEF), be16(12),       // LEA 12(SP),SP
                be16(0x4257),                 // CLR.W (SP): not handled
                be16(0x4ED0)))                // JMP (A0)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = dialog([50, 50, 250, 350])
            let box = rd32(UInt32(LM_CurrentA5)) - 0x30
            for (i, v) in [0, 0, 200, 300].enumerated() { wr16(box + UInt32(i * 2), UInt16(v)) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()).hasPrefix("menu walk found no menu bar"))
        }

        /// A program drawing at the walk's keys and clicks is walked as a
        /// game even when its screen comes back to where it was between
        /// rounds of nudging (Age of Empires' main menu): its screen is
        /// looked at each step.
        @Test func aScreenAnsweringInputIsAGame() throws {
            let dir = try launch(cat(
                be16(0x4267),                 // loop: CLR.W -(SP)
                be16(0x3F3C), be16(0x000A),   // MOVE.W #mDownMask+keyDownMask,-(SP)
                be16(0x486D), be16(0xFFE0),   // PEA event(A5)
                be16(0xA970),                 // _GetNextEvent
                be16(0x4A1F),                 // TST.B (SP)+
                be16(0x67F0),                 // BEQ loop
                be16(0x486D), be16(0xFFD0),   // PEA box(A5)
                be16(0x0C6D), be16(1), be16(0xFFE0), // CMPI.W #mouseDown,event.what(A5)
                be16(0x6704),                 // BEQ erase
                be16(0xA8A2),                 // _PaintRect: a key paints the box
                be16(0x60E0),                 // BRA loop
                be16(0xA8A3),                 // erase: _EraseRect: a click erases it
                be16(0x60DC)))                // BRA loop
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            let w = tb_NewWindow(0, rect([50, 50, 250, 350]), title("Game"), 1, 1, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            let box = rd32(UInt32(LM_CurrentA5)) - 0x30
            for (i, v) in [0, 0, 100, 200].enumerated() { wr16(box + UInt32(i * 2), UInt16(v)) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "menu walk finished")
        }

        /// A program whose SIZE says it runs only in the background (a
        /// server: Syslogd) has nothing on the screen by design: its walk
        /// ends finished, not "no menu bar or window".  It is given no keys or clicks, as a Mac gives it none (Web
        /// Sharing Extension's): the program here quits at any event.
        @Test func aBackgroundOnlyProgramIsWalked() throws {
            let dir = try launch(cat(
                be16(0x4267),                 // loop: CLR.W -(SP)
                be16(0x3F3C), be16(0xFFFF),   // MOVE.W #everyEvent,-(SP)
                be16(0x486D), be16(0xFFE0),   // PEA event(A5)
                be16(0xA970),                 // _GetNextEvent
                be16(0x4A1F),                 // TST.B (SP)+
                be16(0x67F0),                 // BEQ loop
                be16(0xA9F4)))                // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            g_app_size_flags = 0x1480 // canBackground, onlyBackground, 32-bit clean
            defer { g_app_size_flags = 0 }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "menu walk finished")
        }

        /// A window's only button dimmed for now (a licence's Agree while
        /// it counts down, Terrain Builder's) is waited for and pressed
        /// once it is active.
        @Test func aDimmedButtonIsWaitedFor() throws {
            let dir = try launch(untilAButton)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            let w = tb_NewWindow(0, rect([50, 50, 150, 250]), title("Licence"), 1, 1, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            let agree = tb_NewControl(w, rect([10, 10, 30, 80]), title("Agree"), 1, 0, 0, 1, 0, 0)
            tb_HiliteControl(agree, 255) // dimmed
            wr32(rd32(UInt32(LM_CurrentA5)) - 8, w)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(350_000_000) != RUN_HALTED) // past the half minute
            tb_HiliteControl(agree, 0)
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }
        /// A dialog item list: (rectangle, type, text) each.
        func itemList(_ items: [([Int], UInt8, String)]) -> UInt32 {
            var ditl = be16(items.count - 1)
            for (r, type, text) in items {
                var b = cat(be32(0), be16(r[0]), be16(r[1]), be16(r[2]), be16(r[3]),
                            [type, UInt8(text.utf8.count)], Array(text.utf8))
                if b.count % 2 == 1 { b.append(0) }
                ditl += b
            }
            let h = tb_NewHandle(Int32(ditl.count), false, true)
            for (i, b) in ditl.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            return h
        }

        /// A dialog window of the program's own at its start, with the
        /// field it types into (a TextEdit record of its own) left empty
        /// and a complaint at Return (a dialog of the Dialog Manager's, as
        /// MediaPresenter's "You must enter your Name."), has a name typed
        /// in once it has complained: the program here ends once the field
        /// holds the name.  (It takes letters only, not the walk's other
        /// keys.)
        @Test func anEmptyFieldOfTheProgramsOwnIsFilledIn() throws {
            let dir = try launch(cat(
                be16(0x4267),                 // loop: CLR.W -(SP)
                be16(0x3F3C), be16(8),        // MOVE.W #keyDownMask,-(SP)
                be16(0x486D), be16(0xFFE0),   // PEA event(A5)
                be16(0xA970),                 // _GetNextEvent
                be16(0x4A1F),                 // TST.B (SP)+
                be16(0x67F0),                 // BEQ loop
                be16(0x0C2D), be16(13), be16(0xFFE5), // CMPI.B #13,event.message+3(A5)
                be16(0x6616),                 // BNE letter
                be16(0x2F2D), be16(0xFFF0),   // MOVE.L complaint(A5),-(SP)
                be16(0xA915),                 // _ShowWindow
                be16(0x42A7),                 // CLR.L -(SP): no filter
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0x2F2D), be16(0xFFF0),   // MOVE.L complaint(A5),-(SP)
                be16(0xA916),                 // _HideWindow
                be16(0x60D2),                 // BRA loop
                be16(0x0C2D), be16(0x41), be16(0xFFE5), // letter: CMPI.B #'A',event.message+3(A5)
                be16(0x6DCA),                 // BLT loop
                be16(0x3F2D), be16(0xFFE4),   // MOVE.W event.message+2(A5),-(SP)
                be16(0x2F2D), be16(0xFFF4),   // MOVE.L te(A5),-(SP)
                be16(0xA9DC),                 // _TEKey
                be16(0x206D), be16(0xFFF4),   // MOVEA.L te(A5),A0
                be16(0x2050),                 // MOVEA.L (A0),A0
                be16(0x0C68), be16(7), be16(60), // CMPI.W #7,teLength(A0): "BlueBox"
                be16(0x6DB2),                 // BLT loop
                be16(0xA9F4)))                // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            let w = tb_NewWindow(0, rect([100, 100, 200, 400]), title("Personalize"), 1, 1, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            let field = rect([20, 20, 36, 280])
            let te = tb_TENew(field, field)
            tb_TEActivate(te)
            let a5 = rd32(UInt32(LM_CurrentA5))
            wr32(a5 - 12, te)
            let complaint = tb_NewDialog(0, rect([150, 150, 220, 450]), title(""), 0, 1, 0xFFFF_FFFF, 0, 0,
                                         itemList([([40, 220, 60, 290], 4, "OK")]))
            wr32(a5 - 16, complaint)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// A field the program goes on without (Bolo RandomMap's, left
        /// empty for a value of its own choosing) is left empty: the
        /// program here ends at its Return, the field as it was.
        @Test func anEmptyFieldTheProgramTakesIsLeftEmpty() throws {
            let dir = try launch(cat(
                be16(0x42A7),                 // CLR.L -(SP): no filter
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0xA9F4)))                // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            let d = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([70, 200, 90, 270], 4, "OK"), ([10, 80, 26, 270], 16, "")]))
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            let kind = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), box = tb_NewPtr(8, false, true)
            tb_GetDialogItem(d, 2, kind, h, box)
            #expect(tb_GetHandleSize(rd32(h)) == 0)
        }

        /// A modal dialog at the start put up again after its OK (the
        /// program asking again) has each empty edit text item filled in
        /// with the name, Tab moving on from one to the next.
        @Test func emptyEditTextItemsAreFilledInWhenAskedAgain() throws {
            let dir = try launch(cat(
                be16(0x42A7),                 // loop: CLR.L -(SP): no filter
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0x2F2D), be16(0xFFF4),   // MOVE.L dialog(A5),-(SP)
                be16(0xA916),                 // _HideWindow
                be16(0x42A7),                 // CLR.L -(SP)
                be16(0xA975),                 // _TickCount
                be16(0x2E1F),                 // MOVE.L (SP)+,D7
                be16(0x0687), be32(60),       // ADDI.L #60,D7: a second away
                be16(0x4267),                 // wait: CLR.W -(SP)
                be16(0x3F3C), be16(0xFFFF),   // MOVE.W #everyEvent,-(SP): the walk's keys taken
                be16(0x486D), be16(0xFFE0),   // PEA event(A5)
                be16(0xA970),                 // _GetNextEvent
                be16(0x544F),                 // ADDQ #2,SP
                be16(0x42A7),                 // CLR.L -(SP)
                be16(0xA975),                 // _TickCount
                be16(0xBE9F),                 // CMP.L (SP)+,D7
                be16(0x6EEA),                 // BGT wait
                be16(0x2F2D), be16(0xFFF4),   // MOVE.L dialog(A5),-(SP)
                be16(0xA915),                 // _ShowWindow
                be16(0x60C8)))                // BRA loop
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            let d = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([70, 200, 90, 270], 4, "OK"), ([10, 80, 26, 270], 0x90, ""),
                                           ([36, 80, 52, 270], 0x90, "")])) // disabled: only OK returns
            wr32(rd32(UInt32(LM_CurrentA5)) - 12, d)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            _ = machine_run(400_000_000)
            for n in [2, 3] {
                let kind = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), box = tb_NewPtr(8, false, true)
                tb_GetDialogItem(d, Int16(n), kind, h, box)
                let text = rd32(rd32(h))
                let got = (0..<Int(tb_GetHandleSize(rd32(h)))).map { rd8(text + UInt32($0)) }
                // The last has the walk's keys after (the dialog stays up
                // here whatever its OK, and the walk ends at it).
                #expect(String(decoding: got, as: UTF8.self).hasPrefix("Blue Box"))
            }
        }

        /// A program in ModalDialog until item 2 is hit, counting the hits
        /// of any other item at flag(A5).
        let untilItem2 = cat(
            be16(0x42A7),                 // loop: CLR.L -(SP): no filter
            be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
            be16(0xA991),                 // _ModalDialog
            be16(0x0C6D), be16(2), be16(0xFFDE), // CMPI.W #2,itemHit(A5)
            be16(0x6706),                 // BEQ quit
            be16(0x526D), be16(0xFFD0),   // ADDQ.W #1,flag(A5)
            be16(0x60EA),                 // BRA loop
            be16(0xA9F4))                 // quit: _ExitToShell

        /// A program in ModalDialog for ever.
        let modalForEver = cat(
            be16(0x42A7),                 // loop: CLR.L -(SP): no filter
            be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
            be16(0xA991),                 // _ModalDialog
            be16(0x60F6))                 // BRA loop

        /// Edit text item n's text.
        func itemText(_ d: UInt32, _ n: Int16) -> String {
            let kind = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), box = tb_NewPtr(8, false, true)
            tb_GetDialogItem(d, n, kind, h, box)
            let text = rd32(rd32(h))
            return String(decoding: (0..<Int(tb_GetHandleSize(rd32(h)))).map { rd8(text + UInt32($0)) }, as: UTF8.self)
        }

        /// A nag at the start whose Return is Register (Zap'T'Balls',
        /// XTimer's) has its Not Yet clicked first, as a person would: the
        /// program here ends at Not Yet, Register never hit.
        @Test func aNagsNotYetIsClickedBeforeItsRegister() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([70, 200, 90, 290], 4, "Register"), ([70, 100, 90, 190], 4, "Not Yet"),
                                       ([10, 10, 50, 290], 0x88, "Please register this shareware.")]))
            let flag = rd32(UInt32(LM_CurrentA5)) - 0x30
            wr16(flag, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(flag) == 0)
        }

        /// A nag whose Return is its Code (Action Dome's "Not Yet" beside
        /// "Code") has its Not Yet clicked: Code asks for money too.
        @Test func aNagsNotYetIsClickedBeforeItsCode() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([70, 200, 90, 290], 4, "Code"), ([70, 100, 90, 190], 4, "Not Yet"),
                                       ([10, 10, 50, 290], 0x88, "This game is shareware.")]))
            let flag = rd32(UInt32(LM_CurrentA5)) - 0x30
            wr16(flag, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(flag) == 0)
        }

        /// A nag with nothing to go on unregistered but its Cancel
        /// (Mildew's "Enter Code", "Cancel", "Register..."), whose Return is
        /// Enter Code, has its Cancel clicked, not the keys that open the
        /// form for the code: the program here ends at Cancel.
        @Test func aNagsCancelIsClickedWhenNothingElseGoesOn() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([70, 200, 90, 290], 4, "Enter Code"), ([70, 100, 90, 190], 4, "Cancel"),
                                       ([70, 10, 90, 90], 4, "Register..."),
                                       ([10, 10, 50, 290], 0x88, "Please note that this is not a free product.")]))
            let flag = rd32(UInt32(LM_CurrentA5)) - 0x30
            wr16(flag, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(flag) == 0) // Enter Code never pressed
        }

        /// A dialog whose icons, pictures and user items move about (SoftBackup
        /// II's main guide animates its files so) is the same dialog to the
        /// walk; one whose buttons move is another.
        @Test func aDialogsMovingIconsKeepItsSignature() throws {
            launchTestApp()
            _ = initToolbox()
            tb_InitDialogs(0)
            let d = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([70, 200, 90, 290], 4, "OK"), ([10, 10, 42, 42], 0x80, ""),
                                           ([10, 100, 50, 290], 0x88, "Main Guide")]))
            let sig = dialog_signature(d)
            let kind = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), box = tb_NewPtr(8, false, true)
            tb_GetDialogItem(d, 2, kind, h, box)
            for (i, v) in [12, 30, 44, 62].enumerated() { wr16(box + UInt32(i * 2), UInt16(v)) }
            tb_SetDialogItem(d, 2, Int16(bitPattern: rd16(kind)), rd32(h), box)
            #expect(dialog_signature(d) == sig)
            tb_GetDialogItem(d, 1, kind, h, box)
            for (i, v) in [70, 100, 90, 190].enumerated() { wr16(box + UInt32(i * 2), UInt16(v)) }
            tb_SetDialogItem(d, 1, Int16(bitPattern: rd16(kind)), rd32(h), box)
            #expect(dialog_signature(d) != sig)
        }

        /// A nag's Not Yet dimmed while it counts down (ObjectPlant's) is
        /// waited for, not passed for the Return that is its Enter Code:
        /// the program here undims it at its filter's 30th call.
        @Test func aNagsDimmedNotYetIsWaitedFor() throws {
            let dir = try launch(cat(
                be16(0x487A), be16(0x0018),   // loop: PEA filter(PC)
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0x0C6D), be16(2), be16(0xFFDE), // CMPI.W #2,itemHit(A5)
                be16(0x6706),                 // BEQ quit
                be16(0x526D), be16(0xFFD0),   // ADDQ.W #1,flag(A5)
                be16(0x60E8),                 // BRA loop
                be16(0xA9F4),                 // quit: _ExitToShell
                be16(0x526D), be16(0xFFC8),   // filter: ADDQ.W #1,calls(A5)
                be16(0x0C6D), be16(30), be16(0xFFC8), // CMPI.W #30,calls(A5)
                be16(0x660A),                 // BNE.S skip
                be16(0x2F2D), be16(0xFFC0),   // MOVE.L notYet(A5),-(SP)
                be16(0x4267),                 // CLR.W -(SP)
                be16(0xA95D),                 // _HiliteControl
                be16(0x4E71),                 // NOP
                be16(0x205F),                 // skip: MOVE.L (SP)+,A0
                be16(0x4FEF), be16(12),       // LEA 12(SP),SP
                be16(0x4257),                 // CLR.W (SP): not handled
                be16(0x4ED0)))                // JMP (A0)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            let d = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([70, 200, 90, 290], 4, "Enter code..."), ([70, 100, 90, 190], 4, "Not Yet"),
                                           ([10, 10, 50, 290], 0x88, "This product is not free.")]))
            let kind = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), box = tb_NewPtr(8, false, true)
            tb_GetDialogItem(d, 2, kind, h, box)
            tb_HiliteControl(rd32(h), 255)
            let a5 = rd32(UInt32(LM_CurrentA5))
            wr32(a5 - 0x40, rd32(h))
            wr16(a5 - 0x38, 0)
            wr16(a5 - 0x30, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(a5 - 0x38) >= 30) // it was undimmed by then
            #expect(rd16(a5 - 0x30) == 0)  // Enter Code never pressed
        }

        /// A nag's dimmed Not Yet showing the seconds left in place of its
        /// title (ImageMapper's counts 9 to 1) is still waited for: the
        /// program here sets its title to "9" at its filter's 3rd call,
        /// and puts "Not Yet" back and undims it at the 300th.
        @Test func aNagsCountdownInItsNotYetIsWaitedFor() throws {
            let dir = try launch(cat(
                be16(0x487A), be16(0x0018),   // loop: PEA filter(PC)
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0x0C6D), be16(2), be16(0xFFDE), // CMPI.W #2,itemHit(A5)
                be16(0x6706),                 // BEQ quit
                be16(0x526D), be16(0xFFD0),   // ADDQ.W #1,flag(A5)
                be16(0x60E8),                 // BRA loop
                be16(0xA9F4),                 // quit: _ExitToShell
                be16(0x526D), be16(0xFFC8),   // filter: ADDQ.W #1,calls(A5)
                be16(0x0C6D), be16(3), be16(0xFFC8), // CMPI.W #3,calls(A5)
                be16(0x660A),                 // BNE.S check
                be16(0x2F2D), be16(0xFFC0),   // MOVE.L notYet(A5),-(SP)
                be16(0x486D), be16(0xFFB0),   // PEA nine(A5)
                be16(0xA95F),                 // _SetControlTitle
                be16(0x0C6D), be16(300), be16(0xFFC8), // check: CMPI.W #300,calls(A5)
                be16(0x6612),                 // BNE.S skip
                be16(0x2F2D), be16(0xFFC0),   // MOVE.L notYet(A5),-(SP)
                be16(0x486D), be16(0xFFA0),   // PEA notYetTitle(A5)
                be16(0xA95F),                 // _SetControlTitle
                be16(0x2F2D), be16(0xFFC0),   // MOVE.L notYet(A5),-(SP)
                be16(0x4267),                 // CLR.W -(SP)
                be16(0xA95D),                 // _HiliteControl
                be16(0x205F),                 // skip: MOVE.L (SP)+,A0
                be16(0x4FEF), be16(12),       // LEA 12(SP),SP
                be16(0x4257),                 // CLR.W (SP): not handled
                be16(0x4ED0)))                // JMP (A0)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            let d = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([70, 200, 90, 290], 4, "Enter code..."), ([70, 100, 90, 190], 4, "Not Yet"),
                                           ([10, 10, 50, 290], 0x88, "This product is not free.")]))
            let kind = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), box = tb_NewPtr(8, false, true)
            tb_GetDialogItem(d, 2, kind, h, box)
            tb_HiliteControl(rd32(h), 255)
            let a5 = rd32(UInt32(LM_CurrentA5))
            wr32(a5 - 0x40, rd32(h))
            wr16(a5 - 0x38, 0)
            wr16(a5 - 0x30, 0)
            for (i, b) in [UInt8(1), 0x39].enumerated() { wr8(a5 - 0x50 + UInt32(i), b) }
            for (i, b) in ([UInt8(7)] + Array("Not Yet".utf8)).enumerated() { wr8(a5 - 0x60 + UInt32(i), b) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(a5 - 0x38) >= 300) // it was undimmed by then
            #expect(rd16(a5 - 0x30) == 0)   // Enter Code never pressed
        }

        /// A form at the start asking for a serial number with a check box
        /// to go on without one (DataViz's "Install Evaluation Copy") has
        /// the box clicked.
        @Test func anEvaluationCopyIsChosen() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 220, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([90, 200, 110, 290], 4, "OK"), ([90, 10, 106, 180], 5, "Install Evaluation Copy"),
                                       ([10, 10, 26, 95], 0x88, "Serial Number:"), ([10, 100, 26, 280], 0x10, "")]))
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(1_500_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// DataViz's preview installer's "Install Preview Version" is such
        /// a check box too.
        @Test func aPreviewVersionIsChosen() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 220, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([90, 200, 110, 290], 4, "OK"), ([90, 10, 106, 180], 5, "Install Preview Version"),
                                       ([10, 10, 26, 95], 0x88, "Serial Number:"), ([10, 100, 26, 280], 0x10, "")]))
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(1_500_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// A save asked again and again, as long as it is cancelled (Sargon
        /// IV's Piece Sculptor), is answered at its third asking with the
        /// name it suggests: the program here ends once it has a file.
        @Test func aSaveAskedForeverIsAnswered() throws {
            let dir = try launch(cat(
                be16(0x2F3C), be16(0x64), be16(0x64), // loop: MOVE.L #where,-(SP)
                be16(0x42A7),                 // CLR.L -(SP): no prompt
                be16(0x487A), be16(0x0016),   // PEA name(PC)
                be16(0x42A7),                 // CLR.L -(SP): no hook
                be16(0x486D), be16(0xFF10),   // PEA reply(A5)
                be16(0x3F3C), be16(1),        // MOVE.W #SFPutFile,-(SP)
                be16(0xA9EA),                 // _Pack3
                be16(0x4A2D), be16(0xFF10),   // TST.B reply.good(A5)
                be16(0x67E2),                 // BEQ loop
                be16(0xA9F4),                 // _ExitToShell
                [4], Array("Test".utf8), [0])) // name
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// A nag whose OK is the form's own (Personal Log's, which waits for
        /// the name it asks for) has its Not Yet clicked, not its OK.
        @Test func aNagsNotYetIsClickedBeforeItsOK() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([70, 300, 90, 390], 4, "OK"), ([70, 200, 90, 290], 4, "Not Yet"),
                                       ([70, 100, 90, 190], 4, "Print Registration"),
                                       ([10, 10, 50, 290], 0x88, "Please register this copy.")]))
            let flag = rd32(UInt32(LM_CurrentA5)) - 0x30
            wr16(flag, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(flag) == 0)
        }

        /// A program's own dialog with Help beside its Play is no nag: the
        /// walk doesn't click Play first (MacroMind Player's, whose Play
        /// never came back to the walk), and a button that only brought
        /// the dialog back is not clicked again and again.
        @Test func helpBesidePlayIsNoNag() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([70, 300, 90, 390], 4, "Play"), ([70, 200, 90, 290], 4, "Help"),
                                       ([10, 10, 50, 290], 0x88, "MacroMind Player")]))
            let flag = rd32(UInt32(LM_CurrentA5)) - 0x30
            wr16(flag, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            // Return (Play, the default) once, then Enter, then the buttons:
            // Play is pressed a few times at most, not at every step.
            #expect(rd16(flag) < 4)
        }

        /// A question at the start whether to delete something (Remove Old
        /// EMPs' "Delete all old copies?") is answered No, not with Return,
        /// which would be its Yes.
        @Test func aQuestionToDeleteIsAnsweredNo() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([70, 200, 90, 290], 4, "Yes"), ([70, 100, 90, 190], 4, "No"),
                                       ([10, 10, 50, 290], 0x88, "Delete all old copies?")]))
            let flag = rd32(UInt32(LM_CurrentA5)) - 0x30
            wr16(flag, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(flag) == 0)
        }

        /// A sum asked before the program goes on (Multimedia Designer's
        /// "What is 15 + 38?" until it is registered) is worked out and
        /// typed in.
        @Test func aSumAskedIsAnswered() throws {
            let dir = try launch(modalForEver)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            let d = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([10, 10, 30, 290], 0x88, "What is 15 + 38?"),
                                           ([40, 100, 56, 200], 0x10, "")]))
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            _ = machine_run(150_000_000) // (not into the screen walk, whose keys go into the field too)
            #expect(itemText(d, 2).hasPrefix("53"))
        }

        /// A field labelled for a serial number is left empty: the walk
        /// makes up no serial of its own, and the dialog that stays ends
        /// the walk saying what it asks for.
        @Test func aSerialNumberIsAskedFor() throws {
            let dir = try launch(modalForEver)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            machine_walk_answer(nil, nil)
            let d = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([70, 200, 90, 290], 4, "OK"), ([10, 10, 26, 95], 0x88, "Serial Number:"),
                                           ([10, 100, 26, 280], 0x10, "")]))
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(1_000_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()).hasSuffix(": it asks for a serial number"))
            #expect(itemText(d, 3).trimmingCharacters(in: .whitespaces.union(.controlCharacters)).isEmpty) // (an Escape the keys typed)
        }

        /// The user's own answers (their serials file) are typed into a
        /// registration's fields by their labels, the serial into the
        /// field for it, and the program goes on at OK.
        @Test func theUsersSerialIsTyped() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            machine_walk_answer(nil, nil)
            machine_walk_answer("name", "Pat Q")
            machine_walk_answer("serial", "XK-42")
            defer { machine_walk_answer(nil, nil) }
            let d = tb_NewDialog(0, rect([100, 100, 220, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([90, 100, 110, 190], 4, "Cancel"), ([90, 200, 110, 290], 4, "OK"),
                                           ([10, 10, 26, 95], 0x88, "Name:"), ([10, 100, 26, 280], 0x10, ""),
                                           ([40, 10, 56, 95], 0x88, "Serial #:"), ([40, 100, 56, 280], 0x10, "")]))
            // OK is item 2, which ends the program; the walk presses
            // Return (the default, item 1 here) only after typing.
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            _ = machine_run(1_000_000_000)
            #expect(itemText(d, 4).hasPrefix("Pat Q"))
            #expect(itemText(d, 6).uppercased().hasPrefix("XK-42"))
        }

        /// A form asking for a serial number the user has given none for,
        /// with a Demo of its own, has its Demo pressed, not its OK with
        /// a made-up number.
        @Test func aSerialFormsDemoIsPressed() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            machine_walk_answer(nil, nil)
            let d = tb_NewDialog(0, rect([100, 100, 220, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                                 itemList([([90, 200, 110, 290], 4, "OK"), ([90, 100, 110, 190], 4, "Demo"),
                                           ([10, 10, 26, 95], 0x88, "Serial #:"), ([10, 100, 26, 280], 0x10, "")]))
            let flag = rd32(UInt32(LM_CurrentA5)) - 0x30
            wr16(flag, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(1_000_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(flag) == 0) // OK never hit
            #expect(itemText(d, 4).trimmingCharacters(in: .whitespaces.union(.controlCharacters)).isEmpty) // (an Escape the keys typed)
        }

        /// A dialog at the start asking for the program's original disk,
        /// with a Not Yet (Skat's, Sheepshead's), has its Not Yet clicked
        /// first, as a person without the disk would, not its OK.
        @Test func anOriginalDisksNotYetIsClicked() throws {
            let dir = try launch(untilItem2)
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([70, 200, 90, 290], 4, "OK"), ([70, 100, 90, 190], 4, "Not Yet"),
                                       ([10, 10, 50, 290], 0x88, "You can also insert the original software disk.")]))
            let flag = rd32(UInt32(LM_CurrentA5)) - 0x30
            wr16(flag, 0)
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(flag) == 0)
        }

        /// A program that restarts the Mac by jumping to the ROM's start
        /// (World Builder's games, at their end) has quit, as at
        /// ExitToShell: the walk ends clean.
        @Test func aJumpToTheROMsStartIsAQuit() throws {
            let dir = try launch(cat(
                be16(0x2078), be16(0x02AE),   // MOVEA.L ROMBase,A0
                be16(0x4EE8), be16(0x000A)))  // JMP 10(A0)
            defer { try? FileManager.default.removeItem(at: dir) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(100_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()).hasPrefix("ExitToShell (the program restarted the Mac"))
        }

        /// A modal dialog with no buttons at all (Power Players' "Player 2
        /// goes first...", gone at a click) is clicked in its middle.
        @Test func aDialogWithNoButtonsIsClicked() throws {
            let dir = try launch(cat(
                be16(0x42A7),                 // CLR.L -(SP): no filter
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0xA9F4)))                // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            _ = tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 1, 1, 0xFFFF_FFFF, 0, 0,
                             itemList([([0, 0, 10, 10], 0x80, ""), ([20, 20, 80, 280], 8, "Player 2 goes first...")]))
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
        }

        /// A program that is a dialog with a Quit, whose other button puts
        /// up an alert that leads back to it (Apple HD SC Setup with no
        /// drive: Drive, "Drive selection failed", Continue): the alert's
        /// Continue is clicked again each time it comes back, so the walk
        /// ends at the program's dialog, walked, not stuck at the alert.
        @Test func anAlertBackToTheProgramIsAnsweredAgain() throws {
            let dir = try launch(cat(
                be16(0x2F2D), be16(0xFFF4),   // showB: MOVE.L main(A5),-(SP)
                be16(0xA915),                 // _ShowWindow
                be16(0x2F2D), be16(0xFFF4),   // MOVE.L main(A5),-(SP)
                be16(0xA91F),                 // _SelectWindow
                be16(0x42A7),                 // loopB: CLR.L -(SP)
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0x0C6D), be16(1), be16(0xFFDE), // CMPI.W #1,itemHit(A5): Drive
                be16(0x66F0),                 // BNE loopB
                be16(0x2F2D), be16(0xFFF4),   // MOVE.L main(A5),-(SP)
                be16(0xA916),                 // _HideWindow
                be16(0x2F2D), be16(0xFFF0),   // MOVE.L alert(A5),-(SP)
                be16(0xA915),                 // _ShowWindow
                be16(0x2F2D), be16(0xFFF0),   // MOVE.L alert(A5),-(SP)
                be16(0xA91F),                 // _SelectWindow
                be16(0x42A7),                 // CLR.L -(SP)
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0x2F2D), be16(0xFFF0),   // MOVE.L alert(A5),-(SP)
                be16(0xA916),                 // _HideWindow
                be16(0x60C2)))                // BRA showB
            defer { try? FileManager.default.removeItem(at: dir) }
            _ = initToolbox()
            tb_InitDialogs(0)
            let a5 = rd32(UInt32(LM_CurrentA5))
            wr32(a5 - 12, tb_NewDialog(0, rect([100, 100, 250, 400]), title(""), 0, 1, 0xFFFF_FFFF, 0, 0,
                                       itemList([([110, 200, 130, 290], 4, "Drive"),
                                                 ([110, 100, 130, 190], 4, "Quit")])))
            wr32(a5 - 16, tb_NewDialog(0, rect([150, 150, 230, 450]), title(""), 0, 1, 0xFFFF_FFFF, 0, 0,
                                       itemList([([50, 200, 70, 290], 4, "Continue"),
                                                 ([10, 10, 40, 290], 0x88, "Drive selection failed.")])))
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(2_000_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "menu walk finished")
        }

        /// A program with a menu whose About shows the window at
        /// about(A5) and disables the menu, then goes by what comes next
        /// (after: code at byte 74 on, D0 the event's what, phase(A5) 1).
        func aboutProgram(_ after: [UInt8]) -> [UInt8] {
            cat(
                be16(0x4267),                 // loop: CLR.W -(SP)
                be16(0x3F3C), be16(0xFFFF),   // MOVE.W #everyEvent,-(SP)
                be16(0x486D), be16(0xFFE0),   // PEA event(A5)
                be16(0xA970),                 // _GetNextEvent
                be16(0x4A1F),                 // TST.B (SP)+
                be16(0x67F0),                 // BEQ loop
                be16(0x302D), be16(0xFFE0),   // MOVE.W event.what(A5),D0
                be16(0x4A6D), be16(0xFFD0),   // TST.W phase(A5)
                be16(0x6630),                 // BNE after
                be16(0x0C40), be16(1),        // CMPI.W #mouseDown,D0
                be16(0x66E0),                 // BNE loop
                be16(0x42A7),                 // CLR.L -(SP)
                be16(0x2F2D), be16(0xFFEA),   // MOVE.L event.where(A5),-(SP)
                be16(0xA93D),                 // _MenuSelect
                be16(0x201F),                 // MOVE.L (SP)+,D0
                be16(0x67D4),                 // BEQ loop
                be16(0x2F2D), be16(0xFFF4),   // MOVE.L about(A5),-(SP)
                be16(0xA915),                 // _ShowWindow
                be16(0x2F2D), be16(0xFFF4),   // MOVE.L about(A5),-(SP)
                be16(0xA91F),                 // _SelectWindow
                be16(0x2F2D), be16(0xFFF0),   // MOVE.L menu(A5),-(SP)
                be16(0x4267),                 // CLR.W -(SP): the whole menu
                be16(0xA93A),                 // _DisableItem
                be16(0x3B7C), be16(1), be16(0xFFD0), // MOVE.W #1,phase(A5)
                be16(0x6000), be16(0xFFB8),   // BRA loop
                after)                        // after:
        }

        /// The menu and the About window of aboutProgram; result(A5) 0.
        func aboutSetUp() -> UInt32 {
            _ = initToolbox()
            func pstr(_ s: String) -> UInt32 {
                let p = tb_NewPtr(Int32(s.utf8.count + 1), false, true)
                wr8(p, UInt8(s.utf8.count))
                for (i, b) in s.utf8.enumerated() { wr8(p + 1 + UInt32(i), b) }
                return p
            }
            // (About in a menu of its own, not the Apple menu, with an item
            // after it: the walk waits for items still to come.)
            tb_InsertMenu(tb_NewMenu(1, pstr("\u{14}")), 0)
            let m = tb_NewMenu(2, pstr("File"))
            tb_AppendMenu(m, pstr("About Test;Open"))
            tb_InsertMenu(m, 0)
            tb_DrawMenuBar()
            let w = tb_NewWindow(0, rect([100, 100, 250, 400]), pstr("About"), 0, 0, 0xFFFF_FFFF, 1, 0)
            let a5 = rd32(UInt32(LM_CurrentA5))
            wr32(a5 - 12, w)
            wr32(a5 - 16, m)
            wr16(a5 - 0x30, 0)
            wr16(a5 - 0x2E, 0)
            return a5 - 0x2E
        }

        /// An About box of the program's own window, the menus disabled
        /// until it goes (ChessWorks', PowerPlant's), is clicked in as a
        /// person would, not given Return first: the program here quits
        /// at the first click (result 1), or at a key (result 2).
        @Test func anAboutWindowIsClickedNotReturned() throws {
            let dir = try launch(aboutProgram(cat(
                be16(0x0C40), be16(1),        // after: CMPI.W #mouseDown,D0
                be16(0x6608),                 // BNE notClick
                be16(0x3B7C), be16(1), be16(0xFFD2), // MOVE.W #1,result(A5)
                be16(0xA9F4),                 // _ExitToShell
                be16(0x0C40), be16(3),        // notClick: CMPI.W #keyDown,D0
                be16(0x66A2),                 // BNE loop
                be16(0x3B7C), be16(2), be16(0xFFD2), // MOVE.W #2,result(A5)
                be16(0xA9F4))))               // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            let result = aboutSetUp()
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(result) == 1)
        }

        /// One that goes only at a click in its close box has it clicked
        /// there, after a click in it and Escape have done nothing.
        @Test func anAboutWindowsCloseBoxIsClicked() throws {
            let dir = try launch(aboutProgram(cat(
                be16(0x0C40), be16(1),        // after: CMPI.W #mouseDown,D0
                be16(0x66B0),                 // BNE loop
                be16(0x554F),                 // SUBQ #2,SP
                be16(0x2F2D), be16(0xFFEA),   // MOVE.L event.where(A5),-(SP)
                be16(0x486D), be16(0xFFFC),   // PEA which(A5)
                be16(0xA92C),                 // _FindWindow
                be16(0x0C5F), be16(6),        // CMPI.W #inGoAway,(SP)+
                be16(0x669E),                 // BNE loop
                be16(0x3B7C), be16(1), be16(0xFFD2), // MOVE.W #1,result(A5)
                be16(0xA9F4))))               // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            let result = aboutSetUp()
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(600_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(result) == 1)
        }

        /// An About dialog a menu item opened is put away at its OK, not
        /// with Return, which here is its first item (its text, enabled):
        /// result 1 at OK, 2 at anything else.
        @Test func anAboutDialogsOKIsClicked() throws {
            let dir = try launch(aboutProgram(cat(
                be16(0x42A7),                 // after: CLR.L -(SP): no filter
                be16(0x486D), be16(0xFFDE),   // PEA itemHit(A5)
                be16(0xA991),                 // _ModalDialog
                be16(0x0C6D), be16(2), be16(0xFFDE), // CMPI.W #2,itemHit(A5)
                be16(0x6608),                 // BNE other
                be16(0x3B7C), be16(1), be16(0xFFD2), // MOVE.W #1,result(A5)
                be16(0xA9F4),                 // _ExitToShell
                be16(0x3B7C), be16(2), be16(0xFFD2), // other: MOVE.W #2,result(A5)
                be16(0xA9F4))))               // _ExitToShell
            defer { try? FileManager.default.removeItem(at: dir) }
            let result = aboutSetUp()
            tb_InitDialogs(0)
            wr32(rd32(UInt32(LM_CurrentA5)) - 12,
                 tb_NewDialog(0, rect([100, 100, 200, 400]), title(""), 0, 1, 0xFFFF_FFFF, 0, 0,
                              itemList([([10, 10, 50, 290], 8, "Test 1.0, by nobody."),
                                        ([70, 200, 90, 290], 4, "OK")])))
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(400_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(rd16(result) == 1)
        }

        /// So is one waiting with a PPC Toolbox port open (MacDOS's
        /// filters, which their shell sends text to).
        @Test func aPPCToolboxServerIsWalked() throws {
            let dir = try launch(waiting)
            defer { try? FileManager.default.removeItem(at: dir) }
            let name = tb_NewPtr(72, true, true)
            guestPString("doNothing", at: name + 2)
            guestPString("Filt", at: name + 38)
            let pb = tb_NewPtr(64, true, true)
            wr8(pb + 44, 1) // ppcServiceRealTime
            wr32(pb + 46, name)
            #expect(tb_PPCOpenSync(pb) == 0)
            defer { wr32(pb + 46, 0); _ = tb_PPCCloseSync(pb) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(1_000_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "menu walk finished")
        }

        /// A program with nothing on the screen that installed Apple event
        /// handlers of its own waits for them (Cron's commands): its walk
        /// ends finished, not "no menu bar or window".
        @Test func anAppleEventServerIsWalked() throws {
            let dir = try launch(waiting)
            defer { try? FileManager.default.removeItem(at: dir) }
            func fourCC(_ s: String) -> Int32 { Int32(bitPattern: s.utf8.reduce(0) { $0 << 8 | UInt32($1) }) }
            let handler = tb_NewPtr(2, false, true)
            wr16(handler, 0x4E75) // RTS
            #expect(tb_AEInstallEventHandler(fourCC("Cron"), fourCC("beep"), handler, 0, 0) == 0)
            defer { _ = tb_AERemoveEventHandler(fourCC("Cron"), fourCC("beep"), handler, 0) }
            machine_set_menu_walk(true)
            defer { machine_set_menu_walk(false) }
            #expect(machine_run(1_000_000_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "menu walk finished")
        }
    }
}
