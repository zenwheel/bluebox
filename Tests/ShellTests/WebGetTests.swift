// Get Software's rules (WebGet.swift), without a web view: what becomes a
// download, the click a download needs, the names and folders it is
// written to, the cookie jar's file, and a download's rows from its start
// to its import into a library (a synthetic program in BinHex, gzipped, as
// a site might serve it; skipped without unar) or its save to Downloads.
// scripts/web-test.py tries the windows themselves against a local server.

import CCore
import ForkStore
import Foundation
import Testing
@testable import BlueBoxShell

@Suite struct WebGetRules {
    @Test func addresses() {
        #expect(webAddress("macintoshgarden.org") == "https://macintoshgarden.org")
        #expect(webAddress("https://www.macintoshrepository.org/") == "https://www.macintoshrepository.org/")
        #expect(webAddress("localhost:8080/x") == "http://localhost:8080/x")
        #expect(webAddress("127.0.0.1:8000") == "http://127.0.0.1:8000")
        #expect(webAddress("javascript:alert(1)") == nil)
        #expect(webAddress("data:text/html,hi") == nil)
        #expect(webAddress("two words") == nil)
        #expect(webAddress("/tmp/page.html") == "file:///tmp/page.html")
    }

    @Test func theAddressBarShowsTheHost() {
        #expect(webShownAddress("https://macintoshgarden.org/games/marathon")
            == WebShownAddress(text: "macintoshgarden.org", security: .secure,
                               full: "https://macintoshgarden.org/games/marathon"))
        #expect(webShownAddress("http://127.0.0.1:8000/x?y=1").text == "127.0.0.1")
        #expect(webShownAddress("http://127.0.0.1:8000/x").security == .notSecure)
        #expect(webShownAddress("file:///tmp/Page%20One.html").text == "Page One.html")
        #expect(webShownAddress("file:///tmp/page.html").security == .none)
        #expect(webShownAddress("about:blank") == WebShownAddress(text: "", security: .none, full: ""))
        #expect(webShownAddress(nil).text == "")
    }

    @Test func whatIsADownload() {
        func dl(_ mime: String?, _ file: String? = nil, _ url: String = "https://x.org/a", show: Bool = true,
                attach: Bool = false) -> Bool {
            webShouldDownload(mime: mime, filename: file, url: url, canShow: show, attachment: attach)
        }
        #expect(dl("text/html") == false)
        #expect(dl("text/html", nil, "https://x.org/apps/game.sit") == false) // a page, whatever its address
        #expect(dl("application/x-stuffit"))
        #expect(dl("application/octet-stream; charset=binary"))
        #expect(dl("application/pdf", show: false))
        #expect(dl("application/pdf", "Manual.pdf", attach: true))
        #expect(dl("text/plain", "Game.sit.hqx"))
        #expect(dl("application/x-whatever", nil, "https://x.org/files/Disk.dsk.gz"))
        #expect(dl("image/png", nil, "https://x.org/shot.png") == false)
    }

    @Test func importableNames() {
        for n in ["A.sit", "A.SEA", "a.cpt", "a.sit.hqx", "a.bin", "a.zip", "a.img", "a.dsk", "a.dc42", "a.iso",
                  "a.toast", "a.hfs", "a.cdr", "a.dmg", "a.smi", "a.dsk.gz", "a.img.bz2", "a.tgz"] {
            #expect(webLooksImportable(n), "\(n)")
        }
        for n in ["a.pdf", "a.txt", "a", "a.html"] { #expect(!webLooksImportable(n), "\(n)") }
    }

    @Test func dispositions() {
        #expect(webDispositionFilename("attachment; filename=\"Game 1.0.sit\"") == "Game 1.0.sit")
        #expect(webDispositionFilename("attachment; filename=plain.bin") == "plain.bin")
        #expect(webDispositionFilename("attachment; filename=\"x\"; filename*=UTF-8''Caf%C3%A9.sit") == "Café.sit")
        #expect(webDispositionFilename("inline") == nil)
    }

    @Test func safeNames() {
        #expect(webSafeName("../../etc/passwd", url: "") == "passwd")
        #expect(webSafeName(".hidden.sit", url: "") == "hidden.sit")
        #expect(webSafeName(nil, url: "https://x.org/files/Game%201.sit") == "Game 1.sit")
        #expect(webSafeName("", url: "https://x.org/") == "download")
    }

    @Test func aClickLetsOneDownloadThrough() {
        let gate = WebClickGate(window: 60)
        let t0 = Date(timeIntervalSince1970: 1_000_000)
        #expect(!gate.takeClick(at: t0)) // nothing clicked: asked
        gate.noteUserInput(at: t0)
        #expect(gate.takeClick(at: t0.addingTimeInterval(5)))
        #expect(!gate.takeClick(at: t0.addingTimeInterval(6))) // used up
        gate.noteUserInput(at: t0)
        #expect(!gate.takeClick(at: t0.addingTimeInterval(61))) // too long after
    }

    @Test func theJarKeepsLastingCookiesOnly() throws {
        let folder = NSTemporaryDirectory() + "bluebox-jar-\(UUID().uuidString)"
        defer { try? FileManager.default.removeItem(atPath: folder) }
        let file = folder + "/Cookies.json"
        let now = Date(timeIntervalSince1970: 2_000_000_000)
        let lasting = WebCookie(name: "SESSabc", value: "v", domain: ".macintoshgarden.org", path: "/",
                                expires: now.timeIntervalSince1970 + 86_400, secure: true, httpOnly: true, sameSite: "lax")
        let session = WebCookie(name: "tmp", value: "v", domain: "x.org", path: "/", expires: nil, secure: false,
                                httpOnly: false, sameSite: nil)
        let old = WebCookie(name: "old", value: "v", domain: "x.org", path: "/", expires: now.timeIntervalSince1970 - 1,
                            secure: false, httpOnly: false, sameSite: nil)
        WebCookieJar.write([session, lasting, old], to: file, now: now)
        #expect(WebCookieJar.read(from: file, now: now) == [lasting])
        let mode = try FileManager.default.attributesOfItem(atPath: file)[.posixPermissions] as? Int
        #expect(mode == 0o600)
    }
}

