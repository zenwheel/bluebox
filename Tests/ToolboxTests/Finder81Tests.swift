import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

/// Mac OS 8.1's Finder with what its CD puts beside it: Find File in the
/// Apple menu and the Automated Tasks, AppleScript applets that script the
/// Finder.  Each program its own run, as Blue Box runs them: the Finder in
/// one, Find File or an applet in another, talking through Gestalt and
/// Apple events.  Apple's software comes from the user's CD image
/// (FileView.cd) and never into the repository; without it, and without
/// the bluebox executable built, the runs do nothing.
extension BlueBox {
    @Suite(.serialized) struct Finder81 {
        /// A home whose Macintosh HD has the CD's Find File in Apple Menu
        /// Items and the Automated Tasks in a folder there, and Mac OS 8.1's
        /// Finder (the 8.1 update's tome) outside it; nil without the CD.
        struct Setup {
            let home: String, disk: String, finder: String
            var appleMenu: String { disk + "/System Folder/Apple Menu Items" }
            var tasks: String { appleMenu + "/Automated Tasks" }
        }

        static func prepare() -> Setup? {
            guard let cd = FileView.cd,
                  let root = MacOS81CD.extract(cd, ["Mac OS 8.1 Update/Tome 1", "Mac OS 8/Installation Tome"]),
                  let update = MacOS81CD.find(root, "Mac OS 8.1 Update/Tome 1"),
                  let tome = MacOS81CD.find(root, "Mac OS 8/Installation Tome") else { return nil }
            let dir = tempDir().path
            let home = dir + "/h"
            let s = Setup(home: home, disk: home + "/Library/Application Support/Blue Box/Macintosh HD",
                          finder: dir + "/Finder")
            let fm = FileManager.default
            try? fm.createDirectory(atPath: s.tasks, withIntermediateDirectories: true)
            try? fm.createDirectory(atPath: s.disk + "/Desktop Folder", withIntermediateDirectories: true)
            #expect(MacOS81CD.tomeEntry(update, "Finder", to: s.finder))
            #expect(MacOS81CD.tomeEntry(tome, "Find File", to: s.appleMenu + "/Find File"))
            for task in ["Add Alias to Apple Menu", "Synchronize Folders"] {
                #expect(MacOS81CD.tomeEntry(tome, task, to: s.tasks + "/" + task))
            }
            return s
        }

        /// A run of the bluebox executable in the setup's home, among the
        /// runs of folder; what it prints goes to out.
        static func start(_ s: Setup, folder: String, _ args: [String], out: String) throws -> Process {
            let p = Process()
            p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
            p.arguments = args
            var env = ProcessInfo.processInfo.environment
            env["HOME"] = s.home
            env["BLUEBOX_AE_FOLDER"] = folder
            env["BLUEBOX_LIBRARY"] = s.home + "/Library"
            env.removeValue(forKey: "BLUEBOX_HEADLESS_LAUNCH")
            p.environment = env
            FileManager.default.createFile(atPath: out, contents: nil)
            let h = FileHandle(forWritingAtPath: out)
            p.standardOutput = h
            p.standardError = h
            try p.run()
            return p
        }

        /// A run to its end (or killed after the seconds): what it printed.
        static func run(_ s: Setup, folder: String, _ args: [String], seconds: Double = 240) throws -> String {
            let out = tempDir().path + "/out"
            let p = try start(s, folder: folder, args, out: out)
            let end = Date().addingTimeInterval(seconds)
            while p.isRunning && Date() < end { usleep(100_000) }
            if p.isRunning {
                p.terminate()
                p.waitUntilExit()
            }
            return (try? String(contentsOfFile: out, encoding: .utf8)) ?? ""
        }

        /// A folder's place (DInfo's frLocation) as the setup's disk keeps
        /// it, read in this process (the catalog beside Macintosh HD is
        /// shared with the runs).
        static func location(_ s: Setup, onDesktop name: String) -> UInt32 {
            let saved = testDiskPath
            testDiskPath = s.disk
            defer { testDiskPath = saved }
            launchTestApp()
            fm_volume_changed()
            let vp = tb_NewPtr(8, false, true)
            guard tb_FindFolder(-1, Int32(bitPattern: fourCC("desk")), 0, vp, vp + 2) == 0 else { return 0 }
            let pb = tb_NewPtr(Int32(CInfoPBRec_SIZEOF), false, true), pname = tb_NewPtr(64, false, true)
            guestPString(name, at: pname)
            wr32(pb + UInt32(DirInfo_ioNamePtr_off), pname)
            wr16(pb + UInt32(DirInfo_ioVRefNum_off), rd16(vp))
            wr32(pb + UInt32(DirInfo_ioDrDirID_off), rd32(vp + 2))
            guard tb_PBGetCatInfo(pb, false) == 0 else { return 0 }
            return rd32(pb + UInt32(DirInfo_ioDrUsrWds_off) + 10)
        }

        static func flags(_ path: String) -> UInt16 {
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            guard appledouble_read(path, &f, &err, err.count) else { return 0 }
            defer { mac_file_free(&f) }
            return withUnsafeBytes(of: &f.finder_info) { UInt16($0[8]) << 8 | UInt16($0[9]) }
        }

        /// Find (Command-F) in the Finder opens Find File from the Apple
        /// menu, as its own run: the Finder looks it up by its creator in
        /// the desktop database and launches it.
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
        func findOpensFindFile() throws {
            guard let s = Self.prepare() else { return }
            let folder = s.home + "/ae"
            let out = try Self.run(s, folder: folder, ["run", s.finder, "--headless", "--max", "260000000",
                                                       "--keys", "wait:200000000,cmd-f,wait:40000000"])
            #expect(out.contains("launch: ") && out.contains("Apple Menu Items/Find File"), "\(out.prefix(2000))")
        }

