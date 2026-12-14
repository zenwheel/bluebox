import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Low-memory globals that programs read or call directly.
    @Suite struct LowMemory {
        init() { bootMachine() }

        func setStack() {
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
        }

        /// CurApName is the application's name as the File Manager shows it,
        /// in MacRoman: StuffIt InstallerMaker's installers open their own
        /// data fork by it, and a host name's UTF-8 "ƒ" was not found.
        @Test func curApNameIsMacRoman() {
            launchTestApp(name: "Test ƒ App")
            #expect(rd8(UInt32(LM_CurApName)) == 10 && rd8(UInt32(LM_CurApName) + 6) == 0xC4)
            let pb = tb_NewPtr(128, true, true)
            wr32(pb + 18, UInt32(LM_CurApName)) // ioNamePtr, the default volume and directory
            #expect(tb_PBHOpenDF(pb, false) == 0)
            #expect(tb_PBClose(pb, false) == 0)
        }

        /// Location 0, what a nil handle's master pointer reads, points at
        /// zeros of its own: writing through a nil handle (Pirates! Gold's
        /// fade, SimCity 2000's palette) leaves the exception vectors be.
        @Test func nilHandleTargetIsHarmless() {
            launchTestApp()
            let target = rd32(0)
            #expect(target >= 0x100)
            #expect((0..<2048).allSatisfy { rd32(target + UInt32($0) * 4) == 0 })
            let vector = rd32(0x28)
            for i in 0..<256 { wr16(rd32(0) + 8 + UInt32(i) * 8 + 2, 0) } // a colour table's entries
            #expect(rd32(0x28) == vector)
        }

        /// EventQueue holds the pending events as event records.
        @Test func eventQueueMirrorsTheEvents() {
            tb_FlushEvents(-1, 0)
            #expect(rd32(UInt32(LM_EventQueue) + 2) == 0)
            #expect(tb_PostEvent(3, 0x0061) == 0) // keyDown 'a'
            #expect(tb_PostEvent(5, 0x0062) == 0) // autoKey 'b'
            let head = rd32(UInt32(LM_EventQueue) + 2), tail = rd32(UInt32(LM_EventQueue) + 6)
            #expect(head != 0 && tail != 0 && head != tail)
            #expect(rd16(head + 4) == 4 && rd16(head + 6) == 3 && rd32(head + 8) == 0x61) // evType, keyDown, 'a'
            #expect(rd32(head) == tail && rd16(tail + 6) == 5 && rd32(tail) == 0)
            tb_FlushEvents(-1, 0)
            #expect(rd32(UInt32(LM_EventQueue) + 2) == 0)
        }

        /// StillDown is false while a mouse event waits: the second press of
        /// a double click ends the first one's tracking.
        @Test func stillDownEndsAtAQueuedClick() {
            tb_FlushEvents(-1, 0)
            machine_post_mouse(10, 10, 1)
            tb_FlushEvents(-1, 0) // the program has taken the first press
            #expect(tb_StillDown() != 0)
            machine_post_mouse(10, 10, 0)
            machine_post_mouse(10, 10, 1)
            #expect(tb_StillDown() == 0) // down again, but a release and a press wait
            tb_FlushEvents(-1, 0)
            #expect(tb_StillDown() != 0)
            machine_post_mouse(10, 10, 0)
            tb_FlushEvents(-1, 0)
        }

        /// Button is the button itself: a program polling it never takes the
        /// mouse-down from the queue, and still sees the press (The Colony).
        @Test func buttonIgnoresTheQueue() {
            tb_FlushEvents(-1, 0)
            machine_post_mouse(10, 10, 1)
            #expect(tb_Button() != 0 && tb_StillDown() == 0)
            machine_post_mouse(10, 10, 0)
            #expect(tb_Button() == 0)
            tb_FlushEvents(-1, 0)
        }

        /// PortList lists the open ports.
        @Test func portListFollowsOpenAndClose() {
            let port = initToolbox()
            func listed(_ p: UInt32) -> Bool {
                let h = rd32(UInt32(LM_PortList))
                let n = Int(rd16(rd32(h)))
                return (0..<n).contains { rd32(rd32(h) + 2 + UInt32($0 * 4)) == p }
            }
            #expect(listed(port))
            tb_ClosePort(port)
            #expect(!listed(port))
        }

        /// AuxWinHead ends with the default record; SetWinColor gives a window
        /// its own, which goes with the window.
        @Test func auxiliaryWindowRecords() {
            launchTestApp()
            _ = initToolbox()
            let hp = tb_NewPtr(4, false, true)
            #expect(tb_GetAuxWin(0, hp) == 0)
            let def = rd32(hp)
            #expect(def != 0 && rd32(rd32(def) + 8) != 0) // the default colour table
            let r = tb_NewPtr(8, false, true)
            wr16(r, 50); wr16(r + 2, 50); wr16(r + 4, 150); wr16(r + 6, 200)
            let w = tb_NewCWindow(0, r, 0, 0, 0, 0xFFFF_FFFF, 0, 0)
            #expect(tb_GetAuxWin(w, hp) == 0 && rd32(hp) == def)
            let ct = tb_NewHandle(16, false, true)
            tb_SetWinColor(w, ct)
            #expect(tb_GetAuxWin(w, hp) != 0 && rd32(rd32(rd32(hp)) + 8) == ct)
            tb_DisposeWindow(w)
            #expect(rd32(UInt32(LM_AuxWinHead)) == def)
        }

        /// Measuring text leaves the font's width table in WidthTabHandle.
        @Test func widthTableFollowsTheFont() {
            _ = initToolbox()
            tb_TextFont(4) // Monaco
            tb_TextSize(9)
            let s = tb_NewPtr(2, false, true)
            wr8(s, 1); wr8(s + 1, 0x57) // "W"
            let w = tb_StringWidth(s)
            let t = rd32(UInt32(LM_WidthPtr))
            #expect(t != 0 && t == rd32(rd32(UInt32(LM_WidthTabHandle))))
            #expect(Int16(rd32(t + 0x57 * 4) >> 16) == w)
            #expect(rd16(t + UInt32(WidthTable_fID_off)) == 4 && rd16(t + UInt32(WidthTable_fSize_off)) == 9)
            #expect(rd16(t + UInt32(WidthTable_tabSize_off)) == UInt16(WidthTable_SIZEOF))
        }

        /// A key tapped and let go of before the program looks still shows
        /// once, in GetKeys and in KeyMap with its key-down event
        /// (Maelstrom's controls dialog reads the key a key-down was for).
        @Test func tappedKeysShowOnce() {
            tb_FlushEvents(-1, 0)
            let keys = tb_NewPtr(16, false, true)
            machine_post_key(0x77, 13, 0, 1, 0) // 'w' down and up
            machine_post_key(0x77, 13, 0, 0, 0)
            tb_GetKeys(keys)
            #expect(rd8(keys + 1) & 0x20 != 0)  // key code 13: byte 1, bit 5
            tb_GetKeys(keys)
            #expect(rd8(keys + 1) & 0x20 == 0)
            machine_post_key(0x77, 13, 0, 1, 0)
            machine_post_key(0x77, 13, 0, 0, 0)
            let evt = tb_NewPtr(16, false, true)
            #expect(tb_GetOSEvent(8, evt))  // keyDownMask
            #expect(rd8(UInt32(LM_KeyMap) + 1) & 0x20 != 0)
            tb_FlushEvents(-1, 0)
        }

        /// Low memory's KeyMap, written between emulation slices, doesn't
        /// use up a tap a program polling GetKeys has yet to see (S.C.OUT
        /// waits for a key at its opening picture with Button and GetKeys);
        /// the key's event handed over does.
        @Test func tapsOutlastTheLowMemoryKeyMap() {
            tb_FlushEvents(-1, 0)
            let keys = tb_NewPtr(16, false, true)
            machine_post_key(0x0D, 36, 0, 1, 0) // Return down and up
            machine_post_key(0x0D, 36, 0, 0, 0)
            events_sync_lowmem()
            #expect(rd8(UInt32(LM_KeyMap) + 4) & 0x10 != 0) // key code 36: byte 4, bit 4
            events_sync_lowmem()
            #expect(rd8(UInt32(LM_KeyMap) + 4) & 0x10 == 0)
            tb_GetKeys(keys)
            #expect(rd8(keys + 4) & 0x10 != 0)
            tb_GetKeys(keys)
            #expect(rd8(keys + 4) & 0x10 == 0)
            machine_post_key(0x0D, 36, 0, 1, 0)
            machine_post_key(0x0D, 36, 0, 0, 0)
            let evt = tb_NewPtr(16, false, true)
            #expect(tb_GetOSEvent(8, evt)) // keyDownMask
            tb_GetKeys(keys)
            #expect(rd8(keys + 4) & 0x10 == 0)
            tb_FlushEvents(-1, 0)
        }

        /// The keys down told apart from the key events (the GTK host's
        /// keyboard reader): GetKeys and the KeyMap follow the state as it
        /// comes, whenever the events come.  GTK's events, late behind a
        /// slow frame, brought a tap's press and release together; its
        /// key-down handed to the program (Tristan calls WaitNextEvent
        /// between its GetKeys) used up the tap, and the flipper never moved.
        @Test func keyStateApartFromTheEvents() {
            tb_FlushEvents(-1, 0)
            let keys = tb_NewPtr(16, false, true)
            let evt = tb_NewPtr(16, false, true)
            machine_set_key_state_apart(true)
            defer { machine_set_key_state_apart(false); machine_release_keys(); tb_FlushEvents(-1, 0) }
            tb_GetKeys(keys)
            machine_post_key_state(6, 1) // Z down, as the reader saw it
            tb_GetKeys(keys)
            #expect(rd8(keys + 0) & 0x40 != 0) // key code 6: byte 0, bit 6
            events_sync_lowmem()
            #expect(rd8(UInt32(LM_KeyMap)) & 0x40 != 0)
            // The events come late, together: the key is still down.
            machine_post_key(0x7A, 6, 0, 1, 0)
            machine_post_key(0x7A, 6, 0, 0, 0)
            #expect(tb_GetOSEvent(8, evt)) // keyDownMask: the character is there
            #expect(rd32(evt + 2) & 0xFFFF == 0x067A)
            tb_GetKeys(keys)
            #expect(rd8(keys + 0) & 0x40 != 0)
            machine_post_key_state(6, 0) // let go of
            tb_GetKeys(keys)
            #expect(rd8(keys + 0) & 0x40 == 0)
            // A tap the reader saw down and up before the program looked
            // shows once; its events, when they come, don't show it again.
            machine_post_key_state(6, 1)
            machine_post_key_state(6, 0)
            tb_GetKeys(keys)
            #expect(rd8(keys + 0) & 0x40 != 0)
            machine_post_key(0x7A, 6, 0, 1, 0)
            machine_post_key(0x7A, 6, 0, 0, 0)
            tb_GetKeys(keys)
            #expect(rd8(keys + 0) & 0x40 == 0)
            // Off again: the events carry the state, as on macOS.
            machine_set_key_state_apart(false)
            machine_post_key_state(6, 1)
            tb_GetKeys(keys)
            #expect(rd8(keys + 0) & 0x40 == 0)
            machine_post_key(0x7A, 6, 0, 1, 0)
            tb_GetKeys(keys)
            #expect(rd8(keys + 0) & 0x40 != 0)
            machine_post_key(0x7A, 6, 0, 0, 0)
        }

        /// Headless, Button waiting for input lets the clock move on, but
        /// not past a key a program polling GetKeys has yet to see: S.C.OUT calls Button and GetKeys in turn,
        /// and the key's release would come before it looked.
        @Test func buttonWaitsForAnUnseenKey() {
            tb_FlushEvents(-1, 0)
            let keys = tb_NewPtr(16, false, true)
            tb_GetKeys(keys)
            machine_post_key(0x0D, 36, 0, 1, 0)
            machine_post_key(0x0D, 36, 0, 0, 0)
            let before = g_cpu!.pointee.icount
            #expect(tb_Button() == 0)
            #expect(g_cpu!.pointee.icount == before)
            tb_GetKeys(keys)
            #expect(rd8(keys + 4) & 0x10 != 0)
            #expect(tb_Button() == 0)
            #expect(g_cpu!.pointee.icount > before)
            tb_FlushEvents(-1, 0)
        }

        /// A program that polled the keyboard once and then waits on Button
        /// alone (Fusion's About box) isn't held for a tap it never looks at:
        /// after a few calls the clock moves on again.
        @Test func buttonAloneLetsTheClockGo() {
            tb_FlushEvents(-1, 0)
            let keys = tb_NewPtr(16, false, true)
            tb_GetKeys(keys)
            machine_post_key(0x0D, 36, 0, 1, 0)
            machine_post_key(0x0D, 36, 0, 0, 0)
            let before = g_cpu!.pointee.icount
            for _ in 0..<8 { #expect(tb_Button() == 0) }
            #expect(g_cpu!.pointee.icount == before)
            #expect(tb_Button() == 0)
            #expect(g_cpu!.pointee.icount > before)
            tb_FlushEvents(-1, 0)
        }

        /// The System's key maps ('KMAP' 0, and 2 for the Extended Keyboard
        /// KbdType says): raw key codes to virtual ones, the arrows and
        /// Control moved, the right-hand modifiers their own.  S.C.OUT looks
        /// the keys it reads with GetKeys up in KMAP KbdType.
        @Test func theSystemHasKeyMaps() {
            launchTestApp()
            #expect(rd8(0x21E) == 2) // KbdType
            for id: Int16 in [0, 2] {
                let h = tb_GetResource(Int32(bitPattern: fourCC("KMAP")), id)
                #expect(h != 0 && tb_GetHandleSize(h) == 134)
                let p = rd32(h)
                #expect(Int16(bitPattern: rd16(p)) == id)
                let map = { (raw: UInt32) in rd8(p + 4 + raw) }
                #expect(map(0x00) == 0x00 && map(0x5B) == 0x5B && map(0x24) == 0x24) // a, keypad 8, Return
                #expect(map(0x3B) == 0x7B && map(0x3E) == 0x7E && map(0x36) == 0x3B) // left, up, Control
                #expect(map(0x7B) == 0x3C && map(0x7D) == 0x3E) // right Shift, right Control
                #expect(rd16(p + 132) == 0) // no exceptions
            }
        }

        /// A program moving the cursor itself (RawMouse and MTemp, then
        /// CrsrNew, as games recentring it do) moves the mouse: the host
        /// hears of it, and captured motion is added to where it put it.
        @Test func programsMoveTheCursor() {
            machine_post_mouse(100, 100, -1)
            events_sync_lowmem()
            var x: Int32 = 0, y: Int32 = 0, relative = false
            let before = machine_mouse_state(&x, &y, &relative)
            #expect(x == 100 && y == 100)
            let center: UInt32 = 384 << 16 | 512
            wr32(UInt32(LM_MouseLocation), center)
            wr32(UInt32(LM_MTemp), center)
            events_sync_lowmem() // between its writes and CrsrNew: waits
            wr8(0x8CE, 0xFF)
            events_sync_lowmem()
            #expect(machine_mouse_state(&x, &y, &relative) == before + 1)
            #expect(x == 512 && y == 384 && relative)
            #expect(rd8(0x8CE) == 0)
            machine_post_mouse_delta(3.5, -2)
            machine_post_mouse_delta(0.5, 0)
            events_sync_lowmem()
            _ = machine_mouse_state(&x, &y, &relative)
            #expect(x == 516 && y == 382)
            #expect(rd32(UInt32(LM_MTemp)) == UInt32(382) << 16 | 516)
            machine_post_mouse_delta(-5000, 5000) // kept on the screen
            _ = machine_mouse_state(&x, &y, &relative)
            #expect(x == 0 && y > 382)
        }

        /// An ADB mouse service routine (Apeiron's) hears the mouse's own
        /// motion, not the program's moves of the cursor.
        @Test func adbPacketsCarryMotionNotCursorMoves() {
            setStack()
            let out = tb_NewPtr(8, false, true), code = tb_NewPtr(32, false, true)
            let words: [UInt16] = [0x13E8, 1, UInt16(out >> 16), UInt16(out & 0xFFFF),           // MOVE.B 1(A0),out
                                   0x13E8, 2, UInt16((out + 1) >> 16), UInt16((out + 1) & 0xFFFF), // MOVE.B 2(A0),out+1
                                   0x5279, UInt16((out + 2) >> 16), UInt16((out + 2) & 0xFFFF),     // ADDQ.W #1,out+2
                                   0x4E75]
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let info = tb_NewPtr(8, false, true)
            wr32(info, code)
            machine_post_mouse(100, 100, -1)
            events_sync_lowmem()
            #expect(tb_SetADBInfo(info, 3) == 0)
            // The program recentres the cursor: no packet.
            let center: UInt32 = 384 << 16 | 512
            wr32(UInt32(LM_MouseLocation), center)
            wr32(UInt32(LM_MTemp), center)
            wr8(0x8CE, 0xFF)
            events_sync_lowmem()
            adb_pump()
            #expect(rd16(out + 2) == 0)
            // The mouse moves 10 right: one packet saying 5 (an ADB mouse's
            // steps are half the pointer's).
            machine_post_mouse_delta(10, 0)
            events_sync_lowmem()
            adb_pump()
            #expect(rd16(out + 2) == 1)
            #expect(rd8(out) == 0x80 && rd8(out + 1) == 0x85)
        }

        /// Key1Trans translates a key code (D2) with modifiers (D1) to a character.
        @Test func keyTransVectors() {
            setStack()
            let c = g_cpu!
            c.pointee.d.1 = 0
            c.pointee.d.2 = 0 // the A key
            guest_call_regs(rd32(UInt32(LM_Key1Trans)))
            #expect(c.pointee.d.0 & 0xFF == 0x61)
            c.pointee.d.1 = 0x02 // shift
            c.pointee.d.2 = 0
            guest_call_regs(rd32(UInt32(LM_Key2Trans)))
            #expect(c.pointee.d.0 & 0xFF == 0x41)
        }

        /// The translation routine branches over a word of its own at 2,
        /// which APL.run sets and clears as it swaps keyboards (on the ROM's
        /// stub it was the native's number); the keyboard's ADB data area
        /// holds the 'KCHR' it translates with at 20, where the APL
        /// runtimes put theirs.
        @Test func keyTransRoutineAndKeyboardDataArea() {
            setStack()
            let c = g_cpu!
            let routine = rd32(UInt32(LM_Key1Trans))
            #expect(rd16(routine) == 0x6002)
            wr8(routine + 2, 0xFF)
            c.pointee.d.1 = 0
            c.pointee.d.2 = 0 // the A key
            guest_call_regs(routine)
            #expect(c.pointee.d.0 & 0xFF == 0x61)
            wr8(routine + 2, 0)
            let info = tb_NewPtr(10, false, true)
            #expect(tb_GetADBInfo(info, 2) == 0)
            #expect(rd8(info) == 2) // the extended keyboard
            let data = rd32(info + 6)
            #expect(data != 0 && data >= 0x100)
            #expect(rd32(data + 20) == UInt32(bitPattern: tb_GetScriptManagerVariable(38))) // smKCHRCache
            #expect(tb_GetADBInfo(info, 2) == 0 && rd32(info + 6) == data) // the same one
        }

        /// ErrorSound sets the alert sound procedure; InitDialogs keeps ResumeProc.
        @Test func dialogGlobals() {
            #expect(rd32(UInt32(LM_DABeeper)) != 0) // the standard one
            tb_ErrorSound(0x1234)
            #expect(rd32(UInt32(LM_DABeeper)) == 0x1234)
            tb_InitDialogs(0x5678)
            #expect(rd32(UInt32(LM_ResumeProc)) == 0x5678)
        }

        /// A desk hook paints the desktop (D0 = 0) instead of DeskPattern, and
        /// FindWindow gives the desktop to it as inSysWindow.
        @Test func deskHookPaintsTheDesktop() {
            launchTestApp()
            _ = initToolbox()
            let out = tb_NewPtr(8, false, true)
            let words: [UInt16] = [0x52B9, UInt16(out >> 16), UInt16(out & 0xFFFF),               // ADDQ.L #1,out
                                   0x23C0, UInt16((out + 4) >> 16), UInt16((out + 4) & 0xFFFF), 0x4E75] // MOVE.L D0,out+4; RTS
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            wr32(UInt32(LM_DeskHook), code)
            wr32(out + 4, 0xFFFF_FFFF)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 50); wr16(r + 2, 50); wr16(r + 4, 150); wr16(r + 6, 200)
            let title = tb_NewPtr(8, false, true)
            guestPString("Test", at: title)
            let w = tb_NewWindow(0, r, title, 1, 0, 0xFFFF_FFFF, 0, 0)
            #expect(w != 0)
            tb_DisposeWindow(w) // uncovers desktop
            #expect(rd32(out) >= 1 && rd32(out + 4) == 0)
            let wp = tb_NewPtr(4, false, true)
            #expect(tb_FindWindow(0x0200_0200, wp) == 2 && rd32(wp) == 0) // inSysWindow, no window
            wr32(UInt32(LM_DeskHook), 0)
        }

        /// A deferred task runs once at the next interrupt, with A1 = dtParam.
        @Test func deferredTaskRuns() {
            setStack()
            let out = tb_NewPtr(8, false, true)
            let words: [UInt16] = [0x23C9, UInt16(out >> 16), UInt16(out & 0xFFFF),               // MOVE.L A1,out
                                   0x52B9, UInt16((out + 4) >> 16), UInt16((out + 4) & 0xFFFF), 0x4E75] // ADDQ.L #1,out+4; RTS
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let task = tb_NewPtr(20, false, true)
            wr16(task + 4, 7) // dtQType
            wr32(task + 8, code)
            wr32(task + 12, 0xCAFE)
            #expect(tb_DTInstall(task) == 0)
            g_cpu!.pointee.sr = 0x2000
            time_pump()
            time_pump()
            #expect(rd32(out) == 0xCAFE && rd32(out + 4) == 1)
            #expect(rd32(UInt32(LM_JDTInstall)) != 0)
        }
    }
}

