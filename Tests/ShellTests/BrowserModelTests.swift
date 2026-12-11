// The Blue Box Browser's model and rules, shared by macOS's window and
// Linux's GTK one (BrowserListing.swift): what a folder lists, what opening
// items does, whether a drop moves or copies, the questions a copy asks,
// the column view's folders, and the freedesktop.org Trash Linux's window
// moves things to (HostTrash, BrowserTrash.swift).  All in temporary folders, with a
// catalog of their own; they run on both systems.

import BlueBoxHost
import CCore
import ClassicFiles
import Foundation
import Testing
import Toolbox
@testable import BlueBoxShell

@Suite(.serialized) struct BrowserModel {
    /// A temporary folder with a disk, a library and a Trash, the catalog
    /// beside the disk.
    struct Place {
        let root: String, disk: String, library: String, trash: String
        let ops: ClassicFileOps

        init() throws {
            root = FileManager.default.temporaryDirectory.appendingPathComponent("bluebox-browsermodel-\(UUID().uuidString)").path
            disk = root + "/Macintosh HD"
            library = root + "/Library"
            trash = root + "/data/Trash"
            for d in [disk, library] { try FileManager.default.createDirectory(atPath: d, withIntermediateDirectories: true) }
            ops = ClassicFileOps(disk: disk)
        }

        func moveToTrash(_ url: URL) throws -> URL {
            URL(fileURLWithPath: try FreedesktopTrash(dataHome: root + "/data").trash(url.path))
        }

        func cleanUp() {
            catalog_close()
            try? FileManager.default.removeItem(atPath: root)
        }
    }

    @discardableResult
    static func classic(_ path: String, type: String = "TEXT", creator: String = "TEST", flags: UInt16 = 0,
                        data: String = "hello") throws -> ClassicMeta {
        var meta = ClassicMeta()
        meta.type = fourCharCode(type)
        meta.creator = fourCharCode(creator)
        meta.flags = flags
        meta.resourceFork = [UInt8](repeating: 7, count: 300)
        meta.commentText = "A comment"
        try Data(data.utf8).write(to: URL(fileURLWithPath: path))
        try meta.write(sidecarOf: path)
        return meta
    }

    @Test func aClassicFileAndItsSidecarAreOneItem() throws {
        let p = try Place()
        defer { p.cleanUp() }
        let dir = p.library
        try Self.classic(dir + "/Note")
        try Self.classic(dir + "/Alone", data: "")
        try FileManager.default.removeItem(atPath: dir + "/Alone") // a sidecar alone is the file
        try Self.classic(dir + "/Secret", flags: FinderFlags.isInvisible)
        try Data("x".utf8).write(to: URL(fileURLWithPath: dir + "/plain.txt"))
        try Data("x".utf8).write(to: URL(fileURLWithPath: dir + "/.hidden"))
        try FileManager.default.createDirectory(atPath: dir + "/Stuff", withIntermediateDirectories: true)

        let items = BrowserListing.sorted(BrowserListing.items(in: dir, showHidden: false))
        #expect(items.map(\.name) == ["Alone", "Note", "plain.txt", "Stuff"])
        let note = try #require(items.first { $0.name == "Note" })
        #expect(note.isClassic && note.type == fourCharCode("TEXT") && note.creator == fourCharCode("TEST"))
        #expect(note.kind == "Classic text document")
        #expect(note.size == 5 + 300 && note.resourceSize == 300)
        let alone = try #require(items.first { $0.name == "Alone" })
        #expect(alone.isClassic && alone.size == 300)
        #expect(!(items.first { $0.name == "plain.txt" }?.isClassic ?? true))
        #expect(items.first { $0.name == "Stuff" }?.isFolder == true)
        #expect(items.first { $0.name == "Stuff" }?.kind == "Folder")
        let all = BrowserListing.items(in: dir, showHidden: true).map(\.name)
        #expect(Set(all) == ["Alone", "Note", "plain.txt", "Stuff", "Secret", ".hidden"])
        #expect(!all.contains { $0.hasPrefix("._") })
        // Searching finds names below, ignoring case and accents.
        try Self.classic(dir + "/Stuff/Café Notes")
        #expect(Set(BrowserListing.search("cafe", under: dir, showHidden: false).map(\.name)) == ["Café Notes"])
        #expect(Set(BrowserListing.search("note", under: dir, showHidden: false).map(\.name)) == ["Note", "Café Notes"])
    }

