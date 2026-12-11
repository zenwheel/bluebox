// The freedesktop.org Trash (HostTrash.swift), Linux's Trash: items moved
// into a scratch $XDG_DATA_HOME/Trash (never the user's), each with its
// .trashinfo, and on another filesystem into that volume's own
// .Trash-$uid; and `bluebox snapshots delete` putting a snapshot there.

@testable import BlueBoxHost
import Foundation
import Testing

@Suite(.trackedBlocks) struct FreedesktopTrashTests {
    /// A scratch folder for the test, removed after.
    private func scratch(_ body: (String) throws -> Void) rethrows {
        let root = testTempRoot.appendingPathComponent("bluebox-trash-\(UUID().uuidString.prefix(8))").path
        try? FileManager.default.createDirectory(atPath: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: root) }
        try body((root as NSString).resolvingSymlinksInPath)
    }

    private func read(_ path: String) -> String { (try? String(contentsOfFile: path, encoding: .utf8)) ?? "" }

    /// An item on the home filesystem: into Trash/files under its own name,
    /// its .trashinfo saying where from (escaped as in a URL) and when;
    /// the next of the same name gets another.
    @Test func itemsGoToTheHomeTrash() throws {
        try scratch { root in
            let trash = FreedesktopTrash(dataHome: root + "/share")
            let item = root + "/My Game 50%.bbhib"
            _ = FileManager.default.createFile(atPath: item, contents: Data("one".utf8))
            let date = Date(timeIntervalSince1970: 1_700_000_000)
            let went = try trash.trash(item, now: date)
            #expect(went == root + "/share/Trash/files/My Game 50%.bbhib")
            #expect(!FileManager.default.fileExists(atPath: item))
            #expect(read(went) == "one")
            let info = read(root + "/share/Trash/info/My Game 50%.bbhib.trashinfo")
            #expect(info.hasPrefix("[Trash Info]\nPath="))
            #expect(info.contains("\nPath=" + FreedesktopTrash.escape(root) + "/My%20Game%2050%25.bbhib\n"))
            #expect(info.contains("\nDeletionDate=" + FreedesktopTrash.date(date) + "\n"))
            #expect(FreedesktopTrash.date(date).count == 19 && FreedesktopTrash.date(date).dropFirst(10).first == "T")
            // Another of the same name, and a folder.
            _ = FileManager.default.createFile(atPath: item, contents: Data("two".utf8))
            let again = try trash.trash(item)
            #expect(again == root + "/share/Trash/files/My Game 50%.2.bbhib")
            #expect(read(again) == "two")
            #expect(FileManager.default.fileExists(atPath: root + "/share/Trash/info/My Game 50%.2.bbhib.trashinfo"))
            try FileManager.default.createDirectory(atPath: root + "/Folder/Inside", withIntermediateDirectories: true)
            #expect(try trash.trash(root + "/Folder") == root + "/share/Trash/files/Folder")
            #expect(FileManager.default.fileExists(atPath: root + "/share/Trash/files/Folder/Inside"))
            // The trash's folders are the user's alone.
            var st = stat()
            #expect(stat(root + "/share/Trash", &st) == 0 && st.st_mode & 0o777 == 0o700)
            // Not there: an error, and nothing left behind.
            #expect(throws: HostTrashError.self) { try trash.trash(root + "/gone") }
            #expect(!FileManager.default.fileExists(atPath: root + "/share/Trash/info/gone.trashinfo"))
        }
    }

    @Test func namesTriedInTurn() {
        #expect(FreedesktopTrash.name("a.txt", 1) == "a.txt")
        #expect(FreedesktopTrash.name("a.txt", 3) == "a.3.txt")
        #expect(FreedesktopTrash.name("Folder", 2) == "Folder.2")
        #expect(FreedesktopTrash.name(".hidden", 2) == ".hidden.2")
        #expect(FreedesktopTrash.escape("/a b/é&x") == "/a%20b/%C3%A9%26x")
    }

    /// An item on another filesystem than the home trash's: the volume's
    /// own trash at its top folder, $topdir/.Trash-$uid, its Path from
    /// there.  (/dev/shm is a filesystem of its own where there is one.)
    @Test func anotherVolumesOwnTrash() throws {
        let shm = "/dev/shm"
        var a = stat(), b = stat()
        try scratch { root in
            guard stat(shm, &a) == 0, access(shm, W_OK) == 0, stat(root, &b) == 0, a.st_dev != b.st_dev else { return }
            let trash = FreedesktopTrash(dataHome: root + "/share")
            let name = "bluebox-trash-\(UUID().uuidString.prefix(8))"
            let item = shm + "/" + name
            _ = FileManager.default.createFile(atPath: item, contents: Data("x".utf8))
            let can = try trash.can(for: item)
            #expect(can.trash == shm + "/.Trash-\(getuid())" && can.topdir == shm)
            let made = !FileManager.default.fileExists(atPath: can.trash)
            defer {
                if made { try? FileManager.default.removeItem(atPath: can.trash) } else {
                    try? FileManager.default.removeItem(atPath: can.trash + "/files/" + name)
                    try? FileManager.default.removeItem(atPath: can.trash + "/info/" + name + ".trashinfo")
                }
            }
            #expect(try trash.trash(item) == can.trash + "/files/" + name)
            #expect(read(can.trash + "/info/" + name + ".trashinfo").contains("\nPath=\(name)\n"))
            #expect(!FileManager.default.fileExists(atPath: root + "/share/Trash"))
        }
    }

    #if os(Linux)
    /// `bluebox snapshots delete` on Linux: to the freedesktop.org Trash
    /// (in the run's own XDG_DATA_HOME), or at once with --permanently.
    @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
    func snapshotsDeleteGoesToTheTrash() throws {
        try scratch { root in
            let home = root + "/home", share = root + "/share"
            try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)
            func delete(_ args: [String]) throws -> String {
                let p = Process()
                p.executableURL = URL(fileURLWithPath: blueboxExecutable()!)
                p.arguments = ["snapshots", "delete"] + args
                var env = ProcessInfo.processInfo.environment
                env["HOME"] = home
                env["XDG_DATA_HOME"] = share
                env["BLUEBOX_NO_TRASH"] = nil
                p.environment = env
                let out = Pipe()
                p.standardOutput = out
                p.standardError = out
                try p.run()
                let text = String(decoding: out.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
                p.waitUntilExit()
                #expect(p.terminationStatus == 0, "\(text)")
                return text
            }
            let snap = root + "/Game 1.bbhib"
            _ = FileManager.default.createFile(atPath: snap, contents: Data("snapshot".utf8))
            #expect(try delete([snap]).contains("moved to the Trash: \(snap)"))
            #expect(read(share + "/Trash/files/Game 1.bbhib") == "snapshot")
            #expect(read(share + "/Trash/info/Game 1.bbhib.trashinfo").contains("Path=\(FreedesktopTrash.escape(root))/Game%201.bbhib"))
            _ = FileManager.default.createFile(atPath: snap, contents: Data("again".utf8))
            #expect(try delete([snap, "--permanently"]).contains("deleted: \(snap)"))
            #expect(!FileManager.default.fileExists(atPath: snap))
            #expect(!FileManager.default.fileExists(atPath: share + "/Trash/files/Game 1.2.bbhib"))
        }
    }
    #endif
}