/// The rows' way from a download's start to its end, with the library and
/// HOME (Downloads, the staging folder) a scratch folder's.
@Suite(.serialized) struct WebDownloadRows {
    @MainActor private static func withHome(_ body: (String) async throws -> Void) async throws {
        let home = NSTemporaryDirectory() + "bluebox-web-\(UUID().uuidString)"
        try FileManager.default.createDirectory(atPath: home, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: home) }
        try await body(home)
    }

    @MainActor private static func downloads(_ home: String) -> WebDownloads {
        let d = WebDownloads(library: home + "/Library") { f in DispatchQueue.main.async { MainActor.assumeIsolated(f) } }
        d.stagingFolder = home + "/Staging"
        d.saveFolder = home + "/Downloads"
        return d
    }

    @MainActor private static func until(_ condition: () -> Bool) async {
        for _ in 0..<600 where !condition() { try? await Task.sleep(nanoseconds: 50_000_000) }
    }

    /// A program in BinHex, gzipped (as a site serves a .hqx.gz).
    private static func gzippedProgram(at path: String) throws {
        let resources: [(UInt32, [UInt8])] = [(0x434F_4445, [0x70, 0x00, 0x4E, 0x75])]
        var specs: [rsrc_spec] = []
        var fork: UnsafeMutablePointer<UInt8>?
        var len = 0
        let built: Bool = resources[0].1.withUnsafeBufferPointer { buf in
            specs.append(rsrc_spec(type: resources[0].0, id: 1, name: nil, attrs: 0, data: buf.baseAddress!,
                                   len: UInt32(buf.count), name_len: 0))
            return rsrc_build(&specs, specs.count, &fork, &len)
        }
        try #require(built && fork != nil)
        let rsrc = Array(UnsafeBufferPointer(start: fork, count: len))
        bb_free(fork)
        let hqx = path.replacingOccurrences(of: ".gz", with: "")
        try binHex(name: "Rows Test", type: "APPL", creator: "BBrt", data: [], rsrc: rsrc)
            .write(toFile: hqx, atomically: true, encoding: .utf8)
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/gzip")
        p.arguments = ["-f", hqx]
        try p.run()
        p.waitUntilExit()
        try #require(p.terminationStatus == 0)
    }

    @Test(.enabled(if: findUnar() != nil, "needs unar")) @MainActor func anArchiveIsImported() async throws {
        try await Self.withHome { home in
            let library = home + "/Library"
            let d = Self.downloads(home)
            var opened: String?
            d.openProgram = { opened = $0 }
            let (id, path) = try #require(d.begin(suggested: "Rows Test.hqx.gz", url: "http://127.0.0.1/f/Rows%20Test.hqx.gz"))
            #expect(path.hasPrefix(home + "/Staging/"))
            #expect(d.rows.first?.text == "Downloading Rows Test.hqx.gz\u{2026}")
            try Self.gzippedProgram(at: path)
            d.progress(id, 1)
            d.finished(id)
            await Self.until { d.rows.first?.text.hasPrefix("Imported") == true }
            let row = try #require(d.rows.first)
            #expect(row.text == "Imported Rows Test.hqx.gz into the library as Rows Test")
            #expect(row.detail == "Program: Rows Test")
            let open = try #require(row.buttons.first { $0.id.hasPrefix("open:") })
            #expect(row.buttons.last == .close) // an × closes it
            #expect(FileManager.default.fileExists(atPath: library + "/Rows Test"))
            #expect(!FileManager.default.fileExists(atPath: (path as NSString).deletingLastPathComponent)) // not kept
            d.press(id, open.id)
            #expect(opened?.hasSuffix("/Rows Test") == true)
            #expect(d.rows.isEmpty) // done with: the row goes
        }
    }

    @Test @MainActor func otherFilesAreOfferedToDownloads() async throws {
        try await Self.withHome { home in
            let d = Self.downloads(home)
            let (id, path) = try #require(d.begin(suggested: "Manual.pdf", url: "http://127.0.0.1/Manual.pdf"))
            try Data("%PDF-1.4\n".utf8).write(to: URL(fileURLWithPath: path))
            d.finished(id)
            #expect(d.rows.first?.text == "Manual.pdf is not an archive or disk image Blue Box can import")
            var status: [String] = []
            d.say = { status.append($0) }
            d.press(id, "save")
            #expect(FileManager.default.fileExists(atPath: home + "/Downloads/Manual.pdf"))
            #expect(d.rows.isEmpty) // saved: the row goes, the status line says so
            #expect(status.first?.hasPrefix("Saved Manual.pdf to ") == true)
            // A second of the same name is not written over.
            let (id2, path2) = try #require(d.begin(suggested: "Manual.pdf", url: "http://127.0.0.1/Manual.pdf"))
            try Data("%PDF-1.4\n".utf8).write(to: URL(fileURLWithPath: path2))
            d.finished(id2)
            d.press(id2, "save")
            #expect(FileManager.default.fileExists(atPath: home + "/Downloads/Manual 2.pdf"))
            // Discard: the file and the row gone.
            let (id3, path3) = try #require(d.begin(suggested: "Other.pdf", url: "http://127.0.0.1/Other.pdf"))
            try Data("%PDF-1.4\n".utf8).write(to: URL(fileURLWithPath: path3))
            d.finished(id3)
            d.press(id3, "discard")
            #expect(d.rows.isEmpty && !FileManager.default.fileExists(atPath: path3))
        }
    }

    @Test @MainActor func aCancelledDownloadsRowGoes() async throws {
        try await Self.withHome { home in
            let d = Self.downloads(home)
            var cancelled: [Int] = []
            d.cancel = { cancelled.append($0) }
            let (id, _) = try #require(d.begin(suggested: "Big.sit", url: "http://127.0.0.1/Big.sit"))
            d.press(id, "cancel")
            #expect(cancelled == [id])
            d.failed(id, "Cancelled") // the window's report once the bytes stop
            #expect(d.rows.isEmpty && d.said == ["Cancelled Big.sit"])
            // One that fails by itself stays, with an × to close it.
            let (id2, _) = try #require(d.begin(suggested: "Gone.sit", url: "http://127.0.0.1/Gone.sit"))
            d.failed(id2, "Not found")
            #expect(d.rows.first?.text == "Could not download Gone.sit" && d.rows.first?.buttons == [.close])
            d.press(id2, "dismiss")
            #expect(d.rows.isEmpty)
        }
    }

    @Test @MainActor func aDownloadNobodyClickedIsAsked() async throws {
        try await Self.withHome { home in
            let d = Self.downloads(home)
            var answers: [Bool] = []
            d.ask(name: "Auto.sit", url: "http://127.0.0.1/Auto.sit") { answers.append($0) }
            #expect(d.asking)
            #expect(d.rows.first?.text == "127.0.0.1 wants to download Auto.sit")
            d.press(d.rows[0].id, "ignore")
            #expect(answers == [false] && d.rows.isEmpty && !d.asking)
        }
    }
}
