import CCore
import CPU68K
import CPUPPC
import ForkStore
import Foundation
import Testing
import Toolbox

/// A classic file written on the host: its data fork, its type and creator
/// and its resources.
func writeMacFile(_ path: String, type: String, creator: String, data: [UInt8] = [],
                  resources: [TestResource] = []) {
    var f = mac_file()
    var d = data
    var fork = resources.isEmpty ? [] : buildFork(resources)
    var fi = [UInt8](repeating: 0, count: 32)
    fi.replaceSubrange(0..<4, with: be32(fourCC(type)))
    fi.replaceSubrange(4..<8, with: be32(fourCC(creator)))
    withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: fi) }
    f.has_finder_info = true
    var err = [CChar](repeating: 0, count: 256)
    d.withUnsafeMutableBufferPointer { dp in
        fork.withUnsafeMutableBufferPointer { rp in
            f.data = dp.baseAddress
            f.data_len = dp.count
            f.rsrc = rp.baseAddress
            f.rsrc_len = rp.count
            #expect(appledouble_write(path, &f, &err, err.count))
        }
    }
}

/// A file's data fork read through the File Manager.
func guestRead(_ spec: UInt32) -> [UInt8] {
    let ref = svcPtr(2)
    guard tb_FSpOpenDF(spec, 1, ref) == 0 else { return [] }
    let pb = svcPtr(Int(IOParam_SIZEOF))
    wr16(pb + UInt32(IOParam_ioRefNum_off), rd16(ref))
    _ = tb_PBGetEOF(pb, false)
    let n = rd32(pb + UInt32(IOParam_ioMisc_off))
    let buf = svcPtr(Int(max(n, 1)))
    wr32(pb + UInt32(IOParam_ioBuffer_off), buf)
    wr32(pb + UInt32(IOParam_ioReqCount_off), n)
    wr16(pb + UInt32(IOParam_ioPosMode_off), 1)
    wr32(pb + UInt32(IOParam_ioPosOffset_off), 0)
    _ = tb_PBRead(pb, false)
    _ = tb_PBClose(pb, false)
    return svcBytes(buf, Int(n))
}

/// And written.
func guestWrite(_ spec: UInt32, _ bytes: [UInt8]) -> Int16 {
    let ref = svcPtr(2)
    let e = tb_FSpOpenDF(spec, 3, ref)
    guard e == 0 else { return e }
    let buf = svcPtr(max(bytes.count, 1))
    for (i, b) in bytes.enumerated() { wr8(buf + UInt32(i), b) }
    let pb = svcPtr(Int(IOParam_SIZEOF))
    wr16(pb + UInt32(IOParam_ioRefNum_off), rd16(ref))
    wr32(pb + UInt32(IOParam_ioBuffer_off), buf)
    wr32(pb + UInt32(IOParam_ioReqCount_off), UInt32(bytes.count))
    wr16(pb + UInt32(IOParam_ioPosMode_off), 1)
    let w = tb_PBWrite(pb, false)
    _ = tb_PBClose(pb, false)
    return w
}

func fileInfo(_ spec: UInt32) -> (String, String)? {
    let info = svcPtr(16)
    guard tb_FSpGetFInfo(spec, info) == 0 else { return nil }
    func s(_ v: UInt32) -> String { String(decoding: be32(v), as: UTF8.self) }
    return (s(rd32(info)), s(rd32(info + 4)))
}

extension BlueBox {
    /// Translation extensions (Inside Macintosh: More Macintosh Toolbox,
    /// chapter 7): a 'thng' file in the System Folder's Extensions folder,
    /// its component of type 'xlat' called as Easy Open called it.  The
    /// test's translator is a 68k code resource jumping to a routine of the
    /// test's: it makes Word 5 documents ("WORD5" ...) text or RTF, and a
    /// scrap of 'ABCD' text.
    @Suite struct TranslationExtensions {
        nonisolated(unsafe) static var calls: [Int16] = []
        nonisolated(unsafe) static var progressOK = false

        static func list(_ groups: [([[UInt32]], [[UInt32]])], entry: UInt32) -> [UInt8] {
            var b = be32(1) + be32(UInt32(groups.count))
            for (src, dst) in groups {
                for side in [src, dst] {
                    b += be32(UInt32(side.count)) + be32(entry)
                    for spec in side { b += spec.prefix(Int(entry / 4)).flatMap { be32($0) } }
                }
            }
            return b
        }

