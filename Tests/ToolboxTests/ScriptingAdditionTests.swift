import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

/// Third-party scripting additions' code (as_osax.c): an 'osax' resource
/// named for its event, called as an Apple Event handler with the
/// command's event and a reply to fill.
extension BlueBox {
    @Suite struct ScriptingAdditionCode {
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
            var text = [CChar](repeating: 0, count: 1024)
            _ = as_display(r, &text, text.count)
            return String(data: Data(bytes: text, count: strlen(text)), encoding: .macOSRoman) ?? ""
        }

        /// A handler that answers 1234 in the reply's direct parameter
        /// (AEPutParamPtr), and one that fails with -1717 and its own
        /// message in errs.
        func answer() -> [UInt8] {
            code68k([
                0x206F, 0x0008,             // MOVEA.L 8(SP),A0: the reply
                0x4267,                     // CLR.W -(SP)
                0x2F08,                     // MOVE.L A0,-(SP)
                0x2F3C, 0x2D2D, 0x2D2D,     // '----'
                0x2F3C, 0x6C6F, 0x6E67,     // 'long'
                0x487A, 0x001A,             // PEA value(PC)
                0x2F3C, 0x0000, 0x0004,     // 4
                0x303C, 0x0A0F, 0xA816,     // AEPutParamPtr
                0x548F,                     // ADDQ.W #2,SP
                0x205F,                     // MOVEA.L (SP)+,A0
                0x4FEF, 0x000C,             // LEA 12(SP),SP
                0x4257,                     // CLR.W (SP): noErr
                0x4ED0,                     // JMP (A0)
                0x0000, 0x04D2,             // value: 1234
            ])
        }

        func failing() -> [UInt8] {
            code68k([
                0x205F,                     // MOVEA.L (SP)+,A0
                0x4FEF, 0x000C,             // LEA 12(SP),SP
                0x3EBC, 0xF94B,             // MOVE.W #-1717,(SP)
                0x4ED0,                     // JMP (A0)
            ])
        }

        /// A coercion handler (pascal OSErr (const AEDesc *, DescType, long,
        /// AEDesc *)) that fails with -1234, so its call is seen.
        func coercing() -> [UInt8] {
            code68k([
                0x205F,                     // MOVEA.L (SP)+,A0
                0x4FEF, 0x0010,             // LEA 16(SP),SP
                0x3EBC, 0xFB2E,             // MOVE.W #-1234,(SP)
                0x4ED0,                     // JMP (A0)
            ])
        }

        @Test func additionsCodeIsCalled() throws {
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
            let dir = URL(fileURLWithPath: testSystemFolder).appendingPathComponent("Scripting Additions")
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            let path = dir.appendingPathComponent("Test Commands").path
            defer {
                try? FileManager.default.removeItem(atPath: path)
                try? FileManager.default.removeItem(atPath: dir.appendingPathComponent("._Test Commands").path)
            }
            var fork = buildFork([
                TestResource(type: "osax", id: 128, name: "AEVTTestans1", data: answer()),
                TestResource(type: "osax", id: 129, name: "AEVTFail****", data: failing()),
                TestResource(type: "osax", id: 130, name: "CSDSTEXTTest", data: coercing()),
                // AppleScript 1.1's addition info: don't keep the file open
                TestResource(type: "osiz", id: 0, data: [0x80, 0, 0, 0]),
            ])
            var f = mac_file()
            var empty: [UInt8] = []
            var err = [CChar](repeating: 0, count: 256)
            let ok = empty.withUnsafeMutableBufferPointer { e in
                fork.withUnsafeMutableBufferPointer { r -> Bool in
                    f.data = e.baseAddress; f.data_len = 0
                    f.rsrc = r.baseAddress; f.rsrc_len = r.count
                    let info: [UInt8] = Array("osaxascr".utf8) + [UInt8](repeating: 0, count: 24)
                    withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: info) }
                    f.has_finder_info = true
                    return appledouble_write(path, &f, &err, err.count)
                }
            }
            #expect(ok)
            #expect(run("«event Testans1»") == "1234")
            #expect(run("(«event Testans1» \"a direct parameter\") + 1") == "1235")
            // any ID of a class ('****'), and its error raised in the script
            #expect(run("«event Failanyx»").hasPrefix("error -1717"))
            #expect(run("try\n«event Failoops»\non error number n\nn\nend try") == "-1717")
            // an event no addition has is still not understood
            #expect(run("«event Nonenone»").hasPrefix("error -1708"))
            // a program gets an addition's command it has no handler for:
            // the addition handles it, as in any process on a Mac
            #expect(run("tell application \"Test App\" to «event Testans1»") == "1234")
            // a coercion nothing else does is the addition's
            let d = tb_NewPtr(8, false, true), out = tb_NewPtr(8, false, true)
            #expect(tb_AECreateDesc(Int32(bitPattern: 0x5445_5854), 0, 0, d) == 0)
            #expect(tb_AECoerceDesc(d, Int32(bitPattern: 0x5465_7374), out) == -1234)
            #expect(tb_AECoerceDesc(d, Int32(bitPattern: 0x4E6F_6E65), out) == -1700)
            tb_AEDisposeDesc(d)
            tb_DisposePtr(d)
            tb_DisposePtr(out)
        }

        /// BLUEBOX_OSAX_DIR: a folder of real scripting additions (AppleDouble
        /// files: copies of the corpus's), put in the Scripting Additions
        /// folder; BLUEBOX_OSAX_SCRIPTS: a file of scripts (UTF-8, each
        /// ended by a line `----`), each compiled with their terms and run,
        /// its result or error printed.
        @Test func corpusAdditionsAreCalled() throws {
            guard let dir = ProcessInfo.processInfo.environment["BLUEBOX_OSAX_DIR"],
                  let scripts = ProcessInfo.processInfo.environment["BLUEBOX_OSAX_SCRIPTS"] else { return }
            let fm = FileManager.default
            let dest = URL(fileURLWithPath: testSystemFolder).appendingPathComponent("Scripting Additions")
            try fm.createDirectory(at: dest, withIntermediateDirectories: true)
            var copied: [String] = []
            // each read and written as Blue Box keeps files (data file and ._ sidecar)
            for name in try fm.contentsOfDirectory(atPath: dir) where !name.hasPrefix("._") {
                let to = dest.appendingPathComponent(name).path
                var f = mac_file()
                var err = [CChar](repeating: 0, count: 256)
                guard appledouble_read(dir + "/" + name, &f, &err, err.count) else { continue }
                try? fm.removeItem(atPath: to)
                #expect(appledouble_write(to, &f, &err, err.count), "\(name): \(String(cString: err))")
                mac_file_free(&f)
                copied.append(to)
                copied.append(dest.appendingPathComponent("._" + name).path)
            }
            defer { for c in copied { try? fm.removeItem(atPath: c) } }
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
            if let m = ProcessInfo.processInfo.environment["BLUEBOX_OSAX_LOGMASK"], let v = UInt32(m) { g_log_mask = v }
            let text = try String(contentsOfFile: scripts, encoding: .utf8)
            for src in text.components(separatedBy: "\n----\n") where !src.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                print("osax: " + src.replacingOccurrences(of: "\n", with: " / ") + "\nosax:   -> " + run(src))
            }
        }
    }
}
