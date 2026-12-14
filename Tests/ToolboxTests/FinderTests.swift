import CCore
import CPU68K
import ForkStore
import Foundation
import Testing
import Toolbox

/// Native routines for the Finder tests' callbacks: each pops its
/// arguments (sizes in bytes) and leaves a long result.
nonisolated(unsafe) var finderLaunched: [String] = []
nonisolated(unsafe) var finderStages: [UInt32] = []
nonisolated(unsafe) var finderLongBodies: [(sizes: [Int], body: ([UInt32]) -> UInt32)] = []
let finderLongTrampoline: native_fn = { c, trapword in
    guard let c else { return }
    let entry = finderLongBodies[Int(trapword)]
    let ret = cpu_pop32(c)
    var args = [UInt32]()
    for size in entry.sizes.reversed() {
        args.insert(size == 4 ? cpu_pop32(c) : UInt32(cpu_pop16(c)), at: 0)
    }
    wr32(c.pointee.a.7, entry.body(args))
    cpu_push32(c, ret)
}

func longFunction(_ sizes: [Int], _ body: @escaping ([UInt32]) -> UInt32) -> UInt32 {
    finderLongBodies.append((sizes, body))
    return native_register(finderLongTrampoline, "FinderTestProc", UInt16(finderLongBodies.count - 1))
}

extension BlueBox {
    /// What System 7.1's Finder needs from the system (M21): the Process
    /// Manager's Finder process and private calls, the desktop window, the
    /// Icon Utilities' caches, methods and labels, the disk driver's icons,
    /// zones' grow-zone functions and the Command-period checks.
    @Suite struct Finder {
        func psn(_ hi: UInt32, _ lo: UInt32) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            wr32(p, hi)
            wr32(p + 4, lo)
            return p
        }

        @Test func theRunIsTheFinderProcess() {
            launchTestApp()
            g_is_finder = true
            defer { g_is_finder = false }
            let p = psn(0, 0)
            #expect(tb_GetCurrentProcess(p) == 0 && rd32(p) == 0 && rd32(p + 4) == 0x1001)
            let info = tb_NewPtr(Int32(ProcessInfoRec_SIZEOF), false, true)
            wr32(info + UInt32(ProcessInfoRec_processInfoLength_off), UInt32(ProcessInfoRec_SIZEOF))
            #expect(tb_GetProcessInformation(p, info) == 0)
            #expect(rd32(info + UInt32(ProcessInfoRec_processType_off)) == fourCC("FNDR"))
            // First in the list, and no second Finder after it.
            let walk = psn(0, 0)
            #expect(tb_GetNextProcess(walk) == 0 && rd32(walk + 4) == 0x1001)
            let next = tb_GetNextProcess(walk)
            #expect(next != 0 || rd32(walk) == 1) // only other runs follow
            #expect(process_is_us(0, 0x1001) && process_is_us(0, 2) && !process_is_us(0, 0x1000))
            // Its Process Manager entry, and none for another.
            let entry = tb_PEntryFromProcessSerialNumber(p)
            #expect(entry != 0 && rd32(entry + 0x2C) == 0)
            #expect(tb_PEntryFromProcessSerialNumber(psn(1, 99999)) == 0)
        }

        /// SetFrontProcess brings the Finder forward, and GetFrontProcess
        /// says so until this process is brought back (FinderLaunch waits
        /// for the Finder to be in front, asking for ever).
        @Test func theFinderBroughtToTheFront() {
            launchTestApp()
            let front = psn(0, 0), us = psn(0, 0)
            #expect(tb_GetCurrentProcess(us) == 0)
            #expect(tb_SetFrontProcess(psn(0, 0x1001)) == 0)
            #expect(tb_GetFrontProcess(front, 0) == 0 && rd32(front + 4) == 0x1001)
            #expect(tb_SetFrontProcess(us) == 0)
            #expect(tb_GetFrontProcess(front, 0) == 0 && rd32(front + 4) == rd32(us + 4))
        }

        @Test func volumeNotificationAndTheSystemHeap() {
            launchTestApp()
            #expect(tb_RequestVolumeNotification(0x1234, 7) == 0)
            #expect(tb_DeclineVolumeNotification(0x1234, 8) == -50) // not that refCon
            #expect(tb_DeclineVolumeNotification(0x1234, 7) == 0)
            let grow = tb_NewPtr(4, false, true), free = tb_NewPtr(4, false, true)
            #expect(tb_SystemHeapRoom(grow, free) == 0)
            #expect(rd32(free) == UInt32(tb_FreeMem(true)) && rd32(grow) == 0)
            #expect(tb_SystemHeapRoom(0, free) == 0)
            // ExpandMem, with the system heap's reserve the Finder reads.
            let em = rd32(0x2B6)
            #expect(em != 0 && rd32(em + 0x1AE) != 0)
            #expect(tb_ClearAppleMenuItems(0) == 0)
            #expect(tb_AddAppleMenuItem(0, 0, 0, 0, 0, 0, 0) == 0)
            #expect(finder_apple_menu_items() == 1)
        }

        /// The desktop window: not a window FindWindow finds, but the
        /// uncovered desktop is its visible region and its update events
        /// come behind the windows'.
        @Test func theDesktopWindow() {
            launchTestApp()
            _ = initToolbox()
            let out = tb_NewPtr(4, false, true)
            #expect(tb_NewDesktopWindow(out) == 0)
            let desk = rd32(out)
            #expect(desk != 0 && wm_desk_window() == desk)
            #expect(rd32(UInt32(LM_WindowList)) != desk)
            let wp = tb_NewPtr(4, false, true)
            #expect(tb_FindWindow(UInt32(200 << 16 | 300), wp) == 0 && rd32(wp) == 0) // inDesk
            #expect(tb_EmptyRgn(rd32(desk + UInt32(WindowRecord_updateRgn_off))) == 0)
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_CheckUpdate(ev) != 0 && rd16(ev) == 6 && rd32(ev + 2) == desk)
            tb_SetPort(desk)
            tb_BeginUpdate(desk)
            tb_EndUpdate(desk)
            #expect(tb_CheckUpdate(ev) == 0)
            // A window on it takes its place out of the visible region.
            let r = tb_NewPtr(8, false, true)
            wr16(r, 100); wr16(r + 2, 100); wr16(r + 4, 200); wr16(r + 6, 300)
            let w = tb_NewWindow(0, r, 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            let vis = rd32(desk + UInt32(GrafPort_visRgn_off))
            #expect(tb_PtInRgn(UInt32(150 << 16 | 150), vis) == 0 && tb_PtInRgn(UInt32(400 << 16 | 500), vis) != 0)
            // and what it uncovers on closing is the desktop's to draw.
            tb_DisposeWindow(w)
            #expect(tb_PtInRgn(UInt32(150 << 16 | 150), rd32(desk + UInt32(WindowRecord_updateRgn_off))) != 0)
            tb_BeginUpdate(desk)
            tb_EndUpdate(desk)
            // The Display Manager's drawing of the desktop is only its
            // pattern: no update for the Finder to draw its icons again
            // (Mac OS 9's Finder draws them calling it, for ever).
            let all = tb_NewRgn()
            tb_SetRectRgn(all, 0, 0, 2000, 2000)
            tb_DMDrawDesktopRegion(all)
            #expect(tb_EmptyRgn(rd32(desk + UInt32(WindowRecord_updateRgn_off))) != 0)
            #expect(tb_CheckUpdate(ev) == 0)
        }

