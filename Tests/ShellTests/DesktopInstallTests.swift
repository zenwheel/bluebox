// bluebox install on Linux (DesktopInstall.swift): the desktop entry, icons
// and shared-mime-info package it writes for a program, made from a
// synthetic program's Finder bundle.  The text is the same on every
// platform, so these run on macOS too; `sh scripts/linux/ci.sh install`
// checks the files with desktop-file-validate and update-mime-database.

import BlueBoxHost
import CCore
import ForkStore
import Foundation
import Testing
@testable import BlueBoxShell

@Suite struct DesktopInstallFiles {
    let folder: String
    let program: String

    init() throws {
        folder = NSTemporaryDirectory() + "bluebox-desktop-\(UUID().uuidString)"
        try FileManager.default.createDirectory(atPath: folder + "/Library/Test Writer ƒ", withIntermediateDirectories: true)
        program = folder + "/Library/Test Writer ƒ/Test Writer 1.0"
        try #require(writeProgram(at: program))
    }

    /// A program 'BBtx' whose bundle has its own icon (ICN# 128), a TEXT
    /// document with an icon (ICN# 129), a 'BBdc' document without one and
    /// the any-file FREF ('****') of a program that takes everything.
    private func writeProgram(at path: String) -> Bool {
        func be16(_ v: Int) -> [UInt8] { [UInt8(v >> 8 & 0xFF), UInt8(v & 0xFF)] }
        let bndl: [UInt8] = Array("BBtx".utf8) + be16(0) + be16(1)
            + Array("ICN#".utf8) + be16(1) + be16(0) + be16(128) + be16(1) + be16(129)
            + Array("FREF".utf8) + be16(3) + be16(0) + be16(128) + be16(1) + be16(129) + be16(2) + be16(130)
            + be16(3) + be16(131)
        func fref(_ type: String, _ local: Int) -> [UInt8] { Array(type.utf8) + be16(local) + [0] }
        // A filled square and a hollow one, their masks solid.
        let solid = [UInt8](repeating: 0xFF, count: 128)
        let hollow = (0..<32).flatMap { y -> [UInt8] in y == 0 || y == 31 ? [0xFF, 0xFF, 0xFF, 0xFF] : [0x80, 0, 0, 0x01] }
        let resources: [(String, Int16, [UInt8])] = [
            ("BNDL", 128, bndl), ("FREF", 128, fref("APPL", 0)), ("FREF", 129, fref("TEXT", 1)),
            ("FREF", 130, fref("BBdc", 2)), ("FREF", 131, fref("****", 3)),
            ("ICN#", 128, solid + solid), ("ICN#", 129, hollow + solid),
        ]
        func code(_ s: String) -> UInt32 { s.utf8.reduce(0) { $0 << 8 | UInt32($1) } }
        let all = resources.flatMap { $0.2 }
        var specs: [rsrc_spec] = []
        var fork: UnsafeMutablePointer<UInt8>?
        var len = 0
        let built: Bool = all.withUnsafeBufferPointer { buf in
            var at = 0
            for r in resources {
                specs.append(rsrc_spec(type: code(r.0), id: r.1, name: nil, attrs: 0, data: buf.baseAddress! + at,
                                       len: UInt32(r.2.count), name_len: 0))
                at += r.2.count
            }
            return rsrc_build(&specs, specs.count, &fork, &len)
        }
        guard built, let fork else { return false }
        defer { bb_free(fork) }
        var f = mac_file()
        f.rsrc = fork
        f.rsrc_len = len
        withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: Array("APPLBBtx".utf8)) }
        f.has_finder_info = true
        var err = [CChar](repeating: 0, count: 256)
        return appledouble_write(path, &f, &err, err.count)
    }

    private func install() -> DesktopInstall {
        DesktopInstall(program: program, name: "Test Writer 1.0", blueBox: "/opt/blue box/bluebox")
    }

    @Test func theDesktopEntryRunsTheProgram() {
        let inst = install()
        #expect(inst.id == "local.bluebox.test-writer-1-0")
        let lines = inst.desktopEntry.split(separator: "\n").map(String.init)
        #expect(lines.first == "[Desktop Entry]")
        #expect(lines.contains("Name=Test Writer 1.0"))
        #expect(lines.contains("Icon=local.bluebox.test-writer-1-0"))
        #expect(lines.contains("Exec=env BLUEBOX_APP_ID=local.bluebox.test-writer-1-0 \"/opt/blue box/bluebox\" run \"\(program)\" %F"))
        #expect(lines.contains("StartupWMClass=local.bluebox.test-writer-1-0"))
        // Its own types (in the bundle's order, sorted), then the host's: the
        // any-file FREF is not a document type.
        #expect(lines.contains("MimeType=application/x-bluebox-bbtx-bbdc;application/x-bluebox-bbtx-text;text/plain;"))
        #expect(lines.contains("X-BlueBox-Program=\(program)"))
    }

    @Test func theMIMEPackageNamesTheDocumentTypes() throws {
        let xml = try #require(install().mimePackage)
        #expect(xml.contains("<mime-type type=\"application/x-bluebox-bbtx-text\">"))
        #expect(xml.contains("<comment>Test Writer 1.0 document (TEXT)</comment>"))
        #expect(xml.contains("<sub-class-of type=\"text/plain\"/>"))
        #expect(xml.contains("<icon name=\"application-x-bluebox-bbtx-text\"/>"))
        #expect(xml.contains("<mime-type type=\"application/x-bluebox-bbtx-bbdc\">"))
        #expect(xml.components(separatedBy: "<icon ").count == 2) // the BBdc type has none
        #expect(!xml.contains("****"))
    }

    @Test func iconsArePNGsAtTheThemesSizes() throws {
        let files = install().files()
        for size in [16, 32, 48, 64, 128, 256] {
            for rel in ["apps/local.bluebox.test-writer-1-0", "mimetypes/application-x-bluebox-bbtx-text"] {
                let png = try #require(files.first { $0.path == "icons/hicolor/\(size)x\(size)/\(rel).png" }?.data)
                let bytes = [UInt8](png)
                #expect(bytes.prefix(8) == [0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A])
                // IHDR: width and height
                func be32(_ o: Int) -> Int { bytes[o..<o + 4].reduce(0) { $0 << 8 | Int($1) } }
                #expect(bytes.count > 24 && be32(16) == size && be32(20) == size)
            }
        }
        #expect(!files.contains { $0.path.contains("bbdc") })
        #expect(files.count == 2 + 12)
    }

    @Test func installThenRemove() throws {
        let data = folder + "/share"
        let written = try installDesktopFiles(install(), dataHome: data, force: false)
        #expect(written.count == 14)
        let entry = data + "/applications/local.bluebox.test-writer-1-0.desktop"
        #expect(desktopEntryProgram(at: entry) == program)
        // Found again by name, ID or program.
        #expect(installedDesktopID("Test Writer 1.0", dataHome: data) == "local.bluebox.test-writer-1-0")
        #expect(installedDesktopID("local.bluebox.test-writer-1-0.desktop", dataHome: data) == "local.bluebox.test-writer-1-0")
        #expect(installedDesktopID(program, dataHome: data) == "local.bluebox.test-writer-1-0")
        #expect(installedDesktopID("Other", dataHome: data) == nil)
        // A run from the shell takes the launcher's ID for its windows, by the program's path only.
        #expect(desktopLauncherID(program: program, dataHome: data) == "local.bluebox.test-writer-1-0")
        #expect(desktopLauncherID(program: folder + "/Test Writer 1.0", dataHome: data) == nil)
        // Installed again: replaced.
        #expect(try installDesktopFiles(install(), dataHome: data, force: false).count == 14)
        let gone = removeDesktopFiles(id: "local.bluebox.test-writer-1-0", dataHome: data)
        #expect(Set(gone) == Set(written))
        let left = FileManager.default.enumerator(atPath: data)?.allObjects.compactMap { $0 as? String }
            .filter { !$0.isEmpty && !isDirectory(data + "/" + $0) }
        #expect(left == [])
    }

    @Test func anotherEntryIsLeftAlone() throws {
        let data = folder + "/share"
        try FileManager.default.createDirectory(atPath: data + "/applications", withIntermediateDirectories: true)
        let entry = data + "/applications/local.bluebox.test-writer-1-0.desktop"
        try Data("[Desktop Entry]\nType=Application\nName=Mine\nExec=mine\n".utf8).write(to: URL(fileURLWithPath: entry))
        #expect(throws: DesktopInstallError.self) { try installDesktopFiles(install(), dataHome: data, force: false) }
        #expect(try String(contentsOfFile: entry, encoding: .utf8).contains("Name=Mine"))
        #expect(try installDesktopFiles(install(), dataHome: data, force: true).count == 14)
        #expect(desktopEntryProgram(at: entry) == program)
    }

    /// A document type two installed programs share keeps its icon until both are gone.
    @Test func aSharedTypesIconStays() throws {
        let data = folder + "/share"
        try installDesktopFiles(install(), dataHome: data, force: false)
        let other = DesktopInstall(program: program, name: "Test Writer 2.0", blueBox: "/usr/bin/bluebox")
        try installDesktopFiles(other, dataHome: data, force: false)
        let icon = data + "/icons/hicolor/32x32/mimetypes/application-x-bluebox-bbtx-text.png"
        removeDesktopFiles(id: "local.bluebox.test-writer-1-0", dataHome: data)
        #expect(FileManager.default.fileExists(atPath: icon))
        #expect(FileManager.default.fileExists(atPath: data + "/icons/hicolor/32x32/apps/local.bluebox.test-writer-2-0.png"))
        removeDesktopFiles(id: other.id, dataHome: data)
        #expect(!FileManager.default.fileExists(atPath: icon))
    }

    /// The files as the desktop's own tools read them, where the host has
    /// them (the Linux CI installs desktop-file-utils and shared-mime-info):
    /// desktop-file-validate finds nothing to say, update-mime-database takes
    /// the package and the desktop's caches name the launcher.
    @Test(.enabled(if: findOnPath("desktop-file-validate") != nil && findOnPath("update-mime-database") != nil))
    func theDesktopsToolsTakeThem() throws {
        let data = folder + "/share"
        try installDesktopFiles(install(), dataHome: data, force: false)
        let entry = data + "/applications/local.bluebox.test-writer-1-0.desktop"
        let p = Process()
        p.executableURL = URL(fileURLWithPath: try #require(findOnPath("desktop-file-validate")))
        p.arguments = [entry]
        let out = Pipe()
        p.standardOutput = out
        p.standardError = out
        try p.run()
        let said = String(decoding: out.fileHandleForReading.readToEndRetrying(), as: UTF8.self)
        p.waitUntilExit()
        #expect(p.terminationStatus == 0)
        #expect(said == "")
        refreshDesktopDatabases(dataHome: data)
        // shared-mime-info's database: each type's own file, its comment and parent.
        let type = try String(contentsOfFile: data + "/mime/application/x-bluebox-bbtx-text.xml", encoding: .utf8)
        #expect(type.contains("Test Writer 1.0 document (TEXT)"))
        #expect(try String(contentsOfFile: data + "/mime/subclasses", encoding: .utf8)
            .contains("application/x-bluebox-bbtx-text text/plain"))
        if findOnPath("update-desktop-database") != nil {
            let cache = try String(contentsOfFile: data + "/applications/mimeinfo.cache", encoding: .utf8)
            #expect(cache.contains("application/x-bluebox-bbtx-text=local.bluebox.test-writer-1-0.desktop;"))
        }
        if findOnPath("gtk-update-icon-cache") != nil {
            #expect(FileManager.default.fileExists(atPath: data + "/icons/hicolor/icon-theme.cache"))
        }
    }

    private func isDirectory(_ path: String) -> Bool {
        var dir: ObjCBool = false
        return FileManager.default.fileExists(atPath: path, isDirectory: &dir) && dir.boolValue
    }
}