        static func fill(_ h: UInt32, _ bytes: [UInt8]) {
            tb_SetHandleSize(h, Int32(bytes.count))
            for (i, x) in bytes.enumerated() { wr8(rd32(h) + UInt32(i), x) }
        }

        /// ComponentResult (ComponentParameters *, storage), the result above them.
        static let translator: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let p = cpu_pop32(c)
            let what = Int16(bitPattern: rd16(p + 2))
            func arg(_ i: Int, _ n: Int) -> UInt32 { rd32(p + 4 + 4 * UInt32(n - 1 - i)) }
            calls.append(what)
            var r: Int32 = 0
            switch what {
            case -1, -2: r = 0
            case -3: r = [-1, -2, -3, 0, 1, 2, 3, 10, 12].contains(Int16(bitPattern: rd16(p + 4))) ? 1 : 0
            case 0:
                fill(arg(0, 1), list([([[fourCC("WD50"), 0, 0, fourCC("WDBN"), fourCC("MSWD")]],
                                       [[fourCC("TEXT"), 0, 0, fourCC("TEXT"), fourCC("ttxt")],
                                        [fourCC("RTF "), 0, 0, fourCC("RTF "), fourCC("MSWD")]])], entry: 20))
            case 1:
                let data = guestRead(arg(0, 2))
                if data.starts(with: Array("WORD5".utf8)) { wr32(arg(1, 2), fourCC("WD50")) } else { r = -102 }
            case 2: // refNum, src, srcType, srcHint, dst, dstType, dstHint
                let canceled = svcPtr(2)
                progressOK = tb_UpdateTranslationProgress(Int32(bitPattern: arg(0, 7)), 50, canceled) == 0 && rd8(canceled) == 0
                let tag = arg(5, 7) == fourCC("RTF ") ? "rtf:" : "text:"
                let body = Array(guestRead(arg(1, 7)).dropFirst(6))
                r = Int32(guestWrite(arg(4, 7), Array(tag.utf8) + body))
            case 3: // dstType, dstHint, &spec: its name
                guestPString("Letter.txt", at: arg(2, 3) + UInt32(FSSpec_name_off))
            case 10:
                fill(arg(0, 1), list([([[fourCC("ABCD"), 0]], [[fourCC("TEXT"), 0]])], entry: 8))
            case 12: // refNum, srcPtr, srcLen, srcType, srcHint, dstHandle, dstType, dstHint
                let bytes = Array("scrap:".utf8) + svcBytes(arg(1, 8), Int(arg(2, 8)))
                fill(arg(5, 8), bytes)
            default: r = Int32(bitPattern: 0x8000_8002)
            }
            wr32(c.pointee.a.7, UInt32(bitPattern: r))
            cpu_push32(c, ret)
        }

        /// The translator file in Extensions, named by flags (kSupportsFileTranslation 1,
        /// kSupportsScrapTranslation 2, kTranslatorCanGenerateFilename 4); removed after.
        static func installTranslator(flags: UInt32 = 3) -> String {
            let ext = URL(fileURLWithPath: testSystemFolder).appendingPathComponent("Extensions")
            try? FileManager.default.createDirectory(at: ext, withIntermediateDirectories: true)
            let path = ext.appendingPathComponent("Test Translators").path
            let entry = native_register(translator, "TestTranslator", 0)
            let code = be16(0x4EF9) + be32(entry)
            let thng = be32(fourCC("xlat")) + be32(fourCC("Tst1")) + be32(fourCC("TsXl")) + be32(flags) + be32(0)
                + be32(fourCC("xlat")) + be16(128) + be32(fourCC("STR ")) + be16(128) + be32(fourCC("STR ")) + be16(129)
                + be32(0) + be16(0)
            func str(_ s: String) -> [UInt8] { [UInt8(s.utf8.count)] + Array(s.utf8) }
            writeMacFile(path, type: "thng", creator: "TsXl", resources: [
                TestResource(type: "thng", id: 128, data: thng),
                TestResource(type: "xlat", id: 128, data: code),
                TestResource(type: "STR ", id: 128, data: str("Test Translator")),
                TestResource(type: "STR ", id: 129, data: str("Word 5 to text")),
            ])
            calls = []
            return path
        }