        /// Beside a running 8.1 Finder: a folder made in its Desktop Folder
        /// from the Mac is placed on its desktop within a few seconds; Find
        /// File finds the Finder's Gestalt attributes ('fndr') through the
        /// other run, so it starts without "the Finder Scripting Extension
        /// ... unavailable" and error -5550, and finds by name; Synchronize
        /// Folders, given two folders, has the Finder copy each one's files
        /// to the other (the newer of two of a name, and a folder inside);
        /// Add Alias to Apple Menu has it make an alias of a file there.
        /// (The applets reach the Finder's run, listed among the runs; Blue
        /// Box's own suite answers only when no Finder runs.)
        @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
        func findFileAndAutomatedTasksBesideTheFinder() throws {
            guard let s = Self.prepare() else { return }
            let fm = FileManager.default
            let folder = s.home + "/ae"
            aem_set_socket_folder(folder)
            defer { aem_set_socket_folder(nil) }
            let finder = try Self.start(s, folder: folder, ["run", s.finder, "--headless", "--realtime", "--max", "9000000000"],
                                        out: tempDir().path + "/finder")
            defer {
                if finder.isRunning {
                    finder.terminate()
                    finder.waitUntilExit()
                }
            }
            // Its Gestalt selectors told, then its event loop going (its memory told at event calls).
            var value: UInt32 = 0
            for _ in 0..<1200 where !machine_ae_other_gestalt(fourCC("fndr"), &value) { usleep(100_000) }
            #expect(value & 0x8 != 0, "gestaltOSLCompliantFinder") // the object model's
            var detail = machine_ae_run_detail()
            for _ in 0..<600 {
                if machine_ae_run_details(finder.processIdentifier, fourCC("MACS"), &detail), detail.used != 0 { break }
                usleep(100_000)
            }
            sleep(3)

            // A folder made in the Desktop Folder from the Mac: on the
            // desktop within a second or two (the Finder looks at the
            // folder's modification date), placed, its place written.
            let made = s.disk + "/Desktop Folder/Made Outside"
            try fm.createDirectory(atPath: made, withIntermediateDirectories: true)
            sleep(3)
            #expect(Self.location(s, onDesktop: "Made Outside") != 0, "placed on the desktop")

            let found = try Self.run(s, folder: folder, ["run", s.appleMenu + "/Find File", "--headless", "--max", "160000000",
                                                         "--keys", "wait:50000000,text:Note,return,wait:80000000"])
            #expect(!found.contains("alert"), "\(found.prefix(2000))")

            let a = s.disk + "/A", b = s.disk + "/B"
            try fm.createDirectory(atPath: a + "/Inside", withIntermediateDirectories: true)
            try fm.createDirectory(atPath: b, withIntermediateDirectories: true)
            try Data("one".utf8).write(to: URL(fileURLWithPath: a + "/One"))
            try Data("deep".utf8).write(to: URL(fileURLWithPath: a + "/Inside/Deep"))
            try Data("two".utf8).write(to: URL(fileURLWithPath: b + "/Two"))
            try Data("old".utf8).write(to: URL(fileURLWithPath: a + "/Same"))
            try fm.setAttributes([.modificationDate: Date(timeIntervalSinceNow: -86400)], ofItemAtPath: a + "/Same")
            try Data("new".utf8).write(to: URL(fileURLWithPath: b + "/Same"))
            let synced = try Self.run(s, folder: folder, ["run", s.tasks + "/Synchronize Folders", a, b, "--headless",
                                                          "--max", "300000000"])
            #expect(!synced.contains("error"), "\(synced.prefix(2000))")
            for name in ["One", "Two", "Same", "Inside/Deep"] {
                #expect(fm.fileExists(atPath: a + "/" + name) && fm.fileExists(atPath: b + "/" + name), "\(name)")
            }
            #expect((try? String(contentsOfFile: a + "/Same", encoding: .utf8)) == "new")

            let note = s.disk + "/Desktop Folder/Note"
            writeMacFile(note, type: "TEXT", creator: "ttxt", data: Array("a note".utf8))
            let aliased = try Self.run(s, folder: folder, ["run", s.tasks + "/Add Alias to Apple Menu", note, "--headless",
                                                           "--max", "200000000"])
            #expect(aliased.contains("have been added"), "\(aliased.prefix(2000))")
            #expect(Self.flags(s.appleMenu + "/Note") & 0x8000 != 0, "an alias file")
        }

        /// A list, record or text of the script's own, or a reference into
        /// one, is AppleScript's to count, get or test, inside a tell block
        /// too (Add Alias to Apple Menu counts the items of the Finder's
        /// selection so; `repeat with x in` a list counts it): the
        /// application told is not asked.
        @Test func theScriptsOwnValuesInATellBlock() {
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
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
                return String(cString: text)
            }
            let tell = "tell application \"Nobody Here\"\n"
            #expect(run("set l to {1, 2, 3}\n" + tell + "count every item of l\nend tell") == "3")
            #expect(run(tell + "count {4, 5}\nend tell") == "2")
            #expect(run(tell + "get item 2 of {4, 5}\nend tell") == "5")
            #expect(run("set t to 0\n" + tell + "repeat with x in {1, 2, 3}\nset t to t + x\nend repeat\nend tell\nt") == "6")
            // what the application has is still its own to answer
            #expect(run(tell + "count every item of «class cfol» \"A\"\nend tell").hasPrefix("error"))
        }
    }
}