@Suite struct DesktopEntryText {
    @Test func execQuotesWhatTheSpecReserves() {
        #expect(desktopExec(["/usr/bin/bluebox", "run", "/a b/c"]) == "/usr/bin/bluebox run \"/a b/c\"")
        #expect(desktopExec(["100%"]) == "100%%")
        #expect(desktopExec(["x\"y"]) == "\"x\\\\\"y\"")          // "x\"y", its backslash escaped as a string
        #expect(desktopExec(["back\\slash"]) == "\"back\\\\\\\\slash\"") // four backslashes
        #expect(desktopExec(["$HOME", "a`b"]) == "\"\\\\$HOME\" \"a\\\\`b\"")
        #expect(desktopExec([""]) == "\"\"")
    }

    @Test func idsAreASCII() {
        #expect(desktopID(name: "SimpleText") == "local.bluebox.simpletext")
        #expect(desktopID(name: "Escape Velocity ƒ: Nova!") == "local.bluebox.escape-velocity-nova")
        #expect(desktopID(name: "ƒ") == "local.bluebox.program-c692")
    }

    @Test func mimeTypesOfCodes() {
        func code(_ s: String) -> UInt32 { s.utf8.reduce(0) { $0 << 8 | UInt32($1) } }
        #expect(classicMIMEType(creator: code("ttxt"), type: code("TEXT")) == "application/x-bluebox-ttxt-text")
        #expect(classicMIMEType(creator: code("R*ch"), type: code("rtf ")) == "application/x-bluebox-r_2ach-rtf_20")
        #expect(hostMIMEType(for: code("PICT")) == "image/x-pict")
        #expect(hostMIMEType(for: code("BBdc")) == nil)
        #expect(desktopString("a\\b\nc") == "a\\\\b\\nc")
    }
}

