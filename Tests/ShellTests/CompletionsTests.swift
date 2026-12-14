// bluebox's command table (CommandSpec.swift), the help and the completion
// scripts made from it (Completions.swift), for both systems: each made on
// every platform, so these run on macOS too.  scripts/linux/
// completions-check.sh loads the scripts in bash, zsh and fish.

import Foundation
import Testing
@testable import BlueBoxShell

@Suite struct CommandSpecs {
    /// The commands blueboxMain dispatches for people on each system.
    static func dispatched(linux: Bool) -> Set<String> {
        let both: Set = ["run", "pretranslate", "resume", "snapshots", "hibernate-diff", "fingerprint", "screensaver",
                         "import", "send", "quit-all", "apps", "set", "compat-matrix", "report", "chooser", "appletalk",
                         "ppd", "rsrc", "inspect", "exports", "themes", "fonts", "movie-speed", "install", "completions", "shell",
                         "extensions", "startup", "locations", "browser", "web", "airprint"]
        return linux ? both : both.union(["sdef", "export", "install-tools"])
    }

    /// The commands the help gives an entry ("  bluebox NAME ...").
    static func helpCommands(_ text: String) -> Set<String> {
        Set(text.split(separator: "\n").compactMap { line -> String? in
            guard line.hasPrefix("  bluebox ") else { return nil }
            return line.dropFirst(10).split(separator: " ").first.map(String.init)
        })
    }

    @Test(arguments: [false, true]) func tableHelpAndDispatchAgree(linux: Bool) {
        let names = Set(commandSpecs(linux: linux).map(\.name))
        #expect(names == Self.dispatched(linux: linux))
        #expect(Self.helpCommands(usageText(linux: linux)) == names)
    }

    /// Every option in the table is in the help (the help may say more, of
    /// options not for completing).
    @Test(arguments: [false, true]) func helpNamesEveryOption(linux: Bool) {
        let text = usageText(linux: linux)
        for c in commandSpecs(linux: linux) {
            for o in c.options { #expect(text.contains(o.name), "\(c.name) \(o.name) is not in the help") }
        }
    }

    /// set's settings: what applySetting takes, less macOS's own on Linux
    /// and Linux's own (placed-windows, for Wayland) on macOS, and every
    /// value listed accepted.
    @Test(arguments: [false, true]) func settingsAreSetsOwn(linux: Bool) throws {
        let names = settingSpecs(linux: linux).map(\.name)
        #expect(Set(names) == Set(settingNames).subtracting(linux ? ["camera"] : ["placed-windows"]))
        for (name, values) in settingSpecs(linux: linux) {
            for v in values where !v.hasSuffix(":") {
                var s = AppSettings()
                #expect(throws: Never.self, "\(name) \(v)") { try applySetting(name, v, to: &s, linux: linux) }
            }
        }
    }

    /// Linux refuses the settings only macOS's host can do, saying why, and
    /// leaves them out of set --list; "default" still unsets one a macOS
    /// home stored.  macOS takes them all.
    @Test func linuxRefusesMacOSsOwnSettings() {
        let macOnly = [("camera", "on"), ("appletalk", "bridge:eth0")]
        for (name, value) in macOnly {
            var s = AppSettings()
            do {
                try applySetting(name, value, to: &s, linux: true)
                Issue.record("\(name) \(value) taken on Linux")
            } catch {
                #expect(error.message.contains("macOS only"), "\(error.message)")
            }
            #expect(throws: Never.self) { try applySetting(name, value, to: &s, linux: false) }
            #expect(throws: Never.self) { try applySetting(name, "default", to: &s, linux: true) }
            #expect(settingRefusal(name, value, linux: false) == nil)
        }
        // What Linux has of the same settings.
        var s = AppSettings()
        for (name, value) in [("highlight", "#336699"), ("highlight", "host"), ("appletalk", "lan:eth0"), ("printer", "host:Office"),
                              ("printer", "airprint:Office"),
                              ("appearance", "platinum"), ("appearance", "native"), ("debugger", "stop"), ("scale", "2"),
                              ("scale", "1.5")] {
            #expect(throws: Never.self, "\(name) \(value)") { try applySetting(name, value, to: &s, linux: true) }
        }
        do { try applySetting("bogus", "1", to: &s, linux: true) } catch {
            #expect(!error.message.contains("camera") && error.message.contains("depth"))
        }
        let list = settingListText(linux: true)
        #expect(!list.contains("camera") && !list.contains("bridge:") && list.contains("airprint:NAME")
                && list.contains("scale 1|1.5|2|3|default"))
        #expect(list.contains("native|") && list.contains("\ndebugger menu|stop|off|default"))
        #expect(list.contains("\nhighlight host|VALUE|default\n") && list.hasPrefix("depth 1|2|4|8|16|32|default\n"))
        let mac = settingListText(linux: false)
        #expect(mac.contains("\ncamera on|off|default") && mac.contains("airprint:NAME") && mac.contains("highlight host|VALUE|default"))
        // A macOS home's stored ones, shown as not used on Linux.
        var stored = AppSettings()
        stored.camera = true
        stored.highlight = "host"
        stored.appletalk = "bridge:en0"
        let summary = stored.summary(linux: true)
        #expect(!summary.contains("camera") && summary.contains("highlight host,")
                && summary.contains("appletalk bridge:en0 (macOS only: not used here)"))
        #expect(AppSettings().summary(linux: true).contains("highlight default (host: the desktop's accent colour)"))
        #expect(stored.summary(linux: false).contains("camera on"))
    }
}

