import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    /// What Apple's Installer (MacLinkPlus 9.0.2's, on Mac OS 8.1's CD) and
    /// DataViz FileView need of Blue Box: an alias of a document names its
    /// type, creator and the volume it is on; the System file has a
    /// resource fork and the System the special folders' names ('fld#' 0);
    /// a program that opens any kind of document can be given each one as
    /// it is.  With the user's Mac OS 8.1 CD (an image of it), the Installer
    /// installs MacLinkPlus and FileView runs.
    @Suite(.serialized) struct FileView {
        typealias X = TranslationExtensions

        /// A document's alias (the Open Documents event's direct object)
        /// says its type, creator, number and date, and the volume the File
        /// Manager has it on (a mounted folder's, with the directory ID that
        /// goes with it): the Installer opens its script by them, and took
        /// it for damaged without them.
        @Test func anAliasNamesItsTargetsKindAndVolume() {
            let dir = tempDir()
            machine_mount_folder(dir.path, "Install Disk")
            launchTestApp()
            let path = dir.appendingPathComponent("Script").path
            writeMacFile(path, type: "kajr", creator: "kajr", data: [1])
            let spec = svcPtr(70)
            fm_spec_for_path(path, spec)
            let h = svcPtr(4)
            let e = tb_NewAlias(0, spec, h)
            #expect(e == 0, "NewAlias \(e) vref \(Int16(bitPattern: rd16(spec))) dir \(rd32(spec + 2)) \(pstring(at: spec + 6))")
            let rec = rd32(h) == 0 ? 0 : rd32(rd32(h))
            #expect(rec != 0)
            guard rec != 0 else { return }
            #expect(rd32(rec + 122) == fourCC("kajr") && rd32(rec + 126) == fourCC("kajr"))
            #expect(rd32(rec + 114) != 0, "the file's number")
            #expect(rd32(rec + 118) != 0, "its creation date")
            #expect(rd32(rec + 46) == rd32(spec + 2), "its folder's directory ID")
            // the volume's name, as GetVInfo gives it for the spec's volume
            let pb = svcPtr(122), name = svcPtr(64)
            wr32(pb + 18, name)
            wr16(pb + 22, rd16(spec))
            #expect(tb_PBHGetVInfo(pb, false) == 0)
            #expect(pstring(at: name) == "Install Disk")
            #expect(pstring(at: rec + 10) == pstring(at: name))
            // and it still resolves
            let out = svcPtr(70), changed = svcPtr(2)
            #expect(tb_ResolveAlias(0, rd32(h), out, changed) == 0)
            #expect(pstring(at: out + 6) == "Script")
        }

        /// The System file in the System Folder has a resource fork (an
        /// empty one: the Installer took a System file without one for no
        /// active System Folder), yet opening it gives the System's own
        /// resources; and the System has 'fld#' 0, the names of the special
        /// folders, by which the Installer places what goes into
        /// special-extn: and special-ctrl:.
        @Test func theSystemFileAndTheFoldersNames() {
            launchTestApp()
            let system = testSystemFolder + "/System"
            var sum = mac_file_summary()
            #expect(appledouble_read_summary(system, true, &sum))
            #expect(sum.rsrc_len > 0)
            mac_file_summary_free(&sum)
            let spec = svcPtr(70)
            fm_spec_for_path(system, spec)
            let rn = tb_HOpenResFile(Int16(bitPattern: rd16(spec)), Int32(bitPattern: rd32(spec + 2)), spec + 6, 1)
            #expect(rn > 0)
            #expect(tb_Get1Resource(Int32(bitPattern: fourCC("vers")), 1) != 0)
            let fld = tb_Get1Resource(Int32(bitPattern: fourCC("fld#")), 0)
            #expect(fld != 0)
            let size = fld == 0 ? 0 : tb_GetHandleSize(fld)
            #expect(size > 0)
            // entries: type, version, name, to a word
            var names: [String: String] = [:]
            if fld != 0, size > 0 {
                let p = rd32(fld), n = UInt32(size)
                var at: UInt32 = 0
                while at + 7 <= n {
                    let len = UInt32(rd8(p + at + 6))
                    names[String(decoding: be32(rd32(p + at)), as: UTF8.self)] = pstring(at: p + at + 6)
                    at += (7 + len + 1) & ~1
                }
            }
            if rn > 0 { tb_CloseResFile(rn) }
            #expect(names["extn"] == "Extensions")
            #expect(names["ctrl"] == "Control Panels")
            #expect(names["pref"] == "Preferences")
            #expect(names["amnu"] == "Apple Menu Items")
        }

        /// A System file an earlier Blue Box made without a resource fork
        /// gets one at the next boot.
        @Test func anOldStandInSystemFileGetsItsFork() {
            let system = testSystemFolder + "/System"
            try? FileManager.default.createDirectory(atPath: testSystemFolder, withIntermediateDirectories: true)
            writeMacFile(system, type: "zsys", creator: "MACS")
            var sum = mac_file_summary()
            #expect(appledouble_read_summary(system, true, &sum) && sum.rsrc_len == 0)
            mac_file_summary_free(&sum)
            launchTestApp()
            #expect(appledouble_read_summary(system, true, &sum) && sum.rsrc_len > 0)
            mac_file_summary_free(&sum)
        }

        /// A program that opens any kind of document ('****') beside a kind
        /// of its own is given a document it doesn't open translated, unless
        /// translate-documents is off (DataViz FileView, which shows the
        /// file itself): then it has the document as it is.
        @Test func translateDocumentsOff() {
            machine_set_host_translators(false)
            machine_set_translation_autopick(true)
            defer {
                machine_set_host_translators(true)
                machine_set_translation_autopick(false)
                machine_set_translate_documents(true, false)
            }
            let any = TestResource(type: "FREF", id: 128, data: be32(fourCC("****")) + be16(0) + [0])
            let text = TestResource(type: "FREF", id: 129, data: be32(fourCC("TEXT")) + be16(1) + [0])
            for on in [true, false] {
                machine_set_translate_documents(on, !on)
                let dir = tempDir()
                let memo = dir.appendingPathComponent("Memo").path
                writeMacFile(memo, type: "WDBN", creator: "MSWD", data: Array("WORD5 Viewed".utf8))
                var file = ""
                launchTestApp([any, text], documents: [memo]) { file = X.installTranslator() }
                let p = rd32(rd32(UInt32(LM_AppParmHandle)))
                #expect(rd16(p + 2) == 1)
                // "Memo (Converted)", or "(Converted 2)" beside an earlier test's copy
                let name = pstring(at: p + 4 + 8)
                #expect(on ? name.hasPrefix("Memo (Converted") : name == "Memo", "translate-documents \(on): \(name)")
                #expect(rd32(p + 4 + 2) == fourCC(on ? "TEXT" : "WDBN"))
                EasyOpen.remove(file)
            }
        }
    }
}