/// The shell's own launcher (ShellLauncher.swift): the packages' entry and
/// icon are the text bluebox install --shell writes, and it installs and
/// goes again.
@Suite struct ShellLauncher {
    /// packaging/linux, beside this test's folder.
    private let packaging = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
        .deletingLastPathComponent().appendingPathComponent("packaging/linux").path

    @Test func thePackagedFilesAreTheSame() throws {
        let entry = try String(contentsOfFile: packaging + "/\(shellAppID).desktop", encoding: .utf8)
        #expect(entry == shellDesktopEntry(blueBox: "bluebox", icon: "bluebox"))
        #expect(entry.contains("Exec=bluebox shell\n"))
        #expect(entry.contains("StartupWMClass=\(shellAppID)\n"))
        let svg = try String(contentsOfFile: packaging + "/bluebox.svg", encoding: .utf8)
        #expect(svg == blueBoxIconSVG + "\n")
    }

    /// GNOME's image loaders (gdk-pixbuf with glycin, Ubuntu 26.04) tell an
    /// image's type by its content alone; shared-mime-info's SVG magic is
    /// "<svg" in the first 256 bytes.  An icon with a longer comment first
    /// was taken for plain XML and shown as no icon at all.
    @Test func theIconReadsAsSVGByItsFirstBytes() throws {
        let packaged = try Data(contentsOf: URL(fileURLWithPath: packaging + "/bluebox.svg"))
        for data in [packaged, Data(blueBoxIconSVG.utf8)] {
            #expect(String(decoding: data.prefix(256), as: UTF8.self).contains("<svg "))
        }
    }