        func doc(_ name: String, _ bytes: String, type: String = "WDBN", creator: String = "MSWD") -> UInt32 {
            let spec = svcPtr(70)
            _ = tb_FSMakeFSSpec(0, 0, svcPStr(name), spec)
            #expect(tb_FSpCreate(spec, Int32(bitPattern: fourCC(creator)), Int32(bitPattern: fourCC(type)), 0) == 0)
            #expect(guestWrite(spec, Array(bytes.utf8)) == 0)
            return spec
        }

        func types(_ t: [String]) -> UInt32 {
            let p = svcPtr(64 * 4)
            for (i, s) in t.enumerated() { wr32(p + UInt32(4 * i), fourCC(s)) }
            return p
        }

        @Test func fileTranslation() {
            machine_set_host_translators(false)
            machine_set_translation_autopick(true)
            defer { machine_set_host_translators(true); machine_set_translation_autopick(false) }
            launchTestApp()
            let file = Self.installTranslator()
            defer { try? FileManager.default.removeItem(atPath: file); try? FileManager.default.removeItem(atPath: (file as NSString).deletingLastPathComponent + "/._Test Translators") }
            let letter = doc("Letter", "WORD5 Dear Sir")
            let other = doc("Other", "garbage")
            // The ways: Word 5 to text and to RTF, by the translator (what it said the document was)
            let paths = svcPtr(48 * 4)
            #expect(tb_GetFileTranslationPaths(letter, 0, 4, paths) == 2)
            #expect(rd32(paths) == fourCC("TsXl")) // the translator's manufacturer
            #expect(rd32(paths + 8) == fourCC("WD50") && rd32(paths + 28) == fourCC("TEXT") && rd32(paths + 40) == fourCC("TEXT"))
            #expect(rd32(paths + 48 + 28) == fourCC("RTF "))
            #expect(tb_GetFileTranslationPaths(letter, Int32(bitPattern: fourCC("RTF ")), 4, paths) == 1)
            #expect(rd32(paths + 28) == fourCC("RTF "))
            #expect(tb_GetFileTranslationPaths(letter, Int32(bitPattern: fourCC("PICT")), 4, paths) == 0)
            #expect(Self.calls.contains(0) && Self.calls.contains(1))
            // A Word 5 file that isn't (its translator says so) has no way
            #expect(tb_GetFileTranslationPaths(other, 0, 4, paths) == 0)
            // The translator's name
            #expect(tb_GetFileTranslationPaths(letter, Int32(bitPattern: fourCC("TEXT")), 4, paths) == 1)
            let name = svcPtr(32)
            #expect(tb_GetTranslationExtensionName(paths, name) == 0 && pstring(at: name) == "Test Translator")
            // Translated: made as the destination says, filled by the translator, with progress
            let out = svcPtr(70)
            #expect(tb_FSMakeFSSpec(0, 0, svcPStr("Letter text"), out) == -43)
            #expect(tb_TranslateFile(letter, out, paths) == 0)
            #expect(Self.progressOK)
            #expect(fileInfo(out).map { [$0.0, $0.1] } == ["TEXT", "ttxt"])
            #expect(String(decoding: guestRead(out), as: UTF8.self) == "text:Dear Sir")
            // into a file there already: only an empty one
            #expect(tb_TranslateFile(letter, out, paths) == -48)
            // CanDocBeOpened: by an application opening text, after translating
            let how = svcPtr(2), spec = svcPtr(48)
            #expect(tb_CanDocBeOpened(letter, 0, 0, types(["TEXT"]), 0, how, spec) == 0)
            #expect(rd16(how) == 2 && rd32(spec) == fourCC("TsXl") && rd32(spec + 28) == fourCC("TEXT"))
            #expect(tb_CanDocBeOpened(letter, 0, 0, types(["TEXT"]), 1, how, spec) == 0 && rd16(how) == 0)
            #expect(tb_CanDocBeOpened(letter, 0, 0, types(["****"]), 0, how, spec) == 0 && rd16(how) == 3)
            // ExtendFileTypeList: text, and the Word 5 documents made into it
            let ext = svcPtr(64 * 4), n = svcPtr(2)
            #expect(tb_ExtendFileTypeList(types(["TEXT"]), 1, ext, n) == 0)
            #expect(rd16(n) == 2 && rd32(ext) == fourCC("TEXT") && rd32(ext + 4) == fourCC("WDBN"))
            #expect(tb_ExtendFileTypeList(types(["PICT"]), 1, ext, n) == 0 && rd16(n) == 1)
            // GetPathFromTranslationDialog: one way into RTF, taken without asking
            wr16(how, 9)
            #expect(tb_GetPathFromTranslationDialog(letter, 0, types(["RTF "]), how, spec) == 0)
            #expect(rd16(how) == 2 && rd32(spec + 28) == fourCC("RTF "))
            #expect(tb_GetPathFromTranslationDialog(letter, 0, types(["WDBN"]), how, spec) == 0 && rd16(how) == 1)
            #expect(tb_GetPathFromTranslationDialog(letter, 0, types(["PICT"]), how, spec) == -3030)
            // Two ways (text and RTF): the first, chosen for the test
            #expect(tb_GetPathFromTranslationDialog(letter, 0, types(["TEXT", "RTF "]), how, spec) == 0)
            #expect(rd16(how) == 2 && rd32(spec + 28) == fourCC("TEXT"))
            // From PowerPC code, TranslationLib's (and CarbonLib's) name
            #expect(svcCall("GetFileTranslationPaths", letter, 0, 4, paths) == 2)
            // From 68k code, through $ABFC: GetFileTranslationPaths (selector $38)
            #expect(run68k([
                0x4267, 0x2F3C, hiWord(letter), loWord(letter), 0x2F3C, 0x5445, 0x5854, 0x3F3C, 0x0004,
                0x2F3C, hiWord(paths), loWord(paths), 0x7038, 0xABFC, 0x3E1F, 0xA9F4,
            ]) == "ExitToShell")
            #expect(g_cpu!.pointee.d.7 & 0xFFFF == 1)
        }

        /// Several ways: the dialog of ours asks, Return taking the first (Open),
        /// Escape cancelling.
        @Test func theChoiceDialog() {
            machine_set_host_translators(false)
            machine_set_translation_autopick(false)
            defer { machine_set_host_translators(true) }
            launchTestApp()
            _ = initToolbox()
            let file = Self.installTranslator()
            defer { try? FileManager.default.removeItem(atPath: file); try? FileManager.default.removeItem(atPath: (file as NSString).deletingLastPathComponent + "/._Test Translators") }
            let letter = doc("Letter", "WORD5 Dear Sir")
            let how = svcPtr(2), spec = svcPtr(48)
            #expect(tb_PostEvent(3, 0x240D) == 0) // Return
            #expect(tb_GetPathFromTranslationDialog(letter, 0, types(["TEXT", "RTF "]), how, spec) == 0)
            #expect(rd16(how) == 2 && rd32(spec + 28) == fourCC("TEXT"))
            #expect(tb_PostEvent(3, 0x351B) == 0) // Escape
            #expect(tb_GetPathFromTranslationDialog(letter, 0, types(["TEXT", "RTF "]), how, spec) == -128)
            #expect(rd16(how) == 0)
            #expect(tb_FrontWindow() == 0) // the dialog gone
        }

        /// The Finder's open of a document whose application is missing: an
        /// application there is that opens what a translator makes of it.
        @Test func aDocumentWhoseApplicationIsMissing() {
            machine_set_host_translators(false)
            defer { machine_set_host_translators(true) }
            let dir = launchTestApp()
            let file = Self.installTranslator()
            defer { try? FileManager.default.removeItem(atPath: file); try? FileManager.default.removeItem(atPath: (file as NSString).deletingLastPathComponent + "/._Test Translators") }
            let reader = URL(fileURLWithPath: testDiskPath).appendingPathComponent("Reader").path
            writeMacFile(reader, type: "APPL", creator: "RdEr", resources: [
                TestResource(type: "FREF", id: 128, data: be32(fourCC("APPL")) + be16(0) + [0]),
                TestResource(type: "FREF", id: 129, data: be32(fourCC("TEXT")) + be16(1) + [0]),
            ])
            defer { try? FileManager.default.removeItem(atPath: reader); try? FileManager.default.removeItem(atPath: testDiskPath + "/._Reader") }
            _ = tb_PBDTAddAPPL(svcPtr(Int(DTPBRec_SIZEOF)), false) // the applications looked for again
            let memo = dir.appendingPathComponent("Memo").path
            writeMacFile(memo, type: "WDBN", creator: "MSWD", data: Array("WORD5 Dear all".utf8))
            fm_grant(memo, false)
            var app = [CChar](repeating: 0, count: 1024), out = [CChar](repeating: 0, count: 1024)
            #expect(xlat_open_without_app(memo, &app, app.count, &out, out.count) == 0)
            #expect(String(cString: app).hasSuffix("/Reader"))
            let made = String(cString: out)
            #expect((made as NSString).lastPathComponent == "Memo (Converted)")
            let spec = svcPtr(70)
            fm_spec_for_path(made, spec)
            #expect(fileInfo(spec).map { [$0.0, $0.1] } == ["TEXT", "RdEr"])
            #expect(String(decoding: guestRead(spec), as: UTF8.self) == "text:Dear all")
            // A document nothing translates stays unopened
            let other = dir.appendingPathComponent("Junk").path
            writeMacFile(other, type: "JUNK", creator: "MSWD", data: [1, 2, 3])
            #expect(xlat_open_without_app(other, &app, app.count, &out, out.count) == -3030)
        }

        @Test func standardFileOffersAndTranslates() {
            machine_set_host_translators(false)
            machine_set_translation_autopick(true)
            defer { machine_set_host_translators(true); machine_set_translation_autopick(false) }
            let dir = launchTestApp()
            let file = Self.installTranslator(flags: 7)
            defer { try? FileManager.default.removeItem(atPath: file); try? FileManager.default.removeItem(atPath: (file as NSString).deletingLastPathComponent + "/._Test Translators") }
            let path = dir.appendingPathComponent("Memo").path
            writeMacFile(path, type: "WDBN", creator: "MSWD", data: Array("WORD5 To all".utf8))
            fm_grant(path, false)
            var list = [fourCC("TEXT")]
            var offered = [UInt32](repeating: 0, count: 8)
            #expect(xlat_extend_types(&list, 1, &offered, 8) == 2 && offered[1] == fourCC("WDBN"))
            var out = [CChar](repeating: 0, count: 1024)
            #expect(xlat_open_chosen(path, &list, 1, &out, out.count))
            // The translator named it (kTranslatorCanGenerateFilename)
            let made = String(cString: out)
            #expect((made as NSString).lastPathComponent == "Letter.txt")
            #expect(String(decoding: (try? Data(contentsOf: URL(fileURLWithPath: made))) ?? Data(), as: UTF8.self) == "text:To all")
            // A document of the type asked for isn't translated
            let text = dir.appendingPathComponent("Plain").path
            writeMacFile(text, type: "TEXT", creator: "ttxt", data: Array("x".utf8))
            #expect(!xlat_open_chosen(text, &list, 1, &out, out.count))
        }

        @Test func scrapTranslation() {
            machine_set_host_translators(false)
            defer { machine_set_host_translators(true) }
            launchTestApp()
            let file = Self.installTranslator()
            defer { try? FileManager.default.removeItem(atPath: file); try? FileManager.default.removeItem(atPath: (file as NSString).deletingLastPathComponent + "/._Test Translators") }
            // TranslateScrap: the getter has ABCD only
            let upp = svcUPP68k(Self.abcdGetter, "ABCDGetter", 0xFE0)
            let h = tb_NewHandle(0, false, true)
            #expect(svcCall("TranslateScrap", upp, 0, fourCC("TEXT"), h, 0) == 0)
            #expect(svcBytes(rd32(h), Int(tb_GetHandleSize(h))) == Array("scrap:abcd".utf8))
            #expect(svcStatus(svcCall("TranslateScrap", upp, 0, fourCC("PICT"), h, 0)) == -3030)
            // GetScrap of text when the scrap has ABCD: translated, the same until the scrap changes
            _ = tb_ZeroScrap()
            let data = svcPtr(4)
            for (i, b) in Array("wxyz".utf8).enumerated() { wr8(data + UInt32(i), b) }
            _ = tb_PutScrap(4, Int32(bitPattern: fourCC("ABCD")), data)
            let off = svcPtr(4)
            #expect(tb_GetScrap(h, Int32(bitPattern: fourCC("TEXT")), off) == 10)
            #expect(svcBytes(rd32(h), 10) == Array("scrap:wxyz".utf8))
            Self.calls = []
            #expect(tb_GetScrap(0, Int32(bitPattern: fourCC("TEXT")), off) == 10)
            #expect(!Self.calls.contains(12))
            #expect(tb_GetScrap(0, Int32(bitPattern: fourCC("PICT")), off) == -102)
        }

        /// A getter with 'ABCD' data only.
        static let abcdGetter: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let data = cpu_pop32(c)
            let format = cpu_pop32(c)
            var err: UInt32 = UInt32(bitPattern: -102)
            if format == fourCC("ABCD") {
                fill(data, Array("abcd".utf8))
                err = 0
            }
            wr16(c.pointee.a.7, UInt16(err & 0xFFFF))
            cpu_push32(c, ret)
        }
    }

    /// The host as a translator: RTF to styled text, text to RTF, images to PICT.
    @Suite struct HostTranslators {
        @Test func rtfBecomesStyledText() {
            machine_set_host_translators(true)
            machine_set_translation_autopick(true)
            defer { machine_set_translation_autopick(false) }
            let dir = launchTestApp()
            let path = dir.appendingPathComponent("Note.rtf").path
            let rtf = "{\\rtf1\\ansi\\ansicpg1252{\\fonttbl{\\f0\\fswiss Helvetica;}{\\f1\\fmodern Courier New;}}"
                + "{\\colortbl;\\red255\\green0\\blue0;}{\\*\\generator Test;}"
                + "\\f0\\fs24 Hello {\\b bold} caf\\'e9 \\u8212? {\\cf1\\f1\\fs36 red}\\par Line 2\\par}"
            try? Data(rtf.utf8).write(to: URL(fileURLWithPath: path))
            fm_grant(path, false)
            let doc = svcPtr(70)
            fm_spec_for_path(path, doc)
            #expect(fileInfo(doc)?.0 == "RTF ")
            let paths = svcPtr(48 * 4)
            #expect(tb_GetFileTranslationPaths(doc, Int32(bitPattern: fourCC("TEXT")), 4, paths) == 1)
            #expect(rd32(paths) == fourCC("blbx") && rd32(paths + 8) == fourCC("RTF "))
            let out = svcPtr(70)
            _ = tb_FSMakeFSSpec(Int16(bitPattern: rd16(doc)), Int32(bitPattern: rd32(doc + 2)), svcPStr("Note text"), out)
            #expect(tb_TranslateFile(doc, out, paths) == 0)
            #expect(fileInfo(out).map { [$0.0, $0.1] } == ["TEXT", "ttxt"])
            // MacRoman: é is $8E, the em dash $D1
            #expect(guestRead(out) == Array("Hello bold caf".utf8) + [0x8E, 0x20, 0xD1, 0x20] + Array("red\rLine 2".utf8))
            // Its styles: plain, bold, plain, then red 18-point Courier, then plain
            let rn = tb_FSpOpenResFile(out, 1)
            #expect(rn > 0)
            let styl = tb_Get1Resource(Int32(bitPattern: fourCC("styl")), 128)
            #expect(styl != 0)
            if styl != 0 {
                let p = rd32(styl)
                #expect(rd16(p) == 5)
                let run = { (i: UInt32) in p + 2 + 20 * i }
                #expect(rd32(run(1)) == 6 && rd8(run(1) + 10) == 1)          // "bold", bold
                #expect(rd8(run(2) + 10) == 0)
                #expect(rd16(run(3) + 12) == 18 && rd16(run(3) + 14) == 0xFFFF && rd16(run(3) + 16) == 0)
                #expect(rd16(run(3) + 8) == 22)                               // Courier
                #expect(rd16(run(0) + 8) == 21 && rd16(run(0) + 12) == 12)   // Helvetica 12
            }
            tb_CloseResFile(rn)
            // And back: styled text to RTF
            #expect(tb_GetFileTranslationPaths(out, Int32(bitPattern: fourCC("RTF ")), 4, paths) == 1)
            let back = svcPtr(70)
            _ = tb_FSMakeFSSpec(Int16(bitPattern: rd16(doc)), Int32(bitPattern: rd32(doc + 2)), svcPStr("Note again"), back)
            #expect(tb_TranslateFile(out, back, paths) == 0)
            let again = String(decoding: guestRead(back), as: UTF8.self)
            #expect(again.hasPrefix("{\\rtf1") && again.contains("\\b ") && again.contains("bold"))
        }

        @Test func openingAnRTFDocumentInATextProgram() {
            machine_set_host_translators(true)
            machine_set_translation_autopick(false)
            let dir = launchTestApp([TestResource(type: "FREF", id: 128, data: be32(fourCC("TEXT")) + be16(0) + [0])])
            let path = dir.appendingPathComponent("Letter.rtf").path
            try? Data("{\\rtf1\\ansi Dear friend\\par}".utf8).write(to: URL(fileURLWithPath: path))
            fm_grant(path, false)
            // An Open Documents event for it, as from the Finder: the program
            // gets the translated document instead.
            let evt = svcPtr(8), list = svcPtr(8), spec = svcPtr(70), target = svcPtr(8)
            fm_spec_for_path(path, spec)
            var psn: [UInt32] = [0, 2] // kCurrentProcess
            let psnp = svcPtr(8)
            wr32(psnp, psn[0]); wr32(psnp + 4, psn[1])
            psn = []
            #expect(tb_AECreateDesc(Int32(bitPattern: fourCC("psn ")), psnp, 8, target) == 0)
            #expect(tb_AECreateAppleEvent(Int32(bitPattern: fourCC("aevt")), Int32(bitPattern: fourCC("odoc")), target, -1, 0, evt) == 0)
            #expect(tb_AECreateList(0, 0, 0, list) == 0)
            #expect(tb_AEPutPtr(list, 1, Int32(bitPattern: fourCC("fss ")), spec, 70) == 0)
            #expect(tb_AEPutParamDesc(evt, Int32(bitPattern: fourCC("----")), list) == 0)
            xlat_open_event(evt)
            let got = svcPtr(70), kw = svcPtr(4), ty = svcPtr(4), sz = svcPtr(4)
            #expect(tb_AEGetParamDesc(evt, Int32(bitPattern: fourCC("----")), Int32(bitPattern: fourCC("list")), list) == 0)
            #expect(tb_AEGetNthPtr(list, 1, Int32(bitPattern: fourCC("fss ")), kw, ty, got, 70, sz) == 0)
            #expect(pstring(at: got + UInt32(FSSpec_name_off)) == "Letter.rtf (Converted)")
            #expect(String(decoding: guestRead(got), as: UTF8.self) == "Dear friend")
            #expect(fileInfo(got)?.0 == "TEXT")
        }

        @Test func imagesBecomePictures() throws {
            machine_set_host_translators(true)
            let dir = launchTestApp()
            guard hostimage_can_decode(fourCC("PNGf")) && hostimage_can_encode(fourCC("PNGf")) else { return }
            // A 3 by 2 PNG, red
            var rgba = [UInt8](repeating: 0, count: 3 * 2 * 4)
            for i in 0..<6 { rgba[i * 4] = 255; rgba[i * 4 + 3] = 255 }
            var png: UnsafeMutablePointer<UInt8>?
            var len = 0
            #expect(hostimage_encode(fourCC("PNGf"), &rgba, 3, 2, 1, 72, &png, &len))
            let path = dir.appendingPathComponent("dot.png").path
            try Data(bytes: png!, count: len).write(to: URL(fileURLWithPath: path))
            free(png)
            fm_grant(path, false)
            let doc = svcPtr(70)
            fm_spec_for_path(path, doc)
            let paths = svcPtr(48 * 4)
            #expect(tb_GetFileTranslationPaths(doc, Int32(bitPattern: fourCC("PICT")), 4, paths) == 1)
            let out = svcPtr(70)
            _ = tb_FSMakeFSSpec(Int16(bitPattern: rd16(doc)), Int32(bitPattern: rd32(doc + 2)), svcPStr("dot pict"), out)
            #expect(tb_TranslateFile(doc, out, paths) == 0)
            let pict = guestRead(out)
            #expect(pict.count > 512 + 10)
            // picFrame: 0, 0, 2, 3
            #expect(Array(pict[514..<522]) == be16(0) + be16(0) + be16(2) + be16(3))
            #expect(fileInfo(out)?.0 == "PICT")
            // And the picture back to PNG
            #expect(tb_GetFileTranslationPaths(out, Int32(bitPattern: fourCC("PNGf")), 4, paths) == 1)
        }
    }
}