    @Test func openingFollowsTheFinder() throws {
        let p = try Place()
        defer { p.cleanUp() }
        let app = p.library + "/Writer", doc = p.library + "/Letter", other = p.library + "/Orphan"
        let host = p.library + "/notes.txt", folder = p.library + "/Folder", second = p.library + "/Second"
        try Self.classic(app, type: "APPL", creator: "WRTR")
        try Self.classic(doc, type: "TEXT", creator: "WRTR")
        try Self.classic(p.library + "/Letter 2", type: "TEXT", creator: "WRTR")
        try Self.classic(other, type: "TEXT", creator: "NONE")
        try Data().write(to: URL(fileURLWithPath: host))
        for f in [folder, second] { try FileManager.default.createDirectory(atPath: f, withIntermediateDirectories: true) }
        let alias = try p.ops.makeAlias(doc)
        let broken = try p.ops.makeAlias(other)
        try FileManager.default.removeItem(atPath: other)
        try FileManager.default.removeItem(atPath: classicSidecarPath(other))
        func items(_ paths: [String]) -> [BrowserItem] { paths.compactMap { BrowserListing.item($0) } }
        let find: (UInt32) -> String? = { $0 == fourCharCode("WRTR") ? app : nil }

        #expect(BrowserOpening.plan(items([folder]), ops: p.ops, application: find) == [.show(folder)])
        #expect(BrowserOpening.plan(items([folder, second]), ops: p.ops, application: find) == [.window(folder), .window(second)])
        #expect(BrowserOpening.plan(items([app]), ops: p.ops, application: find) == [.program(app)])
        #expect(BrowserOpening.plan(items([host]), ops: p.ops, application: find) == [.host(host)])
        // One application's documents go to it together; an alias opens its original.
        #expect(BrowserOpening.plan(items([doc, p.library + "/Letter 2", alias]), ops: p.ops, application: find)
            == [.documents([doc, p.library + "/Letter 2", doc], application: app)])
        try Self.classic(other, type: "TEXT", creator: "NONE")
        #expect(BrowserOpening.plan(items([other]), ops: p.ops, application: find) == [.noApplication(other)])
        try FileManager.default.removeItem(atPath: other)
        try FileManager.default.removeItem(atPath: classicSidecarPath(other))
        #expect(BrowserOpening.plan(items([broken]), ops: p.ops, application: find) == [.brokenAlias(broken)])
    }

    @Test func dropsMoveOnTheSameVolumeAndNeverIntoThemselves() throws {
        let p = try Place()
        defer { p.cleanUp() }
        let file = p.library + "/Note", folder = p.disk + "/Inside"
        try Self.classic(file)
        try FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(atPath: p.trash, withIntermediateDirectories: true)
        #expect(BrowserDrop.operation([file], into: p.disk, trash: p.trash) == .move)
        #expect(BrowserDrop.operation([file], into: p.disk, trash: p.trash, wantsCopy: true) == .copy)
        #expect(BrowserDrop.operation([file], into: p.disk, trash: p.trash, canMove: false) == .copy)
        #expect(BrowserDrop.operation([p.disk], into: folder, trash: p.trash) == .none)
        #expect(BrowserDrop.operation([p.disk], into: p.disk, trash: p.trash) == .none)
        #expect(BrowserDrop.operation([file], into: p.trash, trash: p.trash) == .trash)
        #expect(BrowserDrop.operation([], into: p.disk, trash: p.trash) == .none)
        // A sidecar dragged with its file goes with it; alone, it is the file.
        #expect(BrowserDrop.sources([file, p.library + "/._Note", p.library + "/._Other", file])
            == [file, p.library + "/._Other"])
    }

    @Test func aCopyAsksAboutNamesTakenAndKeepsClassicFilesWhole() throws {
        let p = try Place()
        defer { p.cleanUp() }
        let a = p.library + "/Note", b = p.library + "/Other"
        let meta = try Self.classic(a)
        try Self.classic(b)
        try Self.classic(p.disk + "/Note", type: "ttro")
        #expect(BrowserTransfer.conflicts([a, b], into: p.disk, move: false, ops: p.ops) == ["Note"])
        var asked: [String] = []
        let stop = BrowserTransfer.plan([a, b], into: p.disk, move: false, ops: p.ops) { asked.append($0); return .stop }
        #expect(stop.isEmpty && asked == ["Note"])
        let both = BrowserTransfer.plan([a, b], into: p.disk, move: false, ops: p.ops) { _ in .keepBoth }
        #expect(both == [.init(source: a, name: "Note copy"), .init(source: b, name: "Other")])
        let replace = BrowserTransfer.plan([a], into: p.disk, move: true, ops: p.ops) { _ in .replace }
        #expect(replace == [.init(source: a, name: "Note", replace: true)])
        // Pasted into its own folder: a copy beside it.
        #expect(BrowserTransfer.plan([a], into: p.library, move: false, ops: p.ops) { _ in .stop }
            == [.init(source: a, name: "Note copy")])

        let made = try BrowserTransfer.perform(both, into: p.disk, move: false, ops: p.ops, trash: p.moveToTrash)
        #expect(made == [p.disk + "/Note copy", p.disk + "/Other"])
        let copied = try #require(ClassicMeta.read(p.disk + "/Note copy"))
        #expect(copied.type == meta.type && copied.resourceFork == meta.resourceFork && copied.commentText == "A comment")
        // Replacing moves what was there to the Trash first, then moves in.
        let moved = try BrowserTransfer.perform(replace, into: p.disk, move: true, ops: p.ops, trash: p.moveToTrash)
        #expect(moved == [p.disk + "/Note"])
        #expect(ClassicMeta.read(p.disk + "/Note")?.type == fourCharCode("TEXT"))
        #expect(ClassicMeta.read(p.trash + "/files/Note")?.type == fourCharCode("ttro"))
        #expect(!FileManager.default.fileExists(atPath: a) && !FileManager.default.fileExists(atPath: p.library + "/._Note"))
    }

    /// The freedesktop.org Trash: each item renamed into files/ with its
    /// .trashinfo in info/, a sidecar under its file's name there; Put
    /// Back and Empty Trash leave no .trashinfo behind.
    @Test func theFreedesktopTrashKeepsPairsTogether() throws {
        let p = try Place()
        defer { p.cleanUp() }
        let first = p.library + "/My Note", second = p.disk + "/My Note"
        let meta = try Self.classic(first)
        try Self.classic(second)
        let t1 = try p.ops.moveToTrash(first, trash: p.moveToTrash)
        let t2 = try p.ops.moveToTrash(second, trash: p.moveToTrash)
        #expect(t1 == p.trash + "/files/My Note")
        #expect(t2 == p.trash + "/files/My Note.2")
        #expect(FileManager.default.fileExists(atPath: p.trash + "/files/._My Note.2"))
        let info = try String(contentsOfFile: p.trash + "/info/My Note.2.trashinfo", encoding: .utf8)
        #expect(info.hasPrefix("[Trash Info]\nPath="))
        #expect(info.contains("Path=" + second.replacingOccurrences(of: " ", with: "%20") + "\n"))
        #expect(info.contains("DeletionDate="))
        #expect(FileManager.default.fileExists(atPath: p.trash + "/info/._My Note.2.trashinfo"))
        let back = try p.ops.putBack(t1)
        #expect(back == first)
        let restored = try #require(ClassicMeta.read(first))
        #expect(restored.resourceFork == meta.resourceFork && restored.commentText == "A comment")
        BrowserTrash.tidy(root: p.trash)
        #expect(!FileManager.default.fileExists(atPath: p.trash + "/info/My Note.trashinfo"))
        #expect(FileManager.default.fileExists(atPath: p.trash + "/info/My Note.2.trashinfo"))
        #expect(try p.ops.emptyTrash(p.trash + "/files") == 1)
        BrowserTrash.tidy(root: p.trash)
        #expect(directoryEntries(p.trash + "/files").map(\.name) == [])
        #expect(directoryEntries(p.trash + "/info").map(\.name) == [])
        // Names with extensions number before them, as file managers do.
        let txt = p.library + "/read.txt"
        try Data().write(to: URL(fileURLWithPath: txt))
        _ = try p.moveToTrash(URL(fileURLWithPath: txt))
        try Data().write(to: URL(fileURLWithPath: txt))
        #expect(try p.moveToTrash(URL(fileURLWithPath: txt)).lastPathComponent == "read.2.txt")
    }

    @Test func columnsStartAtThePlaceTheFolderIsIn() {
        let library = BrowserPlaces.library
        #expect(BrowserPlaces.columnFolders(for: library) == [library])
        #expect(BrowserPlaces.columnFolders(for: library + "/Games/Old") == [library, library + "/Games", library + "/Games/Old"])
        #expect(BrowserPlaces.columnFolders(for: "/nowhere/else") == ["/", "/nowhere", "/nowhere/else"])
        #expect(BrowserPlaces.columnFolders(for: "/") == ["/"])
    }

    @Test func typesAndCreatorsAreFourCharacters() {
        #expect(BrowserCodes.code("TEXT") == fourCharCode("TEXT"))
        #expect(BrowserCodes.code("ab") == fourCharCode("ab  "))
        #expect(BrowserCodes.code("") == 0)
        #expect(BrowserCodes.code("toolong") == nil)
    }

    @Test func theStatusBarCountsAndSaysWhatIsFree() {
        #expect(BrowserListing.status(count: 1, selected: 0, searching: false, free: nil) == "1 item")
        #expect(BrowserListing.status(count: 5, selected: 2, searching: false, free: nil) == "2 of 5 selected")
        #expect(BrowserListing.status(count: 3, selected: 0, searching: true, free: nil) == "3 found")
        #expect(BrowserListing.status(count: 3, selected: 0, searching: false, free: 2_000_000).hasPrefix("3 items, "))
        #expect(BrowserListing.freeSpace(FileManager.default.temporaryDirectory.path) != nil)
    }

    /// Icons put somewhere keep their places where macOS's window and the
    /// Finder in a run keep them (a classic file's sidecar, a folder's
    /// catalog entry), a host file's in the browser's own list; Linux's
    /// window places them from the same places.
    @Test func iconPlacesComeFromFinderInformationAndTheBrowsersList() throws {
        let p = try Place()
        defer { p.cleanUp() }
        let dir = p.disk
        try Self.classic(dir + "/Note")
        try Data("x".utf8).write(to: URL(fileURLWithPath: dir + "/plain.txt"))
        try FileManager.default.createDirectory(atPath: dir + "/Stuff", withIntermediateDirectories: true)
        let note = ClassicPoint(v: 40, h: 120), stuff = ClassicPoint(v: 100, h: 10), plain = ClassicPoint(v: 60, h: 60)
        #expect(try p.ops.setIconLocation(dir + "/Note", note))
        #expect(try p.ops.setIconLocation(dir + "/Stuff", stuff))
        #expect(try !p.ops.setIconLocation(dir + "/plain.txt", plain)) // a host file: the browser keeps it
        let host = HostIconPositions(defaults: nil)
        host.set(plain, for: "plain.txt", in: dir)
        let items = BrowserListing.sorted(BrowserListing.items(in: dir, showHidden: false))
        #expect(items.map(\.name) == ["Note", "plain.txt", "Stuff"])
        let placed = BrowserListing.iconPlaces(items, in: dir, host: host.positions(in: dir))
        #expect(placed == [IconGrid.point(note), IconGrid.point(plain), IconGrid.point(stuff)])
        // Search results, shown in another folder's window: the grid's.
        #expect(BrowserListing.iconPlaces(items, in: p.root, host: [:]) == [nil, nil, nil])
        // Dragged by (35, 70) in the view: (20, 40) further in the Finder's.
        let frames = IconGrid.frames(placed, width: 600)
        #expect(IconGrid.moved(frames[0], by: CGPoint(x: 35, y: 70)) == ClassicPoint(v: 80, h: 140))
        // Not off the view's edge.
        #expect(IconGrid.moved(frames[0], by: CGPoint(x: -1000, y: -1000)) == IconGrid.classic(CGPoint(x: 6, y: 6)))
        // Clean Up snaps them to the grid; by name forgets every place.
        let tidy = BrowserListing.cleanUp(items.map(\.path), placed: placed, width: 600, byName: false)
        #expect(tidy.moves.map(\.0) == items.map(\.path) && tidy.placed.allSatisfy { $0 != nil })
        let byName = BrowserListing.cleanUp(items.map(\.path), placed: placed, width: 600, byName: true)
        #expect(byName.placed == [nil, nil, nil] && byName.moves.allSatisfy { $0.1 == nil })
        // The view's size: what is visible, else to the last icon.
        #expect(IconGrid.contentSize(frames, visible: CGSize(width: 600, height: 400)).width == 600)
        #expect(IconGrid.contentSize(frames, visible: CGSize(width: 100, height: 0)).height == frames.map(\.maxY).max()! + 12)
    }

    /// Documents opened for a program that is running go to its run (the
    /// Finder handed them to the application open); a hibernated one's go
    /// to a new run, which resumes it.
    @Test func documentsGoToTheProgramsRunWhileItIsGoing() throws {
        let p = try Place()
        defer { p.cleanUp() }
        let registry = ProgramRegistry(library: p.library)
        let app = p.library + "/SimpleText"
        #expect(BrowserDocumentTarget.of(app, registry: registry) == .newRun)
        let r = try registry.register(RunningProgram(program: app, executable: "/usr/bin/bluebox", title: "SimpleText",
                                                     launchedBy: .shell))
        #expect(BrowserDocumentTarget.of(p.library + "/./SimpleText", registry: registry) == .running(pid: getpid(), suspended: false))
        #expect(BrowserDocumentTarget.of(p.library + "/TeachText", registry: registry) == .newRun)
        r.setState(.suspended)
        #expect(BrowserDocumentTarget.of(app, registry: registry) == .running(pid: getpid(), suspended: true))
        r.hibernated(snapshot: p.root + "/SimpleText.bbhib")
        r.end(keeping: true)
        #expect(BrowserDocumentTarget.of(app, registry: registry) == .newRun)
    }

    #if os(Linux)
    @Test func hostFilesHaveTheDesktopsKinds() throws {
        let p = try Place()
        defer { p.cleanUp() }
        try Data("x".utf8).write(to: URL(fileURLWithPath: p.library + "/a.txt"))
        let kind = BrowserListing.item(p.library + "/a.txt")?.kind ?? ""
        #expect(!kind.isEmpty)
        #expect(BrowserPlaces.trash == BrowserTrash.root + "/files")
    }
    #endif
}
