// Install Command Line Tools (InstallTools.swift) on scratch folders: the
// PATH, the home folder, Homebrew's prefixes and the administrator's folders
// are all given, and the administrator's prompt is a stand-in that runs
// the script as the user (or only keeps it).  Nothing outside the scratch
// folder is touched.

import Foundation
import Testing
@testable import BlueBoxShell

@Suite final class InstallTools {
    let root: String
    let app: String
    let binary: String
    let completions: String

    init() throws {
        root = NSTemporaryDirectory() + "bluebox-tools-\(UUID().uuidString)"
        app = root + "/Applications/Blue Box.app"
        binary = app + "/Contents/MacOS/bluebox"
        completions = app + "/Contents/Resources/completions"
        let fm = FileManager.default
        try fm.createDirectory(atPath: app + "/Contents/MacOS", withIntermediateDirectories: true)
        try fm.createDirectory(atPath: completions, withIntermediateDirectories: true)
        for f in [binary, completions + "/bluebox.bash", completions + "/_bluebox", completions + "/bluebox.fish"] {
            _ = fm.createFile(atPath: f, contents: Data("#".utf8))
        }
        try fm.createDirectory(atPath: root + "/home", withIntermediateDirectories: true)
    }

    deinit { try? FileManager.default.removeItem(atPath: root) }

    private func mkdirs(_ dirs: String...) throws {
        for d in dirs { try FileManager.default.createDirectory(atPath: root + d, withIntermediateDirectories: true) }
    }

    /// An installer on the scratch folders; the administrator's scripts are
    /// run as the user, or only kept (run: false).
    private func installer(path: [String], prefixes: [String] = ["/brew", "/usr-local"], run: Bool = true,
                           kept: @escaping (String) -> Void = { _ in }) -> ToolsInstaller {
        ToolsInstaller(binary: binary, completions: completions, path: path.map { root + $0 }, home: root + "/home",
                       prefixes: prefixes.map { root + $0 }, adminBin: root + "/admin/bin",
                       adminZsh: root + "/admin/zsh", runAsAdmin: { script in
                           kept(script)
                           guard run else { return }
                           let p = Process()
                           p.executableURL = URL(fileURLWithPath: "/bin/sh")
                           p.arguments = ["-c", script]
                           try p.run()
                           p.waitUntilExit()
                       })
    }

    private func target(_ path: String) -> String? {
        try? FileManager.default.destinationOfSymbolicLink(atPath: root + path)
    }

    /// Homebrew's folders writable: every link there, no prompt, nothing to add.
    @Test func homebrewsFolders() throws {
        try mkdirs("/brew/bin", "/brew/share/zsh/site-functions", "/brew/etc/bash_completion.d",
                   "/brew/share/fish/vendor_completions.d")
        var prompted = false
        let t = installer(path: ["/brew/bin"], kept: { _ in prompted = true })
        let report = try t.install()
        #expect(!prompted && !report.admin && report.notes.isEmpty)
        #expect(target("/brew/bin/bluebox") == binary)
        #expect(target("/brew/share/zsh/site-functions/_bluebox") == completions + "/_bluebox")
        #expect(target("/brew/etc/bash_completion.d/bluebox") == completions + "/bluebox.bash")
        #expect(target("/brew/share/fish/vendor_completions.d/bluebox.fish") == completions + "/bluebox.fish")
        // Again: the links are replaced, not refused.
        #expect(try t.install().links.count == 4)
        #expect(try t.remove().count == 4)
        #expect(target("/brew/bin/bluebox") == nil && target("/brew/share/zsh/site-functions/_bluebox") == nil)
    }

    /// Nothing writable on the PATH: /usr/local/bin and zsh's folder made as
    /// an administrator, bash's in the user's own folder, and what to add said.
    @Test func asAnAdministrator() throws {
        var scripts: [String] = []
        let t = installer(path: ["/usr/bin"], kept: { scripts.append($0) })
        let report = try t.install()
        #expect(report.admin && scripts.count == 1)
        #expect(scripts.first?.contains("mkdir -p '\(root)/admin/bin'") == true)
        #expect(target("/admin/bin/bluebox") == binary)
        #expect(target("/admin/zsh/_bluebox") == completions + "/_bluebox")
        #expect(target("/home/.local/share/bash-completion/completions/bluebox") == completions + "/bluebox.bash")
        #expect(target("/home/.config/fish/completions/bluebox.fish") == nil) // no fish here
        #expect(report.notes.contains { $0.contains("not on your PATH") })
        #expect(report.notes.contains { $0.hasPrefix("bash:") })
        // Removed as an administrator where the folder isn't the user's to change.
        let ro = root + "/admin/bin"
        try FileManager.default.setAttributes([.posixPermissions: 0o555], ofItemAtPath: ro)
        defer { try? FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: ro) }
        scripts = []
        let gone = try installer(path: ["/usr/bin"], run: false, kept: { scripts.append($0) }).remove()
        #expect(gone.count == 3)
        // (root, as in a container, may write in it all the same)
        #expect(scripts == (getuid() == 0 ? [] : ["rm -f '\(root)/admin/bin/bluebox'"]))
    }

    /// ~/.local/bin on the PATH: the link there, zsh's in ~/.zfunc (with the
    /// line for ~/.zshrc), fish's in its own configuration folder.
    @Test func theUsersOwnFolders() throws {
        try mkdirs("/home/.local/bin", "/home/.config/fish")
        var prompted = false
        let report = try installer(path: ["/home/.local/bin"], kept: { _ in prompted = true }).install()
        #expect(!prompted)
        #expect(target("/home/.local/bin/bluebox") == binary)
        #expect(target("/home/.zfunc/_bluebox") == completions + "/_bluebox")
        #expect(target("/home/.config/fish/completions/bluebox.fish") == completions + "/bluebox.fish")
        #expect(report.notes.contains { $0.contains("fpath=(~/.zfunc $fpath)") })
    }

    /// --to: that folder, said not to be on the PATH; someone else's file
    /// there is left alone, by install and by remove.
    @Test func toAFolderAndOthersFiles() throws {
        try mkdirs("/brew/bin", "/tools")
        _ = FileManager.default.createFile(atPath: root + "/brew/bin/bluebox", contents: Data("theirs".utf8))
        let t = installer(path: ["/brew/bin"])
        let report = try t.install()
        #expect(report.notes.contains { $0.contains("not a link of Blue Box's") })
        #expect(FileManager.default.contents(atPath: root + "/brew/bin/bluebox") == Data("theirs".utf8))
        let to = try t.install(to: root + "/tools/bin")
        #expect(target("/tools/bin/bluebox") == binary)
        #expect(to.notes.contains { $0.contains("/tools/bin is not on your PATH") })
        let gone = try t.remove(to: root + "/tools/bin")
        #expect(gone.contains(root + "/tools/bin/bluebox") && !gone.contains(root + "/brew/bin/bluebox"))
        #expect(FileManager.default.fileExists(atPath: root + "/brew/bin/bluebox"))
    }

    /// A link of someone else's (not into a Blue Box.app) is kept.
    @Test func othersLinksKept() throws {
        try mkdirs("/brew/bin")
        try FileManager.default.createSymbolicLink(atPath: root + "/brew/bin/bluebox", withDestinationPath: "/usr/bin/true")
        let t = installer(path: ["/brew/bin"])
        let report = try t.install()
        #expect(report.notes.contains { $0.contains("someone else's link") })
        #expect(target("/brew/bin/bluebox") == "/usr/bin/true")
        #expect(try !t.remove().contains(root + "/brew/bin/bluebox"))
    }
}