extension BlueBox {
    /// Apple's PC Clipboard Translators (DOS Compatibility 1.0.1's, Easy
    /// Open scrap translators in 68k code) when the user has them:
    /// BLUEBOX_PC_CLIPBOARD names the file, else the corpus's copy.
    @Suite struct RealTranslators {
        static var file: String? {
            let env = ProcessInfo.processInfo.environment["BLUEBOX_PC_CLIPBOARD"]
            let corpus = NSHomeDirectory() + "/VAM/corpus/batch-0006/DOS Compatibility 1.0.1/DOS Compatibility 1.0.1/Macintosh Disk/DOS Compatibility Install/Extensions/PC Clipboard Translators"
            let path = env ?? corpus
            return FileManager.default.fileExists(atPath: path) ? path : nil
        }

        nonisolated(unsafe) static var have: [UInt32: [UInt8]] = [:]
        static let getter: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let data = cpu_pop32(c)
            let format = cpu_pop32(c)
            var err: UInt32 = UInt32(bitPattern: -102)
            if let b = have[format] {
                BlueBox.TranslationExtensions.fill(data, b)
                err = 0
            }
            wr16(c.pointee.a.7, UInt16(err & 0xFFFF))
            cpu_push32(c, ret)
        }

        @Test func pcClipboardTranslatorsTranslateText() throws {
            guard let src = Self.file else { return }
            machine_set_host_translators(false)
            defer { machine_set_host_translators(true) }
            launchTestApp()
            let ext = URL(fileURLWithPath: testSystemFolder).appendingPathComponent("Extensions")
            try? FileManager.default.createDirectory(at: ext, withIntermediateDirectories: true)
            let dst = ext.appendingPathComponent("PC Clipboard Translators").path
            let side = ext.appendingPathComponent("._PC Clipboard Translators").path
            try? FileManager.default.removeItem(atPath: dst)
            try? FileManager.default.removeItem(atPath: side)
            try FileManager.default.copyItem(atPath: src, toPath: dst)
            try FileManager.default.copyItem(atPath: (src as NSString).deletingLastPathComponent + "/._PC Clipboard Translators", toPath: side)
            defer { try? FileManager.default.removeItem(atPath: dst); try? FileManager.default.removeItem(atPath: side) }
            let upp = svcUPP68k(Self.getter, "PCGetter", 0xFE0)
            let h = tb_NewHandle(0, false, true)
            // Text to Windows text and back (é, and the line ends; the
            // translator gets its hints the right way round: gestaltTranslationMgrHintOrder)
            Self.have = [fourCC("TEXT"): Array("Caf".utf8) + [0x8E] + Array("\rLine".utf8)]
            #expect(svcCall("TranslateScrap", upp, 0, fourCC("wx !"), h, 0) == 0)
            #expect(svcBytes(rd32(h), Int(tb_GetHandleSize(h))) == Array("Caf".utf8) + [0xE9] + Array("\r\nLine".utf8))
            Self.have = [fourCC("wx !"): Array("Caf".utf8) + [0xE9] + Array("\r\nLine".utf8)]
            #expect(svcCall("TranslateScrap", upp, 0, fourCC("TEXT"), h, 0) == 0)
            #expect(svcBytes(rd32(h), Int(tb_GetHandleSize(h))) == Array("Caf".utf8) + [0x8E] + Array("\rLine".utf8))
            // Pasting Windows text as text: GetScrap translates
            _ = tb_ZeroScrap()
            let data = svcPtr(16)
            let win = Array("A\r\nB".utf8)
            for (i, b) in win.enumerated() { wr8(data + UInt32(i), b) }
            _ = tb_PutScrap(Int32(win.count), Int32(bitPattern: fourCC("wx !")), data)
            #expect(tb_GetScrap(h, Int32(bitPattern: fourCC("TEXT")), svcPtr(4)) == 3)
            #expect(svcBytes(rd32(h), 3) == Array("A\rB".utf8))
        }
    }
}
