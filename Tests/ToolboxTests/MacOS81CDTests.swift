import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

/// Programs from the user's Mac OS 8.1 CD (an image of it: BLUEBOX_MACOS81_CD,
/// else ~/VAM/media/MAC_OS_8-1_RETAIL.ISO), read out of the image by Blue
/// Box's own partition map and HFS code; Apple's and DataViz's software
/// never comes into the repository, and without the image these do nothing.
extension BlueBox {
    @Suite(.serialized) struct MacOS81CD {
        nonisolated(unsafe) static var answer = ""

        /// The files of the CD whose paths contain one of the parts, read
        /// into a folder of their own: the folder.
        static func extract(_ cd: String, _ parts: [String]) -> String? {
            guard let data = try? Data(contentsOf: URL(fileURLWithPath: cd), options: .alwaysMapped) else { return nil }
            let root = tempDir().path
            var err = [CChar](repeating: 0, count: 256)
            MacOS81CD.keep = parts
            let ok = data.withUnsafeBytes { (raw: UnsafeRawBufferPointer) -> Bool in
                let base = raw.bindMemory(to: UInt8.self).baseAddress!
                var off = 0, len = 0
                guard diskimage_locate_raw(base, raw.count, &off, &len), let v = hfs_open(base + off, len, &err, err.count)
                else { return false }
                defer { hfs_close(v) }
                let keep: hfs_keep_fn = { _, rel in
                    guard let rel else { return false }
                    let r = String(cString: rel)
                    return MacOS81CD.keep.contains { r.contains($0) }
                }
                return hfs_extract(v, root, keep, nil, nil, &err, err.count)
            }
            guard ok else {
                Issue.record("the CD image: \(String(cString: err))")
                return nil
            }
            return root
        }
        nonisolated(unsafe) static var keep: [String] = []

        /// The one file under root whose path ends so.
        static func find(_ root: String, _ suffix: String) -> String? {
            FileManager.default.enumerator(atPath: root)?.compactMap { $0 as? String }
                .first { $0.hasSuffix(suffix) && !($0 as NSString).lastPathComponent.hasPrefix("._") }
                .map { root + "/" + $0 }
        }

        /// An entry of an Apple Installer tome stored as it is (Mac OS 8.1's
        /// Installation Tome keeps MoviePlayer so), written as an AppleDouble
        /// file: the entries are 128 bytes from $20 (the name a Pascal string
        /// at 10, the type and creator at $2A, the dates at $32 and $36, the
        /// Finder flags at $3E, the forks' length, offset and stored length at
        /// $40 and $50), each fork in blocks of up to 64K, a stored block a
        /// header whose first byte is 1.  nil if compressed or absent.
        static func tomeEntry(_ tome: String, _ name: String, to path: String) -> Bool {
            guard let d = try? [UInt8](Data(contentsOf: URL(fileURLWithPath: tome))), d.count > 0x20 else { return false }
            func u32(_ o: Int) -> Int { Int(d[o]) << 24 | Int(d[o + 1]) << 16 | Int(d[o + 2]) << 8 | Int(d[o + 3]) }
            let n = Int(d[0x1E]) << 8 | Int(d[0x1F])
            for i in 0..<n {
                let e = 0x20 + i * 0x80
                guard e + 0x80 <= d.count else { break }
                let nl = Int(d[e + 10])
                guard String(decoding: d[(e + 11)..<(e + 11 + nl)], as: UTF8.self) == name else { continue }
                func fork(_ at: Int) -> [UInt8]? {
                    let len = u32(at), off = u32(at + 4), stored = u32(at + 8)
                    var out: [UInt8] = []
                    var p = off
                    while out.count < len && p + 4 <= off + stored {
                        guard d[p] == 1 else { return nil }
                        let take = min(0x10000, len - out.count)
                        out += d[(p + 4)..<(p + 4 + take)]
                        p += 4 + take
                    }
                    return out.count == len ? out : nil
                }
                guard var data = fork(e + 0x40), var rsrc = fork(e + 0x50) else { return false }
                var f = mac_file()
                var err = [CChar](repeating: 0, count: 256)
                withUnsafeMutableBytes(of: &f.finder_info) { fi in
                    for k in 0..<16 { fi[k] = 0 }
                    for k in 0..<8 { fi[k] = d[e + 0x2A + k] }
                    fi[8] = d[e + 0x3E]
                    fi[9] = d[e + 0x3F]
                }
                f.has_finder_info = true
                return data.withUnsafeMutableBufferPointer { db in
                    rsrc.withUnsafeMutableBufferPointer { rb in
                        f.data = db.baseAddress
                        f.data_len = db.count
                        f.rsrc = rb.baseAddress
                        f.rsrc_len = rb.count
                        return appledouble_write(path, &f, &err, err.count)
                    }
                }
            }
            return false
        }