    /// The run's entry names the class gtkhost.c's set_app_id gives a run's
    /// windows when no launcher's ID is in BLUEBOX_APP_ID.
    @Test func theRunEntryMatchesItsWindows() throws {
        let entry = try String(contentsOfFile: packaging + "/bluebox.desktop", encoding: .utf8)
        #expect(entry.contains("\nStartupWMClass=bluebox\n"))
        #expect(entry.contains("\nIcon=bluebox\n"))
        let host = try String(contentsOfFile: packaging + "/../../Sources/HostGTK/gtkhost.c", encoding: .utf8)
        #expect(host.contains("g_set_prgname(\"bluebox\");"))
    }

    @Test func noProgramsLauncherIsTheShells() {
        #expect(desktopID(name: "Shell") != shellAppID)
        #expect(desktopID(name: "local.bluebox.Shell") != shellAppID)
    }

    @Test func installThenRemove() throws {
        let data = NSTemporaryDirectory() + "bluebox-shell-launcher-\(UUID().uuidString)"
        defer { try? FileManager.default.removeItem(atPath: data) }
        let written = try installShellDesktopFiles(blueBox: "/opt/blue box/bluebox", dataHome: data, force: false)
        #expect(written.count == 2)
        let entry = try String(contentsOfFile: data + "/applications/\(shellAppID).desktop", encoding: .utf8)
        #expect(entry.contains("Exec=\"/opt/blue box/bluebox\" shell\n"))
        #expect(entry.contains("Icon=\(shellAppID)\n"))
        #expect(FileManager.default.fileExists(atPath: data + "/icons/hicolor/scalable/apps/\(shellAppID).svg"))
        #expect(installedDesktopID(shellAppID, dataHome: data) == shellAppID)
        // Again: replaced, as its own.
        #expect(try installShellDesktopFiles(blueBox: "/usr/bin/bluebox", dataHome: data, force: false).count == 2)
        #expect(Set(removeDesktopFiles(id: shellAppID, dataHome: data)) == Set(written))
    }

    @Test func anotherEntryIsLeftAlone() throws {
        let data = NSTemporaryDirectory() + "bluebox-shell-launcher-\(UUID().uuidString)"
        defer { try? FileManager.default.removeItem(atPath: data) }
        try FileManager.default.createDirectory(atPath: data + "/applications", withIntermediateDirectories: true)
        let entry = data + "/applications/\(shellAppID).desktop"
        try Data("[Desktop Entry]\nType=Application\nName=Mine\nExec=mine\n".utf8).write(to: URL(fileURLWithPath: entry))
        #expect(throws: DesktopInstallError.self) { try installShellDesktopFiles(blueBox: "/b", dataHome: data, force: false) }
        #expect(try installShellDesktopFiles(blueBox: "/b", dataHome: data, force: true).count == 2)
    }

    @Test(.enabled(if: findOnPath("desktop-file-validate") != nil))
    func desktopFileValidateTakesIt() throws {
        for path in [packaging + "/\(shellAppID).desktop", packaging + "/bluebox.desktop"] {
            let p = Process()
            p.executableURL = URL(fileURLWithPath: try #require(findOnPath("desktop-file-validate")))
            p.arguments = [path]
            let out = Pipe()
            p.standardOutput = out
            p.standardError = out
            try p.run()
            let said = String(decoding: out.fileHandleForReading.readToEndRetrying(), as: UTF8.self)
            p.waitUntilExit()
            #expect(p.terminationStatus == 0, "\(said)")
            #expect(said == "")
        }
    }
}
