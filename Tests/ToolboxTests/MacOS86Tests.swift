import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// What PowerPC programs see as Mac OS 8.6, and the calls of 8.5 and
    /// 8.6 they then make.
    @Suite struct MacOS86 {
        func os(_ s: String) -> Int32 { Int32(bitPattern: fourCC(s)) }
        func pname(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }
        func gestalt(_ s: String) -> UInt32? {
            var r: UInt32 = 0
            return tb_Gestalt(os(s), &r) == 0 ? r : nil
        }

        @Test func powerPCProgramsSeeMacOS86() {
            bootMachine()
            // A 68k program's view: System 7.1, without 8.5's managers,
            // with the Translation Manager and the Dictionary Manager.
            #expect(gestalt("sysv") == 0x0710)
            #expect(gestalt("menu") == nil && gestalt("wind") == nil && gestalt("qdtx") == nil)
            #expect(gestalt("xlat") == 0x9 && gestalt("dict") == 0x1 && gestalt("tree") == 0x1)
            #expect(gestalt("drag") == 0x1)
            gestalt_powerpc()
            #expect(gestalt("sysv") == 0x0922)
            #expect(rd16(UInt32(LM_SysVersion)) == 0x0922)
            #expect(gestalt("menu") == 0x1 && gestalt("wind") == 0x5)
            #expect(gestalt("cntl") == 0x1 && gestalt("dlog") == 0x1)
            #expect(gestalt("drag") == 0x1F && gestalt("xlat") == 0xD)
            #expect(gestalt("qdtx") == 0x0100 && gestalt("qdtf") == 0)
            #expect(gestalt("uisv") == 0x0002_0000 && gestalt("uisf") == 0x1)
            #expect(gestalt("tsmv") == 0x0150 && gestalt("tsma") == 0x3)
            #expect(gestalt("tmTE") == 0x1 && gestalt("tmTV") == 0x0152)
            #expect(gestalt("fbcv") == 0x0011)
            // A G4's 256 MB, more than Photoshop 6's 128 MB partition.
            #expect(gestalt("ram ") == 0x1000_0000 && gestalt("lram") == 0x1000_0000)
            // An override still wins.
            gestalt_override(fourCC("sysv"), 0x0810)
            gestalt_powerpc()
            #expect(gestalt("sysv") == 0x0810 && rd16(UInt32(LM_SysVersion)) == 0x0810)
            gestalt_init()
        }

        /// _MixedModeDispatch is a Power Mac's: a 68k Mac's GetTrapAddress
        /// finds it unimplemented (ultraSECURE's Administrator loads its
        /// PowerPC patches when it is there), a Power Mac's finds it.
        @Test func mixedModeTrapOnlyOnAPowerMac() {
            bootMachine()
            let unimp = tb_GetTrapAddress(0xA89F, true, true)
            #expect(tb_GetTrapAddress(0xAAFE, true, true) == unimp)
            #expect(tb_GetTrapAddress(0xAAFE, false, false) == unimp)
            #expect(tb_GetTrapAddress(0xA9F4, true, true) != unimp)
            gestalt_powerpc()
            #expect(tb_GetTrapAddress(0xAAFE, true, true) != unimp)
            gestalt_init()
        }

        @Test func lowMemoryAccessorsOf85() {
            bootMachine()
            for name in ["LMGetKeyTime", "LMSetKeyTime", "LMGetMBTicks", "LMSetMBTicks", "LMGetABusGlobals",
                         "LMSetABusGlobals"] {
                #expect(cfm_export_fn(name) != nil, "\(name)")
            }
            wr32(0x0186, 0x1234_5678)
            wr32(0x016E, 0x0000_4242)
            #expect(ilCall("LMGetKeyTime", []) == 0x1234_5678)
            #expect(ilCall("LMGetMBTicks", []) == 0x4242)
            _ = ilCall("LMSetMBTicks", [77])
            #expect(rd32(0x016E) == 77)
        }

        /// GetNextFOND: the same family's FOND in a file further down the
        /// resource chain.
        @Test func nextFONDIsFurtherDownTheChain() {
            launchTestApp()
            let spec = tb_NewPtr(70, false, true)
            let id: Int16 = 20_000
            var rns: [Int16] = []
            for (i, name) in ["FOND A", "FOND B"].enumerated() {
                _ = tb_FSMakeFSSpec(0, 0, pname(name), spec)
                tb_FSpCreateResFile(spec, os("movr"), os("FFIL"), 0)
                let rn = tb_FSpOpenResFile(spec, 3)
                let h = tb_NewHandle(4, false, true)
                wr32(rd32(h), UInt32(i + 1))
                tb_AddResource(h, os("FOND"), id, 0)
                tb_WriteResource(h)
                rns.append(rn)
            }
            // B is on top: its FOND first, then A's, then none.
            let top = tb_GetResource(os("FOND"), id)
            #expect(top != 0 && rd32(rd32(top)) == 2)
            let next = tb_GetNextFOND(top)
            #expect(next != 0 && rd32(rd32(next)) == 1)
            #expect(tb_GetNextFOND(next) == 0 && tb_ResError() == -192) // resNotFound
            #expect(tb_GetNextFOND(0) == 0)
            for rn in rns.reversed() { tb_CloseResFile(rn) }
        }

        /// NewAlias of a file not there yet: the record, and fnfErr.
        @Test func aliasOfAFileNotThereYet() {
            launchTestApp()
            let spec = tb_NewPtr(70, false, true)
            _ = tb_FSMakeFSSpec(0, 0, pname("Not Yet There"), spec)
            let out = tb_NewPtr(4, false, true)
            #expect(tb_NewAlias(0, spec, out) == -43)
            #expect(rd32(out) != 0)
            tb_DisposeHandle(rd32(out))
            #expect(tb_FSpCreate(spec, os("ttxt"), os("TEXT"), 0) == 0)
            #expect(tb_NewAlias(0, spec, out) == 0 && rd32(out) != 0)
            _ = tb_FSpDelete(spec)
        }

        /// PBHGetVInfo by index -1 with a file's name (no colon) in the
        /// block: ioVRefNum's volume, as PowerMail asks.
        @Test func volumeInfoByAFileName() {
            launchTestApp()
            let pb = tb_NewPtr(128, false, true)
            wr32(pb + UInt32(IOParam_ioNamePtr_off), pname("PMKey"))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), 0)
            wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 0xFFFF)
            #expect(tb_PBHGetVInfo(pb, false) == 0)
            // A volume name that isn't one, with its colon, is still nsvErr.
            wr32(pb + UInt32(IOParam_ioNamePtr_off), pname("No Such Disk:"))
            wr16(pb + UInt32(VolumeParam_ioVolIndex_off), 0xFFFF)
            #expect(tb_PBHGetVInfo(pb, false) == -35)
        }

        @Test func processVisibility() {
            launchTestApp()
            _ = initToolbox()
            let psn = tb_NewPtr(8, false, true)
            #expect(tb_GetCurrentProcess(psn) == 0)
            #expect(tb_IsProcessVisible(psn) == 1)
            let r = tb_NewPtr(8, false, true)
            for (i, v) in [40, 40, 140, 240].enumerated() { wr16(r + UInt32(2 * i), UInt16(v)) }
            let w = tb_NewWindow(0, r, pname("W"), 1, 0, 0xFFFF_FFFF, 1, 0)
            #expect(tb_ShowHideProcess(psn, 0) == 0)
            #expect(tb_IsProcessVisible(psn) == 0)
            #expect(rd8(w + UInt32(WindowRecord_visible_off)) == 0)
            #expect(tb_ShowHideProcess(psn, 1) == 0)
            #expect(tb_IsProcessVisible(psn) == 1)
            #expect(rd8(w + UInt32(WindowRecord_visible_off)) != 0)
            wr32(psn, 0)
            wr32(psn + 4, 0x7777)
            #expect(tb_ShowHideProcess(psn, 0) == -600) // procNotFound
            tb_DisposeWindow(w)
        }
    }
}
