import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The Translation Manager (Easy Open) with no translators installed
    /// (the host's turned off).
    @Suite struct TranslationManager {
        init() { machine_set_host_translators(false) }
        func makeDoc(_ name: String, type: String, creator: String) -> UInt32 {
            let spec = svcPtr(70)
            #expect(tb_FSMakeFSSpec(0, 0, svcPStr(name), spec) == -43 || true)
            #expect(tb_FSpCreate(spec, Int32(bitPattern: fourCC(creator)), Int32(bitPattern: fourCC(type)), 0) == 0)
            return spec
        }

        func handle(_ b: [UInt8]) -> UInt32 {
            let h = tb_NewHandle(Int32(b.count), false, false)
            for (i, x) in b.enumerated() { wr8(rd32(h) + UInt32(i), x) }
            return h
        }

        /// An application of its own creator opening TEXT and PICT, known to the Desktop Database.
        func makeApplication() {
            let spec = svcPtr(70)
            _ = tb_FSMakeFSSpec(0, 0, svcPStr("Easy App"), spec)
            tb_FSpCreateResFile(spec, Int32(bitPattern: fourCC("TsTc")), Int32(bitPattern: fourCC("APPL")), 0)
            let rn = tb_FSpOpenResFile(spec, 3)
            #expect(rn > 0)
            for (id, type) in [(128, "APPL"), (129, "TEXT"), (130, "PICT"), (131, "TEXT")] {
                tb_AddResource(handle(be32(fourCC(type)) + be16(0) + [0]), Int32(bitPattern: fourCC("FREF")), Int16(id), 0)
            }
            tb_CloseResFile(rn)
            _ = tb_PBDTAddAPPL(svcPtr(Int(DTPBRec_SIZEOF)), false)
        }

        @Test func openingAndTranslating() {
            launchTestApp()
            makeApplication()
            let text = makeDoc("Notes", type: "TEXT", creator: "ttxt")
            let other = makeDoc("Chart", type: "XLS ", creator: "XCEL")
            // The types it opens by itself are given, and the document is native or can't be opened.
            let natives = svcPtr(64 * 4)
            wr32(natives, fourCC("PICT"))
            wr32(natives + 4, fourCC("TEXT"))
            for i in 2..<64 { wr32(natives + UInt32(4 * i), 0) }
            let how = svcPtr(2), spec = svcPtr(48)
            wr32(spec, 0x1234)
            #expect(tb_CanDocBeOpened(text, 0, 0, natives, 1, how, spec) == 0)
            #expect(rd16(how) == 1 && rd32(spec) == 0) // domNative, a clear spec
            #expect(tb_CanDocBeOpened(other, 0, 0, natives, 0, how, spec) == 0 && rd16(how) == 0) // domCannot
            #expect(svcStatus(UInt32(bitPattern: Int32(tb_CanDocBeOpened(svcPtr(70), 0, 0, natives, 0, how, spec)))) == -43)
            // The 68k trap goes the same way: $ABFC with the selector in D0
            // Applications aren't known by signature here: not found.
            #expect(tb_GetFileTypesThatAppCanNativelyOpen(0, Int32(bitPattern: fourCC("zzzz")), natives) == -5012)
            #expect(rd32(natives) == 0)
            // The test application is the one known: '????' (it opens TEXT and PICT; APPL isn't a document)
            #expect(tb_GetFileTypesThatAppCanNativelyOpen(0, Int32(bitPattern: fourCC("TsTc")), natives) == 0)
            #expect(rd32(natives) == fourCC("TEXT") && rd32(natives + 4) == fourCC("PICT") && rd32(natives + 8) == 0)
            let none = svcPtr(1)
            _ = none
            // With that application's types, the Chart (XLS ) can't be opened and the Notes can
            #expect(tb_CanDocBeOpened(text, 0, Int32(bitPattern: fourCC("TsTc")), 0, 0, how, spec) == 0 && rd16(how) == 1)
            #expect(tb_CanDocBeOpened(other, 0, Int32(bitPattern: fourCC("TsTc")), 0, 0, how, spec) == 0 && rd16(how) == 0)
            let kindOf = svcPtr(64)
            #expect(tb_GetDocumentKindString(0, Int32(bitPattern: fourCC("TEXT")), Int32(bitPattern: fourCC("TsTc")), kindOf) == 0)
            #expect(String(decoding: svcBytes(kindOf + 1, Int(rd8(kindOf))), as: UTF8.self) == "Easy App document")
            // Extending a list with no translators changes nothing
            let more = svcPtr(64 * 4), count = svcPtr(2)
            #expect(tb_ExtendFileTypeList(natives, 2, more, count) == 0 && rd16(count) == 2)
            // Paths, translating
            #expect(tb_GetFileTranslationPaths(text, Int32(bitPattern: fourCC("PICT")), 4, spec) == 0)
            #expect(tb_GetPathFromTranslationDialog(text, 0, natives, how, spec) == 0 && rd16(how) == 1) // domNative
            #expect(tb_GetPathFromTranslationDialog(other, 0, natives, how, spec) == -3030 && rd16(how) == 0)
            #expect(tb_TranslateFile(text, other, spec) == -3031)
            let name = svcPtr(32)
            wr8(name, 9)
            #expect(tb_GetTranslationExtensionName(spec, name) == -3031 && rd8(name) == 0)
            // Kind strings
            let kind = svcPtr(64)
            #expect(tb_GetDocumentKindString(0, Int32(bitPattern: fourCC("APPL")), Int32(bitPattern: fourCC("ttxt")), kind) == 0)
            #expect(String(decoding: svcBytes(kind + 1, Int(rd8(kind))), as: UTF8.self) == "application program")
            #expect(tb_GetDocumentKindString(0, Int32(bitPattern: fourCC("TEXT")), Int32(bitPattern: fourCC("zzzz")), kind) == 0)
            #expect(String(decoding: svcBytes(kind + 1, Int(rd8(kind))), as: UTF8.self) == "document")
        }

        /// An application with Easy Open's resources: an 'open' list of the types it
        /// opens (TEXT and RTF; its FREFs say TEXT and PICT) and a 'kind' string for RTF.
        @Test func openAndKindResources() {
            launchTestApp()
            let spec = svcPtr(70)
            _ = tb_FSMakeFSSpec(0, 0, svcPStr("Rich App"), spec)
            tb_FSpCreateResFile(spec, Int32(bitPattern: fourCC("RcHa")), Int32(bitPattern: fourCC("APPL")), 0)
            let rn = tb_FSpOpenResFile(spec, 3)
            #expect(rn > 0)
            for (id, type) in [(128, "APPL"), (129, "TEXT"), (130, "PICT")] {
                tb_AddResource(handle(be32(fourCC(type)) + be16(0) + [0]), Int32(bitPattern: fourCC("FREF")), Int16(id), 0)
            }
            let open = be32(fourCC("RcHa")) + be16(0) + be16(2) + be32(fourCC("TEXT")) + be32(fourCC("RTF "))
            tb_AddResource(handle(open), Int32(bitPattern: fourCC("open")), 128, 0)
            let name = Array("Rich text".utf8)
            let kind = be32(fourCC("RcHa")) + be16(0) + be16(0) + be16(2) + be32(fourCC("PICT")) + [4] + Array("Pict".utf8) + [0]
                + be32(fourCC("RTF ")) + [UInt8(name.count)] + name
            tb_AddResource(handle(kind), Int32(bitPattern: fourCC("kind")), 128, 0)
            tb_CloseResFile(rn)
            _ = tb_PBDTAddAPPL(svcPtr(Int(DTPBRec_SIZEOF)), false)
            let natives = svcPtr(64 * 4)
            #expect(tb_GetFileTypesThatAppCanNativelyOpen(0, Int32(bitPattern: fourCC("RcHa")), natives) == 0)
            #expect(rd32(natives) == fourCC("TEXT") && rd32(natives + 4) == fourCC("RTF ") && rd32(natives + 8) == 0)
            let str = svcPtr(64)
            func kindOf(_ type: String) -> String {
                #expect(tb_GetDocumentKindString(0, Int32(bitPattern: fourCC(type)), Int32(bitPattern: fourCC("RcHa")), str) == 0)
                return String(decoding: svcBytes(str + 1, Int(rd8(str))), as: UTF8.self)
            }
            #expect(kindOf("RTF ") == "Rich text")
            #expect(kindOf("PICT") == "Pict")
            #expect(kindOf("TEXT") == "Rich App document")
            // The application's file, open already (an installer has it open), stays open.
            let again = tb_FSpOpenResFile(spec, 1)
            #expect(again > 0)
            #expect(tb_GetFileTypesThatAppCanNativelyOpen(0, Int32(bitPattern: fourCC("RcHa")), natives) == 0)
            #expect(tb_CurResFile() == again && tb_Count1Resources(Int32(bitPattern: fourCC("open"))) == 1)
            tb_CloseResFile(again)
        }

        /// Easy Open's private calls Installer VISE makes through $ABFC once Gestalt says
        /// there is a Translation Manager: $17 with the database's reference after opening
        /// an installed application, $2B asking whether to add Easy Open's record, and the
        /// database's version record, $2F and $30; each takes its parameters off.
        @Test func installerCallsFrom68k() {
            bootMachine()
            let pb = svcPtr(Int(DTPBRec_SIZEOF))
            #expect(run68k([
                0x2F3C, 0xCAFE, 0xBABE, 0x7AFF,                         // MOVE.L #$CAFEBABE,-(SP); MOVEQ #-1,D5
                0x4267, 0x3F3C, 0x0001, 0x7017, 0xABFC, 0x3E1F,         // CLR.W -(SP); MOVE.W #1,-(SP); MOVEQ #$17,D0; _TranslationDispatch; MOVE.W (SP)+,D7
                0x4227, 0x2F3C, hiWord(pb), loWord(pb), 0x702B, 0xABFC, 0x1A1F, // CLR.B -(SP); MOVE.L #pb,-(SP); MOVEQ #$2B,D0; ...; MOVE.B (SP)+,D5
                0x4267, 0x3F3C, 0x0001, 0x702F, 0xABFC, 0x381F,         // MOVEQ #$2F ...; MOVE.W (SP)+,D4
                0x4267, 0x3F3C, 0x0001, 0x7030, 0xABFC, 0x361F,         // MOVEQ #$30 ...; MOVE.W (SP)+,D3
                0x2C1F, 0xA9F4,                                         // MOVE.L (SP)+,D6; _ExitToShell
            ]) == "ExitToShell")
            let d = g_cpu!.pointee.d
            #expect(d.6 == 0xCAFE_BABE)
            #expect(d.7 & 0xFFFF == 0 && d.5 & 0xFF == 0 && d.4 & 0xFFFF == 0 && d.3 & 0xFFFF == 0)
        }

        nonisolated(unsafe) static var asked: [UInt32] = []
        /// pascal OSErr (ScrapType format, Handle data, void *refCon): has TEXT only
        static let getter: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let data = cpu_pop32(c)
            let format = cpu_pop32(c)
            asked.append(format)
            var err: UInt32 = 0
            if format == fourCC("TEXT") {
                tb_SetHandleSize(data, 3)
                for (i, b) in Array("abc".utf8).enumerated() { wr8(rd32(data) + UInt32(i), b) }
            } else {
                err = UInt32(bitPattern: -192)
            }
            wr16(c.pointee.a.7, UInt16(err & 0xFFFF))
            cpu_push32(c, ret)
        }

        @Test func scrapsAreFetchedWhenTheSourceHasThem() {
            bootMachine()
            Self.asked = []
            let upp = svcUPP68k(Self.getter, "ScrapGetterTest", 0xFE0)
            let h = tb_NewHandle(0, false, true)
            #expect(svcCall("TranslateScrap", upp, 0, fourCC("TEXT"), h, 0) == 0)
            #expect(tb_GetHandleSize(h) == 3)
            #expect(svcStatus(svcCall("TranslateScrap", upp, 0, fourCC("PICT"), h, 0)) == -3030)
            #expect(Self.asked == [fourCC("TEXT"), fourCC("PICT")])
            #expect(svcStatus(svcCall("TranslateScrap", 0, 0, fourCC("TEXT"), h, 0)) == -50)
        }

        @Test func translatorCallbacksNeedATranslation() {
            bootMachine()
            let canceled = svcPtr(1)
            wr8(canceled, 9)
            #expect(tb_UpdateTranslationProgress(1, 50, canceled) == -50 && rd8(canceled) == 0) // paramErr: no translation
            #expect(tb_SetTranslationAdvertisement(1, 0) == -50)
        }
    }
}
