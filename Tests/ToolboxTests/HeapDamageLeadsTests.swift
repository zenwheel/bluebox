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
    }
}