        /// Run a program headless until the limit, the steps (instruction
        /// counts after its start: a key, a menu choice) given on the way.
        static func run(_ app: String, documents: [String], steps: [(UInt64, Int32, Int32, Int32, Int32)],
                        limit: UInt64) -> String {
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_set_jit(true, tempDir().path))
            defer { machine_set_jit(false, nil) }
            let cs = documents.map { strdup($0) }
            defer { cs.forEach { free($0) } }
            cs.map { UnsafePointer($0) }.withUnsafeBufferPointer { machine_set_launch_documents($0.baseAddress, Int32($0.count)) }
            guard machine_launch(app, &err, err.count) else { return "launch: " + String(cString: err) }
            cs.map { UnsafePointer($0) }.withUnsafeBufferPointer { machine_open_documents($0.baseAddress, Int32($0.count), false) }
            let start = g_cpu!.pointee.icount
            for s in steps { machine_script_add(start + s.0, s.1, s.2, s.3, s.4) }
            machine_set_instruction_limit(start + limit)
            _ = machine_run(limit)
            machine_set_instruction_limit(0)
            machine_script_clear()
            return String(cString: machine_halt_reason())
        }

        static func frontTitle() -> String {
            let w = tb_FrontWindow()
            guard w != 0 else { return "" }
            let title = svcPtr(256)
            tb_GetWTitle(w, title)
            return pstring(at: title)
        }

        /// MoviePlayer 2.5 (the Installation Tome's) opens "QT Clock - 30fps"
        /// from CD Extras after its personalization dialog (Return: OK), and
        /// its Export (File, item 8) makes a picture of it: the save panel's
        /// name ending ".pct" picks "Movie to Picture".
        @Test func moviePlayerOpensAndExports() throws {
            guard let cd = FileView.cd,
                  let root = Self.extract(cd, ["Mac OS 8/Installation Tome", "MoviePlayer Extras/Animation/QT Clock"]),
                  let tome = Self.find(root, "System Software/Mac OS 8/Installation Tome"),
                  let clock = Self.find(root, "Animation/QT Clock - 30fps") else { return }
            let dir = tempDir()
            let mp = dir.appendingPathComponent("MoviePlayer").path
            #expect(Self.tomeEntry(tome, "MoviePlayer", to: mp))
            launchTestApp()
            #expect(machine_boot(false))
            let out = dir.appendingPathComponent("Clock.pct").path
            Self.answer = out
            machine_set_file_handler({ _, path, size, _ in
                guard let path else { return false }
                let bytes = Array(BlueBox.MacOS81CD.answer.utf8.prefix(size - 1)) + [0]
                for (i, b) in bytes.enumerated() { path[i] = CChar(bitPattern: b) }
                return true
            }, nil)
            defer { machine_set_file_handler(nil, nil) }
            let why = Self.run(mp, documents: [clock], steps: [(60_000_000, 0, 0x0D, 0, 0), (140_000_000, 2, 129, 8, 0)],
                               limit: 220_000_000)
            #expect(why.isEmpty || (why.contains("instruction limit") && !why.contains("call from")), "MoviePlayer: \(why)")
            #expect(Self.frontTitle() == "QT Clock - 30fps")
            #expect(machine_file_type(out) == fourCC("PICT"), "the export")
        }

