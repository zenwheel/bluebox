import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    /// Standard File's classic dialog (stdfile_classic.c): System 7's own
    /// Open and Save dialogs run by the Dialog Manager in the machine, for a
    /// program that reaches into them (hooks, filters, its own items).
    /// Headless, with no host's panel, keys posted before the call work it.
    @Suite(.serialized) struct StandardFileClassic {
        nonisolated(unsafe) static var hookItems: [Int16] = []
        nonisolated(unsafe) static var keys = 0, clicks = 0, nulls = 0
        nonisolated(unsafe) static var firstAnswer: Int16 = -1   // what the hook answers its first call
        nonisolated(unsafe) static var data: UInt32 = 0          // yourDataPtr seen

        /// DlgHookYD(item, dialog, data): INTEGER.  Notes the item (null
        /// events counted apart); item 10, the program's check box, toggled.
        static let hook: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            StandardFileClassic.data = cpu_pop32(c)
            let dialog = cpu_pop32(c)
            var item = Int16(bitPattern: cpu_pop16(c))
            if item == 100 {
                StandardFileClassic.nulls += 1
            } else {
                StandardFileClassic.hookItems.append(item)
            }
            if item == -1 {
                item = StandardFileClassic.firstAnswer
            } else if item == 10, tb_GetWRefCon(dialog) == 0x7374_6466 {
                let t = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
                tb_GetDialogItem(dialog, 10, t, h, r)
                if rd16(t) & 0x7F == 5 { tb_SetControlValue(rd32(h), 1 - tb_GetControlValue(rd32(h))) }
            }
            wr16(c.pointee.a.7, UInt16(bitPattern: item))
            cpu_push32(c, ret)
        }

        /// The old DlgHook(item, dialog): INTEGER.
        static let oldHook: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let item = Int16(bitPattern: cpu_pop16(c))
            if item == 100 { StandardFileClassic.nulls += 1 } else { StandardFileClassic.hookItems.append(item) }
            wr16(c.pointee.a.7, UInt16(bitPattern: item))
            cpu_push32(c, ret)
        }

        /// ModalFilterYD(dialog, event, itemHit, data): BOOLEAN, counting
        /// the keys and clicks it is shown; it handles none of them.
        static let filter: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            _ = cpu_pop32(c)
            let event = cpu_pop32(c)
            _ = cpu_pop32(c)
            switch rd16(event) {
            case 1: StandardFileClassic.clicks += 1
            case 3: StandardFileClassic.keys += 1
            default: break
            }
            wr16(c.pointee.a.7, 0)
            cpu_push32(c, ret)
        }

        /// The old ModalFilter(dialog, event, itemHit): BOOLEAN.
        static let oldFilter: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let event = cpu_pop32(c)
            _ = cpu_pop32(c)
            if rd16(event) == 3 { StandardFileClassic.keys += 1 }
            wr16(c.pointee.a.7, 0)
            cpu_push32(c, ret)
        }

        /// FileFilterYD(pb, data): BOOLEAN, true (hidden) for names
        /// starting "skip".
        static let fileFilter: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let pb = cpu_pop32(c)
            let name = rd32(pb + 18)
            var hide = false
            if name != 0, rd8(name) >= 4 {
                hide = (1...4).map { rd8(name + UInt32($0)) } == Array("skip".utf8)
            }
            wr16(c.pointee.a.7, hide ? 0x0100 : 0)
            cpu_push32(c, ret)
        }

        func reset(_ firstAnswer: Int16 = -1) {
            Self.hookItems = []
            Self.keys = 0; Self.clicks = 0; Self.nulls = 0
            Self.firstAnswer = firstAnswer
            Self.data = 0
        }

        func file(_ dir: URL, _ name: String, _ type: String = "TEXT") {
            var f = mac_file()
            var bytes = Array("x".utf8)
            bytes.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 1 }
            withUnsafeMutableBytes(of: &f.finder_info) { raw in
                for (i, b) in (type + "ttxt").utf8.enumerated() { raw[i] = b }
            }
            f.has_finder_info = true
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(dir.appendingPathComponent(name).path, &f, &err, err.count))
        }

        /// The program's folder with documents in it; the dialogs start there.
        func setUp(_ extra: [TestResource] = [], mounting spare: URL? = nil) -> URL {
            let dir = launchTestApp(extra, prepare: spare.map { disk in { machine_mount_folder(disk.path, "Spare") } })
            _ = initToolbox()
            guestStack()
            machine_set_file_handler(nil, nil)
            for n in ["alpha", "beta", "gamma", "skip me"] { file(dir, n) }
            file(dir, "picture", "PICT")
            let sub = dir.appendingPathComponent("Sub")
            try? FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
            file(sub, "inner")
            tb_FlushEvents(-1, 0)
            return dir
        }

        func type(_ text: String, mods: UInt32 = 0) {
            for b in text.utf8 {
                let code: Int32 = b == 0x1D ? 0x7C : b == 13 ? 0x24 : b == 3 ? 0x4C : b == 27 ? 0x35 : b == 0x1F ? 0x7D : b == 0x1E ? 0x7E : 0
                machine_post_key(Int32(b), code, mods, 1, 0)
                machine_post_key(Int32(b), code, mods, 0, 0)
            }
        }

        func name(_ addr: UInt32) -> String {
            String(decoding: (0..<Int(rd8(addr))).map { rd8(addr + 1 + UInt32($0)) }, as: UTF8.self)
        }

        func types(_ t: String) -> UInt32 {
            let p = tb_NewPtr(4, false, true)
            for (i, b) in t.utf8.enumerated() { wr8(p + UInt32(i), b) }
            return p
        }

        /// CustomGetFile: typing chooses a document in the list, the filter
        /// sees each key, the hook each item (and the keys as
        /// sfHookCharOffset + the character), the file filter hides what it
        /// says, and the reply names the document.
        @Test func customGetFileTypeAhead() {
            _ = setUp()
            reset()
            let hook = native_register(Self.hook, "classic hook", 0)
            let filter = native_register(Self.filter, "classic filter", 0)
            let ff = native_register(Self.fileFilter, "classic file filter", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            // "skip me" is hidden: "sk" comes to the name after it, the
            // folder Sub, which Open opens; then "inner" in it.
            type("sk\rin\r")
            tb_CustomGetFile(ff, 1, types("TEXT"), reply, 0, 0xFFFF_FFFF, hook, filter, 0, 0, 0x1234)
            #expect(rd8(reply) == 1)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "inner")
            #expect(Self.hookItems.first == -1 && Self.hookItems.last == -2)
            #expect(Self.hookItems.contains(0x1000 + Int16(UInt8(ascii: "s"))))
            #expect(Self.hookItems.filter { $0 == 1 }.count == 2)
            #expect(Self.keys == 6)
            #expect(Self.data == 0x1234)
            #expect(rd32(reply + StandardFileReply_sfType_off) == 0x5445_5854)
        }

        /// Type-ahead picks the first name at or after what was typed; with
        /// no file filter "skip me" is there to be chosen.
        @Test func typingChoosesByName() {
            _ = setUp()
            reset()
            let hook = native_register(Self.hook, "classic hook", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            type("ga\r")
            tb_CustomGetFile(0, 1, types("TEXT"), reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 1)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "gamma")
            reset()
            type("sk\r")
            tb_CustomGetFile(0, 1, types("TEXT"), reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "skip me")
        }

        /// Folders: Command-Down opens the folder chosen (the hook sees
        /// sfHookOpenFolder), Command-Up goes back (sfHookGoToParent), and a
        /// document in the folder comes back with its directory.
        @Test func foldersAreOpenedAndLeft() {
            _ = setUp()
            reset()
            let hook = native_register(Self.hook, "classic hook", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            type("Su")
            type("\u{1F}", mods: 0x0100)     // Command-Down: open Sub
            type("\u{1E}", mods: 0x0100)     // Command-Up: back out
            type("Su")
            type("\u{1F}", mods: 0x0100)
            type("in\r")
            tb_CustomGetFile(0, -1, 0, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 1)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "inner")
            #expect(Self.hookItems.filter { $0 == 103 }.count == 2)
            #expect(Self.hookItems.contains(107))
            // The reply's place is Sub's: the File Manager finds "inner" there.
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true), inner = tb_NewPtr(8, false, true)
            guestPString("inner", at: inner)
            #expect(tb_FSMakeFSSpec(Int16(bitPattern: rd16(reply + StandardFileReply_sfFile_off)),
                                    Int32(bitPattern: rd32(reply + StandardFileReply_sfFile_off + FSSpec_parID_off)),
                                    inner, spec) == 0)
        }

        /// The hook's own answers are acted on: its first call answering
        /// sfHookGoToDesktop shows the desktop (Desktop dims), and Escape
        /// cancels, the hook seeing Cancel (2) and the last call.
        @Test func hookPseudoItemsAreActedOn() {
            _ = setUp()
            reset(105)
            let hook = native_register(Self.hook, "classic hook", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            type("\u{1B}")
            tb_CustomGetFile(0, -1, 0, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 0)
            #expect(Self.hookItems == [-1, 2, -2])
            // At the desktop its first item was chosen, the reply saying so
            // while the dialog was up: a volume, or something on the desktop.
            let vref = tb_NewPtr(2, false, true), desk = tb_NewPtr(4, false, true)
            #expect(tb_FindFolder(-1, 0x6465_736B, 0, vref, desk) == 0)   // 'desk'
            #expect(rd8(reply + StandardFileReply_sfIsVolume_off) == 1
                || rd32(reply + StandardFileReply_sfFile_off + FSSpec_parID_off) == rd32(desk))
        }

        /// CustomPutFile: the name typed over the default one is saved; a
        /// name there already asks Replace? and the reply says replacing.
        @Test func customPutFileNamesAndReplaces() {
            let dir = setUp()
            reset()
            let hook = native_register(Self.hook, "classic hook", 0)
            let filter = native_register(Self.filter, "classic filter", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            let prompt = tb_NewPtr(32, false, true), def = tb_NewPtr(32, false, true)
            guestPString("Save as:", at: prompt)
            guestPString("Untitled", at: def)
            type("Report\r")
            tb_CustomPutFile(prompt, def, reply, 0, 0xFFFF_FFFF, hook, filter, 0, 0, 0)
            #expect(rd8(reply) == 1)
            #expect(rd8(reply + 1) == 0)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "Report")
            #expect(Self.hookItems.filter { $0 == 10 }.count == 6)   // the name field, a key at a time
            #expect(Self.keys == 7)
            // A name that is there: Replace? (Return: Replace).
            reset()
            type("alpha\r\r")
            tb_CustomPutFile(prompt, def, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 1)
            #expect(rd8(reply + 1) == 1)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "alpha")
            // Cancelled at Replace?: the Save dialog stays, Escape there ends it.
            reset()
            type("alpha\r\u{1B}\u{1B}")
            tb_CustomPutFile(prompt, def, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 0)
            _ = dir
        }

        /// The program's own dialog (a DLOG with the standard items and a
        /// check box): its item reaches the hook, which toggles it.
        @Test func theProgramsOwnDialog() {
            var items = [
                ditlItem(4, (138, 256, 156, 336), Array("Open".utf8)),
                ditlItem(4, (1135, 256, 1153, 336), Array("Hidden".utf8)),
                ditlItem(4, (163, 256, 181, 336), Array("Cancel".utf8)),
                ditlItem(0x80, (39, 232, 59, 347), []),
                ditlItem(4, (68, 256, 86, 336), Array("Eject".utf8)),
                ditlItem(4, (93, 256, 111, 336), Array("Desktop".utf8)),
                ditlItem(0x80, (39, 12, 185, 230), []),
                ditlItem(0x80, (19, 12, 37, 230), []),
                ditlItem(0x80, (119, 250, 120, 342), []),
            ]
            items.append(ditlItem(5, (190, 12, 206, 120), Array("Show all".utf8)))
            _ = setUp([TestResource(type: "DLOG", id: 400, data: dlog(items: 400, visible: false)),
                       TestResource(type: "DITL", id: 400, data: ditl(items))])
            reset()
            let hook = native_register(Self.hook, "classic hook", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            // Tab goes nowhere (one list); Return opens the first document.
            type("\r")
            tb_CustomGetFile(0, 1, types("TEXT"), reply, 400, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 1)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "alpha")
        }

        /// SFPGetFile and SFPPutFile with old-style hooks and filters: the
        /// SFReply has the name, type and a working directory.
        @Test func oldFormsFillTheSFReply() {
            _ = setUp()
            reset()
            let hook = native_register(Self.oldHook, "classic old hook", 0)
            let filter = native_register(Self.oldFilter, "classic old filter", 0)
            let reply = tb_NewPtr(Int32(SFReply_SIZEOF), false, true)
            type("b\r")
            tb_SFPGetFile(0x0050_0050, 0, 0, 1, types("TEXT"), hook, reply, -4000, filter)
            #expect(rd8(reply) == 1)
            #expect(name(reply + SFReply_fName_off) == "beta")
            #expect(rd32(reply + SFReply_fType_off) == 0x5445_5854)
            #expect(rd16(reply + SFReply_vRefNum_off) != 0)
            #expect(Self.hookItems.first == -1)
            #expect(Self.hookItems.contains(1))
            #expect(!Self.hookItems.contains(-2))   // the old forms have no last call
            #expect(Self.keys == 2)
            reset()
            let prompt = tb_NewPtr(32, false, true), def = tb_NewPtr(32, false, true)
            guestPString("Save:", at: prompt)
            guestPString("Old Save", at: def)
            type("\r")
            tb_SFPPutFile(0x0050_0050, prompt, def, hook, reply, -3999, filter)
            #expect(rd8(reply) == 1)
            #expect(name(reply + SFReply_fName_off) == "Old Save")
            #expect(Self.hookItems == [-1, 1])
        }

        /// A hook for the eject and drive tests: it notes the dimming of
        /// items 5 and 6 (Eject, and Desktop or Drive) at each call, a
        /// change only, and answers the next of `script` at the first call.
        nonisolated(unsafe) static var script: [Int16] = []
        nonisolated(unsafe) static var hilites: [[UInt8]] = []
        static func noteHilites(_ dialog: UInt32) {
            let t = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
            var states: [UInt8] = []
            for n: Int16 in [5, 6] {
                tb_GetDialogItem(dialog, n, t, h, r)
                states.append(rd8(rd32(rd32(h)) + UInt32(ControlRecord_contrlHilite_off)))
            }
            if Self.hilites.last != states { Self.hilites.append(states) }
        }
        static let scriptHook: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let dialog = cpu_pop32(c)
            var item = Int16(bitPattern: cpu_pop16(c))
            if item != -2 { noteHilites(dialog) }
            if item == -1, !Self.script.isEmpty { item = Self.script.removeFirst() }
            wr16(c.pointee.a.7, UInt16(bitPattern: item))
            cpu_push32(c, ret)
        }

        /// The old form's hook, the same.
        static let oldScriptHook: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            let dialog = cpu_pop32(c)
            var item = Int16(bitPattern: cpu_pop16(c))
            noteHilites(dialog)
            if item == -1, !Self.script.isEmpty { item = Self.script.removeFirst() }
            wr16(c.pointee.a.7, UInt16(bitPattern: item))
            cpu_push32(c, ret)
        }

        func volumeNames() -> [String] {
            let pb = tb_NewPtr(Int32(HParamBlockRec_SIZEOF), false, true), np = tb_NewPtr(64, false, true)
            var names: [String] = []
            for i in 1..<10 {
                wr32(pb + UInt32(IOParam_ioNamePtr_off), np)
                wr16(pb + UInt32(IOParam_ioVRefNum_off), 0)
                wr16(pb + 28, UInt16(i))   // ioVolIndex
                if tb_PBHGetVInfo(pb, false) != 0 { break }
                names.append(name(np))
            }
            return names
        }

        /// Balloon Help's item (3) is a help item as System 7's dialogs
        /// have it: type 1 and disabled, no rectangle, naming the dialog's
        /// 'hdlg' (scan 1, the dialog's ID); nothing of it is drawn, and
        /// the old dialogs have none.
        @Test func balloonHelpItemIsAHelpItem() {
            _ = setUp()
            let t = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
            for id: Int16 in [-6042, -6043] {
                let d = tb_GetNewDialog(id, 0, 0xFFFF_FFFF)
                #expect(d != 0)
                tb_GetDialogItem(d, 3, t, h, r)
                #expect(rd16(t) == 0x81)
                #expect((0..<4).map { rd16(r + UInt32($0 * 2)) } == [0, 0, 0, 0])
                tb_DisposeDialog(d)
            }
            let ditl = tb_GetResource(0x4449_544C, -6042)
            let p = rd32(ditl)
            // Item 3 follows the Open and Cancel buttons: 14 bytes each plus the title.
            var off: UInt32 = 2
            for _ in 0..<2 { let len = UInt32(rd8(p + off + 13)); off += 14 + ((len + 1) & ~1) }
            #expect(rd8(p + off + 12) == 0x81 && rd8(p + off + 13) == 4)
            #expect(rd16(p + off + 14) == 1 && rd16(p + off + 16) == UInt16(bitPattern: -6042))
        }

        /// The volume name, Eject and Desktop sit where System 7's own
        /// StandardFile.r put them: the volume at the top right (item 4),
        /// Eject below it (item 5) and Desktop under that (item 6), the same
        /// in the Get and the Put dialog (checked against the real DITLs).
        @Test func volumeEjectDesktopFollowSystem7Layout() {
            _ = setUp()
            let t = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true)
            func rect(_ d: UInt32, _ item: Int16) -> [Int] {
                tb_GetDialogItem(d, item, t, h, r)
                return (0..<4).map { Int(rd16(r + UInt32($0 * 2))) }
            }
            for id: Int16 in [-6042, -6043] {
                let d = tb_GetNewDialog(id, 0, 0xFFFF_FFFF)
                #expect(d != 0)
                #expect(rect(d, 4) == [8, 235, 24, 337])   // volume, top right
                #expect(rect(d, 5) == [32, 252, 52, 332])  // Eject
                #expect(rect(d, 6) == [60, 252, 80, 332])  // Desktop
                tb_DisposeDialog(d)
            }
        }

        /// Eject is dimmed in the startup disk and enabled in a mounted
        /// disk; Command-E puts the disk away as the Finder's Eject does,
        /// and the dialog is back in the startup disk with Eject dimmed.
        @Test func ejectPutsTheDiskAway() {
            _ = setUp(mounting: tempDir())
            reset()
            #expect(volumeNames().count == 2)
            Self.script = []
            Self.hilites = []
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            let hook = native_register(Self.scriptHook, "classic script hook", 0)
            type("\u{1D}", mods: 0x0100)            // Command-Right: the next drive, Spare
            type("e", mods: 0x0100)                  // Command-E: Eject
            type("\u{1B}")
            tb_CustomGetFile(0, -1, 0, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(Self.hilites.map { $0[0] } == [255, 0, 255])   // startup disk, Spare, startup disk again
            #expect(volumeNames().count == 1)
        }

        /// On the desktop, Eject is enabled for a selected ejectable volume
        /// only: not for the startup disk, nor with nothing selected.
        @Test func ejectOnTheDesktop() {
            _ = setUp(mounting: tempDir())
            reset()
            Self.script = [105]                      // sfHookGoToDesktop
            Self.hilites = []
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            let hook = native_register(Self.scriptHook, "classic script hook", 0)
            type("Sp")                               // Spare is selected
            type("\u{1B}")
            tb_CustomGetFile(0, -1, 0, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(Self.hilites.first?[0] == 255 && Self.hilites.last?[0] == 0)   // Spare selected: Eject
            #expect(volumeNames().count == 2)
            Self.hilites = []
            Self.script = [105]
            type("Mac")                              // the startup disk, whatever it is called
            type("\u{1B}")
            tb_CustomGetFile(0, -1, 0, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(Self.hilites.allSatisfy { $0[0] == 255 })
        }

        /// The old forms' Drive goes round the volumes by their drives, and is
        /// dimmed with only one volume.
        @Test func oldDriveGoesRound() {
            _ = setUp()
            reset()
            Self.hilites = []
            Self.script = []
            let reply = tb_NewPtr(Int32(SFReply_SIZEOF), false, true)
            var hook = native_register(Self.oldScriptHook, "classic old script hook", 0)
            type("\u{1B}")
            tb_SFPGetFile(0x0050_0050, 0, 0, 1, types("TEXT"), hook, reply, -4000, 0)
            #expect(Self.hilites == [[255, 255]])    // one volume: Eject and Drive dimmed
            _ = setUp(mounting: tempDir())
            reset()
            Self.hilites = []
            Self.script = [6]                        // Drive: Spare
            hook = native_register(Self.oldScriptHook, "classic old script hook", 0)
            type("\u{1B}")
            tb_SFPGetFile(0x0050_0050, 0, 0, 1, types("TEXT"), hook, reply, -4000, 0)
            #expect(Self.hilites.first?[1] == 0)     // two volumes: Drive enabled
            #expect(Self.hilites.map { $0[0] } == [255, 0])   // in Spare, Eject is enabled
            #expect(Int16(bitPattern: rd16(UInt32(LM_SFSaveDisk))) == 2)   // SFSaveDisk: -(Spare's vref -2)
        }

        /// Drive again (Command-Right here) goes on round the drives, wrapping.
        @Test func oldDriveWraps() {
            _ = setUp(mounting: tempDir())
            reset()
            Self.hilites = []
            Self.script = [6]                        // from the startup disk: Spare
            let reply = tb_NewPtr(Int32(SFReply_SIZEOF), false, true)
            let hook = native_register(Self.oldScriptHook, "classic old script hook", 0)
            type("\u{1D}", mods: 0x0100)            // round to the startup disk again
            type("\u{1D}", mods: 0x0100)            // and to Spare
            type("\u{1B}")
            tb_SFPGetFile(0x0050_0050, 0, 0, 1, types("TEXT"), hook, reply, -4000, 0)
            #expect(Self.hilites.map { $0[0] } == [255, 0, 255, 0])
            #expect(Int16(bitPattern: rd16(UInt32(LM_SFSaveDisk))) == 2)
        }

        /// No host's panel and no input: the dialog is cancelled at once
        /// (the hook sees Cancel), as a headless run's always were; a file
        /// handler that answers (--file-answer) is worked through the
        /// dialog, the hook seeing Open.
        @Test func headlessAnswers() {
            let dir = setUp()
            reset()
            let hook = native_register(Self.hook, "classic hook", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            tb_CustomGetFile(0, -1, 0, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 0)
            #expect(Self.hookItems == [-1, 2, -2])
            reset()
            StandardFileClassic.answer = dir.appendingPathComponent("Sub/inner").path
            machine_set_file_handler({ _, out, size, _ in
                guard let out else { return false }
                let bytes = Array(StandardFileClassic.answer.utf8)
                for (i, b) in bytes.enumerated() where i < size - 1 { out[i] = CChar(bitPattern: b) }
                out[min(bytes.count, size - 1)] = 0
                return true
            }, nil)
            defer { machine_set_file_handler(nil, nil) }
            tb_CustomGetFile(0, -1, 0, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 1)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "inner")
            #expect(Self.hookItems == [-1, 1, -2])
        }

        nonisolated(unsafe) static var answer = ""

        /// stdfile native keeps the host's panel even with a hook (the old
        /// path); stdfile classic gives a plain StandardGetFile the classic
        /// dialog.
        @Test func theSettingChooses() {
            _ = setUp()
            reset()
            let hook = native_register(Self.hook, "classic hook", 0)
            let reply = tb_NewPtr(Int32(StandardFileReply_SIZEOF), false, true)
            machine_set_stdfile_mode(Int32(MACHINE_STDFILE_CLASSIC))
            type("g\r")
            tb_StandardGetFile(0, 1, types("TEXT"), reply)
            machine_set_stdfile_mode(Int32(MACHINE_STDFILE_AUTO))
            #expect(rd8(reply) == 1)
            #expect(name(reply + StandardFileReply_sfFile_off + FSSpec_name_off) == "gamma")
            tb_FlushEvents(-1, 0)
            machine_set_stdfile_mode(Int32(MACHINE_STDFILE_NATIVE))
            defer { machine_set_stdfile_mode(Int32(MACHINE_STDFILE_AUTO)) }
            tb_CustomGetFile(0, -1, 0, reply, 0, 0xFFFF_FFFF, hook, 0, 0, 0, 0)
            #expect(rd8(reply) == 0)
            #expect(Self.hookItems.contains(-1))
        }

        /// The SFHooks probe (Tests/Probes/SFHooks, Retro68: 68k and
        /// PowerPC), when built: CustomGetFile with its own dialog, a file
        /// filter, a hook and a modal filter, CustomPutFile, SFPGetFile and
        /// SFPPutFile, worked by scripted keys and a click.
        @Test(arguments: ["probes/SFHooks/SFHooks", "ppc-probes/PPCSFHooks/PPCSFHooks"])
        func probe(_ which: String) throws {
            let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
                .deletingLastPathComponent()
            let built = root.appendingPathComponent(".cache/" + which)
            let base = built.lastPathComponent
            let data = built.deletingLastPathComponent().appendingPathComponent(base + ".ad")
            let sidecar = built.deletingLastPathComponent().appendingPathComponent("%" + base + ".ad")
            guard FileManager.default.fileExists(atPath: sidecar.path) else { return }
            let dir = tempDir()
            let app = dir.appendingPathComponent(base)
            try FileManager.default.copyItem(at: data, to: app)
            try FileManager.default.copyItem(at: sidecar, to: dir.appendingPathComponent("._" + base))
            bootMachine()
            machine_set_file_handler(nil, nil)
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(app.path, &err, err.count), "\(String(cString: err))")
            func keys(_ at: UInt64, _ s: String) { for b in s.utf8 { machine_script_add(at, 0, Int32(b), 0, 0) } }
            keys(2_000_000, "g")
            machine_script_add(2_300_000, 1, 80, 233, 1)    // the program's check box: Show all
            machine_script_add(2_300_100, 1, 80, 233, 0)
            keys(2_600_000, "sk")
            keys(2_900_000, "\r")
            keys(4_900_000, "new doc\r")
            keys(6_900_000, "a\r")
            keys(8_900_000, "\r")
            _ = machine_run(30_000_000)
            machine_script_clear()
            #expect(String(cString: machine_halt_reason()).hasPrefix("ExitToShell"),
                    "jit \(machine_jit_on()) power-mac \(machine_power_mac()) ppc \(machine_prefers_ppc())")
            let results = try String(contentsOf: dir.appendingPathComponent("SF Results"), encoding: .macOSRoman)
            let lines = results.split(separator: "\r").map(String.init)
            #expect(lines == [
                "get good 1 name skip me indocs 1 type TEXT items -1,'g,10,'s,'k,1,-2 nulls>0 keys 4 clicks 1",
                "put good 1 name new doc replacing 0 items -1,10,10,10,10,10,10,10,1,-2 nulls>0 keys 8 clicks 0",
                "oldget good 1 name alpha items -1,'a,1 nulls>0 keys 2 clicks 0",
                "oldput good 1 name Old Save items -1,1 nulls>0 keys 1 clicks 0",
            ])
        }
    }
}
