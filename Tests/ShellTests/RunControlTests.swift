// What the Linux shell asks a run through its socket (RunControl), and the
// shells' shared Trash and folder model (ShellLibrary.swift).  Plain
// sockets and files, so these run on both platforms.

import BlueBoxHost
import Foundation
import Testing
@testable import BlueBoxShell

@Suite struct RunControlLines {
    @Test func everyCommandReadsBackAsItself() {
        let all: [RunCommand] = [.suspend, .resume, .hibernate, .savepoint, .restore, .quit, .debugger,
                                 .front(token: nil), .front(token: "abc_123:wayland")]
        for c in all { #expect(RunCommand(line: c.line) == c) }
        #expect(RunCommand(line: "savepoint") == .savepoint)
        #expect(RunCommand(line: "restore") == .restore)
    }

    @Test func aTokenThatIsNotOneWordIsLeftOut() {
        #expect(RunCommand.front(token: "two words").line == "front")
        #expect(RunCommand.front(token: "").line == "front")
    }

    @Test func unknownOrExtraWordsAreRefused() {
        #expect(RunCommand(line: "reboot") == nil)
        #expect(RunCommand(line: "suspend now") == nil)
        #expect(RunCommand(line: "") == nil)
        #expect(RunCommand(line: "  resume \n") == .resume)
    }

    @Test func socketsGoInTheRuntimeFolderElseTheTemporaryOne() throws {
        let runtime = NSTemporaryDirectory()
        #expect(RunControl.socketPath(pid: 42, environment: ["XDG_RUNTIME_DIR": runtime])
                == runtime + "/bluebox/run-42.sock")
        #expect(RunControl.directory(environment: ["XDG_RUNTIME_DIR": "/no/such/folder", "TMPDIR": "/t"])
                == "/t/bluebox-\(getuid())")
        #expect(RunControl.directory(environment: [:]) == "/tmp/bluebox-\(getuid())")
    }
}

@Suite(.serialized) struct RunControlSocket {
    private func folder() throws -> String {
        // Short: a socket's path has about a hundred bytes.
        let dir = "/tmp/bluebox-rc-\(getpid())-\(UInt16.random(in: 0...UInt16.max))"
        try FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        return dir
    }

    @Test func aRequestIsHeardAndAnswered() throws {
        let dir = try folder()
        defer { try? FileManager.default.removeItem(atPath: dir) }
        let heard = Heard()
        let server = try RunControlServer(path: dir + "/r.sock") { command, answer in
            heard.add(command)
            answer(command == .quit ? .refused("not now") : .ok)
        }
        defer { server.stop() }
        #expect(RunControl.send(.suspend, path: server.path) == .ok)
        #expect(RunControl.send(.front(token: "t0k3n"), path: server.path) == .ok)
        #expect(RunControl.send(.quit, path: server.path) == .refused("not now"))
        #expect(heard.commands == [.suspend, .front(token: "t0k3n"), .quit])
    }

    @Test func anAnswerGivenLaterArrives() throws {
        let dir = try folder()
        defer { try? FileManager.default.removeItem(atPath: dir) }
        let server = try RunControlServer(path: dir + "/r.sock") { _, answer in
            DispatchQueue.global().asyncAfter(deadline: .now() + 0.3) { answer(.ok) }
        }
        defer { server.stop() }
        #expect(RunControl.send(.hibernate, path: server.path, timeout: 5) == .ok)
    }

    @Test func noRunThereIsUnreachable() throws {
        let dir = try folder()
        defer { try? FileManager.default.removeItem(atPath: dir) }
        guard case .unreachable = RunControl.send(.resume, path: dir + "/none.sock") else {
            Issue.record("a missing socket answered")
            return
        }
    }

    @Test func stoppingRemovesTheSocket() throws {
        let dir = try folder()
        defer { try? FileManager.default.removeItem(atPath: dir) }
        let server = try RunControlServer(path: dir + "/r.sock") { _, answer in answer(.ok) }
        #expect(FileManager.default.fileExists(atPath: server.path))
        server.stop()
        #expect(!FileManager.default.fileExists(atPath: server.path))
    }
}

private final class Heard: @unchecked Sendable {
    private let lock = NSLock()
    private var list: [RunCommand] = []
    func add(_ c: RunCommand) { lock.lock(); list.append(c); lock.unlock() }
    var commands: [RunCommand] { lock.lock(); defer { lock.unlock() }; return list }
}

@Suite struct ShellTrashModel {
    private func node(_ place: String, _ folder: String) -> ShellNode {
        ShellNode(id: "folder:\(place)/\(folder)", name: folder, app: nil, children: [], place: place, folder: folder)
    }

    @Test func foldersInsideThePlacesMayGoNeverThePlacesOrTheSystemFolder() {
        #expect(shellCanTrash(node("Library", "Games"), library: "/lib", disk: "/hd"))
        #expect(shellCanTrash(node("Macintosh HD", "Applications/Games"), library: "/lib", disk: "/hd"))
        #expect(!shellCanTrash(node("Library", ""), library: "/lib", disk: "/hd"))
        #expect(!shellCanTrash(node("Macintosh HD", "System Folder"), library: "/lib", disk: "/hd"))
        #expect(!shellCanTrash(node("Macintosh HD", "System Folder/Extensions"), library: "/lib", disk: "/hd"))
        #expect(!shellCanTrash(node("Library", "Games/../.."), library: "/lib", disk: "/hd"))
        #expect(shellFolderPath(node("Macintosh HD", "Games"), library: "/lib", disk: "/hd") == "/hd/Games")
        #expect(shellFolderPath(node("Library", "Games"), library: "/lib", disk: "/hd") == "/lib/Games")
    }

    @Test func aFoldersApplicationsAreThoseAtAnyDepth() {
        let apps = [ShellApp(path: "/lib/Games/A", place: "Library", folder: "Games", architecture: "68k", creator: 0),
                    ShellApp(path: "/lib/Games/Old/B", place: "Library", folder: "Games/Old", architecture: "68k", creator: 0),
                    ShellApp(path: "/lib/Games2/C", place: "Library", folder: "Games2", architecture: "68k", creator: 0),
                    ShellApp(path: "/hd/Games/D", place: "Macintosh HD", folder: "Games", architecture: "68k", creator: 0)]
        #expect(shellApps(apps, in: node("Library", "Games")).map(\.name) == ["A", "B"])
    }

    @Test func aFileGoesWithItsSidecarAndFailuresAreSaid() throws {
        let dir = NSTemporaryDirectory() + "bluebox-trash-\(UUID().uuidString)"
        try FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: dir) }
        let file = dir + "/SimpleText"
        try Data("x".utf8).write(to: URL(fileURLWithPath: file))
        try Data("y".utf8).write(to: URL(fileURLWithPath: sidecarPath(file)))
        var asked: [String] = []
        let done = shellTrash(file) { asked.append($0) }
        #expect(done.trashed && done.failures.isEmpty)
        #expect(asked == [file, sidecarPath(file)])

        let refused = shellTrash(file) { _ in throw HostTrashError("no Trash here") }
        #expect(!refused.trashed)
        #expect(refused.failures.count == 2 && refused.failures[0].contains("no Trash here"))

        let none = shellTrash(dir + "/Nothing") { _ in Issue.record("nothing to trash") }
        #expect(!none.trashed && none.failures.isEmpty)
    }
}
