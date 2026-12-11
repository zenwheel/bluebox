// bluebox's help (usageText in Commands.swift), macOS's and Linux's: each
// names the commands its build dispatches, and Linux's none built only
// on macOS.  Both texts are made on every platform, so these run on
// macOS too.

import Testing
@testable import BlueBoxShell

@Suite struct Usage {
    /// The commands blueboxMain dispatches on both systems.
    static let everywhere = ["run", "pretranslate", "resume", "snapshots", "hibernate-diff", "fingerprint",
                             "screensaver", "import", "send", "quit-all", "apps", "set", "compat-matrix", "report",
                             "chooser", "appletalk", "ppd", "rsrc", "inspect", "exports", "themes", "fonts",
                             "movie-speed", "install", "shell", "extensions", "startup", "locations"]
    /// Those built only with AppKit, and AirPrint (Bonjour) and bridged
    /// AppleTalk, which Linux builds but cannot do.  (The library's and
    /// fonts' folders are this host's, so macOS's paths when run there.)
    static let macOnly = ["bluebox browser", "bluebox export ", "bluebox sdef", "bluebox airprint",
                          "make-iconset", "--background", "--standalone", "--screen-window", "--camera", "--script",
                          "bridge:IF", "airprint:", "avspeech", "appearance native", "native (macOS", "Dock",
                          "macOS", "~/Library", "Application Support/Blue Box/Hibernated"]

    @Test func linuxNamesNoMacOnlyCommand() {
        let text = usageText(linux: true)
        for name in Self.macOnly { #expect(!text.contains(name), "Linux's help names \(name)") }
    }

    @Test func eachNamesItsCommands() {
        for linux in [false, true] {
            let text = usageText(linux: linux)
            for command in Self.everywhere {
                #expect(text.contains("bluebox \(command)"), "\(linux ? "Linux" : "macOS")'s help lacks \(command)")
            }
        }
        let mac = usageText(linux: false)
        for command in ["browser", "export", "sdef", "airprint"] { #expect(mac.contains("bluebox \(command)")) }
        #expect(!mac.contains("On Linux:"))
    }

    /// Linux's install is the desktop launcher, its options as installCommand takes them.
    @Test func linuxInstallIsTheLauncher() {
        let text = usageText(linux: true)
        #expect(text.contains("bluebox install --remove <app-or-name> [--to folder]"))
        #expect(text.contains("local.bluebox.<name>.desktop"))
        #expect(!text.contains("bundle"))
        #expect(text.contains("bluebox install --shell [--remove]"))
    }
}