extension BlueBox.FileView {
    /// The user's Mac OS 8.1 CD, an image of it (BLUEBOX_MACOS81_CD, else
    /// ~/VAM/media/MAC_OS_8-1_RETAIL.ISO): Apple's and DataViz's software,
    /// never in the repository; without it these do nothing.
    static var cd: String? {
        let p = ProcessInfo.processInfo.environment["BLUEBOX_MACOS81_CD"]
            ?? NSHomeDirectory() + "/VAM/media/MAC_OS_8-1_RETAIL.ISO"
        return FileManager.default.fileExists(atPath: p) ? p : nil
    }

    /// The CD's "MacLink Plus" folder (its Installer, the script and the
    /// six archives), read out of the image by Blue Box's own partition map
    /// and HFS reading, into a folder of its own.
    static func macLinkPlusFolder(_ cd: String) -> String? {
        guard let data = try? Data(contentsOf: URL(fileURLWithPath: cd), options: .alwaysMapped) else { return nil }
        let root = tempDir().path
        var err = [CChar](repeating: 0, count: 256)
        let ok = data.withUnsafeBytes { (raw: UnsafeRawBufferPointer) -> Bool in
            let base = raw.bindMemory(to: UInt8.self).baseAddress!
            var off = 0, len = 0
            guard diskimage_locate_raw(base, raw.count, &off, &len), let v = hfs_open(base + off, len, &err, err.count)
            else { return false }
            defer { hfs_close(v) }
            let keep: hfs_keep_fn = { _, rel in
                guard let rel else { return false }
                return String(cString: rel).contains("Software Installers/MacLink Plus/")
            }
            return hfs_extract(v, root, keep, nil, nil, &err, err.count)
        }
        guard ok else {
            Issue.record("the CD image: \(String(cString: err))")
            return nil
        }
        let found = FileManager.default.enumerator(atPath: root)?.compactMap { $0 as? String }
            .first { $0.hasSuffix("Software Installers/MacLink Plus/MacLinkPlus Installer") }
        return found.map { root + "/" + ($0 as NSString).deletingLastPathComponent }
    }

