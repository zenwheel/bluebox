#if canImport(Darwin) // Mac applications made of programs (bundles, signatures, forks in extended attributes) are macOS's
import BlueBoxHost
import Foundation
import ForkStore
import Testing

/// bluebox export: the bundle's layout and Info.plist, the settings baked
/// in, where an exported program's files go, its run from the bundle with
/// no Blue Box library, and the signing choices and commands.
@Suite(.trackedBlocks) struct ExportTests {
    // MARK: - Bundle identifiers

    @Test func bundleIdentifierFromCreatorAndName() {
        #expect(ExportBundle.bundleIdentifier(creator: fourCC("ttxt"), name: "TeachText") == "local.bluebox.export.ttxt.teachtext")
        // A creator's characters a bundle identifier can't hold, as hex; a name's, as hyphens.
        #expect(ExportBundle.bundleIdentifier(creator: 0x506F_C450, name: "Prince of Persia™")
                    == "local.bluebox.export.Po-c4P.prince-of-persia")
        #expect(ExportBundle.bundleIdentifier(creator: fourCC("SP  "), name: "PaintScroll 1.0")
                    == "local.bluebox.export.SP-20-20.paintscroll-1-0")
        #expect(ExportBundle.bundleIdentifier(creator: 0, name: "ƒ") == "local.bluebox.export.program")
        #expect(ExportBundle.bundleIdentifier(creator: fourCC("????"), name: "Moose") == "local.bluebox.export.moose")
    }

    @Test func supportAndCacheFolders() {
        #expect(ExportBundle.supportFolder(home: "/Users/u", bundleIdentifier: "local.x")
                    == "/Users/u/Library/Application Support/local.x")
        #expect(ExportBundle.cacheFolder(home: "/Users/u", bundleIdentifier: "local.x") == "/Users/u/Library/Caches/local.x")
    }

    // MARK: - Packing and the first run

    /// A program folder: an application (data and sidecar), a data file of
    /// its own in a folder, the import's note of its source, and a file
    /// whose resource fork is in its extended attributes.
    private func programFolder() throws -> String {
        let dir = tempDir().appendingPathComponent("Game").path
        let fm = FileManager.default
        try fm.createDirectory(atPath: dir + "/Data", withIntermediateDirectories: true)
        try Data("app".utf8).write(to: URL(fileURLWithPath: dir + "/Game"))
        try Data("sidecar".utf8).write(to: URL(fileURLWithPath: dir + "/._Game"))
        try Data("level 1".utf8).write(to: URL(fileURLWithPath: dir + "/Data/Levels"))
        try Data("/Users/someone/Downloads/Game.sit".utf8).write(to: URL(fileURLWithPath: dir + "/.classic-source"))
        let native = dir + "/Native"
        try Data("data".utf8).write(to: URL(fileURLWithPath: native))
        let fork = buildFork([TestResource(type: "STR ", id: 128, data: [3, 0x61, 0x62, 0x63])])
        #expect(fork.withUnsafeBufferPointer { setxattr(native, "com.apple.ResourceFork", $0.baseAddress, $0.count, 0, 0) } == 0)
        return dir
    }

    @Test func packRenamesSidecarsAndCarriesNativeForks() throws {
        let src = try programFolder()
        let dest = tempDir().appendingPathComponent("Program/Game").path
        try ExportBundle.pack(src, to: dest)
        let fm = FileManager.default
        #expect(fm.fileExists(atPath: dest + "/Game"))
        #expect(fm.fileExists(atPath: dest + "/.ad_Game"))
        #expect(!fm.fileExists(atPath: dest + "/._Game"))
        #expect(fm.fileExists(atPath: dest + "/Data/Levels"))
        #expect(!fm.fileExists(atPath: dest + "/.classic-source"))
        // The fork from the extended attributes, now in a (renamed) sidecar.
        #expect(fm.fileExists(atPath: dest + "/.ad_Native"))
        // The source is untouched.
        #expect(fm.fileExists(atPath: src + "/._Game") && !fm.fileExists(atPath: src + "/._Native"))

        // Unpacked: the sidecars under their own names, and readable.
        let out = tempDir().appendingPathComponent("Game").path
        #expect(try ExportBundle.unpack(dest, to: out) == 5) // Game, Levels, Native and two sidecars
        #expect(fm.contents(atPath: out + "/._Game") == Data("sidecar".utf8))
        var mf = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_read(out + "/Native", &mf, &err, err.count))
        #expect(mf.rsrc_len > 0)
        mac_file_free(&mf)

        // Again over a folder the program has changed: only what is missing comes back.
        try Data("saved".utf8).write(to: URL(fileURLWithPath: out + "/Data/Levels"))
        try fm.removeItem(atPath: out + "/Game")
        #expect(try ExportBundle.unpack(dest, to: out) == 1)
        #expect(fm.contents(atPath: out + "/Data/Levels") == Data("saved".utf8))
    }

    @Test func prepareCopiesOncePerExport() throws {
        let resources = tempDir().path
        try ExportBundle.pack(try programFolder(), to: resources + "/Program/Game")
        let fonts = tempDir().appendingPathComponent("Fonts").path
        try FileManager.default.createDirectory(atPath: fonts, withIntermediateDirectories: true)
        try Data("font".utf8).write(to: URL(fileURLWithPath: fonts + "/Charcoal"))
        try ExportBundle.pack(fonts, to: resources + "/System Folder/Fonts")

        let support = tempDir().appendingPathComponent("local.bluebox.export.game").path
        let app = try ExportBundle.prepare(resources: resources, support: support, program: "Game/Game", stamp: "one")
        let fm = FileManager.default
        #expect(app == support + "/Program/Game/Game")
        #expect(fm.fileExists(atPath: support + "/Program/Game/._Game"))
        #expect(fm.fileExists(atPath: support + "/Macintosh HD/System Folder/Fonts/Charcoal"))
        #expect(fm.contents(atPath: support + "/.export-stamp") == Data("one".utf8))

        // The same export: nothing copied again (a file the user removed stays removed).
        try fm.removeItem(atPath: support + "/Program/Game/Data/Levels")
        _ = try ExportBundle.prepare(resources: resources, support: support, program: "Game/Game", stamp: "one")
        #expect(!fm.fileExists(atPath: support + "/Program/Game/Data/Levels"))
        // A newer export adds what is missing.
        _ = try ExportBundle.prepare(resources: resources, support: support, program: "Game/Game", stamp: "two")
        #expect(fm.fileExists(atPath: support + "/Program/Game/Data/Levels"))
    }

    // MARK: - The program as a disk image

    /// programFolder() with real AppleDouble: Game's sidecar holds a type and creator.
    private func imageProgramFolder() throws -> String {
        let dir = try programFolder()
        var f = mac_file()
        f.has_finder_info = true
        withUnsafeMutableBytes(of: &f.finder_info) { b in
            for (i, c) in "APPLGame".utf8.enumerated() { b[i] = c }
        }
        var err = [CChar](repeating: 0, count: 256)
        var data = Array("app".utf8)
        data.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 3 }
        try FileManager.default.removeItem(atPath: dir + "/._Game")
        #expect(appledouble_write(dir + "/Game", &f, &err, err.count))
        return dir
    }

    @Test func packLeavesOutLinksToWhatIsNotCarried() throws {
        // The Apple Menu Items folder as a run leaves it: its Scripts a link
        // to ../Scripts, which the export doesn't carry; a link inside it is kept.
        let fm = FileManager.default
        let system = tempDir().appendingPathComponent("System Folder").path
        let items = system + "/Apple Menu Items"
        try fm.createDirectory(atPath: system + "/Scripts", withIntermediateDirectories: true)
        try fm.createDirectory(atPath: items, withIntermediateDirectories: true)
        try Data().write(to: URL(fileURLWithPath: items + "/Note Pad"))
        try fm.createSymbolicLink(atPath: items + "/Scripts", withDestinationPath: "../Scripts")
        try fm.createSymbolicLink(atPath: items + "/Pad", withDestinationPath: "Note Pad")
        try fm.createSymbolicLink(atPath: items + "/Gone", withDestinationPath: "Nothing")
        try fm.createSymbolicLink(atPath: items + "/Root", withDestinationPath: "/")
        let dest = tempDir().appendingPathComponent("System Folder/Apple Menu Items").path
        try ExportBundle.pack(items, to: dest)
        #expect(fm.fileExists(atPath: dest + "/Note Pad"))
        #expect((try? fm.destinationOfSymbolicLink(atPath: dest + "/Pad")) == "Note Pad")
        for name in ["Scripts", "Gone", "Root"] {
            #expect((try? fm.attributesOfItem(atPath: dest + "/" + name)) == nil, "\(name) left in")
        }
        // The source keeps its links.
        #expect((try? fm.destinationOfSymbolicLink(atPath: items + "/Scripts")) == "../Scripts")
    }

    @Test func packImageKeepsForksAndUnpacksOnlyWhatIsMissing() throws {
        let src = try imageProgramFolder()
        let fm = FileManager.default
        let image = tempDir().path + "/Program.hfs"
        let summary = try ExportBundle.packImage(src, to: image, volume: "Game")
        // Game, Data, Levels, Native (the sidecar belongs to Game; the note of the source is left out).
        #expect(summary.entries == 4)
        #expect(ExportBundle.inspectImage(image) == summary)

        let out = tempDir().appendingPathComponent("Game").path
        #expect(try ExportBundle.unpackImage(image, to: out) >= 3)
        #expect(fm.contents(atPath: out + "/Game") == Data("app".utf8))
        var game = mac_file()
        var gerr = [CChar](repeating: 0, count: 256)
        #expect(appledouble_read(out + "/Game", &game, &gerr, gerr.count))
        #expect(mac_file_type(&game) == fourCC("APPL") && mac_file_creator(&game) == fourCC("Game"))
        mac_file_free(&game)
        #expect(fm.contents(atPath: out + "/Data/Levels") == Data("level 1".utf8))
        #expect(!fm.fileExists(atPath: out + "/.classic-source"))
        // Native's resource fork (from extended attributes) came through.
        var mf = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_read(out + "/Native", &mf, &err, err.count))
        #expect(mf.rsrc_len > 0 && mf.data_len == 4)
        mac_file_free(&mf)
        // What the program changed stays; what is gone comes back.
        try Data("saved".utf8).write(to: URL(fileURLWithPath: out + "/Data/Levels"))
        try fm.removeItem(atPath: out + "/Game")
        #expect(try ExportBundle.unpackImage(image, to: out) >= 1)
        #expect(fm.contents(atPath: out + "/Data/Levels") == Data("saved".utf8))
        #expect(fm.contents(atPath: out + "/Game") == Data("app".utf8))
        // No half-made folders left beside it.
        #expect(try fm.contentsOfDirectory(atPath: (out as NSString).deletingLastPathComponent) == ["Game"])
    }

    @Test func packImageOfOneFileAndOfBadNames() throws {
        let fm = FileManager.default
        let dir = tempDir().path
        let alone = dir + "/Alone"
        try Data("x".utf8).write(to: URL(fileURLWithPath: alone))
        var f = mac_file()
        f.has_finder_info = true
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_write(alone, &f, &err, err.count))
        let image = tempDir().path + "/one.hfs"
        #expect(try ExportBundle.packImage(alone, to: image, volume: "Alone").entries == 1)
        let out = tempDir().appendingPathComponent("o").path
        _ = try ExportBundle.unpackImage(image, to: out)
        #expect(fm.fileExists(atPath: out + "/Alone"))
        // A name a classic disk can't hold is said, not cut.
        let long = tempDir().appendingPathComponent("Long").path
        try fm.createDirectory(atPath: long, withIntermediateDirectories: true)
        try Data("x".utf8).write(to: URL(fileURLWithPath: long + "/" + String(repeating: "n", count: 32)))
        #expect(throws: ExportError.self) { try ExportBundle.packImage(long, to: image, volume: "Long") }
    }

    @Test func prepareFromAnImage() throws {
        let resources = tempDir().path
        try ExportBundle.packImage(try imageProgramFolder(), to: resources + "/" + ExportBundle.imageFile, volume: "Game")
        let support = tempDir().appendingPathComponent("local.bluebox.export.game").path
        let app = try ExportBundle.prepare(resources: resources, support: support, program: "Game/Game", stamp: "one",
                                           image: ExportBundle.imageFile, imageFolder: "Game")
        #expect(app == support + "/Program/Game/Game")
        #expect(FileManager.default.fileExists(atPath: app))
        #expect(FileManager.default.contents(atPath: support + "/Program/Game/Data/Levels") == Data("level 1".utf8))
    }

    // MARK: - Signing

    /// A stand-in for the tools, recording what was run.
    final class Tools: @unchecked Sendable {
        var answers: [String: (Int32, String)] = [:]
        var ran: [String] = []
        func run(_ tool: String, _ args: [String], _ env: [String: String]) -> (status: Int32, output: String)? {
            let line = ([tool] + args).joined(separator: " ")
            ran.append(line)
            guard let a = answers[line] else { return nil }
            return (a.0, a.1)
        }
    }

    @Test func developerIDOnlyWhenTheKeychainHasOne() {
        let tools = Tools()
        let find = "/usr/bin/security find-identity -v -p codesigning"
        tools.answers[find] = (0, """
              1) 0123456789ABCDEF0123456789ABCDEF01234567 "Apple Development: Some One (ABCDE12345)"
                 1 valid identities found

            """)
        #expect(ExportSigning.developerIDIdentities(run: tools.run).isEmpty)
        #expect(ExportSigning.identities(run: tools.run) == ["Apple Development: Some One (ABCDE12345)"])
        tools.answers[find] = (0, """
              1) 0123456789ABCDEF0123456789ABCDEF01234567 "Apple Development: Some One (ABCDE12345)"
              2) 89ABCDEF0123456789ABCDEF0123456789ABCDEF "Developer ID Application: Some One (ABCDE12345)"
                 2 valid identities found

            """)
        #expect(ExportSigning.developerIDIdentities(run: tools.run) == ["Developer ID Application: Some One (ABCDE12345)"])
        // An identity by its SHA-1, as release.sh and codesign name it, in
        // either case; by its name; or by part of its name.
        #expect(ExportSigning.identityName("89ABCDEF0123456789ABCDEF0123456789ABCDEF", run: tools.run)
                == "Developer ID Application: Some One (ABCDE12345)")
        #expect(ExportSigning.identityName("89abcdef0123456789abcdef0123456789abcdef", run: tools.run)
                == "Developer ID Application: Some One (ABCDE12345)")
        #expect(ExportSigning.identityName("Apple Development: Some One (ABCDE12345)", run: tools.run)
                == "Apple Development: Some One (ABCDE12345)")
        #expect(ExportSigning.identityName("Developer ID", run: tools.run)
                == "Developer ID Application: Some One (ABCDE12345)")
        #expect(ExportSigning.identityName("FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF", run: tools.run) == nil)
        tools.answers[find] = (1, "security: error")
        #expect(ExportSigning.identities(run: tools.run).isEmpty)
    }

    @Test func notaryToolsNeverAskTheInstallerStub() {
        // No developer directory: xcode-select says so, and xcrun (the stub
        // that offers to install the tools) is never run.
        let tools = Tools()
        tools.answers["/usr/bin/xcode-select -p"] = (2, "xcode-select: error: unable to get active developer directory")
        #expect(ExportSigning.notaryTools(environment: [:], fileExists: { _ in true }, run: tools.run) == nil)
        #expect(!tools.ran.contains { $0.hasPrefix("/usr/bin/xcrun") })

        // A developer directory that has gone, or lacks the tools: still no xcrun.
        let clt = "/Library/Developer/CommandLineTools"
        tools.answers["/usr/bin/xcode-select -p"] = (0, clt + "\n")
        #expect(ExportSigning.notaryTools(environment: [:], fileExists: { _ in false }, run: tools.run) == nil)
        #expect(ExportSigning.notaryTools(environment: [:], fileExists: { !$0.hasSuffix("stapler") }, run: tools.run) == nil)
        #expect(!tools.ran.contains { $0.hasPrefix("/usr/bin/xcrun") })

        // Both there: xcrun finds them.
        tools.answers["/usr/bin/xcrun --find notarytool"] = (0, clt + "/usr/bin/notarytool\n")
        tools.answers["/usr/bin/xcrun --find stapler"] = (0, clt + "/usr/bin/stapler\n")
        let found = ExportSigning.notaryTools(environment: [:], fileExists: { _ in true }, run: tools.run)
        #expect(found == NotaryTools(developerDir: clt, notarytool: clt + "/usr/bin/notarytool", stapler: clt + "/usr/bin/stapler"))

        // DEVELOPER_DIR wins over xcode-select.
        tools.ran = []
        _ = ExportSigning.notaryTools(environment: ["DEVELOPER_DIR": clt], fileExists: { _ in true }, run: tools.run)
        #expect(!tools.ran.contains("/usr/bin/xcode-select -p"))
    }

    @Test func signingChoicesSayWhyNotarizingIsOff() {
        #expect(SigningChoices().adHoc)
        #expect(SigningChoices().notaryNote == ExportSigning.toolsNote)
        #expect(!SigningChoices().canNotarize)
        let tools = NotaryTools(developerDir: "/d", notarytool: "/d/n", stapler: "/d/s")
        #expect(SigningChoices(notary: tools).notaryNote == ExportSigning.developerIDNote)
        let both = SigningChoices(developerIDs: ["Developer ID Application: X (T)"], notary: tools)
        #expect(both.canNotarize && both.notaryNote == nil)
    }

    @Test func codesignRunsInsideOut() {
        let adHoc = ExportSigning.signCommands(bundle: "/x/A.app", nested: ["/x/A.app/Contents/Frameworks/F.framework",
                                                                             "/x/A.app/Contents/MacOS/helper"],
                                               identity: "-", entitlements: "/t/e.plist")
        #expect(adHoc == [
            ["/usr/bin/xattr", "-cr", "/x/A.app"],
            ["/usr/bin/codesign", "--force", "--sign", "-", "--options", "runtime", "/x/A.app/Contents/Frameworks/F.framework"],
            ["/usr/bin/codesign", "--force", "--sign", "-", "--options", "runtime", "/x/A.app/Contents/MacOS/helper"],
            ["/usr/bin/codesign", "--force", "--sign", "-", "--options", "runtime", "--entitlements", "/t/e.plist", "/x/A.app"],
            ["/usr/bin/codesign", "--verify", "--deep", "--strict", "/x/A.app"],
        ])
        let id = "Developer ID Application: X (T)"
        let signed = ExportSigning.signCommands(bundle: "/x/A.app", identity: id, entitlements: "/t/e.plist")
        #expect(signed[1] == ["/usr/bin/codesign", "--force", "--sign", id, "--options", "runtime", "--timestamp",
                              "--entitlements", "/t/e.plist", "/x/A.app"])
    }

    @Test func notarizeThenStaple() {
        #expect(ExportSigning.notarizeCommands(bundle: "/x/A.app", zip: "/t/A.app.zip", profile: "notary") == [
            ["/usr/bin/ditto", "-c", "-k", "--keepParent", "/x/A.app", "/t/A.app.zip"],
            ["/usr/bin/xcrun", "notarytool", "submit", "/t/A.app.zip", "--keychain-profile", "notary", "--wait"],
            ["/usr/bin/xcrun", "stapler", "staple", "/x/A.app"],
        ])
    }

    /// The entitlements an export is signed with are Blue Box.app's.
    @Test func entitlementsMatchTheApp() throws {
        let file = repositoryRoot() + "/scripts/BlueBox.entitlements"
        let theirs = try PropertyListSerialization.propertyList(from: Data(contentsOf: URL(fileURLWithPath: file)),
                                                                format: nil) as? NSDictionary
        let ours = try PropertyListSerialization.propertyList(from: Data(ExportSigning.entitlements.utf8),
                                                              format: nil) as? NSDictionary
        #expect(theirs != nil && theirs == ours)
    }

    // MARK: - A real export, run from its bundle

    /// A 68k program that creates a file "Saved" in the default folder
    /// (its own, as the Finder launched programs) and quits.
    private func savingProgram(in dir: String) -> String {
        let code0 = cat(be32(40), be32(256), be32(8), be32(32), be16(0), be16(0x3F3C), be16(1), be16(0xA9F0))
        let code1 = cat(be16(0), be16(1),
                        be16(0x9EFC), be16(80),           // SUBA.W #80,SP: a parameter block
                        be16(0x204F),                     // MOVEA.L SP,A0
                        be16(0x42A8), be16(12),           // CLR.L ioCompletion(A0)
                        be16(0x43FA), be16(18),           // LEA name(PC),A1
                        be16(0x2149), be16(18),           // MOVE.L A1,ioNamePtr(A0)
                        be16(0x4268), be16(22),           // CLR.W ioVRefNum(A0)
                        be16(0x4228), be16(26),           // CLR.B ioFVersNum(A0)
                        be16(0xA008),                     // _Create
                        be16(0xA9F4),                     // _ExitToShell
                        [5] + Array("Saved".utf8))
        var fork = buildFork([
            TestResource(type: "CODE", id: 0, data: code0),
            TestResource(type: "CODE", id: 1, data: code1),
            TestResource(type: "SIZE", id: -1, data: cat(be16(0), be32(0x80000), be32(0x80000))),
        ])
        try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        let path = dir + "/Saver"
        var f = mac_file()
        f.has_finder_info = true
        withUnsafeMutableBytes(of: &f.finder_info) { b in
            for (i, c) in "APPLSvTt".utf8.enumerated() { b[i] = c }
        }
        var empty: [UInt8] = []
        empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
        fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_write(path, &f, &err, err.count))
        return path
    }

    private func run(_ tool: String, _ args: [String], home: String) -> (Int32, String) {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: tool)
        p.arguments = args
        var env = ProcessInfo.processInfo.environment
        env["HOME"] = home
        env["BLUEBOX_LIBRARY"] = nil
        env["TMPDIR"] = testTempRoot.path
        p.environment = env
        let pipe = Pipe()
        p.standardOutput = pipe
        p.standardError = pipe
        p.standardInput = FileHandle.nullDevice
        guard (try? p.run()) != nil else { return (-1, "cannot run \(tool)") }
        let out = pipe.fileHandleForReading.readDataToEndOfFile()
        p.waitUntilExit()
        return (p.terminationStatus, String(decoding: out, as: UTF8.self))
    }

    @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
    func exportedProgramRunsFromItsBundle() throws {
        let bluebox = blueboxExecutable()!
        let fm = FileManager.default
        let home = tempDir().path
        let src = savingProgram(in: tempDir().path + "/Saver Folder")
        try Data("level".utf8).write(to: URL(fileURLWithPath: (src as NSString).deletingLastPathComponent + "/Levels"))

        // Its settings, with some that stay on this Mac.
        var r = run(bluebox, ["set", src, "depth", "8", "scale", "2", "user-name", "Some One", "email", "a@b.c"], home: home)
        #expect(r.0 == 0, "\(r.1)")
        r = run(bluebox, ["set", "--default", "cpu", "68020"], home: home)
        #expect(r.0 == 0, "\(r.1)")

        let out = tempDir().path
        r = run(bluebox, ["export", src, "--to", out, "--name", "Saver Test"], home: home)
        #expect(r.0 == 0, "\(r.1)")
        let app = out + "/Saver Test.app"
        let contents = app + "/Contents"

        // The layout: Blue Box without Sparkle, the program's folder, its sidecars renamed.
        #expect(fm.isExecutableFile(atPath: contents + "/MacOS/Saver Test"))
        #expect(!fm.fileExists(atPath: contents + "/Frameworks"))
        #expect(fm.fileExists(atPath: contents + "/Resources/Program/Saver Folder/.ad_Saver"))
        #expect(fm.fileExists(atPath: contents + "/Resources/Program/Saver Folder/Levels"))
        #expect(fm.fileExists(atPath: contents + "/_CodeSignature/CodeResources"))
        let info = try #require(NSDictionary(contentsOfFile: contents + "/Info.plist") as? [String: Any])
        #expect(info["CFBundleIdentifier"] as? String == "local.bluebox.export.SvTt.saver-test")
        #expect(info["CFBundleExecutable"] as? String == "Saver Test")
        #expect(info["CFBundleName"] as? String == "Saver Test")
        #expect(info["CFBundleSignature"] as? String == "SvTt")
        #expect(info["SUFeedURL"] == nil && info["ClassicApplicationPath"] == nil)
        #expect((info["CFBundleDocumentTypes"] as? [Any])?.isEmpty == false)
        let export = try #require(info[ExportBundle.infoKey] as? [String: Any])
        #expect(export[ExportInfo.program] as? String == "Saver Folder/Saver")
        #expect(export[ExportInfo.command] as? String == "run")
        // The settings baked in: the program's over the defaults, less the user's own.
        let settings = try #require(export[ExportInfo.settings] as? [String: Any])
        #expect(settings["depth"] as? Int == 8)
        #expect(settings["scale"] as? Double == 2)
        #expect(settings["cpu"] as? Int == 68020)
        #expect(settings["userName"] == nil && settings["internet"] == nil)
        #expect(run("/usr/bin/codesign", ["--verify", "--deep", "--strict", app], home: home).0 == 0)

        // Run from the bundle on a Mac without Blue Box: a fresh home.
        let elsewhere = tempDir().path
        r = run(contents + "/MacOS/Saver Test", ["--headless", "--max", "5000000"], home: elsewhere)
        #expect(r.0 == 0, "\(r.1)")
        #expect(r.1.contains("ExitToShell"), "\(r.1)")
        let support = elsewhere + "/Library/Application Support/local.bluebox.export.SvTt.saver-test"
        #expect(fm.fileExists(atPath: support + "/Program/Saver Folder/._Saver"))
        #expect(fm.fileExists(atPath: support + "/Program/Saver Folder/Saved"), "\(r.1)")
        #expect(fm.fileExists(atPath: support + "/Macintosh HD"))
        #expect(!fm.fileExists(atPath: elsewhere + "/Library/Application Support/Blue Box"))
        #expect(!fm.fileExists(atPath: contents + "/Resources/Program/Saver Folder/Saved"))
        // The bundle is as it was signed.
        #expect(run("/usr/bin/codesign", ["--verify", "--deep", "--strict", app], home: home).0 == 0)

        // Made again over it, and a bundle export didn't make is not replaced.
        #expect(run(bluebox, ["export", src, "--to", out, "--name", "Saver Test"], home: home).0 == 0)
        try fm.createDirectory(atPath: out + "/Other.app/Contents", withIntermediateDirectories: true)
        #expect(run(bluebox, ["export", src, "--to", out, "--name", "Other"], home: home).0 != 0)
    }

    /// `--as-image`: the program's folder is one file in the bundle (no
    /// sidecars to part from their files), opened by the first run into the
    /// application's own folder; the outside-references check looks at it.
    @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
    func exportAsImageCarriesOneDiskImage() throws {
        let bluebox = blueboxExecutable()!
        let fm = FileManager.default
        let home = tempDir().path
        let src = savingProgram(in: tempDir().path + "/Saver Folder")
        try Data("level".utf8).write(to: URL(fileURLWithPath: (src as NSString).deletingLastPathComponent + "/Levels"))
        let out = tempDir().path
        var r = run(bluebox, ["export", src, "--to", out, "--name", "Image Test", "--as-image"], home: home)
        #expect(r.0 == 0, "\(r.1)")
        #expect(r.1.contains("one disk image"), "\(r.1)")
        #expect(r.1.contains("refers to nothing outside itself"), "\(r.1)")
        let app = out + "/Image Test.app"
        let resources = app + "/Contents/Resources"
        #expect(fm.fileExists(atPath: resources + "/" + ExportBundle.imageFile))
        #expect(!fm.fileExists(atPath: resources + "/Program"))
        let info = try #require(NSDictionary(contentsOfFile: app + "/Contents/Info.plist") as? [String: Any])
        let export = try #require(info[ExportBundle.infoKey] as? [String: Any])
        #expect(export[ExportInfo.image] as? String == ExportBundle.imageFile)
        #expect(export[ExportInfo.imageFolder] as? String == "Saver Folder")
        #expect(ExportBundle.outsideReferences(bundle: app).isEmpty)
        #expect(run("/usr/bin/codesign", ["--verify", "--deep", "--strict", app], home: home).0 == 0)

        // Run on a Mac without Blue Box, from a copy as a zip would leave it.
        let elsewhere = tempDir().path
        let copy = tempDir().path + "/Image Test.app"
        try fm.copyItem(atPath: app, toPath: copy)
        r = run(copy + "/Contents/MacOS/Image Test", ["--headless", "--max", "5000000"], home: elsewhere)
        #expect(r.0 == 0 && r.1.contains("ExitToShell"), "\(r.1)")
        let support = elsewhere + "/Library/Application Support/" + (info["CFBundleIdentifier"] as? String ?? "")
        #expect(fm.fileExists(atPath: support + "/Program/Saver Folder/Saved"), "\(r.1)")
        #expect(fm.contents(atPath: support + "/Program/Saver Folder/Levels") == Data("level".utf8))
        // The program's resource fork came out of the image (it ran, so it has code).
        #expect(fm.fileExists(atPath: support + "/Program/Saver Folder/._Saver"))
        #expect(!fm.fileExists(atPath: resources + "/Saved"))
        #expect(run("/usr/bin/codesign", ["--verify", "--deep", "--strict", copy], home: home).0 == 0)

        // A damaged image is named by the check.
        let broken = tempDir().path + "/Broken.app"
        try fm.copyItem(atPath: app, toPath: broken)
        try Data("not a disk".utf8).write(to: URL(fileURLWithPath: broken + "/Contents/Resources/" + ExportBundle.imageFile))
        #expect(ExportBundle.outsideReferences(bundle: broken).contains { $0.contains("not a disk image") })

        // install --standalone takes the option too.
        let installed = tempDir().path
        r = run(bluebox, ["install", "--standalone", src, "--to", installed, "--as-image"], home: home)
        #expect(r.0 == 0, "\(r.1)")
        #expect(fm.fileExists(atPath: installed + "/Saver.app/Contents/Resources/" + ExportBundle.imageFile))
    }

    /// A theme the program's appearance names goes with it, with the sound
    /// sets beside it, and the setting names the copy.
    @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
    func exportCarriesTheTheme() throws {
        let bluebox = blueboxExecutable()!
        let fm = FileManager.default
        let home = tempDir().path
        let src = savingProgram(in: tempDir().path + "/Themed")
        let themes = home + "/Library/Application Support/Blue Box/Library/Themes"
        try fm.createDirectory(atPath: themes, withIntermediateDirectories: true)
        for (name, type) in [("Gilded", "thmeappr"), ("Gilded Sounds", "tsndappr")] {
            var f = mac_file()
            f.has_finder_info = true
            withUnsafeMutableBytes(of: &f.finder_info) { b in
                for (i, c) in type.utf8.enumerated() { b[i] = c }
            }
            var fork = buildFork([TestResource(type: "STR ", id: 128, data: [1, 0x61])])
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(themes + "/" + name, &f, &err, err.count))
        }
        var r = run(bluebox, ["set", src, "appearance", "Gilded"], home: home)
        #expect(r.0 == 0, "\(r.1)")
        let out = tempDir().path
        r = run(bluebox, ["export", src, "--to", out], home: home)
        #expect(r.0 == 0, "\(r.1)")
        let resources = out + "/Saver.app/Contents/Resources"
        #expect(fm.fileExists(atPath: resources + "/Themes/Gilded"))
        #expect(fm.fileExists(atPath: resources + "/Themes/.ad_Gilded"))
        #expect(fm.fileExists(atPath: resources + "/Themes/.ad_Gilded Sounds"))
        let info = try #require(NSDictionary(contentsOfFile: out + "/Saver.app/Contents/Info.plist") as? [String: Any])
        let settings = (info[ExportBundle.infoKey] as? [String: Any])?[ExportInfo.settings] as? [String: Any]
        #expect(settings?["appearance"] as? String == "Gilded")
    }
    // MARK: - Standing alone (install --standalone)

    /// A 64-bit Mach-O with the load commands given: (cmd, string, offset
    /// of the string, size of the command).
    private func machO(_ commands: [(UInt32, String, Int, Int)]) -> [UInt8] {
        func le32(_ v: UInt32) -> [UInt8] { (0..<4).map { UInt8(v >> (8 * UInt32($0)) & 0xFF) } }
        var cmds: [UInt8] = []
        for (cmd, s, off, size) in commands {
            var c = le32(cmd) + le32(UInt32(size)) + le32(UInt32(off))
            c += [UInt8](repeating: 0, count: off - 12) + Array(s.utf8)
            c += [UInt8](repeating: 0, count: size - c.count)
            cmds += c
        }
        return le32(0xFEED_FACF) + le32(0x0100_000C) + le32(0) + le32(2) + le32(UInt32(commands.count))
            + le32(UInt32(cmds.count)) + le32(0) + le32(0) + cmds + [UInt8](repeating: 0x90, count: 64)
    }

    @Test func searchPathsOutsideTheSystemBecomeTheBundles() throws {
        let dir = tempDir().path
        let exe = dir + "/tool"
        let xcode = "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift-6.2/macosx"
        let bytes = machO([(0x8000_001C, "/usr/lib/swift", 12, 32),
                           (0x8000_001C, xcode, 12, 120),
                           (0x8000_001C, "/opt/x", 12, 24), // too short for either: kept
                           (0xC, "/usr/lib/libSystem.B.dylib", 24, 56),
                           (0x8000_0018, "@rpath/Sparkle.framework/Versions/B/Sparkle", 24, 72)])
        try Data(bytes).write(to: URL(fileURLWithPath: exe))
        #expect(chmod(exe, 0o755) == 0)
        #expect(try ExportBundle.keepSearchPathsInside(executable: exe) == [xcode])
        let after = [UInt8](try Data(contentsOf: URL(fileURLWithPath: exe)))
        #expect(after.count == bytes.count)
        let rpaths = ExportBundle.loadCommands(after, image: 0).filter { $0.cmd == 0x8000_001C }
            .compactMap { ExportBundle.commandString(after, at: $0.at, size: $0.size) }
        #expect(rpaths == ["/usr/lib/swift", "@executable_path/../Frameworks", "/opt/x"])
        // Nothing else moved.
        #expect(after[0..<32] == bytes[0..<32] && after.suffix(64) == bytes.suffix(64))
        // Done twice, nothing more to do.
        #expect(try ExportBundle.keepSearchPathsInside(executable: exe).isEmpty)
    }

    @Test func outsideReferencesFindWhatABundleLeansOn() throws {
        let fm = FileManager.default
        let app = tempDir().path + "/Lean.app"
        try fm.createDirectory(atPath: app + "/Contents/MacOS", withIntermediateDirectories: true)
        try fm.createDirectory(atPath: app + "/Contents/Resources", withIntermediateDirectories: true)
        let exe = app + "/Contents/MacOS/Lean"
        try Data(machO([(0x8000_001C, "/usr/lib/swift", 12, 32), (0x8000_001C, "@loader_path", 12, 32),
                        (0xC, "/usr/lib/libSystem.B.dylib", 24, 56),
                        (0x8000_0018, "/opt/homebrew/lib/libvlc.dylib", 24, 64)])).write(to: URL(fileURLWithPath: exe))
        #expect(chmod(exe, 0o755) == 0)
        let info: [String: Any] = ["CFBundleExecutable": "Lean", "ClassicApplicationPath": "/Users/u/Library/x",
                                   "Inside": app + "/Contents/Resources", "Sys": "/System/Library/x"]
        try PropertyListSerialization.data(fromPropertyList: info, format: .xml, options: 0)
            .write(to: URL(fileURLWithPath: app + "/Contents/Info.plist"))
        try fm.createSymbolicLink(atPath: app + "/Contents/Resources/out", withDestinationPath: "/Users/u/Program")
        try fm.createSymbolicLink(atPath: app + "/Contents/Resources/in", withDestinationPath: "../MacOS/Lean")
        let found = ExportBundle.outsideReferences(bundle: app)
        #expect(found.sorted() == ["Contents/MacOS/Lean: loads /opt/homebrew/lib/libvlc.dylib",
                                   "Contents/Resources/out: a link to /Users/u/Program",
                                   "Info.plist ClassicApplicationPath: /Users/u/Library/x"])
    }

    /// `bluebox install --standalone`: the bundle export makes, in the
    /// folder given, over a bundle `install` made there; it refers to
    /// nothing outside itself; moved and copied to other folders it runs
    /// on a Mac with no Blue Box, its files kept in its own folder in
    /// Application Support from one launch to the next, the bundle never
    /// written; and Blue Box's own old System Folder is left alone.
    @Test(.enabled(if: blueboxExecutable() != nil, "the bluebox executable is built"))
    func standaloneInstallMovesAndKeepsItsFiles() throws {
        let bluebox = blueboxExecutable()!
        let fm = FileManager.default
        let home = tempDir().path
        let src = savingProgram(in: tempDir().path + "/Saver Folder")
        let out = tempDir().path
        // A launcher bundle install made earlier: replaced.
        try fm.createDirectory(atPath: out + "/Saver.app/Contents", withIntermediateDirectories: true)
        try PropertyListSerialization.data(fromPropertyList: ["ClassicApplicationPath": src], format: .xml, options: 0)
            .write(to: URL(fileURLWithPath: out + "/Saver.app/Contents/Info.plist"))
        var r = run(bluebox, ["install", "--standalone", src, "--to", out], home: home)
        #expect(r.0 == 0, "\(r.1)")
        #expect(r.1.contains("refers to nothing outside itself"), "\(r.1)")
        #expect(!fm.fileExists(atPath: home + "/Applications"))
        let app = out + "/Saver.app"
        let info = try #require(NSDictionary(contentsOfFile: app + "/Contents/Info.plist") as? [String: Any])
        #expect(info[ExportBundle.infoKey] != nil && info["ClassicApplicationPath"] == nil)
        #expect(info["CFBundleName"] as? String == "Saver")
        #expect(ExportBundle.outsideReferences(bundle: app).isEmpty)
        #expect(run("/usr/bin/codesign", ["--verify", "--deep", "--strict", app], home: home).0 == 0)

        // Another Mac: a fresh home, with only an old Blue Box System Folder
        // that is not this application's.
        let elsewhere = tempDir().path
        let oldSystem = elsewhere + "/Library/Application Support/Blue Box/System Folder"
        try fm.createDirectory(atPath: oldSystem, withIntermediateDirectories: true)
        let first = tempDir().path + "/Saver.app"
        try fm.moveItem(atPath: app, toPath: first)
        r = run(first + "/Contents/MacOS/Saver", ["--headless", "--max", "5000000"], home: elsewhere)
        #expect(r.0 == 0 && r.1.contains("ExitToShell"), "\(r.1)")
        let support = elsewhere + "/Library/Application Support/" + (info["CFBundleIdentifier"] as? String ?? "")
        let saved = support + "/Program/Saver Folder/Saved"
        #expect(fm.fileExists(atPath: saved), "\(r.1)")
        #expect(fm.fileExists(atPath: support + "/Macintosh HD/System Folder"))
        #expect(fm.fileExists(atPath: oldSystem))
        // What it saved is there for a copy of it in another folder.
        try Data("kept".utf8).write(to: URL(fileURLWithPath: saved))
        let second = tempDir().path + "/Copy of Saver.app"
        try fm.copyItem(atPath: first, toPath: second)
        r = run(second + "/Contents/MacOS/Saver", ["--headless", "--max", "5000000"], home: elsewhere)
        #expect(r.0 == 0, "\(r.1)")
        #expect(fm.contents(atPath: saved) == Data("kept".utf8))
        for bundle in [first, second] {
            #expect(!fm.fileExists(atPath: bundle + "/Contents/Resources/Program/Saver Folder/Saved"))
            #expect(run("/usr/bin/codesign", ["--verify", "--deep", "--strict", bundle], home: home).0 == 0)
        }
    }
}

#endif