extension BlueBox {
    /// The environment profile: the host's input timing and --lowmem
    /// settings at boot, only real settings; Blue Box's own Gestalt marker.
    @Suite struct Profile {
        @Test func settingsAtBoot() {
            machine_set_input_timing(20, 0, 15, 2)
            #expect(machine_set_lowmem("SdVolume", 3))
            #expect(machine_set_lowmem("CaretTime", 40))
            #expect(!machine_set_lowmem("ApplZone", 0)) // the machine's own state
            #expect(!machine_set_lowmem("NoSuchThing", 0))
            launchTestApp()
            defer {
                _ = machine_set_lowmem(nil, 0)
                machine_set_input_timing(30, 32, 16, 4)
            }
            #expect(rd32(UInt32(LM_DoubleTime)) == 20 && rd16(UInt32(LM_KeyThresh)) == 15)
            #expect(rd16(UInt32(LM_KeyRepThresh)) == 2)
            #expect(rd32(UInt32(LM_CaretTime)) == 40 && rd8(UInt32(LM_SdVolume)) == 3)
            var v: Int32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("blbx")), &v) == 0 && v >> 16 == 0x0100)
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("bbox")), &v) != 0) // not Classic's
        }

        /// The trap tables' bases, as Gestalt gives them (Cascade Light
        /// calls its traps' routines through them).
        @Test func trapTables() {
            launchTestApp()
            var os: Int32 = 0, tb: Int32 = 0, xt: Int32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("ostt")), &os) == 0 && os == 0x400)
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("tbtt")), &tb) == 0 && tb == 0xE00)
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("xttt")), &xt) == 0 && xt == 0xE00 + 0x800)
            // NewPtr's routine, and GetResource's, where the dispatcher finds them.
            #expect(rd32(UInt32(os) + 0x1E * 4) == tb_GetTrapAddress(0xA11E, true, false))
            #expect(rd32(UInt32(tb) + 0x1A0 * 4) == tb_GetTrapAddress(0xA9A0, true, true))
        }
    }

    /// A folder mounted as a volume of its own, as an application's CD.
    @Suite struct MountedVolumes {
        @Test func theApplicationsDiskIsAVolume() {
            let dir = tempDir()
            _ = FileManager.default.createFile(atPath: dir.appendingPathComponent("Readme").path, contents: Data("hi".utf8))
            machine_mount_folder(dir.path, "FREAKSHOW")
            launchTestApp()
            _ = initToolbox()
            // Index 2 is the mounted volume, with its own refnum and name.
            let pb = tb_NewPtr(Int32(HVolumeParam_SIZEOF), false, true)
            let name = tb_NewPtr(256, false, true)
            wr32(pb + UInt32(IOParam_ioNamePtr_off), name)
            wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 2)
            #expect(tb_PBHGetVInfo(pb, false) == 0)
            let vref = Int16(bitPattern: rd16(pb + UInt32(IOParam_ioVRefNum_off)))
            #expect(vref == -2)
            #expect(pstring(at: name) == "FREAKSHOW")
            // Its root is directory 2; a file there has parent 2 on that volume.
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            guestPString("Readme", at: name)
            #expect(tb_FSMakeFSSpec(vref, 2, name, spec) == 0)
            #expect(Int16(bitPattern: rd16(spec)) == -2 && rd32(spec + 2) == 2)
            // A full path by the volume's name.
            guestPString("FREAKSHOW:Readme", at: name)
            #expect(tb_FSMakeFSSpec(0, 0, name, spec) == 0)
            #expect(Int16(bitPattern: rd16(spec)) == -2)
            // A full path ignores the directory given with it, even one that doesn't exist.
            #expect(tb_FSMakeFSSpec(-2, 65546, name, spec) == 0)
        }

        /// A floppy's volume, its image in the drive, is on drive 1 with the
        /// Sony driver, as the disk in the internal drive was (Flight
        /// Simulator 1.0 checks the default volume's vcbDrvNum).
        @Test func aFloppysVolumeIsOnDriveOne() {
            let dir = tempDir()
            _ = FileManager.default.createFile(atPath: dir.appendingPathComponent("Readme").path, contents: Data("hi".utf8))
            machine_mount_floppy_folder(dir.path, "Flight")
            launchTestApp()
            _ = initToolbox()
            let pb = tb_NewPtr(Int32(HVolumeParam_SIZEOF), false, true)
            wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 2)
            #expect(tb_PBHGetVInfo(pb, false) == 0)
            #expect(rd16(pb + UInt32(HVolumeParam_ioVDrvInfo_off)) == 1)
            #expect(Int16(bitPattern: rd16(pb + UInt32(HVolumeParam_ioVDRefNum_off))) == -5)
            var found = false
            var v = rd32(UInt32(LM_VCBQHdr) + 2)
            while v != 0 {
                if rd16(v + UInt32(VCB_vcbDrvNum_off)) == 1 { found = true }
                v = rd32(v)
            }
            #expect(found)
        }

        /// The volume counts its files and folders, as programs that show a
        /// search's progress against them divide by their sum (CatFinder).
        @Test func theVolumeCountsItsFilesAndFolders() {
            let dir = tempDir()
            let sub = dir.appendingPathComponent("Folder")
            try? FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
            for url in [dir.appendingPathComponent("One"), sub.appendingPathComponent("Two"), sub.appendingPathComponent("Three")] {
                _ = FileManager.default.createFile(atPath: url.path, contents: Data("x".utf8))
            }
            machine_mount_folder(dir.path, "Counted")
            launchTestApp()
            _ = initToolbox()
            let pb = tb_NewPtr(Int32(HVolumeParam_SIZEOF), false, true)
            wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 2)
            #expect(tb_PBHGetVInfo(pb, false) == 0)
            #expect(rd32(pb + UInt32(HVolumeParam_ioVFilCnt_off)) == 3)
            #expect(rd32(pb + UInt32(HVolumeParam_ioVDirCnt_off)) == 1)
        }

        /// The boot volume's folders count the application's folder and the
        /// folders in it, as its catalog lists them (Disk Librarian makes a
        /// table of as many folders as the volume says, then walks them all).
        @Test func theBootVolumeCountsTheApplicationsFolder() {
            // A home folder of its own, beside the application's rather than
            // around it, wherever the test's folders are (an application in
            // ~ is reached through ~, not as a folder of the disk's own).
            machine_set_home_folder(tempDir().path)
            defer { machine_set_home_folder(nil) }
            func dirCount() -> UInt32 {
                _ = initToolbox()
                let pb = tb_NewPtr(Int32(HVolumeParam_SIZEOF), false, true)
                wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 1)
                #expect(tb_PBHGetVInfo(pb, false) == 0)
                return rd32(pb + UInt32(HVolumeParam_ioVDirCnt_off))
            }
            let first = launchTestApp()
            let before = dirCount()
            // The same application in a folder with two folders in it.
            let dir = tempDir()
            for name in ["A", "B", "Test App", "._Test App"] {
                let from = first.appendingPathComponent(name), to = dir.appendingPathComponent(name)
                if FileManager.default.fileExists(atPath: from.path) {
                    try? FileManager.default.copyItem(at: from, to: to)
                } else {
                    try? FileManager.default.createDirectory(at: to, withIntermediateDirectories: true)
                }
            }
            bootMachine()
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(dir.appendingPathComponent("Test App").path, &err, err.count))
            #expect(dirCount() == before + 2)
        }

        /// The boot volume's folder count is what a walk of its catalog
        /// finds but in Host, the home folder (~) and what is in it too: Disk Librarian
        /// sized its table of folders by it and wrote past its end.
        @Test func theBootVolumesFolderCountIsWhatItsCatalogHolds() throws {
            let home = tempDir()
            let inner = home.appendingPathComponent("a").appendingPathComponent("b")
            try FileManager.default.createDirectory(at: inner, withIntermediateDirectories: true)
            let doc = inner.appendingPathComponent("Doc")
            try Data("x".utf8).write(to: doc)
            machine_set_home_folder(home.path)
            defer { machine_set_home_folder(nil) }
            launchTestApp(documents: [doc.path])
            _ = initToolbox()
            let pb = tb_NewPtr(Int32(HVolumeParam_SIZEOF), false, true)
            wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 1)
            #expect(tb_PBHGetVInfo(pb, false) == 0)
            let counted = rd32(pb + UInt32(HVolumeParam_ioVDirCnt_off))
            // The folders an indexed walk of the catalog reaches.
            let cpb = tb_NewPtr(Int32(CInfoPBRec_SIZEOF), false, true), name = tb_NewPtr(256, false, true)
            var walked: UInt32 = 0
            func walk(_ dir: UInt32, depth: Int) {
                var i: Int16 = 1
                while depth < 12 {
                    gmemset(cpb, 0, UInt32(CInfoPBRec_SIZEOF))
                    wr32(cpb + UInt32(IOParam_ioNamePtr_off), name)
                    wr16(cpb + UInt32(IOParam_ioVRefNum_off), rd16(pb + UInt32(IOParam_ioVRefNum_off)))
                    wr16(cpb + UInt32(FileParam_ioFDirIndex_off), UInt16(bitPattern: i))
                    wr32(cpb + UInt32(HFileInfo_ioDirID_off), dir)
                    if tb_PBGetCatInfo(cpb, false) != 0 { break }
                    let isHost = depth == 0 && pstring(at: name) == "Host" // the host's disk: not counted
                    if rd8(cpb + UInt32(DirInfo_ioFlAttrib_off)) & 0x10 != 0 && !isHost {
                        walked += 1
                        let id = rd32(cpb + UInt32(DirInfo_ioDrDirID_off))
                        walk(id, depth: depth + 1)
                    }
                    i += 1
                }
            }
            walk(2, depth: 0)
            #expect(walked >= 3) // the System Folder, ~, a and b at least
            #expect(counted == walked, "counted \(counted), walked \(walked)")
        }

        /// The volume's counts follow what is made and removed at once, not
        /// a few seconds later: Disk Librarian asked at its start, again
        /// after its Apple menu had put Apple Menu Items and Preferences
        /// into the System Folder, and was told the first count; its table
        /// of folders was two short and it wrote past its end.
        @Test func theVolumesCountsFollowWhatIsMadeAndRemoved() {
            let app = launchTestApp()
            _ = initToolbox()
            let pb = tb_NewPtr(Int32(HVolumeParam_SIZEOF), false, true)
            func counts() -> (files: UInt32, dirs: UInt32) {
                wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 1)
                #expect(tb_PBHGetVInfo(pb, false) == 0)
                return (rd32(pb + UInt32(HVolumeParam_ioVFilCnt_off)), rd32(pb + UInt32(HVolumeParam_ioVDirCnt_off)))
            }
            func pname(_ s: String) -> UInt32 {
                let p = tb_NewPtr(256, false, true)
                guestPString(s, at: p)
                return p
            }
            let before = counts()
            let fspec = tb_NewPtr(70, false, true), dirID = tb_NewPtr(4, false, true)
            _ = tb_FSMakeFSSpec(0, 0, pname("Counted Folder"), fspec)
            #expect(tb_FSpDirCreate(fspec, 0, dirID) == 0)
            #expect(counts().dirs == before.dirs + 1)
            let file = tb_NewPtr(70, false, true)
            _ = tb_FSMakeFSSpec(0, 0, pname("Counted File"), file)
            #expect(tb_FSpCreate(file, Int32(bitPattern: fourCC("ttxt")), Int32(bitPattern: fourCC("TEXT")), 0) == 0)
            #expect(counts().files == before.files + 1)
            #expect(tb_FSpDelete(file) == 0 && tb_FSpDelete(fspec) == 0)
            #expect(counts() == before)
            // Made behind the File Manager by Blue Box itself.
            let made = app.appendingPathComponent("Made Here")
            try? FileManager.default.createDirectory(at: made, withIntermediateDirectories: true)
            fm_volume_changed()
            #expect(counts().dirs == before.dirs + 1)
            try? FileManager.default.removeItem(at: made)
            fm_volume_changed()
            #expect(counts() == before)
        }

        /// The mounted volume's drive is in the drive queue, on the CD-ROM
        /// driver (Prince of Persia 2 looks for it there and checks the
        /// driver's name), and the driver reports the drive's status.
        @Test func theVolumesDriveIsOnTheCDDriver() {
            machine_mount_folder(tempDir().path, "PoP")
            launchTestApp()
            _ = initToolbox()
            let pb = tb_NewPtr(Int32(HVolumeParam_SIZEOF), false, true)
            wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 2)
            #expect(tb_PBHGetVInfo(pb, false) == 0)
            let drive = rd16(pb + UInt32(HVolumeParam_ioVDrvInfo_off))
            let refnum = Int16(bitPattern: rd16(pb + UInt32(HVolumeParam_ioVDRefNum_off)))
            var el = rd32(UInt32(LM_DrvQHdr) + 2), found: UInt32 = 0
            while el != 0 {
                if rd16(el + UInt32(DrvQEl_dQDrive_off)) == drive { found = el }
                el = rd32(el)
            }
            #expect(found != 0)
            #expect(Int16(bitPattern: rd16(found + UInt32(DrvQEl_dQRefNum_off))) == refnum)
            #expect(rd8(found - 4) == 0x80) // write-protected
            // The unit table's entry for the driver names it.
            let dce = rd32(rd32(rd32(UInt32(LM_UTableBase)) + UInt32(-1 - Int32(refnum)) * 4))
            #expect(pstring(at: rd32(dce + UInt32(DCtlEntry_dCtlDriver_off)) + 18) == ".AppleCD")
            // Status 8: the drive's status.
            let st = tb_NewPtr(Int32(CntrlParam_SIZEOF), false, true)
            wr16(st + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: refnum))
            wr16(st + UInt32(IOParam_ioVRefNum_off), drive)
            wr16(st + UInt32(CntrlParam_csCode_off), 8)
            #expect(tb_PBStatus(st, false) == 0)
            let sts = st + UInt32(CntrlParam_csParam_off)
            #expect(rd8(sts + UInt32(DrvSts_writeProt_off)) == 0x80 && rd8(sts + UInt32(DrvSts_installed_off)) == 1)
            #expect(rd16(sts + UInt32(DrvSts_dQDrive_off)) == drive)
        }
    }
}
