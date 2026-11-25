import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// What PowerPC programs see as Mac OS 9.2.2 with CarbonLib 1.6, the
    /// calls CarbonLib 1.3 to 1.6 and Mac OS 9 added, and the setting an
    /// alert refusing the version names.
    @Suite struct MacOS9 {
        func os(_ s: String) -> Int32 { Int32(bitPattern: fourCC(s)) }
        func gestalt(_ s: String) -> UInt32? {
            var r: UInt32 = 0
            return tb_Gestalt(os(s), &r) == 0 ? r : nil
        }
        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }
        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(bitPattern: Int16(v))) }
            return p
        }
        func cfString(_ s: String) -> UInt32 {
            let c = tb_NewPtr(Int32(s.utf8.count + 1), false, true)
            for (i, b) in s.utf8.enumerated() { wr8(c + UInt32(i), b) }
            return ilCall("CFStringCreateWithCString", [0, c, 0x0800_0100]) // kCFStringEncodingUTF8
        }
        func status(_ v: UInt32) -> Int32 { Int32(bitPattern: v) }
        /// A window's content's left edge on the screen.
        func globalLeft(_ w: UInt32) -> Int { Int(wm_global_content(w).left) }

        @Test func powerPCProgramsSeeMacOS922AndCarbonLib16() {
            bootMachine()
            #expect(gestalt("sysv") == 0x0710)
            #expect(gestalt("fs  ") == 0x3)
            #expect(tb_NavLibraryVersion() == 0x0110_8000)
            gestalt_powerpc()
            #expect(gestalt("sysv") == 0x0922)
            #expect(rd16(UInt32(LM_SysVersion)) == 0x0922)
            #expect(gestalt("cbon") == 0x0160)
            #expect(gestalt("fs  ") == 0x1003) // gestaltHasHFSPlusAPIs
            #expect(tb_NavLibraryVersion() == 0x0300_8000) // Navigation Services 3.0
            // A program's own version (bluebox set ... system/carbonlib) wins.
            gestalt_override(fourCC("cbon"), 0x0140)
            gestalt_powerpc()
            #expect(gestalt("cbon") == 0x0140 && gestalt("sysv") == 0x0922)
            gestalt_init()
        }

        /// An alert refusing the version names the setting to try (the
        /// option hint the run says when it ends).
        @Test func refusalNamesTheSetting() {
            launchTestApp()
            gestalt_powerpc()
            let item = tb_NewPtr(2, true, true)
            func hint() -> (String, String) {
                var option = [CChar](repeating: 0, count: 32), value = [CChar](repeating: 0, count: 32)
                var why = [CChar](repeating: 0, count: 256)
                #expect(machine_option_hint(&option, option.count, &value, value.count, &why, why.count))
                return (String(cString: option), String(cString: value))
            }
            gestalt_override(fourCC("sysv"), 0x0860)
            _ = tb_StandardAlert(0, pstr("This program requires Mac OS 9.1 or later."), 0, 0, item)
            #expect(hint() == ("system", "9.1"))
            gestalt_override(fourCC("sysv"), 0x0922)
            _ = tb_StandardAlert(0, pstr("Sorry, this needs CarbonLib 1.1 to 1.4."), 0, 0, item)
            #expect(hint() == ("carbonlib", "1.4"))
            gestalt_init()
        }

        @Test func flattenedDescriptorsComeBackTheSame() {
            launchTestApp()
            let rec = tb_NewPtr(8, true, true)
            #expect(tb_AECreateList(0, 0, 1, rec) == 0)
            let text = pstr("hello")
            #expect(tb_AEPutParamPtr(rec, os("name"), os("TEXT"), text + 1, 5) == 0)
            #expect(ilCall("AECheckIsRecord", [rec]) & 0xFF == 1)
            let size = ilCall("AESizeOfFlattenedDesc", [rec])
            #expect(size > 16)
            let buf = tb_NewPtr(Int32(size), true, true), actual = tb_NewPtr(4, true, true)
            #expect(status(ilCall("AEFlattenDesc", [rec, buf, size - 1, actual])) == -1741) // errAEBufferTooSmall
            #expect(status(ilCall("AEFlattenDesc", [rec, buf, size, actual])) == 0 && rd32(actual) == size)
            let back = tb_NewPtr(8, true, true)
            #expect(status(ilCall("AEUnflattenDesc", [buf, back])) == 0)
            #expect(rd32(back) == fourCC("reco"))
            let out = tb_NewPtr(16, true, true), type = tb_NewPtr(4, true, true), got = tb_NewPtr(4, true, true)
            #expect(tb_AEGetParamPtr(back, os("name"), os("TEXT"), type, out, 16, got) == 0)
            #expect(rd32(got) == 5 && rd8(out) == UInt8(ascii: "h") && rd8(out + 4) == UInt8(ascii: "o"))
            ilCall("AEInitializeDesc", [back])
            #expect(rd32(back) == fourCC("null") && rd32(back + 4) == 0)
            #expect(status(ilCall("AEUnflattenDesc", [text, back])) == -1704) // errAENotAEDesc
        }

        @Test func windowGroupsLayerAndMoveTogether() {
            launchTestApp()
            _ = initToolbox()
            let a = tb_NewCWindow(0, rect(60, 40, 160, 200), pstr("A"), 1, 0, 0xFFFF_FFFF, 0, 0)
            let b = tb_NewCWindow(0, rect(80, 260, 180, 420), pstr("B"), 1, 0, 0xFFFF_FFFF, 0, 0)
            let other = tb_NewCWindow(0, rect(220, 40, 320, 200), pstr("C"), 1, 0, 0xFFFF_FFFF, 0, 0)
            let docs = ilCall("GetWindowGroupOfClass", [6]) // kDocumentWindowClass
            #expect(docs != 0 && ilCall("GetWindowGroup", [a]) == docs)
            let out = tb_NewPtr(4, true, true)
            #expect(status(ilCall("CreateWindowGroup", [0x6, out])) == 0) // move and layer together
            let g = rd32(out)
            #expect(ilCall("GetWindowGroupRetainCount", [g]) == 1)
            #expect(status(ilCall("SetWindowGroup", [a, g])) == 0 && status(ilCall("SetWindowGroup", [b, g])) == 0)
            #expect(ilCall("IsWindowContainedInGroup", [a, g]) & 0xFF == 1)
            #expect(ilCall("IsWindowContainedInGroup", [other, g]) & 0xFF == 0)
            #expect(ilCall("CountWindowGroupContents", [g, 1]) == 2) // kWindowGroupContentsReturnWindows
            // Selecting one brings the other up behind it.
            tb_SelectWindow(other)
            tb_SelectWindow(a)
            #expect(tb_FrontWindow() == a && WindowRecord_nextWindow(a) == b)
            // Moving one moves the other as much.
            let before = globalLeft(b)
            tb_MoveWindow(a, 70, 60, 0)
            #expect(globalLeft(a) == 70)
            #expect(globalLeft(b) == before + 30)
            // A higher level stays in front.
            #expect(status(ilCall("SetWindowGroupLevel", [g, 3])) == 0)
            tb_SelectWindow(other)
            #expect(tb_FrontWindow() == a)
            // Attributes, name, release.
            #expect(status(ilCall("ChangeWindowGroupAttributes", [g, 0x10, 0x2])) == 0)
            #expect(status(ilCall("GetWindowGroupAttributes", [g, out])) == 0 && rd32(out) == 0x14)
            #expect(status(ilCall("SetWindowGroupName", [g, cfString("palettes")])) == 0)
            #expect(ilCall("GetWindowGroupParent", [g]) == ilCall("GetWindowGroupOfClass", [0xFFFF_FFFF]))
            ilCall("ReleaseWindowGroup", [g])
            #expect(ilCall("GetWindowGroup", [a]) == docs)
            #expect(status(ilCall("GetWindowActivationScope", [a, out])) == 0 && rd32(out) == 2) // kWindowActivationScopeAll
        }

        @Test func scrapsByName() {
            launchTestApp()
            let ref = tb_NewPtr(4, true, true)
            #expect(status(ilCall("GetScrapByName", [cfString("com.example.private"), 0, ref])) == 0)
            let scrap = rd32(ref)
            let data = pstr("abc")
            #expect(status(ilCall("PutScrapFlavor", [scrap, fourCC("TEXT"), 0, 3, data + 1])) == 0)
            let count = tb_NewPtr(4, true, true), dest = tb_NewPtr(16, true, true)
            wr32(count, 16)
            #expect(status(ilCall("GetScrapFlavorData", [scrap, fourCC("TEXT"), count, dest])) == 0)
            #expect(rd32(count) == 3 && rd8(dest + 2) == UInt8(ascii: "c"))
            // Unicode text from the text, as the clipboard translates.
            #expect(status(ilCall("GetScrapFlavorSize", [scrap, fourCC("utxt"), count])) == 0 && rd32(count) == 6)
            // The same name is the same scrap; the clipboard is the desk scrap.
            #expect(status(ilCall("GetScrapByName", [cfString("com.example.private"), 0, ref])) == 0 && rd32(ref) == scrap)
            #expect(status(ilCall("GetScrapByName", [cfString("com.apple.scrap.clipboard"), 0, ref])) == 0)
            let current = tb_NewPtr(4, true, true)
            ilCall("GetCurrentScrap", [current])
            #expect(rd32(ref) == rd32(current))
            wr32(ref, scrap)
            #expect(status(ilCall("ClearScrap", [ref])) == 0)
            #expect(status(ilCall("GetScrapFlavorSize", [scrap, fourCC("TEXT"), count])) == -102) // noTypeErr
        }

        @Test func fontFallbackObjects() {
            launchTestApp()
            let out = tb_NewPtr(4, true, true)
            #expect(status(ilCall("ATSUCreateFontFallbacks", [out])) == 0)
            let fb = rd32(out)
            #expect(status(ilCall("ATSUSetObjFontFallbacks", [fb, 0, 0, 1])) == 0)
            let method = tb_NewPtr(2, true, true), count = tb_NewPtr(4, true, true)
            #expect(status(ilCall("ATSUGetObjFontFallbacks", [fb, 0, 0, method, count])) == 0)
            #expect(rd16(method) == 1 && rd32(count) == 0)
            #expect(status(ilCall("ATSUDisposeFontFallbacks", [fb])) == 0)
            #expect(status(ilCall("ATSUDisposeFontFallbacks", [fb])) == -50)
        }

        @Test func multiprocessingDiagnostics() {
            launchTestApp()
            let q = tb_NewPtr(4, true, true)
            #expect(status(ilCall("MPCreateQueue", [q])) == 0)
            #expect(status(ilCall("MPNotifyQueue", [rd32(q), 1, 2, 3])) == 0)
            let info = tb_NewPtr(64, true, true)
            #expect(status(ilCall("MPGetQueueInfo", [rd32(q), 0x0004_0001, info])) == 0) // kOpaqueQueueID, version 1
            #expect(rd32(info + 20) == 1 && rd32(info + 28) == 1 && rd32(info + 36) == 3)
            let id = tb_NewPtr(4, true, true)
            #expect(status(ilCall("MPGetNextQueueID", [0, id])) == 0 && rd32(id) == rd32(q))
            #expect(status(ilCall("MPGetNextQueueID", [0, id])) == -29275) // kMPIterationEndErr
            let process = tb_NewPtr(4, true, true)
            #expect(status(ilCall("MPGetNextProcessID", [process])) == 0 && rd32(process) != 0)
            let s = ilCall("_MPStatusCString", [UInt32(bitPattern: -29296)])
            #expect(rd8(s) == UInt8(ascii: "k") && rd8(s + 2) == UInt8(ascii: "P"))
        }

        @Test func powerManager21() {
            launchTestApp()
            #expect(ilCall("NumBatteriesInstalled", []) == 0)
            ilCall("EnableServerMode", [1])
            #expect(ilCall("IsServerModeEnabled", []) & 0xFF == 1)
            let entry = tb_NewPtr(16, true, true), level = tb_NewPtr(1, true, true)
            wr32(entry, 0x1234)
            #expect(status(ilCall("AddDevicePowerHandler", [entry, 0x1000, 7, 0])) == 0)
            #expect(status(ilCall("SetDevicePowerLevel", [entry, 2])) == 0)
            #expect(status(ilCall("GetDevicePowerLevel", [entry, level])) == 0 && rd8(level) == 2)
            #expect(status(ilCall("RemoveDevicePowerHandler", [entry])) == 0)
            #expect(status(ilCall("SetDevicePowerLevel", [entry, 1])) == -50)
            let pb = tb_NewPtr(116, true, true)
            #expect(status(ilCall("AddPowerSource", [pb])) == 0 && rd32(pb) != 0)
            #expect(status(ilCall("RemovePowerSource", [rd32(pb)])) == 0)
            ilCall("EnableServerMode", [0])
        }

        /// The Icon Utilities answer an empty slot for Icon Services'
        /// members (Icon Machine III asks for each).
        @Test func iconSuitesHaveIconServicesSlots() {
            launchTestApp()
            let suite = tb_NewPtr(4, true, true), icon = tb_NewPtr(4, true, true)
            #expect(tb_NewIconSuite(suite) == 0)
            #expect(tb_GetIconFromSuite(icon, rd32(suite), os("il32")) == 0 && rd32(icon) == 0)
            #expect(tb_GetIconFromSuite(icon, rd32(suite), os("t8mk")) == 0)
            #expect(tb_GetIconFromSuite(icon, rd32(suite), os("zzzz")) == -50)
        }

        @Test func controlKinds() {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewCWindow(0, rect(40, 40, 240, 340), pstr("Test"), 1, 0, 0xFFFF_FFFF, 0, 0)
            let check = tb_NewControl(w, rect(10, 10, 30, 100), pstr("Check"), 1, 0, 0, 1, 1, 0)
            let kind = tb_NewPtr(8, true, true)
            #expect(status(ilCall("GetControlKind", [check, kind])) == 0)
            #expect(rd32(kind) == fourCC("appl") && rd32(kind + 4) == fourCC("chek"))
        }
    }
}