        /// MacLinkPlus 9's Easy Open translator (the Power Mac Easy Install
        /// from the CD) from a 68k program on a Power Mac (power-mac on): the
        /// safe-fat component runs its PowerPC half, with the Power Mac
        /// translator libraries, from SimpleText (the CD's Utilities), which
        /// is given a document it doesn't open (RTF) translated by it.
        @Test func macLinkPlusPowerPCTranslatorFromA68kProgram() throws {
            guard let cd = FileView.cd, let folder = FileView.macLinkPlusFolder(cd),
                  let root = Self.extract(cd, ["Utilities/SimpleText"]),
                  let simpleText = Self.find(root, "Utilities/SimpleText") else { return }
            let fm = FileManager.default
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
                machine_set_power_mac(false)
                machine_set_host_translators(true)
                machine_set_translation_autopick(false)
            }
            #expect(machine_boot(false))
            let why = FileView.run(folder + "/Installer", documents: [folder + "/MacLinkPlus Installer"],
                                   returns: [60_000_000, 1_500_000_000], limit: 4_000_000_000)
            #expect(why.contains("restarted"), "the Installer: \(why)")
            #expect(fm.fileExists(atPath: sys + "/Extensions/MacLinkPlus for Easy Open"))
            // the letter: RTF, typed so (SimpleText opens TEXT, not 'RTF ')
            let docs = tempDir()
            let letter = docs.appendingPathComponent("Letter").path
            writeMacFile(letter, type: "RTF ", creator: "MSWD", data: Array("{\\rtf1\\ansi Dear SimpleText,\\par}".utf8))
            machine_set_power_mac(true)
            machine_set_host_translators(false)
            machine_set_translation_autopick(true)
            #expect(machine_boot(false))
            // MacLinkPlus's "First Use" screen once (Return: Continue Translation)
            let ran = Self.run(simpleText, documents: [letter], steps: [(80_000_000, 0, 0x0D, 0, 0)], limit: 500_000_000)
            #expect(ran.isEmpty || (ran.contains("instruction limit") && !ran.contains("call from")), "SimpleText: \(ran)")
            #expect(gestalt_value(fourCC("sysa"), 1) == 2)
            // what MacLinkPlus made: a converted copy beside it or among the temporary items
            let made = ([docs.path, sys + "/Temporary Items"].flatMap { d in
                ((try? fm.contentsOfDirectory(atPath: d)) ?? []).map { d + "/" + $0 }
            }).filter { !($0 as NSString).lastPathComponent.hasPrefix("._") && $0 != letter }
            let sizes = made.map { (try? fm.attributesOfItem(atPath: $0)[.size] as? Int) ?? 0 }
            #expect(sizes.contains { $0 > 0 }, "translated: \(made) \(sizes)")
            // the first way autopicked: WordPerfect Works for Windows 2 ("\u{FF}WPC"), which only the
            // PowerPC translators installed could make
            let wpc = made.compactMap { try? Data(contentsOf: URL(fileURLWithPath: $0)) }.contains { $0.starts(with: [0xFF, 0x57, 0x50, 0x43]) }
            #expect(wpc, "\(made)")
        }
    }
}

extension BlueBox {
    /// A 68k program's run on a Power Mac (power-mac on): Gestalt says
    /// PowerPC, and Mixed Mode's and the Code Fragment Manager's traps are
    /// there for its code and what it uses; without the setting, a 68k
    /// Mac's answers.
    @Suite(.serialized) struct PowerMac68k {
        @Test func aSixtyEightKRunOnAPowerMac() {
            for on in [false, true] {
                machine_set_power_mac(on)
                defer { machine_set_power_mac(false) }
                launchTestApp()
                #expect(gestalt_value(fourCC("sysa"), 1) == (on ? 2 : 1))
                #expect(gestalt_value(fourCC("cfrg"), 0) == (on ? 1 : 0))
                let unimplemented = tb_GetTrapAddress(0xA89F, false, false)
                #expect((tb_GetTrapAddress(0xAAFE, false, false) != unimplemented) == on, "_MixedModeMagic")
                #expect((tb_GetTrapAddress(0xAA5A, false, false) != unimplemented) == on, "_CodeFragmentDispatch")
            }
        }
    }
}
