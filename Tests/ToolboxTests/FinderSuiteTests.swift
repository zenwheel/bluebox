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
        }
    }
}