        /// ResourceDispatch's private calls on a map that System 7.1's
        /// Finder makes reading an Apple menu item's resources: GetMap (0),
        /// IsThisASystemResourceMap (-1), Get/SetOverrideAttributes (8, 9),
        /// each taking its arguments off the stack.
        @Test func privateResourceMapCalls() {
            launchTestApp()
            let sysRef = rd16(UInt32(LM_SysMap))
            let words: [UInt16] = [
                0x280F,                 // move.l a7,d4
                0x598F, 0x3F3C, sysRef, // subq #4,a7; move.w #sysRef,-(a7)
                0x7000, 0xA822,         // GetMap
                0x2E1F,                 // move.l (a7)+,d7
                0x558F, 0x2F07,         // subq #2,a7; move.l d7,-(a7)
                0x70FF, 0xA822,         // IsThisASystemResourceMap
                0x1C1F,                 // move.b (a7)+,d6
                0x2F07, 0x1F3C, 0x000C, // move.l d7,-(a7); move.b #$0C,-(a7)
                0x7009, 0xA822,         // SetOverrideAttributes
                0x558F, 0x2F07,         // subq #2,a7; move.l d7,-(a7)
                0x7008, 0xA822,         // GetOverrideAttributes
                0x1A1F,                 // move.b (a7)+,d5
                0x988F,                 // sub.l a7,d4
                0xA9F4,
            ]
            let cpu = g_cpu!
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let stack = tb_NewPtr(4096, false, true)
            cpu.pointee.a.7 = stack + 4096 - 16
            cpu.pointee.pc = code
            cpu.pointee.halted = false
            _ = cpu_run(cpu, 10_000)
            #expect(String(cString: machine_halt_reason()).hasPrefix("ExitToShell"))
            #expect(cpu.pointee.d.7 == rd32(UInt32(LM_SysMapHndl)) && cpu.pointee.d.7 != 0)
            #expect(cpu.pointee.d.6 & 0xFF == 1)
            #expect(cpu.pointee.d.5 & 0xFF == 0x0C)
            #expect(cpu.pointee.d.4 == 0) // the stack as it was
            #expect(tb_GetMap(-1) == 0 && tb_IsThisASystemResourceMap(0) == 0)
        }

