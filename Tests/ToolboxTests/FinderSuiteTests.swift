import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

/// The Finder's suite with no Finder running (finder_suite.c): a script's
/// `tell application "Finder"` carried out on the guest's files.
extension BlueBox {
    @Suite(.serialized) struct FinderSuite {
        func run(_ source: String) -> String {
            let bytes = [UInt8](source.replacingOccurrences(of: "\n", with: "\r").data(using: .macOSRoman)!)
            var id: UInt32 = 0
            let err = bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) }
            if err != 0 { return "compile error \(err): " + String(cString: as_error_message()) }
            defer { as_dispose(id) }
            var r: UInt32 = 0
            let rerr = as_run_script(id, &r)
            if rerr != 0 { return "error \(rerr): " + String(cString: as_error_message()) }
            defer { as_dispose(r) }
            var text = [CChar](repeating: 0, count: 2048)
            _ = as_display(r, &text, text.count)
            return String(data: Data(bytes: text, count: strlen(text)), encoding: .macOSRoman) ?? ""
        }

        func finder(_ body: String) -> String { run("tell application \"Finder\"\n\(body)\nend tell") }

        func textFile(_ path: String, _ text: String) {
            var f = mac_file()
            var bytes = Array(text.utf8)
            var err = [CChar](repeating: 0, count: 256)
            bytes.withUnsafeMutableBufferPointer { d in
                f.data = d.baseAddress; f.data_len = d.count
                f.rsrc = nil; f.rsrc_len = 0
                let info: [UInt8] = Array("TEXTttxt".utf8) + [UInt8](repeating: 0, count: 24)
                withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: info) }
                f.has_finder_info = true
                _ = appledouble_write(path, &f, &err, err.count)
            }
        }

        @Test func finderSuiteOnTheGuestsFiles() throws {
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
            // the run's startup disk, and its Desktop Folder
            let vp = tb_NewPtr(8, false, true), empty = tb_NewPtr(2, false, true)
            #expect(tb_FindFolder(-1, Int32(bitPattern: fourCC("desk")), 1, vp, vp + 2) == 0)
            var host = [CChar](repeating: 0, count: 1024)
            #expect(fm_host_path(Int16(bitPattern: rd16(vp)), 2, empty, false, &host, host.count))
            let desk = String(cString: host) + "/Desktop Folder"
            let docs = desk + "/Docs"
            try? FileManager.default.removeItem(atPath: docs)
            try FileManager.default.createDirectory(atPath: docs + "/Sub", withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(atPath: docs) }
            textFile(docs + "/a.txt", "alpha")
            textFile(docs + "/b.txt", "beta")
            fm_volume_changed()
            let D = "«class cfol» \"Docs\" of «property desk»"
            // items of folders: every file, every item, by index, whose
            #expect(finder("count (every «class file» of \(D))") == "2")
            #expect(finder("count every «class cobj» of \(D)") == "3")
            #expect(finder("name of every «class file» of \(D)") == "{\"a.txt\", \"b.txt\"}")
            #expect(finder("name of «class cobj» 1 of \(D)") == "\"a.txt\"")
            #expect(finder("name of every «class file» of \(D) whose name begins with \"b\"") == "{\"b.txt\"}")
            // get info: kind, size, type, the container
            #expect(finder("«property kind» of «class cfol» \"Sub\" of \(D)") == "\"folder\"")
            #expect(finder("«property ptsz» of «class file» \"a.txt\" of \(D)") == "5")
            #expect(finder("«property fitp» of «class file» \"a.txt\" of \(D)") == "\"TEXT\"")
            #expect(finder("name of «property ctnr» of «class file» \"a.txt\" of \(D)") == "\"Docs\"")
            // an item comes back as the Finder's specifier
            #expect(finder("«class file» \"a.txt\" of \(D)").contains("\"a.txt\" of «class cfol» \"Docs\""))
            // make new folder, move, duplicate, rename, delete
            #expect(finder("name of (make new «class cfol» at \(D) with properties {name:\"New\"})") == "\"New\"")
            var isDir: ObjCBool = false
            #expect(FileManager.default.fileExists(atPath: docs + "/New", isDirectory: &isDir) && isDir.boolValue)
            #expect(!finder("move «class file» \"a.txt\" of \(D) to «class cfol» \"New\" of \(D)").hasPrefix("error"))
            #expect(FileManager.default.fileExists(atPath: docs + "/New/a.txt"))
            #expect(!FileManager.default.fileExists(atPath: docs + "/a.txt"))
            #expect(finder("name of (duplicate «class file» \"b.txt\" of \(D))") == "\"b.txt copy\"")
            #expect(String(data: FileManager.default.contents(atPath: docs + "/b.txt copy") ?? Data(), encoding: .utf8) == "beta")
            #expect(!finder("set name of «class file» \"b.txt copy\" of \(D) to \"c.txt\"").hasPrefix("error"))
            #expect(FileManager.default.fileExists(atPath: docs + "/c.txt"))
            #expect(!finder("delete «class file» \"c.txt\" of \(D)").hasPrefix("error"))
            #expect(!FileManager.default.fileExists(atPath: docs + "/c.txt"))
            #expect(finder("exists «class file» \"c.txt\" of «property trsh»") == "true")
            #expect(!finder("«event fndrempt»").hasPrefix("error"))
            #expect(finder("exists «class file» \"c.txt\" of «property trsh»") == "false")
            // exists, reveal, and what isn't there
            #expect(finder("exists «class file» \"zzz\" of \(D)") == "false")
            #expect(!finder("«event miscmvis» «class cfol» \"Sub\" of \(D)").hasPrefix("error"))
            #expect(finder("name of «class cfol» \"Nope\" of «property desk»").hasPrefix("error -1728"))
            // in the Finder's own words (its suite, with no Finder on the disks)
            textFile(desk + "/notes.txt", "n")
            fm_volume_changed()
            let source = """
                set f to make new folder at desktop with properties {name:"Reports"}
                move every file of desktop whose name ends with ".txt" to f
                name of every file of f
                """
            #expect(finder(source) == "{\"notes.txt\"}")
            #expect(FileManager.default.fileExists(atPath: desk + "/Reports/notes.txt"))
            try? FileManager.default.removeItem(atPath: desk + "/Reports")
            // the startup disk's name, the volume's
            #expect(!finder("name of «property sdsk»").hasPrefix("error"))
            // properties: every property as a record (it was every 'prop', {})
            let props = finder("properties of «class cfol» \"Docs\" of «property desk»")
            #expect(props.contains("name:\"Docs\"") && props.contains("«class kind»:\"folder\""), "\(props)")
        }

        /// The processes, as System 7.5's and Mac OS 8's Finders scripted
        /// them: this run's own among them (the Finder leaves itself out),
        /// by name and index, their properties one by one and as a record
        /// (`properties of process` answered {}).
        @Test func processesAndTheirProperties() {
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
            let names = finder("name of every process")
            #expect(names.hasPrefix("{\"") && !names.contains("\"Finder\""), "\(names)")
            #expect(finder("count every process") != "0")
            #expect(finder("name of process 1") == names.dropFirst().prefix(while: { $0 != "," && $0 != "}" }).description)
            #expect(finder("class of process 1") == "«class pcap»")
            #expect(finder("file type of process 1") == "\"APPL\"")
            #expect(finder("visible of process 1") == "true")
            #expect(finder("frontmost of process 1") == "true")
            #expect(Int(finder("partition size of process 1")) ?? 0 > 0)
            #expect(Int(finder("partition space used of process 1")) ?? 0 > 0)
            let props = finder("properties of process 1")
            #expect(props.hasPrefix("{class:«class pcap», name:\"") && props.contains("«class asty»:\"APPL\""), "\(props)")
            let each = "set p to properties of process 1\n" +
                "{class of p, name of p = name of process 1, visible of p, frontmost of p, partition size of p > 0, " +
                "partition space used of p > 0, partition space used of p ≤ partition size of p}"
            #expect(finder(each) == "{«class pcap», true, true, true, true, true, true}")
            let one = finder("name of process 1")
            let one1 = String(one.dropFirst().dropLast())
            #expect(finder("name of process \(one)") == one)
            #expect(finder("name of every process whose visible is true").contains(one))
            #expect(finder("properties of process \"Nothing Here\"").hasPrefix("error -1728"))
            #expect(finder("delete process 1").hasPrefix("error"))
            // a run of Apple's Finder 8.1 answering every property of
            // process 1 with {} (its `properties`): given the record
            func code(_ s: String) -> Int32 { Int32(bitPattern: fourCC(s)) }
            func long(_ v: UInt32) -> UInt32 { let p = tb_NewPtr(4, false, true); wr32(p, v); return p }
            let null = tb_NewPtr(8, false, true), first = tb_NewPtr(8, false, true), all = tb_NewPtr(8, false, true)
            let proc = tb_NewPtr(8, false, true), spec = tb_NewPtr(8, false, true)
            let evt = tb_NewPtr(8, false, true), reply = tb_NewPtr(8, false, true), answer = tb_NewPtr(8, false, true)
            #expect(tb_AECreateDesc(code("null"), 0, 0, null) == 0)
            #expect(tb_AECreateDesc(code("long"), long(1), 4, first) == 0)
            #expect(tb_AECreateDesc(code("abso"), long(fourCC("all ")), 4, all) == 0)
            #expect(tb_CreateObjSpecifier(code("prcs"), null, code("indx"), first, 0, proc) == 0)
            #expect(tb_CreateObjSpecifier(code("prop"), proc, code("indx"), all, 0, spec) == 0)
            #expect(tb_AECreateAppleEvent(code("core"), code("getd"), null, -1, 0, evt) == 0)
            #expect(tb_AEPutParamDesc(evt, code("----"), spec) == 0)
            #expect(tb_AECreateAppleEvent(code("aevt"), code("ansr"), null, -1, 0, reply) == 0)
            #expect(tb_AECreateList(0, 0, 1, answer) == 0)
            #expect(tb_AEPutParamDesc(reply, code("----"), answer) == 0)
            #expect(finder_suite_properties(evt, reply, 0) == 0)
            let got = tb_NewPtr(8, false, true), name = tb_NewPtr(64, false, true), size = tb_NewPtr(4, false, true)
            #expect(tb_AEGetParamDesc(reply, code("----"), code("reco"), got) == 0)
            #expect(tb_AEGetParamPtr(got, code("pnam"), code("TEXT"), 0, name, 63, size) == 0)
            #expect(String(bytes: (0..<Int(rd32(size))).map { rd8(name + UInt32($0)) }, encoding: .macOSRoman) == one1)
            let disk = finder("properties of startup disk")
            #expect(disk.hasPrefix("{class:«class cdis», name:\"") && disk.contains("«class kind»:\"disk\"") &&
                    !disk.contains("«class ctnr»"), "\(disk)")
        }

        /// What Mac OS 8's Automated Tasks ask of the Finder, with none
        /// running: the special folders (apple menu items folder and the
        /// rest), make new alias file (Add Alias to Apple Menu), a folder
        /// named by an alias (AppleScript sends it by index), AppleScript's
        /// alias by its whole path, duplicate replacing (Synchronize
        /// Folders), and an empty selection.
        @Test func whatTheAutomatedTasksAsk() throws {
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
            let vp = tb_NewPtr(8, false, true), empty = tb_NewPtr(2, false, true)
            #expect(tb_FindFolder(-1, Int32(bitPattern: fourCC("desk")), 1, vp, vp + 2) == 0)
            var host = [CChar](repeating: 0, count: 1024)
            #expect(fm_host_path(Int16(bitPattern: rd16(vp)), 2, empty, false, &host, host.count))
            let disk = String(cString: host)
            let fm = FileManager.default
            let a = disk + "/Sync A", b = disk + "/Sync B"
            for d in [a, b] { try? fm.removeItem(atPath: d) }
            try fm.createDirectory(atPath: a, withIntermediateDirectories: true)
            try fm.createDirectory(atPath: b, withIntermediateDirectories: true)
            defer { for d in [a, b] { try? fm.removeItem(atPath: d) } }
            textFile(a + "/Same", "old")
            textFile(b + "/Same", "new")
            fm_volume_changed()
            #expect(finder("name of «property amnu»") == "\"Apple Menu Items\"")
            #expect(finder("name of «property ctrl»") == "\"Control Panels\"")
            #expect(finder("«property sele»") == "{}")
            // duplicate alias (path) to folder (an alias) replacing
            let volume = String(finder("name of «property sdsk»").dropFirst().dropLast())
            let dup = "set f to alias \"\(volume):Sync A:\"\n" + "tell application \"Finder\"\n"
                + "duplicate «class alis» (\"\(volume):Sync B:\" & \"Same\") to «class cfol» f «class alrp» true\n"
                + "end tell"
            #expect(!run(dup).hasPrefix("error"), "\(run(dup))")
            #expect(String(data: fm.contents(atPath: a + "/Same") ?? Data(), encoding: .utf8) == "new")
            #expect(!fm.fileExists(atPath: a + "/Same 2"))
            // make new alias file at a folder to an item (at the Apple Menu
            // Items folder in Add Alias to Apple Menu)
            let made = finder("name of («event corecrel» given «class kocl»:«class alia», «class insh»:«class cfol» \"Sync A\" "
                              + "of «property sdsk», «class to  »:«class cfol» \"Sync B\" of «property sdsk»)")
            #expect(made == "\"Sync B\"", "\(made)")
            let alias = a + "/Sync B"
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(alias, &f, &err, err.count))
            defer { mac_file_free(&f) }
            #expect(mac_file_type(&f) == fourCC("fdrp") && mac_file_creator(&f) == fourCC("MACS"))
            #expect(withUnsafeBytes(of: &f.finder_info) { $0[8] } & 0x80 != 0) // kIsAlias
            #expect(f.rsrc_len > 0) // its 'alis' 0
        }
    }
}