@Suite struct CompletionScripts {
    @Test(arguments: [false, true]) func scriptsNameEveryCommand(linux: Bool) throws {
        for shell in ["bash", "zsh", "fish"] {
            let script = try #require(completionScript(shell, linux: linux))
            for c in CommandSpecs.dispatched(linux: linux) { #expect(script.contains(c), "\(shell) lacks \(c)") }
            for s in settingSpecs(linux: linux) { #expect(script.contains(s.name), "\(shell) lacks set's \(s.name)") }
        }
        #expect(completionScript("tcsh", linux: linux) == nil)
    }

    @Test func linuxScriptsLeaveOutMacOS() throws {
        for shell in ["bash", "zsh", "fish"] {
            let script = try #require(completionScript(shell, linux: true))
            for name in ["sdef", "--background", "--camera", "avspeech", "bridge:"] {
                #expect(!script.contains(name), "\(shell) has \(name)")
            }
        }
    }

    /// The shells' own syntax checks, where the shell is here.
    @Test func shellsParseThem() throws {
        for (shell, flag) in [("bash", "-n"), ("zsh", "-n"), ("fish", "-n")] {
            guard let exe = ["/bin", "/usr/bin", "/opt/homebrew/bin", "/usr/local/bin"].map({ $0 + "/" + shell })
                .first(where: FileManager.default.isExecutableFile) else { continue }
            for linux in [false, true] {
                let file = NSTemporaryDirectory() + "bluebox-completion-\(UUID().uuidString).\(shell)"
                try #require(completionScript(shell, linux: linux)).write(toFile: file, atomically: true, encoding: .utf8)
                defer { try? FileManager.default.removeItem(atPath: file) }
                let p = Process()
                p.executableURL = URL(fileURLWithPath: exe)
                p.arguments = [flag, file]
                try p.run()
                p.waitUntilExit()
                #expect(p.terminationStatus == 0, "\(shell) -n refused the script")
            }
        }
    }

    /// The library's programs by name, from the sidecars' Finder types,
    /// and given again from the cache while no folder changed.
    @Test func libraryNamesFromSidecars() throws {
        let root = NSTemporaryDirectory() + "bluebox-names-\(UUID().uuidString)"
        defer { try? FileManager.default.removeItem(atPath: root) }
        try FileManager.default.createDirectory(atPath: root + "/System Folder", withIntermediateDirectories: true)
        try FileManager.default.createDirectory(atPath: root + "/Games", withIntermediateDirectories: true)
        func sidecar(_ path: String, _ type: String) throws {
            // AppleDouble: magic, version, filler, one entry (Finder info, 9) at 38.
            var b: [UInt8] = [0, 5, 0x16, 7, 0, 2, 0, 0] + [UInt8](repeating: 0, count: 16) + [0, 1]
            b += [0, 0, 0, 9, 0, 0, 0, 38, 0, 0, 0, 32] + Array(type.utf8) + Array("BBzz".utf8) + [UInt8](repeating: 0, count: 24)
            try Data(b).write(to: URL(fileURLWithPath: path))
        }
        try sidecar(root + "/Games/._Space Game", "APPL")
        try sidecar(root + "/Games/._Read Me", "TEXT")
        try sidecar(root + "/System Folder/._Finder", "APPL")
        try sidecar(root + "/._Copland", "thme")
        let cache = root + "-cache"
        defer { try? FileManager.default.removeItem(atPath: cache) }
        #expect(libraryNames(roots: [root], types: ["APPL"], cache: cache) == ["Space Game"])
        #expect(libraryNames(roots: [root], types: ["thme"]) == ["Copland"])
        try FileManager.default.removeItem(atPath: root + "/Games/._Space Game")
        try sidecar(root + "/Games/._Space Game 2", "APPL")
        #expect(libraryNames(roots: [root], types: ["APPL"], cache: cache) == ["Space Game 2"])
    }
}