        /// What About This Macintosh shows: the machine's icon (Gestalt
        /// 'micn', a family in the System file) and name ('STR#' -16395
        /// by 'mach'), and temporary memory no more than the machine has
        /// left (its System Software is the total less that and the
        /// partitions: the system heap and the Finder's, not nothing).
        @Test func aboutThisMacintosh() {
            launchTestApp()
            var micn: UInt32 = 0, mach: UInt32 = 0, ram: UInt32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("micn")), &micn) == 0)
            #expect(Int16(truncatingIfNeeded: micn) == -16400)
            #expect(tb_GetResource(Int32(bitPattern: fourCC("ICN#")), Int16(truncatingIfNeeded: micn)) != 0)
            #expect(tb_GetResource(Int32(bitPattern: fourCC("icl8")), Int16(truncatingIfNeeded: micn)) != 0)
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("mach")), &mach) == 0)
            let names = tb_GetResource(Int32(bitPattern: fourCC("STR#")), -16395)
            #expect(names != 0 && rd16(rd32(names)) >= UInt16(mach))
            var p = rd32(names) + 2
            for _ in 1..<mach { p += 1 + UInt32(rd8(p)) }
            #expect(pstring(at: p).hasPrefix("Macintosh"))
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("ram ")), &ram) == 0)
            let largest = UInt32(tb_TempMaxMem(0)), free = UInt32(tb_TempFreeMem())
            let sysHeap = rd32(rd32(UInt32(LM_SysZone)))  // bkLim: the system heap's end
            #expect(largest > 0 && largest <= free && free <= ram - sysHeap)
        }

        /// Labels: System 7's, changed by SetLabel (the Labels control
        /// panel's), which the catalog keeps from run to run.
        @Test func labels() {
            let folder = launchTestApp()
            var rgb = tb_NewPtr(6, false, true), name = tb_NewPtr(256, false, true)
            #expect(tb_GetLabel(2, rgb, name) == 0 && pstring(at: name) == "Hot" && rd16(rgb) > 0xC000)
            let hot = (0..<3).map { rd16(rgb + UInt32($0 * 2)) }
            guestPString("Urgent", at: name)
            wr16(rgb, 0x1111); wr16(rgb + 2, 0x2222); wr16(rgb + 4, 0x3333)
            #expect(tb_SetLabel(2, rgb, name) == 0)
            gmemset(rgb, 0, 6)
            #expect(tb_GetLabel(2, rgb, name) == 0 && pstring(at: name) == "Urgent" && rd16(rgb + 2) == 0x2222)
            #expect(tb_GetLabel(8, rgb, name) == -50 && tb_SetLabel(0, rgb, name) == -50)
            relaunch(folder)
            rgb = tb_NewPtr(6, false, true)
            name = tb_NewPtr(256, false, true)
            #expect(tb_GetLabel(2, rgb, name) == 0 && pstring(at: name) == "Urgent" && rd16(rgb + 4) == 0x3333)
            #expect(tb_GetLabel(3, rgb, name) == 0 && pstring(at: name) == "In Progress")
            // put back for the other tests
            guestPString("Hot", at: name)
            for (i, v) in hot.enumerated() { wr16(rgb + UInt32(i * 2), v) }
            #expect(tb_SetLabel(2, rgb, name) == 0)
        }

        /// An ICN# whose mask is the top half.
        func topHalfIcon() -> UInt32 {
            let h = tb_NewHandle(256, false, true)
            for i in 0..<64 { wr8(rd32(h) + 128 + UInt32(i), 0xFF) }
            return h
        }

        /// An icon cache asks its getter for what it lacks, and keeps it;
        /// regions and hit tests follow the mask.
        @Test func iconCachesAndMasks() {
            launchTestApp()
            guestStack()
            let icon = topHalfIcon()
            var asked: [UInt32] = []
            let getter = longFunction([4, 4]) { args in
                asked.append(args[0])
                return args[0] == fourCC("ICN#") && args[1] == 0x55 ? icon : 0
            }
            let cp = tb_NewPtr(4, false, true)
            #expect(tb_MakeIconCache(cp, getter, 0x55) == 0)
            let cache = rd32(cp)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 0); wr16(r + 2, 0); wr16(r + 4, 32); wr16(r + 6, 32)
            #expect(tb_LoadIconCache(r, 0, 0, cache) == 0)
            #expect(asked.contains(fourCC("ICN#")))
            let got = tb_NewPtr(4, false, true)
            #expect(tb_GetIconFromSuite(got, cache, Int32(bitPattern: fourCC("ICN#"))) == 0 && rd32(got) == icon)
            let data = tb_NewPtr(4, false, true)
            #expect(tb_GetIconCacheData(cache, data) == 0 && rd32(data) == 0x55)
            #expect(tb_SetIconCacheData(cache, 0x66) == 0 && tb_GetIconCacheData(cache, data) == 0 && rd32(data) == 0x66)
            #expect(tb_GetIconCacheProc(cache, data) == 0 && rd32(data) == getter)
            // The mask, not the square: the top half is in, the bottom out.
            #expect(tb_PtInIconSuite(UInt32(5 << 16 | 10), r, 0, cache) != 0)
            #expect(tb_PtInIconSuite(UInt32(25 << 16 | 10), r, 0, cache) == 0)
            let rgn = tb_NewRgn()
            #expect(tb_IconSuiteToRgn(rgn, r, 0, cache) == 0)
            let box = rd32(rgn) + 2
            #expect(rd16(box) == 0 && rd16(box + 4) == 16 && rd16(box + 6) == 32)
            let test = tb_NewPtr(8, false, true)
            wr16(test, 20); wr16(test + 2, 0); wr16(test + 4, 30); wr16(test + 6, 32)
            #expect(tb_RectInIconSuite(test, r, 0, cache) == 0)
            // The same through a method (a cache for the call).
            #expect(tb_PtInIconMethod(UInt32(5 << 16 | 10), r, 0, getter, 0x55) != 0)
            #expect(tb_RectInIconMethod(test, r, 0, getter, 0x55) == 0)
            #expect(tb_IconMethodToRgn(rgn, r, 0, getter, 0x55) == 0 && rd16(rd32(rgn) + 6) == 16)
            #expect(tb_DisposeIconSuite(cache, 0) == 0)
        }

        /// A member a suite lacks is a nil handle and noErr (Icon Machine's
        /// paint pane asks an empty suite for its 'ics#'); a type that is
        /// no member of the family is paramErr.
        @Test func missingSuiteMemberIsNil() {
            launchTestApp()
            let sp = tb_NewPtr(4, false, true)
            #expect(tb_NewIconSuite(sp) == 0)
            let got = tb_NewPtr(4, false, true)
            wr32(got, 0x1234)
            #expect(tb_GetIconFromSuite(got, rd32(sp), Int32(bitPattern: fourCC("ics#"))) == 0 && rd32(got) == 0)
            #expect(tb_GetIconFromSuite(got, rd32(sp), Int32(bitPattern: fourCC("PICT"))) == -50)
            #expect(tb_GetIconFromSuite(got, 0, Int32(bitPattern: fourCC("ICN#"))) == -50)
        }

        @Test func forEachIconDoVisitsTheMembers() {
            launchTestApp()
            guestStack()
            let sp = tb_NewPtr(4, false, true)
            #expect(tb_NewIconSuite(sp) == 0)
            let suite = rd32(sp)
            let icon = topHalfIcon()
            #expect(tb_AddIconToSuite(icon, suite, Int32(bitPattern: fourCC("ICN#"))) == 0)
            var seen: [UInt32: UInt32] = [:]
            let action = pascalProc([4, 4, 4]) { args in
                seen[args[0]] = rd32(args[1])
                if args[0] == fourCC("ics#") { wr32(args[1], 0x4242) } // fill a member in
                return 0
            }
            #expect(tb_ForEachIconDo(suite, 0x101, action, 0) == 0) // ICN# and ics#
            #expect(seen[fourCC("ICN#")] == icon && seen[fourCC("ics#")] == 0 && seen.count == 2)
            let got = tb_NewPtr(4, false, true)
            #expect(tb_GetIconFromSuite(got, suite, Int32(bitPattern: fourCC("ics#"))) == 0 && rd32(got) == 0x4242)
        }

        /// The main volume's driver gives the Finder its drive icon and the
        /// drive's kind.
        @Test func diskDriverIcons() {
            launchTestApp()
            let pb = tb_NewPtr(Int32(CntrlParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: Int16(-1 - DISK_DRIVER_UNIT)))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), 1)
            wr16(pb + UInt32(CntrlParam_csCode_off), 21)
            #expect(tb_PBControl(pb, false) == 0)
            let icon = rd32(pb + UInt32(CntrlParam_csParam_off))
            #expect(icon != 0 && (0..<256).contains { rd8(icon + UInt32($0)) != 0 })
            // and after it the string Get Info shows for where it is
            // (SoftPC copies it out)
            let whereLen = rd8(icon + 256)
            #expect(whereLen > 0 && whereLen < 64)
            #expect((0..<UInt32(whereLen)).allSatisfy { (0x20..<0x7F).contains(rd8(icon + 257 + $0)) })
            wr16(pb + UInt32(CntrlParam_csCode_off), 23)
            #expect(tb_PBControl(pb, false) == 0 && rd32(pb + UInt32(CntrlParam_csParam_off)) & 0xFF == 1)
            wr16(pb + UInt32(CntrlParam_csCode_off), 99)
            #expect(tb_PBControl(pb, false) == -17)
            wr16(pb + UInt32(CntrlParam_csCode_off), 8)
            #expect(tb_PBStatus(pb, false) == 0)
        }

        /// A zone's grow-zone function is called when it is full, and the
        /// allocation tried again with what it freed (the Finder's code zone).
        @Test func growZoneFunctionsAreCalled() {
            launchTestApp()
            guestStack()
            let size: UInt32 = 4096
            let sub = tb_NewPtr(Int32(size), false, true)
            let args = tb_NewPtr(14, false, true)
            wr32(args, sub)
            wr32(args + 4, sub + size)
            wr16(args + 8, 4)
            var c = cpu68k()
            c.a.0 = args
            raw_InitZone(&c, 0xA019)
            let filler = tb_NewHandle(2048, false, false)
            #expect(filler != 0)
            var calls = 0
            let gz = longFunction([4]) { _ in
                calls += 1
                if calls > 1 { return 0 }
                tb_DisposeHandle(filler)
                return 2048
            }
            tb_SetGrowZone(gz)
            let h = tb_NewHandle(2600, false, false)
            #expect(h != 0 && calls >= 1)
            #expect(mm_check_zone(sub))
            tb_SetZone(rd32(UInt32(LM_ApplZone)))
        }

        @Test func commandPeriodChecks() {
            launchTestApp()
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            wr16(ev, 3) // keyDown
            wr32(ev + 2, 0x2F2E) // '.'
            wr16(ev + 14, 0x0100) // cmdKey
            #expect(tb_IsUserCancelEvent(ev) != 0)
            wr16(ev + 14, 0)
            #expect(tb_IsUserCancelEvent(ev) == 0)
            wr32(ev + 2, 0x351B) // Escape
            #expect(tb_IsUserCancelEvent(ev) != 0)
            wr16(ev, 1)
            #expect(tb_IsUserCancelEvent(ev) == 0)
            #expect(tb_CheckEventQueueForUserCancel(0) == 0)
            machine_post_key(0x1B, 0x35, 0, 1, 0)
            #expect(tb_CheckEventQueueForUserCancel(0) != 0)
            #expect(tb_CheckEventQueueForUserCancel(0) == 0)
        }

        func pname(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        /// A file in the test application's folder, with some data.
        func makeFile(_ folder: URL, _ name: String, _ text: String) -> UInt32 {
            try? text.write(to: folder.appendingPathComponent(name), atomically: true, encoding: .utf8)
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname(name), spec) == 0)
            return spec
        }

        /// Plain host text locked and unlocked is still plain host text: its
        /// type from its name, its Finder information kept through the lock,
        /// and no sidecar left behind (Linux keeps the lock in one).
        @Test func lockedHostTextKeepsItsType() {
            let folder = launchTestApp()
            let spec = makeFile(folder, "Note.txt", "plain")
            let host = folder.appendingPathComponent("Note.txt").path
            let side = folder.appendingPathComponent("._Note.txt").path
            defer { fork_set_locked(host, false) }
            #expect(tb_SetFLock(pname("Note.txt"), 0) == 0 && fork_locked(host))
            let info = tb_NewPtr(16, false, true)
            #expect(tb_FSpGetFInfo(spec, info) == 0 && rd32(info) == fourCC("TEXT"))
            #if !canImport(Darwin)
            // Its label set while locked (as the Finder may): the sidecar
            // written again keeps the lock.  (macOS's flag refuses the
            // write: Blue Box writes the data fork again with the sidecar.)
            wr16(info + 8, rd16(info + 8) | 0x0C)
            #expect(tb_FSpSetFInfo(spec, info) == 0)
            #expect(fork_locked(host))
            #expect(tb_FSpGetFInfo(spec, info) == 0 && rd32(info) == fourCC("TEXT") && rd16(info + 8) & 0x0E == 0x0C)
            #expect(tb_RstFLock(pname("Note.txt"), 0) == 0 && !fork_locked(host))
            wr16(info + 8, rd16(info + 8) & ~0x0E)
            #expect(tb_FSpSetFInfo(spec, info) == 0)
            #endif
            #expect(tb_RstFLock(pname("Note.txt"), 0) == 0 && !fork_locked(host))
            #expect(!FileManager.default.fileExists(atPath: side))
            #expect((try? String(contentsOfFile: host, encoding: .utf8)) == "plain")
        }

        /// A file's lock (Get Info's Locked) is the host file's locked flag
        /// (on Linux a bit in its sidecar, fork_locked):
        /// kept, shown in ioFlAttrib and nodeFlags, and it keeps the file
        /// from being written, renamed or deleted, though not moved.
        @Test func fileLocksAreKept() throws {
            let folder = launchTestApp()
            let spec = makeFile(folder, "Locked One", "keep me")
            let host = folder.appendingPathComponent("Locked One").path
            defer { fork_set_locked(host, false) }
            #expect(tb_SetFLock(pname("Locked One"), 0) == 0)
            #expect(fork_locked(host))
            let pb = catInfo(Int16(bitPattern: rd16(spec)), rd32(spec + 2), "Locked One")
            #expect(rd8(pb + UInt32(FileParam_ioFlAttrib_off)) & 1 == 1)
            #expect(tb_FSpDelete(spec) == -45)                      // fLckdErr
            #expect(tb_FSpRename(spec, pname("Renamed")) == -45)
            let rn = tb_NewPtr(2, false, true)
            #expect(tb_FSpOpenDF(spec, 2, rn) == -54)               // fsWrPerm: permErr
            // Moved into a folder, still locked.
            let sub = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true), dirID = tb_NewPtr(4, false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname("Holder"), sub) == -43)
            #expect(tb_FSpDirCreate(sub, 0, dirID) == 0)
            #expect(tb_FSpCatMove(spec, sub) == 0)
            let moved = folder.appendingPathComponent("Holder/Locked One").path
            defer { fork_set_locked(moved, false) }
            #expect(fork_locked(moved))
            // FSGetCatalogInfo's nodeFlags, and FSSetCatalogInfo unlocking it.
            let spec2 = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            #expect(tb_FSMakeFSSpec(0, Int32(bitPattern: rd32(dirID)), pname("Locked One"), spec2) == 0)
            let ref = tb_NewPtr(80, false, true), ci = tb_NewPtr(Int32(FSCatalogInfo_SIZEOF), false, true)
            #expect(tb_FSpMakeFSRef(spec2, ref) == 0)
            #expect(tb_FSGetCatalogInfo(ref, 0x2, ci, 0, 0, 0) == 0 && rd16(ci + UInt32(FSCatalogInfo_nodeFlags_off)) & 1 == 1)
            wr16(ci + UInt32(FSCatalogInfo_nodeFlags_off), 0)
            #expect(tb_FSSetCatalogInfo(ref, 0x2, ci) == 0)
            #expect(tb_FSGetCatalogInfo(ref, 0x2, ci, 0, 0, 0) == 0 && rd16(ci + UInt32(FSCatalogInfo_nodeFlags_off)) & 1 == 0)
            #expect(tb_FSpDelete(spec2) == 0)
        }

        /// System 7's volume folders are at the volume's root, and volumes
        /// say they have a desktop database, file IDs, CatSearch, deny modes,
        /// CopyFile and MoveRename.
        @Test func volumeFoldersAndParameters() {
            launchTestApp()
            let vref = tb_NewPtr(2, false, true), dir = tb_NewPtr(4, false, true)
            #expect(tb_FindFolder(-32768, Int32(bitPattern: fourCC("trsh")), 1, vref, dir) == 0)
            let pb = tb_NewPtr(Int32(CInfoPBRec_SIZEOF), false, true)
            let name = tb_NewPtr(256, false, true)
            wr32(pb + UInt32(IOParam_ioNamePtr_off), name)
            wr16(pb + UInt32(IOParam_ioVRefNum_off), rd16(vref))
            wr16(pb + UInt32(FileParam_ioFDirIndex_off), UInt16(bitPattern: -1))
            wr32(pb + UInt32(HFileInfo_ioDirID_off), rd32(dir))
            #expect(tb_PBGetCatInfo(pb, false) == 0 && pstring(at: name) == "Trash")
            #expect(rd32(pb + UInt32(DirInfo_ioDrParID_off)) == 2) // at the root
            #expect(tb_FindFolder(-32768, Int32(bitPattern: fourCC("desk")), 1, vref, dir) == 0)
            wr32(pb + UInt32(HFileInfo_ioDirID_off), rd32(dir))
            #expect(tb_PBGetCatInfo(pb, false) == 0 && pstring(at: name) == "Desktop Folder")
            #expect(rd32(pb + UInt32(DirInfo_ioDrParID_off)) == 2)

            let vp = tb_NewPtr(Int32(HParamBlockRec_SIZEOF), false, true)
            let buf = tb_NewPtr(20, false, true)
            wr16(vp + UInt32(IOParam_ioVRefNum_off), rd16(vref))
            wr32(vp + UInt32(HIoParam_ioBuffer_off), buf)
            wr32(vp + UInt32(HIoParam_ioReqCount_off), 20)
            #expect(tb_PBHGetVolParms(vp, false) == 0)
            let attrib = rd32(buf + 2)
            for bit in [6, 7, 12, 13, 14, 15] { #expect(attrib & (1 << UInt32(bit)) != 0) }
        }

        /// AliasDispatch $0A: FindFolder with an 'fld#' naming the folders it
        /// may make (System 7.6's Installer).  A type the Folder Manager
        /// knows is found as ever; one it doesn't, made in the System Folder
        /// under the 'fld#''s name, or not found when not to be made.
        @Test func findFolderWithAnFldResource() {
            launchTestApp()
            _ = initToolbox()
            func entry(_ type: String, _ name: String) -> [UInt8] {
                var e = Array(type.utf8) + [0, 0, 0, UInt8(name.utf8.count)] + Array(name.utf8)
                if e.count % 2 == 1 { e.append(0) }
                return e
            }
            let table = entry("prnt", "PrintMonitor Documents") + entry("zqzq", "Installer Things")
            let names = tb_NewHandle(Int32(table.count), false, true)
            for (i, b) in table.enumerated() { wr8(rd32(names) + UInt32(i), b) }
            let vref = tb_NewPtr(2, false, true), dir = tb_NewPtr(4, false, true)
            func push(_ v: UInt32) -> [UInt16] { [0x2F3C, hiWord(v), loWord(v)] }
            func call(_ type: String, create: Bool) -> Int16 {
                #expect(run68k([0x4267, 0x3F3C, 0x8000] + push(fourCC(type)) + [0x1F3C, create ? 1 : 0]
                               + push(vref) + push(dir) + push(names) + [0x700A, 0xA823, 0x3E1F, 0xA9F4]) == "ExitToShell")
                return Int16(truncatingIfNeeded: g_cpu!.pointee.d.7)
            }
            let sys = tb_NewPtr(4, false, true)
            #expect(tb_FindFolder(-32768, Int32(bitPattern: fourCC("macs")), 1, vref, sys) == 0)
            #expect(call("zqzr", create: true) == -43) // in no table
            #expect(call("zqzq", create: false) == -43)
            #expect(call("zqzq", create: true) == 0)
            let pb = tb_NewPtr(Int32(CInfoPBRec_SIZEOF), false, true)
            let name = tb_NewPtr(256, false, true)
            wr32(pb + UInt32(IOParam_ioNamePtr_off), name)
            wr16(pb + UInt32(IOParam_ioVRefNum_off), rd16(vref))
            wr16(pb + UInt32(FileParam_ioFDirIndex_off), UInt16(bitPattern: -1))
            wr32(pb + UInt32(HFileInfo_ioDirID_off), rd32(dir))
            #expect(tb_PBGetCatInfo(pb, false) == 0 && pstring(at: name) == "Installer Things")
            #expect(rd32(pb + UInt32(DirInfo_ioDrParID_off)) == rd32(sys))
            #expect(call("zqzq", create: false) == 0) // there now
            #expect(call("prnt", create: true) == 0)
            wr32(pb + UInt32(HFileInfo_ioDirID_off), rd32(dir))
            #expect(tb_PBGetCatInfo(pb, false) == 0 && pstring(at: name) == "PrintMonitor Documents")
        }

        /// PBHCopyFile, PBHMoveRename and PBExchangeFiles.
        @Test func copyMoveAndExchange() {
            let folder = launchTestApp()
            let a = makeFile(folder, "Alpha", "first")
            _ = makeFile(folder, "Beta", "second, longer")
            let sub = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            _ = tb_FSMakeFSSpec(0, 0, pname("Sub"), sub)
            let subID = tb_NewPtr(4, false, true)
            #expect(tb_FSpDirCreate(sub, 0, subID) == 0)
            let vref = Int16(bitPattern: rd16(a + UInt32(FSSpec_vRefNum_off)))
            let parent = rd32(a + UInt32(FSSpec_parID_off))

            let pb = tb_NewPtr(Int32(HParamBlockRec_SIZEOF), false, true)
            func setup(_ src: String, into dirID: UInt32, as copyName: String?) {
                gmemset(pb, 0, UInt32(HParamBlockRec_SIZEOF))
                wr32(pb + UInt32(IOParam_ioNamePtr_off), pname(src))
                wr16(pb + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: vref))
                wr32(pb + 48, parent)
                wr16(pb + 24, UInt16(bitPattern: vref))
                wr32(pb + 36, dirID)
                wr32(pb + 32, copyName.map { pname($0) } ?? 0)
            }
            setup("Alpha", into: rd32(subID), as: nil)
            #expect(tb_PBHCopyFile(pb, false) == 0)
            let copied = folder.appendingPathComponent("Sub/Alpha").path
            #expect((try? String(contentsOfFile: copied, encoding: .utf8)) == "first")
            #expect(FileManager.default.fileExists(atPath: folder.appendingPathComponent("Alpha").path))
            #expect(tb_PBHCopyFile(pb, false) == -48) // dupFNErr
            setup("Alpha", into: rd32(subID), as: "Gamma")
            #expect(tb_PBHMoveRename(pb, false) == 0)
            #expect(!FileManager.default.fileExists(atPath: folder.appendingPathComponent("Alpha").path))
            #expect((try? String(contentsOfFile: folder.appendingPathComponent("Sub/Gamma").path, encoding: .utf8)) == "first")

            gmemset(pb, 0, UInt32(HParamBlockRec_SIZEOF))
            wr32(pb + UInt32(IOParam_ioNamePtr_off), pname("Beta"))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: vref))
            wr32(pb + 48, parent)
            wr32(pb + 28, pname("Gamma"))
            wr32(pb + 36, rd32(subID))
            #expect(tb_PBExchangeFiles(pb, false) == 0)
            #expect((try? String(contentsOfFile: folder.appendingPathComponent("Beta").path, encoding: .utf8)) == "first")
            #expect((try? String(contentsOfFile: folder.appendingPathComponent("Sub/Gamma").path, encoding: .utf8)) == "second, longer")
        }

        /// The test application started again, in a fresh machine.
        func relaunch(_ folder: URL) {
            catalog_close()
            bootMachine()
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(folder.appendingPathComponent("Test App").path, &err, err.count))
        }

        func catInfo(_ vref: Int16, _ dir: UInt32, _ name: String?) -> UInt32 {
            let pb = tb_NewPtr(Int32(CInfoPBRec_SIZEOF), false, true)
            wr32(pb + UInt32(IOParam_ioNamePtr_off), name.map { pname($0) } ?? tb_NewPtr(256, false, true))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: vref))
            wr16(pb + UInt32(FileParam_ioFDirIndex_off), name == nil ? UInt16(bitPattern: -1) : 0)
            wr32(pb + UInt32(HFileInfo_ioDirID_off), dir)
            #expect(tb_PBGetCatInfo(pb, false) == 0)
            return pb
        }

        /// A folder's Finder information and comment are kept in the
        /// catalog: from one run to the next, and with the folder when it
        /// is renamed.
        @Test func folderInformationIsKept() {
            let folder = launchTestApp()
            try? FileManager.default.createDirectory(at: folder.appendingPathComponent("Kept"), withIntermediateDirectories: true)
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname("Kept"), spec) == 0)
            let vref = Int16(bitPattern: rd16(spec))
            let parent = rd32(spec + 2)
            var pb = catInfo(vref, parent, "Kept")
            // The window's rectangle, the icon's place, a label and the view.
            let di = (0..<16).map { UInt8($0 + 1) }, dx = (0..<16).map { UInt8(0xA0 + $0) }
            for (i, b) in di.enumerated() { wr8(pb + UInt32(DirInfo_ioDrUsrWds_off) + UInt32(i), b) }
            for (i, b) in dx.enumerated() { wr8(pb + UInt32(DirInfo_ioDrFndrInfo_off) + UInt32(i), b) }
            wr32(pb + UInt32(HFileInfo_ioDirID_off), parent)
            #expect(tb_PBSetCatInfo(pb, false) == 0)
            pb = catInfo(vref, parent, "Kept")
            #expect((0..<16).map { rd8(pb + UInt32(DirInfo_ioDrUsrWds_off) + UInt32($0)) } == di)
            #expect((0..<16).map { rd8(pb + UInt32(DirInfo_ioDrFndrInfo_off) + UInt32($0)) } == dx)

            // A comment, through the desktop database.
            let dtp = tb_NewPtr(Int32(DTPBRec_SIZEOF), false, true)
            wr16(dtp + UInt32(DTPBRec_ioVRefNum_off), UInt16(bitPattern: vref))
            #expect(tb_PBDTGetPath(dtp) == 0)
            wr32(dtp + UInt32(DTPBRec_ioNamePtr_off), pname("Kept"))
            wr32(dtp + UInt32(DTPBRec_ioDirID_off), parent)
            let text = Array("A folder to keep".utf8)
            let buf = tb_NewPtr(256, false, true)
            for (i, b) in text.enumerated() { wr8(buf + UInt32(i), b) }
            wr32(dtp + UInt32(DTPBRec_ioDTBuffer_off), buf)
            wr32(dtp + UInt32(DTPBRec_ioDTReqCount_off), UInt32(text.count))
            #expect(tb_PBDTSetComment(dtp, false) == 0)

            // Renamed, then the machine started again: all still there.
            #expect(tb_FSpRename(spec, pname("Moved")) == 0)
            relaunch(folder)
            let spec2 = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname("Moved"), spec2) == 0)
            pb = catInfo(Int16(bitPattern: rd16(spec2)), rd32(spec2 + 2), "Moved")
            #expect((0..<16).map { rd8(pb + UInt32(DirInfo_ioDrUsrWds_off) + UInt32($0)) } == di)
            let dtp2 = tb_NewPtr(Int32(DTPBRec_SIZEOF), false, true)
            wr16(dtp2 + UInt32(DTPBRec_ioVRefNum_off), rd16(spec2))
            #expect(tb_PBDTGetPath(dtp2) == 0)
            wr32(dtp2 + UInt32(DTPBRec_ioNamePtr_off), pname("Moved"))
            wr32(dtp2 + UInt32(DTPBRec_ioDirID_off), rd32(spec2 + 2))
            let out = tb_NewPtr(256, false, true)
            wr32(dtp2 + UInt32(DTPBRec_ioDTBuffer_off), out)
            wr32(dtp2 + UInt32(DTPBRec_ioDTReqCount_off), 256)
            #expect(tb_PBDTGetComment(dtp2, false) == 0)
            #expect((0..<text.count).map { rd8(out + UInt32($0)) } == text)

            // The Trash at the root is invisible until the Finder says otherwise.
            let vr = tb_NewPtr(2, false, true), dir = tb_NewPtr(4, false, true)
            #expect(tb_FindFolder(-32768, Int32(bitPattern: fourCC("trsh")), 1, vr, dir) == 0)
            pb = catInfo(Int16(bitPattern: rd16(vr)), rd32(dir), nil)
            #expect(rd16(pb + UInt32(DirInfo_ioDrUsrWds_off) + 8) & 0x4000 != 0)
        }

        /// The startup volume's Finder information (the folders the Finder
        /// reopens, chained from its third long) is kept in the catalog,
        /// from PBSetVInfo or FSSetVolumeInfo; its blessed folder is always
        /// the System Folder, and the VCB carries the rest for System 7's
        /// Finder, which reads it there.
        @Test func volumeFinderInformationIsKept() {
            let folder = launchTestApp()
            let vpb = tb_NewPtr(Int32(HParamBlockRec_SIZEOF), false, true)
            wr16(vpb + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: -1))
            #expect(tb_PBHGetVInfo(vpb, false) == 0)
            let fi = vpb + UInt32(HVolumeParam_ioVFndrInfo_off)
            let blessed = rd32(fi)
            #expect(blessed != 0)
            wr32(fi, 0x1234) // not taken: the System Folder stays blessed
            wr32(fi + 8, 0x99)
            wr32(fi + 12, 0x55)
            #expect(tb_PBSetVInfo(vpb, false) == 0)
            func vcbInfo(_ i: UInt32) -> UInt32 { rd32(rd32(UInt32(LM_VCBQHdr) + 2) + UInt32(VCB_vcbFndrInfo_off) + 4 * i) }
            #expect(vcbInfo(2) == 0x99 && vcbInfo(3) == 0x55 && vcbInfo(0) == blessed) // the VCB names it too
            relaunch(folder)
            #expect(vcbInfo(2) == 0x99 && vcbInfo(0) == blessed)
            let vpb2 = tb_NewPtr(Int32(HParamBlockRec_SIZEOF), false, true)
            wr16(vpb2 + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: -1))
            #expect(tb_PBHGetVInfo(vpb2, false) == 0)
            let fi2 = vpb2 + UInt32(HVolumeParam_ioVFndrInfo_off)
            #expect(rd32(fi2) == blessed && rd32(fi2 + 8) == 0x99 && rd32(fi2 + 12) == 0x55)
            // FSGetVolumeInfo and FSSetVolumeInfo's finderInfo (kFSVolInfoFinderInfo).
            let info = tb_NewPtr(Int32(FSVolumeInfo_SIZEOF), false, true)
            #expect(tb_FSGetVolumeInfo(-1, 0, 0, 0x1000, info, 0, 0) == 0)
            let vfi = info + UInt32(FSVolumeInfo_finderInfo_off)
            #expect(rd32(vfi) == blessed && rd32(vfi + 8) == 0x99)
            wr32(vfi + 8, 0x77)
            #expect(tb_FSSetVolumeInfo(-1, 0x1000, info) == 0)
            #expect(tb_PBHGetVInfo(vpb2, false) == 0 && rd32(fi2 + 8) == 0x77 && vcbInfo(2) == 0x77)
        }

        /// Mac OS 8's Finder sends its Quit All Applications to the system
        /// process with AESend, a reply queued and a return ID of its own
        /// ('shut' or 'rest', a long): once the other runs have quit, the
        /// answer comes back with that return ID and no error, and the Finder
        /// then shuts down by itself. (Sent a Quit instead, it tore down
        /// while its desktop rebuild was still walking a CD.)
        @Test func quitAllSentToTheSystemProcessIsAnswered() {
            launchTestApp(sizeFlags: 0x0040) // takes high-level events
            guestStack()
            let runs = testTempRoot.path + "/" + "bbr-" + UUID().uuidString.prefix(8).lowercased()
            aem_set_socket_folder(runs)
            defer { aem_set_socket_folder(nil); try? FileManager.default.removeItem(atPath: runs) }
            g_is_finder = true
            defer { g_is_finder = false }
            func code(_ s: String) -> Int32 { Int32(bitPattern: fourCC(s)) }
            let target = tb_NewPtr(8, false, true), evt = tb_NewPtr(8, false, true), reply = tb_NewPtr(8, false, true)
            let system = psn(0, 1)
            #expect(tb_AECreateDesc(code("psn "), system, 8, target) == 0)
            #expect(tb_AECreateAppleEvent(code("aevt"), code("quia"), target, -1, 0, evt) == 0)
            let shut = tb_NewPtr(4, false, true)
            wr32(shut, fourCC("shut"))
            #expect(tb_AEPutAttributePtr(evt, code("rtid"), code("long"), shut, 4) == 0)
            #expect(tb_AESend(evt, reply, 2 /* kAEQueueReply */, 0, -1, 0, 0) == 0)
            var rtid: UInt32 = 0, errn: Int32 = -1
            let answer = pascalProc([4, 4, 4]) { a in
                let out = tb_NewPtr(4, false, true)
                if tb_AEGetAttributePtr(a[0], code("rtid"), code("long"), 0, out, 4, 0) == 0 { rtid = rd32(out) }
                if tb_AEGetParamPtr(a[0], code("errn"), code("long"), 0, out, 4, 0) == 0 {
                    errn = Int32(bitPattern: rd32(out))
                }
                return 0
            }
            _ = tb_AEInstallEventHandler(code("aevt"), code("ansr"), answer, 0, 0)
            let e = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            var got = false
            for _ in 0..<150 where !got {
                got = tb_GetNextEvent(0x0400, e) != 0
                if !got { usleep(20_000) }
            }
            #expect(got && rd32(e + UInt32(EventRecord_where_off)) == fourCC("ansr"))
            if got { _ = tb_AEProcessAppleEvent(e) }
            #expect(rtid == fourCC("shut") && errn == 0)
        }

        /// System 7's Finder posts it with PostHighLevelEvent, the refCon
        /// saying which ('shut' or 'rest'): it is sent a Quit, and its run
        /// ends saying the Finder shut the Mac down.
        @Test func quitAllPostedBySystem7sFinder() {
            launchTestApp(sizeFlags: 0x0040)
            let runs = testTempRoot.path + "/" + "bbr-" + UUID().uuidString.prefix(8).lowercased()
            aem_set_socket_folder(runs)
            defer { aem_set_socket_folder(nil); try? FileManager.default.removeItem(atPath: runs) }
            g_is_finder = true
            defer { g_is_finder = false; _ = shutdown_exit_reason() }
            let evt = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true), receiver = tb_NewPtr(8, false, true)
            wr16(evt, 23)
            wr32(evt + 2, fourCC("aevt"))
            wr32(evt + UInt32(EventRecord_where_off), fourCC("quia"))
            wr32(receiver, 0)
            wr32(receiver + 4, 1) // the system process
            #expect(tb_PostHighLevelEvent(evt, receiver, Int32(bitPattern: fourCC("shut")), 0, 0, 0x8000 /* receiverIDisPSN */) == 0)
            let e = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            var got = false
            for _ in 0..<150 where !got {
                got = tb_GetNextEvent(0x0400, e) != 0
                if !got { usleep(20_000) }
            }
            #expect(got && rd32(e + UInt32(EventRecord_where_off)) == fourCC("quit"))
            #expect(String(cString: shutdown_exit_reason()) == "ExitToShell (the Finder shut the Mac down)")
            #expect(String(cString: shutdown_exit_reason()) == "ExitToShell") // said once
        }

        /// A Finder's run gets the System Folder a Mac had: the Finder in it
        /// (a link to the one run) and a stand-in for each file its 'oktb'
        /// 128 lists, which Mac OS 8's Finder checks for at Shut Down.
        @Test func theFinderInTheSystemFolder() throws {
            bootMachine()
            let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0))
            var oktb = be16(2)
            for (t, c, f, n) in [("INIT", "appr", "extn", "Appearance Extension"),
                                 ("shlb", "encv", "extn", "Text Encoding Converter")] {
                oktb += Array(t.utf8) + Array(c.utf8) + Array(f.utf8) + [UInt8(n.utf8.count)] + Array(n.utf8)
                if oktb.count % 2 == 1 { oktb.append(0) }
            }
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: cat(be32(40), be32(256), be32(8), be32(32), jt)),
                TestResource(type: "CODE", id: 1, data: cat(be16(0), be16(1), be16(0xA9F4))),
                TestResource(type: "oktb", id: 128, data: oktb),
            ])
            let dir = tempDir()
            let path = dir.appendingPathComponent("Finder").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            withUnsafeMutableBytes(of: &f.finder_info) { b in
                for (i, ch) in Array("FNDRMACS".utf8).enumerated() { b[i] = ch }
            }
            f.has_finder_info = true
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))
            #expect(machine_launch(path, &err, err.count))
            defer { g_is_finder = false }
            #expect(machine_is_finder())
            let sys = String(cString: fm_system_folder_host())
            let link = try FileManager.default.destinationOfSymbolicLink(atPath: sys + "/Finder")
            #expect(URL(fileURLWithPath: link).resolvingSymlinksInPath() == URL(fileURLWithPath: path).resolvingSymlinksInPath())
            #expect(FileManager.default.fileExists(atPath: sys + "/._Finder"))
            for (name, type) in [("Appearance Extension", "INITappr"), ("Text Encoding Converter", "shlbencv")] {
                var mf = mac_file()
                #expect(appledouble_read(sys + "/Extensions/" + name, &mf, &err, err.count))
                let got = withUnsafeBytes(of: mf.finder_info) { Array($0.prefix(8)) }
                #expect(got == Array(type.utf8), "\(name)")
                mac_file_free(&mf)
            }
        }

        /// The desktop database in the catalog: new the first time it is
        /// opened, then the applications and icons programs add, kept from
        /// run to run until it is reset.
        @Test func desktopDatabaseIsKept() {
            let folder = launchTestApp()
            let dtp = tb_NewPtr(Int32(DTPBRec_SIZEOF), false, true)
            wr16(dtp + UInt32(DTPBRec_ioVRefNum_off), UInt16(bitPattern: -1))
            #expect(tb_PBDTOpenInform(dtp) == 0)
            let first = rd32(dtp + UInt32(DTPBRec_ioTagInfo_off))
            #expect(tb_PBDTOpenInform(dtp) == 0 && rd32(dtp + UInt32(DTPBRec_ioTagInfo_off)) == 0)
            _ = first // new unless an earlier test opened it

            try? "x".write(to: folder.appendingPathComponent("Tool"), atomically: true, encoding: .utf8)
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname("Tool"), spec) == 0)
            wr32(dtp + UInt32(DTPBRec_ioNamePtr_off), pname("Tool"))
            wr32(dtp + UInt32(DTPBRec_ioDirID_off), rd32(spec + 2))
            wr32(dtp + UInt32(DTPBRec_ioFileCreator_off), fourCC("TOOL"))
            wr32(dtp + UInt32(DTPBRec_ioTagInfo_off), 0)
            #expect(tb_PBDTAddAPPL(dtp, false) == 0)
            let icon = (0..<256).map { UInt8(truncatingIfNeeded: $0 * 7) }
            let buf = tb_NewPtr(1024, false, true)
            for (i, b) in icon.enumerated() { wr8(buf + UInt32(i), b) }
            wr32(dtp + UInt32(DTPBRec_ioDTBuffer_off), buf)
            wr32(dtp + UInt32(DTPBRec_ioDTReqCount_off), 256)
            wr32(dtp + UInt32(DTPBRec_ioFileType_off), fourCC("TDOC"))
            wr8(dtp + UInt32(DTPBRec_ioIconType_off), 1)
            #expect(tb_PBDTAddIcon(dtp, false) == 0)
            wr32(dtp + UInt32(DTPBRec_ioDTLgLen_off), 0)
            #expect(tb_PBDTGetInfo(dtp, false) == 0 && rd32(dtp + UInt32(DTPBRec_ioDTLgLen_off)) >= 256)

            relaunch(folder)
            let d2 = tb_NewPtr(Int32(DTPBRec_SIZEOF), false, true)
            wr16(d2 + UInt32(DTPBRec_ioVRefNum_off), UInt16(bitPattern: -1))
            #expect(tb_PBDTGetPath(d2) == 0)
            let name = tb_NewPtr(64, false, true)
            wr32(d2 + UInt32(DTPBRec_ioNamePtr_off), name)
            wr32(d2 + UInt32(DTPBRec_ioFileCreator_off), fourCC("TOOL"))
            #expect(tb_PBDTGetAPPL(d2, false) == 0 && pstring(at: name) == "Tool")
            let out = tb_NewPtr(1024, false, true)
            wr32(d2 + UInt32(DTPBRec_ioDTBuffer_off), out)
            wr32(d2 + UInt32(DTPBRec_ioDTReqCount_off), 1024)
            wr32(d2 + UInt32(DTPBRec_ioFileType_off), fourCC("TDOC"))
            wr8(d2 + UInt32(DTPBRec_ioIconType_off), 1)
            #expect(tb_PBDTGetIcon(d2, false) == 0)
            #expect((0..<256).map { rd8(out + UInt32($0)) } == icon)

            // Reset: the icons and applications go; deleted: new again.
            #expect(tb_PBDTReset(d2, false) == 0)
            #expect(tb_PBDTGetIcon(d2, false) == -5012)
            let spec2 = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname("Tool"), spec2) == 0)
            wr32(d2 + UInt32(DTPBRec_ioNamePtr_off), pname("Tool"))
            wr32(d2 + UInt32(DTPBRec_ioDirID_off), rd32(spec2 + 2))
            #expect(tb_PBDTRemoveAPPL(d2, false) == -5012)
            #expect(tb_PBDTDelete(d2, false) == 0)
            #expect(tb_PBDTOpenInform(d2) == 0 && rd32(d2 + UInt32(DTPBRec_ioTagInfo_off)) == 1)
        }

        /// The Finder goes on after it launches a program, whatever the
        /// flags: the program is its own run.
        @Test func launchingFromTheFinderGoesOn() {
            let folder = launchTestApp()
            g_is_finder = true
            defer { g_is_finder = false }
            finderLaunched = []
            machine_set_launch_handler({ path, _, _, _ in
                finderLaunched.append(String(cString: path!))
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            fm_spec_for_path(folder.appendingPathComponent("Test App").path, spec)
            let pb = tb_NewPtr(Int32(LaunchParamBlockRec_SIZEOF), false, true)
            wr16(pb + UInt32(LaunchParamBlockRec_launchBlockID_off), 0x4C43)
            wr16(pb + UInt32(LaunchParamBlockRec_launchControlFlags_off), 0) // no launchContinue
            wr32(pb + UInt32(LaunchParamBlockRec_launchAppSpec_off), spec)
            #expect(tb_LaunchApplication(pb) == 0)
            #expect(finderLaunched.count == 1 && !g_cpu!.pointee.halted)
            #expect(tb_MenuDispatchFB(pname("Test App"), 0, 1) == 0)
        }

        /// WakeUpProcess ends this process's sleep; asleep, a headless
        /// machine's clock moves on by the ticks asked for and no more.
        @Test func sleepingAndWaking() {
            launchTestApp()
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            tb_FlushEvents(-1, 0)
            var before = g_cpu!.pointee.icount
            _ = tb_WaitNextEvent(0, ev, 6, 0)
            let slept = g_cpu!.pointee.icount - before
            #expect(slept >= 6 * 166_000 && slept < 7 * 166_667 + 10_000)
            let me = psn(0, 2)
            #expect(tb_WakeUpProcess(me) == 0)
            before = g_cpu!.pointee.icount
            _ = tb_WaitNextEvent(0, ev, 60, 0)
            #expect(g_cpu!.pointee.icount - before < 200_000) // a tick at most
        }

        /// With no sleep asked for, WaitNextEvent returns at once: the
        /// clock moves on by the call's own time, not a tick (ApplLoader
        /// counts 3000 null events before it quits).
        @Test func noSleepTakesNoTick() {
            launchTestApp()
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            tb_FlushEvents(-1, 0)
            for _ in 0..<3 {
                let before = g_cpu!.pointee.icount
                _ = tb_WaitNextEvent(0, ev, 0, 0)
                #expect(g_cpu!.pointee.icount - before < 20_000)
            }
        }

        /// Quit All Applications from another program (an installer or
        /// updater making way: At Ease 2.0.3 Updater) leaves it running and
        /// answers it, as the Process Manager does once the others quit.
        @Test func quitAllFromAProgramIsAnswered() {
            launchTestApp(sizeFlags: 0x0040) // takes high-level events
            let evt = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            wr16(evt, 23)
            wr32(evt + UInt32(EventRecord_message_off), fourCC("aevt"))
            wr32(evt + UInt32(EventRecord_where_off), fourCC("quia"))
            #expect(tb_PostHighLevelEvent(evt, psn(0, 1), 0, 0, 0, 0x8000) == 0) // receiverIDisPSN
            let e = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_GetNextEvent(0x0400, e) != 0 && rd16(e) == 23)
            #expect(rd32(e + UInt32(EventRecord_message_off)) == fourCC("aevt"))
            #expect(rd32(e + UInt32(EventRecord_where_off)) == fourCC("ansr"))
            #expect(tb_GetNextEvent(0x0400, e) == 0) // and no Quit
        }

        /// Quit All Applications to the system process from the Finder
        /// asks the other runs to quit (none here: a folder of runs of the
        /// test's own), then quits it (it then shuts down).
        @Test func quitAllToTheSystemProcess() {
            launchTestApp(sizeFlags: 0x0040) // takes high-level events
            let runs = testTempRoot.path + "/" + "bbr-" + UUID().uuidString.prefix(8).lowercased()
            aem_set_socket_folder(runs)
            defer { aem_set_socket_folder(nil); try? FileManager.default.removeItem(atPath: runs) }
            g_is_finder = true
            defer { g_is_finder = false }
            let evt = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            wr16(evt, 23)
            wr32(evt + UInt32(EventRecord_message_off), fourCC("aevt"))
            wr32(evt + UInt32(EventRecord_where_off), fourCC("quia"))
            #expect(tb_PostHighLevelEvent(evt, psn(0, 1), 0, 0, 0, 0x8000) == 0) // receiverIDisPSN
            let e = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            var got = false
            for _ in 0..<100 where !got { // the others asked on a thread of its own first
                got = tb_GetNextEvent(0x0400, e) != 0
                if !got { usleep(20_000) }
            }
            #expect(got && rd16(e) == 23)
            #expect(rd32(e + UInt32(EventRecord_message_off)) == fourCC("aevt"))
            #expect(rd32(e + UInt32(EventRecord_where_off)) == fourCC("quit"))
            // An event to the Finder's own serial number is its own.
            wr32(evt + UInt32(EventRecord_where_off), fourCC("abcd"))
            #expect(tb_PostHighLevelEvent(evt, psn(0, 0x1001), 0, 0, 0, 0x8000) == 0)
            #expect(tb_GetNextEvent(0x0400, e) != 0 && rd32(e + UInt32(EventRecord_where_off)) == fourCC("abcd"))
        }

        /// The Shutdown Manager: procedures for each stage, then the run ends.
        @Test func shutdownManager() {
            launchTestApp()
            // a folder of runs of its own: the user's runs are never asked to quit
            let runs = testTempRoot.path + "/" + "bbr-" + UUID().uuidString.prefix(8).lowercased()
            aem_set_socket_folder(runs)
            defer { aem_set_socket_folder(nil); try? FileManager.default.removeItem(atPath: runs) }
            guestStack()
            finderStages = []
            let proc = native_register({ c, _ in finderStages.append(c!.pointee.d.0 & 0xFFFF) }, "SDProc", 0)
            let other = native_register({ _, _ in finderStages.append(99) }, "SDOther", 0)
            tb_ShutDwnInstall(proc, 3 | 8)  // power off or restart, and drivers
            tb_ShutDwnInstall(other, 3)
            tb_ShutDwnRemove(other)
            tb_ShutDwnStart()
            #expect(finderStages == [8, 2])
            #expect(g_cpu!.pointee.halted)
            // The program's own end, as a quit.
            #expect(String(cString: machine_halt_reason()).hasPrefix("ExitToShell"))
            #expect(String(cString: machine_halt_reason()).contains("restarted"))
        }

        /// Whose window is under the mouse: this run's, or none over the desktop.
        @Test func windowOwners() {
            launchTestApp()
            _ = initToolbox()
            let me = tb_CurrentProcessToken()
            #expect(me != 0)
            #expect(tb_ProcessTokenAt(UInt32(300 << 16 | 400)) == 0)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 100); wr16(r + 2, 100); wr16(r + 4, 200); wr16(r + 6, 300)
            _ = tb_NewWindow(0, r, 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            #expect(tb_ProcessTokenAt(UInt32(150 << 16 | 150)) == me)
        }

        /// A folder Blue Box may write gives the user every access; the
        /// Finder asks before putting things in it.
        @Test func folderAccess() {
            let folder = launchTestApp()
            try? FileManager.default.createDirectory(at: folder.appendingPathComponent("Open"), withIntermediateDirectories: true)
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname("Open"), spec) == 0)
            let pb = tb_NewPtr(Int32(CInfoPBRec_SIZEOF), false, true)
            gmemset(pb, 0xFF, UInt32(CInfoPBRec_SIZEOF))
            wr32(pb + UInt32(IOParam_ioNamePtr_off), pname("Open"))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), rd16(spec))
            wr16(pb + UInt32(FileParam_ioFDirIndex_off), 0)
            wr32(pb + UInt32(HFileInfo_ioDirID_off), rd32(spec + 2))
            wr32(pb + UInt32(IOParam_ioCompletion_off), 0)
            #expect(tb_PBGetCatInfo(pb, false) == 0)
            #expect(rd8(pb + UInt32(DirInfo_ioACUser_off)) == 0)
        }

        /// A folder's and a file's IDs on the volume are the same in the
        /// next run, and after a rename (the Finder's Put Away and aliases
        /// keep them).
        @Test func idsAreKept() {
            let disk = URL(fileURLWithPath: testDisk)
            let folder = disk.appendingPathComponent("Kept IDs \(UUID().uuidString.prefix(6))")
            try? FileManager.default.createDirectory(at: folder.appendingPathComponent("Inner"), withIntermediateDirectories: true)
            try? "x".write(to: folder.appendingPathComponent("Inner/File"), atomically: true, encoding: .utf8)
            launchTestApp()
            func ids(_ inner: String) -> (UInt32, UInt32) {
                let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
                let path = ":" + folder.lastPathComponent + ":" + inner
                #expect(tb_FSMakeFSSpec(-1, 2, pname(path + ":File"), spec) == 0)
                let pb = catInfo(-1, 2, path + ":File")
                return (rd32(spec + 2), rd32(pb + UInt32(FileParam_ioFlNum_off)))
            }
            let (dir, file) = ids("Inner")
            #expect(dir > 2 && file > 0x10000)
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            #expect(tb_FSMakeFSSpec(-1, 2, pname(":" + folder.lastPathComponent + ":Inner"), spec) == 0)
            #expect(tb_FSpRename(spec, pname("Renamed")) == 0)
            catalog_close()
            launchTestApp()
            let (dir2, file2) = ids("Renamed")
            #expect(dir2 == dir && file2 == file)
        }

        /// A mounted volume is put away: unmounted, its drive ejected, its
        /// refnum gone; the startup disk is not.
        @Test func puttingAwayAVolume() {
            let folder = launchTestApp()
            let spare = tempDir()
            bootMachine()
            machine_mount_folder(spare.path, "Spare")
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(folder.appendingPathComponent("Test App").path, &err, err.count))
            let pb = tb_NewPtr(Int32(HParamBlockRec_SIZEOF), false, true)
            let name = tb_NewPtr(64, false, true)
            func volume(_ index: Int16) -> (Int16, Int16)? {
                wr32(pb + UInt32(IOParam_ioNamePtr_off), name)
                wr16(pb + UInt32(IOParam_ioVRefNum_off), 0)
                wr16(pb + 28, UInt16(bitPattern: index)) // ioVolIndex
                guard tb_PBHGetVInfo(pb, false) == 0 else { return nil }
                return (Int16(bitPattern: rd16(pb + UInt32(IOParam_ioVRefNum_off))), Int16(bitPattern: rd16(pb + 48 - 2 + 2)))
            }
            guard let (vref, _) = volume(2) else { Issue.record("no second volume"); return }
            #expect(pstring(at: name) == "Spare")
            // Its drive, from the VCB.
            var drive: Int16 = 0
            var v = rd32(UInt32(LM_VCBQHdr) + 2)
            while v != 0 { if Int16(bitPattern: rd16(v + UInt32(VCB_vcbVRefNum_off))) == vref { drive = Int16(bitPattern: rd16(v + UInt32(VCB_vcbDrvNum_off))) }; v = rd32(v) }
            #expect(drive > 1)
            gmemset(pb, 0, UInt32(HParamBlockRec_SIZEOF))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: vref))
            #expect(tb_PBUnmountVol(pb) == 0)
            #expect(volume(2) == nil)
            wr16(pb + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: drive))
            wr32(pb + UInt32(IOParam_ioNamePtr_off), 0)
            #expect(tb_PBEject(pb) == 0) // the drive, its volume gone already
            wr16(pb + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: -1))
            #expect(tb_PBUnmountVol(pb) == -47) // fBsyErr: the startup disk
        }
    }
}
