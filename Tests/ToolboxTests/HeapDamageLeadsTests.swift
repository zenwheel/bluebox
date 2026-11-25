import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Toolbox behaviour behind heap damage the corpus walk found.
    @Suite struct HeapDamageLeads {
        func rectAt(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            wr16(p, UInt16(t)); wr16(p + 2, UInt16(l)); wr16(p + 4, UInt16(b)); wr16(p + 6, UInt16(r))
            return p
        }

        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        /// PtrAndHand leaves the destination handle in A0 (Checkmate adds
        /// to a dialog's item count through it).
        @Test func ptrAndHandLeavesTheHandleInA0() {
            launchTestApp()
            _ = initToolbox()
            let p = tb_NewPtr(4, false, true), h = tb_NewHandle(2, false, true)
            #expect(run68k([0x207C, hiWord(p), loWord(p),   // MOVEA.L #p,A0
                            0x227C, hiWord(h), loWord(h),   // MOVEA.L #h,A1
                            0x7004, 0xA9EF, 0xA9F4]) == "ExitToShell") // MOVEQ #4,D0; _PtrAndHand
            #expect(g_cpu!.pointee.a.0 == h && tb_GetHandleSize(h) == 6)
        }

        /// DisposeControl(nil) disposes of nothing (BMAPEdit's every
        /// control went, all being embedded at the top level).
        @Test func disposeControlOfNilDisposesNothing() {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewCWindow(0, rectAt(40, 40, 240, 340), pstr("Test"), 1, 0, 0xFFFF_FFFF, 0, 0)
            let c = tb_NewControl(w, rectAt(10, 10, 30, 90), pstr("OK"), 1, 0, 0, 1, 0, 0)
            tb_DisposeControl(0)
            #expect(rd32(w + UInt32(WindowRecord_controlList_off)) == c)
            tb_DisposeWindow(w)
        }

        /// NewPixMap copies the device's pixel map, the pixels' address
        /// too (ZOA Demo flips its window to one it never gives pixels).
        @Test func newPixMapCopiesTheDevicesPixels() {
            launchTestApp()
            _ = initToolbox()
            let screen = rd32(rd32(rd32(rd32(UInt32(LM_MainDevice))) + UInt32(GDevice_gdPMap_off)))
            let pm = tb_NewPixMap()
            #expect(rd32(rd32(pm)) == rd32(screen) && rd32(screen) != 0)
            tb_DisposePixMap(pm)
        }

        /// A GWorld's port is a locked handle's (HyperCard hands NewGWorld
        /// one through a NewHandle patch).
        @Test func aGWorldsPortIsAHandles() {
            launchTestApp()
            _ = initToolbox()
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 8, rectAt(0, 0, 32, 32), 0, 0, 0) == 0)
            let port = rd32(gw), h = tb_RecoverHandle(port, false)
            #expect(h != 0 && rd32(h) == port && UInt8(bitPattern: tb_HGetState(h)) & 0x80 != 0)
            tb_DisposeGWorld(port)
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
        }

        /// Minimal aliases are one size whatever they name (TruePix
        /// Installer copies its second into a block its first's size).
        @Test func minimalAliasesAreOneSize() {
            launchTestApp()
            _ = initToolbox()
            var sizes: [Int32] = []
            for path in ["Macintosh HD:System Folder:", "Macintosh HD:System Folder:Preferences:A Longer Name"] {
                let bytes = Array(path.utf8)
                let p = tb_NewPtr(Int32(bytes.count), false, true)
                for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
                let out = tb_NewPtr(4, false, true)
                #expect(tb_NewAliasMinimalFromFullPath(Int16(bytes.count), p, 0, 0, out) == 0)
                sizes.append(tb_GetHandleSize(rd32(out)))
            }
            #expect(sizes[0] == sizes[1] && sizes[0] > 150)
        }

        /// The vectors nothing takes point at stubs with room after them:
        /// ProCreation Life writes through TRAP #6's as a record.
        @Test func trapVectorsHaveRoomAfterTheirStubs() {
            launchTestApp()
            let v = rd32(0x98)
            #expect(rd16(v) == 0x4E73 && mm_block_end(v) - v >= 0x30)
        }

        /// DisposeGWorld disposes of GWorlds only: RubikSolver disposes of
        /// the port GetGWorld gave it, its window, in an update.
        @Test func disposeGWorldLeavesAWindowAlone() {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewCWindow(0, rectAt(40, 40, 240, 340), pstr("Test"), 1, 0, 0xFFFF_FFFF, 0, 0)
            let vis = rd32(w + UInt32(GrafPort_visRgn_off))
            tb_DisposeGWorld(w)
            #expect(mm_handle_valid(vis) && rd32(w + UInt32(GrafPort_visRgn_off)) == vis)
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
            tb_DisposeWindow(w)
        }

        /// GetProcessInformation fills the record as far as its length
        /// says: TakeABreak's has no processAppSpec, and what follows it
        /// is no FSSpec to write.
        @Test func processInformationStopsAtTheRecordsLength() {
            launchTestApp()
            let psn = tb_NewPtr(8, false, true)
            #expect(tb_GetCurrentProcess(psn) == 0)
            let info = tb_NewPtr(64, false, true)
            let guardPtr = tb_NewPtr(4, false, true)
            wr32(info, 56)                    // System 7.0's record
            wr32(info + 56, guardPtr)         // whatever follows it
            #expect(tb_GetProcessInformation(psn, info) == 0)
            #expect(rd32(guardPtr) == 0 && tb_GetPtrSize(guardPtr) == 4)
            #expect(rd32(info + 16) == fourCC("APPL"))
            wr32(info, 60)
            let spec = tb_NewPtr(70, false, true)
            wr32(info + 56, spec)
            #expect(tb_GetProcessInformation(psn, info) == 0 && rd16(spec) != 0)
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
        }

        /// The System file opened by its place in the System Folder is a
        /// file of its own, read only: what a program does to a resource
        /// it took from there goes when it closes it (PowerStrip makes the
        /// printer's name a C string where it lies).
        @Test func theSystemFileOpenedAgainIsACopy() {
            launchTestApp()
            let vref = tb_NewPtr(2, false, true), dir = tb_NewPtr(4, false, true)
            #expect(tb_FindFolder(-32768, Int32(bitPattern: fourCC("macs")), 0, vref, dir) == 0)
            for _ in 0..<2 {
                let rn = tb_HOpenResFile(Int16(bitPattern: rd16(vref)), Int32(bitPattern: rd32(dir)), pstr("System"), 1)
                #expect(rn > 0)
                let h = tb_GetString(-8192)
                #expect(h != 0 && rd8(rd32(h)) > 0 && rd8(rd32(h)) < 64)
                wr8(rd32(h), 0x50) // made a C string of
                tb_CloseResFile(rn)
                #expect(resErr() == 0)
            }
            #expect(mm_check_zone(rd32(UInt32(LM_SysZone))))
        }

        /// The Window Manager erases on the screen: a window whose port the
        /// program has pointed at pixels of its own is left to its update,
        /// not erased in screen coordinates through it (MacCheck's buffer
        /// was smaller than its window, and SizeWindow went past it).
        @Test func windowsDrawingOffscreenAreNotErasedThroughTheirPorts() {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewWindow(0, rectAt(40, 40, 240, 340), pstr("Test"), 1, 0, 0xFFFF_FFFF, 0, 0)
            let pixels = tb_NewPtr(64, false, true), after = tb_NewPtr(16, false, true)
            for i in 0..<16 { wr8(after + UInt32(i), 0x5A) }
            wr32(w + UInt32(GrafPort_portBits_off), pixels)
            tb_SizeWindow(w, 400, 300, 1)
            #expect(rd8(after) == 0x5A && rd8(after + 15) == 0x5A)
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
            wr32(w + UInt32(GrafPort_portBits_off), rd32(UInt32(LM_ScrnBase)))
            tb_DisposeWindow(w)
        }
    }
}