    /// Run a program headless until it stops (or the limit), with Return
    /// pressed at each of the given counts after its start; translated as
    /// the runs are (the Installer decompresses six archives).
    static func run(_ app: String, documents: [String], returns: [UInt64], limit: UInt64) -> String {
        var err = [CChar](repeating: 0, count: 256)
        #expect(machine_set_jit(true, tempDir().path))
        defer { machine_set_jit(false, nil) }
        let cs = documents.map { strdup($0) }
        defer { cs.forEach { free($0) } }
        cs.map { UnsafePointer($0) }.withUnsafeBufferPointer { machine_set_launch_documents($0.baseAddress, Int32($0.count)) }
        guard machine_launch(app, &err, err.count) else { return "launch: " + String(cString: err) }
        // and an Open Documents event, as the Finder sends one
        cs.map { UnsafePointer($0) }.withUnsafeBufferPointer { machine_open_documents($0.baseAddress, Int32($0.count), false) }
        let start = g_cpu!.pointee.icount
        for at in returns { machine_script_add(start + at, 0, 0x0D, 0, 0) }
        machine_set_instruction_limit(start + limit)
        _ = machine_run(limit)
        machine_set_instruction_limit(0)
        machine_script_clear()
        return String(cString: machine_halt_reason())
    }

    /// Apple's Installer, given MacLinkPlus 9.0.2's script as the Finder
    /// gives it (an Open Documents event): Easy Install (Return) puts the
    /// Power Mac translators in the System Folder's DataViz folder,
    /// MacLinkPlus for Easy Open in Extensions, MacLinkPlus Setup in Control
    /// Panels and FileView in "MacLinkPlus 9.0", and says it was successful
    /// (Return: Restart).  Then FileView, given a document, shows it and
    /// waits in its event loop.
    @Test func theInstallerAndFileViewFromTheCD() {
        guard let cd = Self.cd, let folder = Self.macLinkPlusFolder(cd) else { return }
        let fm = FileManager.default
        // a disk and System Folder of the test's own: MacLinkPlus stays out of the other tests'
        let disk = tempDir().appendingPathComponent("Macintosh HD").path
        let sys = disk + "/System Folder"
        try? fm.createDirectory(atPath: sys, withIntermediateDirectories: true)
        #expect(machine_set_ltoudp(":\(testLToUDPPort)"))
        machine_reset_clock()
        machine_set_disk(disk)
        machine_set_system_folder(sys)
        defer {
            machine_set_disk(testDiskPath)
            machine_set_system_folder(testSystemFolder)
        }
        #expect(machine_boot(false))
        let why = Self.run(folder + "/Installer", documents: [folder + "/MacLinkPlus Installer"],
                           returns: [60_000_000, 1_500_000_000], limit: 4_000_000_000)
        #expect(why.contains("restarted"), "the Installer: \(why)")
        for p in ["Extensions/MacLinkPlus for Easy Open", "Control Panels/MacLinkPlus Setup",
                  "DataViz/DataViz Translation Mgr.", "DataViz/Word 4.0, 5.0, 5.1 Mac", "DataViz/RTF Rich Text Format"] {
            #expect(fm.fileExists(atPath: sys + "/" + p), "\(p)")
        }
        let fileView = disk + "/MacLinkPlus 9.0/DataViz FileView™"
        #expect(fm.fileExists(atPath: fileView))
        guard fm.fileExists(atPath: fileView) else { return }

        // FileView with an RTF document: MacLinkPlus's "First Use" screen
        // once (Return: Continue Translation), then the document's window
        machine_set_translate_documents(false, true)
        defer { machine_set_translate_documents(true, false) }
        let doc = tempDir().appendingPathComponent("Letter").path
        writeMacFile(doc, type: "TEXT", creator: "ttxt", data: Array("{\\rtf1\\ansi Dear FileView,\\par}".utf8))
        #expect(machine_boot(false))
        let viewed = Self.run(fileView, documents: [doc], returns: [60_000_000], limit: 200_000_000)
        #expect(viewed.isEmpty || (viewed.contains("instruction limit") && !viewed.contains("call from")), "FileView: \(viewed)")
        let w = tb_FrontWindow()
        #expect(w != 0)
        if w != 0 {
            let title = svcPtr(256)
            tb_GetWTitle(w, title)
            #expect(pstring(at: title).hasPrefix("DataViz FileView"))
        }
    }
}
