// The shell's model, shared by macOS's SwiftUI shell and Linux's GTK one
// (ShellLibrary.swift, SettingsFields.swift): the sidebar's tree and search,
// the settings form's fields and what they write, Settings.json.  It is
// plain data, so these run on both platforms.

import BlueBoxHost
import Foundation
import Testing
@testable import BlueBoxShell

@Suite struct ShellSidebar {
    private func app(_ folder: String, _ name: String, place: String = "Library") -> ShellApp {
        ShellApp(path: "/lib/\(folder)/\(name)", place: place, folder: folder, architecture: "68k", creator: 0)
    }

    @Test func aFolderOfOneApplicationIsThatApplication() {
        let nodes = shellTree([app("SimpleText ƒ", "SimpleText")])
        #expect(nodes.count == 1)
        #expect(nodes[0].app?.name == "SimpleText")
    }

    @Test func foldersOfOneFolderJoinAndFoldersComeFirst() {
        let apps = [app("Journeyman.toast_.zip/Journeyman", "Journeyman"), app("Journeyman.toast_.zip/Journeyman", "Installer"),
                    app("", "Zed"), app("Games", "Alpha"), app("Games", "Beta")]
        let nodes = shellTree(apps)
        #expect(nodes.map(\.name) == ["Games", "Journeyman.toast_.zip/Journeyman", "Zed"])
        #expect(nodes[1].children?.map(\.name) == ["Installer", "Journeyman"])
        #expect(nodes[1].folder == "Journeyman.toast_.zip")
        #expect(Set(nodes[0].paths) == ["/lib/Games/Alpha", "/lib/Games/Beta"])
    }

    @Test func searchFindsEveryWordInFolderAndName() {
        let apps = [app("Games", "Alpha"), app("Tools", "Café Writer"), app("Games", "Beta")]
        #expect(shellSearch(apps, "").count == 3)
        #expect(shellSearch(apps, "games bet").map(\.name) == ["Beta"])
        #expect(shellSearch(apps, "cafe").map(\.name) == ["Café Writer"])
        #expect(shellSearch(apps, "nothing").isEmpty)
    }

    @Test func placesAreTheLibraryThenTheDisk() {
        let apps = [app("", "Disk App", place: "Macintosh HD"), app("", "Lib App")]
        #expect(ShellContents.places(apps, query: "").map(\.place) == ["Library", "Macintosh HD"])
        #expect(ShellContents.places(apps, query: "disk").map(\.place) == ["Macintosh HD"])
    }

    @Test func systemItemsSayWhatTheyAre() {
        let cdev = SystemItem(path: "/sf/Control Panels/Sound", folder: "Control Panels", type: "cdev", creator: "soun",
                              architecture: "68k")
        #expect(cdev.kind == "control panel")
        #expect(!cdev.isApplication)
        #expect(SystemItem(path: "/x", folder: "", type: "APPL", creator: "", architecture: "").isApplication)
    }
}

@Suite struct ShellSettingsForm {
    private func form(isDefault: Bool = false, fallback: AppSettings = AppSettings(), printers: [String] = [],
                      linux: Bool = false) -> SettingsFormModel {
        SettingsFormModel(themes: ["Gizmo"], printers: printers, isDefault: isDefault, fallback: fallback,
                          interfaces: [NetworkInterface(name: "eth0", address: "10.0.0.2")], serialDevices: ["/dev/ttyS0"],
                          userName: "Pat", linux: linux)
    }

    /// Linux's form (the GTK shell's) has none of macOS's own: no window
    /// frames, no bridged EtherTalk (scale 1.5 it has); a macOS home's stored
    /// value is shown as not used.  The highlight colour's host is the
    /// desktop's accent colour there.
    @Test func linuxsFormLeavesOutMacOSsOwn() {
        let f = form(linux: true)
        #expect(choices(field("scale", f)).map(\.value) == [nil, "1.0", "1.5", "2.0", "3.0"])
        #expect(choices(field("appearance", f)).contains { $0.value == "native" })
        // Rootless by default, as on macOS: the desktop's frames.
        #expect(choices(field("appearance", f)).first?.label == "Default (\(hostFramesName.lowercased()))")
        var whole = AppSettings()
        whole.display = "screen"
        #expect(choices(field("appearance", f, whole)).first?.label == "Default (black and white)")
        #expect(choices(field("display", f)).first?.label == "Default (rootless, or the whole screen when wanted)")
        #expect(choices(field("highlight", f)).map(\.value) == [nil, "host", "custom"])
        #expect(choices(field("highlight", f)).map(\.label)
            == ["Default (the desktop's accent colour)", "The desktop's accent colour", "Custom"])
        #expect(field("highlight", f)?.help?.contains("accent colour") == true)
        #expect(!choices(field("appletalk", f)).contains { $0.value?.hasPrefix("bridge:") == true })
        #expect(choices(field("appletalk", form(linux: false))).contains { $0.value == "bridge:eth0" })
        var stored = AppSettings()
        stored.highlight = "host"
        stored.appletalk = "bridge:en0"
        stored.scale = 1.5
        #expect(field("highlight", f, stored)?.selected(stored).map { choices(field("highlight", f, stored))[$0].label }
            == "The desktop's accent colour")
        for id in ["appletalk"] {
            let c = choices(field(id, f, stored))
            let shown = field(id, f, stored)?.selected(stored).map { c[$0].label } ?? ""
            #expect(shown.contains("macOS only: not used here"), "\(id): \(shown)")
        }
        let scales = choices(field("scale", f, stored))
        #expect(field("scale", f, stored)?.selected(stored).map { scales[$0].label } == "1.5×")
    }

    private func field(_ id: String, _ f: SettingsFormModel, _ s: AppSettings = AppSettings()) -> SettingField? {
        f.sections(s).flatMap(\.fields).first { $0.id == id }
    }

    private func choices(_ field: SettingField?) -> [SettingChoice] {
        guard case .choice(let c)? = field?.control else { return [] }
        return c
    }

    @Test func theSectionsAreMacOSs() {
        #expect(form().sections(AppSettings()).map(\.title)
            == ["Display", "Machine", "Folders and extensions", "Network and ports", "Printing", "Speech", "Internet", "Proxies"])
        #expect(form().sections(AppSettings())[6].footer?.hasPrefix("Internet Config's preferences") == true)
    }

    @Test func theFirstChoiceInheritsAndSaysWhat() {
        let f = form(fallback: { var s = AppSettings(); s.depth = 8; return s }())
        let depth = choices(field("depth", f))
        #expect(depth.first == SettingChoice(label: "Default (256 colours)", value: nil))
        #expect(depth.map(\.value) == [nil, "1", "2", "4", "8", "16", "32"])
        #expect(choices(field("depth", form(isDefault: true))).first?.label == "Built-in (millions of colours)")
        #expect(choices(field("scale", f)).map(\.label) == ["Default (1×)", "1×", "1.5×", "2×", "3×"])
        #expect(choices(field("appearance", f)).last?.label == "Theme: Gizmo")
        #if !os(Linux)
        #expect(choices(field("appearance", f))[2].label == "macOS window frames")
        #expect(choices(field("highlight", f)).map(\.label)
            == ["Default (macOS's selection colour)", "macOS's selection colour", "Custom"])
        #endif
    }

    @Test func aKnownProgramsValueIsNamed() {
        let row = CompatRow(program: "Test Game", option: "depth", value: "8", why: "it says so")
        var f = SettingsFormModel(themes: [], printers: [], isDefault: false, fallback: { var s = AppSettings(); s.depth = 8; return s }(),
                                  known: ["depth": row], interfaces: [], serialDevices: [], userName: "Pat")
        #expect(choices(field("depth", f)).first?.label == "Default (256 colours, known for Test Game)")
        f = SettingsFormModel(themes: [], printers: [], isDefault: false, fallback: AppSettings(), known: ["timing": row],
                              interfaces: [], serialDevices: [], userName: "Pat")
        #expect(field("timing", f)?.label == "Accurate timing (known for Test Game)")
    }

    /// Every picker's every choice, chosen, is what it then shows.
    @Test func everyChoiceIsWhatItSets() {
        let f = form(printers: ["Office_Laser"])
        var start = AppSettings()
        start.printFolder = "/tmp/pdfs" // so printing to PDF needs no folder asked for
        for section in f.sections(start) {
            for field in section.fields {
                guard case .choice(let all) = field.control else { continue }
                for c in all {
                    var s = start
                    if field.asksFolder(s, c.value) { continue }
                    field.set(&s, c.value)
                    #expect(field.get(s) == c.value, "\(field.id): \(c.label)")
                }
            }
        }
    }

    @Test func theFieldsWriteAppSettings() throws {
        let f = form()
        var s = AppSettings()
        try #require(field("depth", f)).set(&s, "8")
        try #require(field("scale", f)).set(&s, "1.5")
        try #require(field("jit", f)).set(&s, "false")
        try #require(field("timing", f)).set(&s, "on")
        try #require(field("userName", f)).set(&s, String(repeating: "x", count: 40))
        try #require(field("internet.Email address", f)).set(&s, "  pat@example.com ")
        try #require(field("speechVoices", f)).set(&s, " Victoria=female2;Fred=English (America)+klatt ")
        #expect(s.depth == 8 && s.scale == 1.5 && s.jit == false && s.timing == "accurate")
        #expect(s.userName?.count == 31)
        #expect(s.internet?.email == "pat@example.com")
        #expect(s.speechVoices == "Victoria=female2;Fred=English (America)+klatt")
        #expect(field("speechVoices", f, s)?.get(s) == "Victoria=female2;Fred=English (America)+klatt")
        // Empty again: unset, inherited.
        try #require(field("speechVoices", f)).set(&s, "")
        #expect(s.speechVoices == nil)
        // Off again, as it inherits: unset.
        try #require(field("timing", f)).set(&s, nil)
        #expect(s.timing == nil)
        try #require(field("internet.Email address", f)).set(&s, "")
        #expect(s.internet == nil)
    }

    @Test func aProxyIsCheckedAsHostPort() throws {
        let f = form()
        let proxy = try #require(field("internet.Web proxy (HTTP)", f))
        var s = AppSettings()
        proxy.set(&s, "proxy.example.com:8080")
        #expect(proxy.valid?(s) == true)
        proxy.set(&s, "not a proxy")
        #expect(proxy.valid?(s) == false)
        proxy.set(&s, "none")
        #expect(proxy.valid?(s) == true)
    }

    @Test func fieldsComeWithWhatTheyNeed() throws {
        let f = form()
        var s = AppSettings()
        #expect(field("router", f, s) == nil)
        try #require(field("appletalk", f, s)).set(&s, "router:")
        #expect(field("router", f, s) != nil)
        try #require(field("router", f, s)).set(&s, " hub.example.net ")
        #expect(s.appletalk == "router:hub.example.net")
        #expect(choices(field("appletalk", f, AppSettings())).contains { $0.value == "lan:eth0" })

        #expect(field("modemPort.value", f, s) == nil)
        try #require(field("modemPort", f, s)).set(&s, "tcp")
        #expect(s.modemPort == "tcp:localhost:23")
        try #require(field("modemPort.value", f, s)).set(&s, "bbs.example.com:23")
        #expect(s.modemPort == "tcp:bbs.example.com:23")
        try #require(field("printerPort", f, s)).set(&s, "device")
        #expect(s.printerPort == "/dev/ttyS0")

        try #require(field("highlight", f, s)).set(&s, "custom")
        #expect(s.highlight == "#CCCCFF")
        #expect(field("highlightColour", f, s)?.get(s) == "#CCCCFF")
    }

    @Test func printingToPDFAsksForAFolderFirst() throws {
        let f = form()
        var s = AppSettings()
        let printer = try #require(field("printer", f, s))
        #expect(printer.asksFolder(s, "pdf"))
        #expect(!printer.asksFolder(s, "panel"))
        f.folderChosen("/tmp/out", &s)
        #expect(s.printer == "pdf" && s.printFolder == "/tmp/out")
        #expect(field("printFolder", f, s) != nil)
        try #require(field("printer", f, s)).set(&s, nil)
        #expect(s.printer == nil && s.printFolder == nil)
    }
}

@Suite struct ShellSettingsFile {
    @Test func storedSettingsGoToSettingsJSON() throws {
        let library = NSTemporaryDirectory() + "bluebox-shell-settings-\(UUID().uuidString)"
        defer { try? FileManager.default.removeItem(atPath: library) }
        var all: [String: AppSettings] = [:]
        var s = AppSettings()
        s.depth = 8
        // A speech-voices mapping, set as the command does, round-trips too.
        try applySetting("speech-voices", "Victoria=female2;Fred=English (America)+klatt", to: &s)
        #expect(s.speechVoices == "Victoria=female2;Fred=English (America)+klatt")
        storeSettings(s, key: "SimpleText", in: &all, library: library)
        storeSettings(AppSettings(), key: defaultSettingsKey, in: &all, library: library)
        #expect(loadSettings(library)["SimpleText"]?.depth == 8)
        #expect(loadSettings(library)["SimpleText"]?.speechVoices == "Victoria=female2;Fred=English (America)+klatt")
        #expect(loadSettings(library)[defaultSettingsKey] == nil)
        let text = try String(contentsOfFile: settingsPath(library), encoding: .utf8)
        #expect(text.contains("\"depth\" : 8"))
        #expect(s.summary.contains("speech-voices \"Victoria=female2;Fred=English (America)+klatt\""))
        try applySetting("speech-voices", "default", to: &s)
        #expect(s.speechVoices == nil)
        storeSettings(AppSettings(), key: "SimpleText", in: &all, library: library)
        #expect(loadSettings(library).isEmpty)
    }

    @Test func anImportThatFailsSaysWhy() {
        let r = shellImport("/nonexistent/Nothing.sit", library: NSTemporaryDirectory() + "bluebox-shell-import-\(UUID().uuidString)")
        #expect(r.entry == nil)
        #expect(r.error != nil)
        #expect(r.message.hasPrefix("Could not import Nothing.sit: "))
    }
}

/// Rootless, the whole screen from the start, or the screen in a window,
/// from the display setting and the run's options: the same on macOS and
/// Linux, where the default had been the screen in a window whatever the
/// setting said.
@Suite struct DisplayModeChoice {
    func start(given: Bool = false, window: Bool = false, display: String? = nil, finder: Bool = false,
               known: Bool = false, resumed: String? = nil) -> DisplayStart {
        displayStart(rootlessGiven: given, screenWindowGiven: window, display: display, finder: finder,
                     knownScreen: known, resumed: resumed)
    }
    func rootless(given: Bool = false, window: Bool = false, display: String? = nil, finder: Bool = false,
                  known: Bool = false, resumedWhole: Bool = false) -> Bool {
        start(given: given, window: window, display: display, finder: finder, known: known,
              resumed: resumedWhole ? "screen" : nil) != .screenWindow
    }

    @Test func theDefaultIsRootless() {
        #expect(start() == .rootless)
        #expect(start(display: "rootless") == .rootless)
        #expect(start(display: "screen") == .screenWindow)
    }

    @Test func theScreenInAWindowWhenAskedOrNeeded() {
        #expect(!rootless(window: true))                  // --screen-window, --screen WxH
        #expect(!rootless(known: true))                   // a game known to need a 640x480 screen
        #expect(!rootless(finder: true))                  // the Finder draws the desktop
        #expect(rootless(display: "rootless", finder: true))
        #expect(!rootless(resumedWhole: true))            // resumed as it was shown
        #expect(rootless(display: "rootless", resumedWhole: true))
        #expect(rootless(given: true, window: true, display: "screen", finder: true, resumedWhole: true))
    }

    /// display whole: the rootless host on the whole screen from the start,
    /// as a program that went there by itself was shown.
    @Test func theWholeScreenFromTheStart() {
        #expect(start(display: "whole") == .whole)
        #expect(start(display: "whole", known: true) == .whole)      // its period screen, scaled on the whole screen
        #expect(start(display: "whole", finder: true) == .whole)
        #expect(start(display: "whole", resumed: "rootless") == .whole)
        #expect(start(given: true, display: "whole") == .rootless)   // --rootless
        #expect(start(window: true, display: "whole") == .screenWindow) // --screen-window
    }

    /// A snapshot made on the whole screen resumes there when nothing is
    /// set; a setting says otherwise.
    @Test func resumedAsItWasShown() {
        #expect(start(resumed: "whole") == .whole)
        #expect(start(resumed: "screen") == .screenWindow)
        #expect(start(resumed: "rootless") == .rootless)
        #expect(start(resumed: "background") == .rootless)
        #expect(start(display: "rootless", resumed: "whole") == .rootless)
        #expect(start(display: "screen", resumed: "whole") == .screenWindow)
    }

    /// A program that goes to the whole screen by itself is remembered as
    /// display whole (where it opens next time), not display screen, the
    /// screen in a window it was never shown in; a setting of its own stays.
    @Test func theWholeScreenRemembered() {
        let remembered = rememberingWholeScreen(AppSettings())
        #expect(remembered?.display == "whole")
        #expect(start(display: remembered?.display) == .whole)
        var depth = AppSettings()
        depth.depth = 8
        #expect(rememberingWholeScreen(depth)?.depth == 8)
        for own in ["rootless", "screen", "whole"] {
            var s = AppSettings()
            s.display = own
            #expect(rememberingWholeScreen(s) == nil)
        }
    }

    /// bluebox set takes whole; the settings page offers it.
    @Test func wholeIsASetting() throws {
        var s = AppSettings()
        try applySetting("display", "whole", to: &s)
        #expect(s.display == "whole")
        #expect(SettingsFormModel.displayName("whole") == "The whole screen")
    }
}

/// What the shell says when a run it launched ends badly (Linux's shell
/// passes on the run's standard error and keeps its last words): the
/// reason in words, not only "status 1".
@Suite struct RunEnds {
    private func output(_ chunks: [String]) -> RunOutput {
        let o = RunOutput()
        for c in chunks { o.take(Data(c.utf8)) }
        return o
    }

    @Test func aNormalEndSaysNothing() {
        #expect(runEndedMessage("Finder", status: 0, signalled: false, reason: "stopped: anything") == nil)
    }

    @Test func aStopIsSaidInWords() {
        let o = output(["rsrc: 'CODE' 3: corrupt compressed resource ('dcmp' 0)\nsto", "pped: LoadSeg: cannot load CODE 3\n",
                        "(bluebox:79): Gtk-WARNING **: 06:49:17.369: Unable to acquire session bus\n"])
        #expect(o.reason == "stopped: LoadSeg: cannot load CODE 3")
        #expect(runEndedMessage("Finder", status: 1, signalled: false, reason: o.reason)
            == "Finder stopped: LoadSeg: cannot load CODE 3")
    }

    @Test func aFailureIsSaidInWords() {
        let o = output(["sound: no PipeWire server to connect to; the run is silent\n", "bluebox: could not set up guest memory\n",
                        "libEGL warning: DRI3 error\n"])
        #expect(runEndedMessage("Finder", status: 1, signalled: false, reason: o.reason)
            == "Finder could not run: could not set up guest memory")
        // Anything else it said last, when nothing says why.
        let other = output(["something went wrong\n"])
        #expect(runEndedMessage("Tristan", status: 2, signalled: false, reason: other.reason) == "Tristan could not run: something went wrong")
    }

    @Test func silenceOrASignalIsTheStatus() {
        #expect(runEndedMessage("Finder", status: 1, signalled: false, reason: nil) == "Finder ended with status 1")
        #expect(runEndedMessage("Finder", status: 1, signalled: false, reason: output(["libEGL warning: x\n"]).reason)
            == "Finder ended with status 1")
        #expect(runEndedMessage("Finder", status: 11, signalled: true, reason: nil) == "Finder crashed (signal 11)")
    }
}

/// The highlight colour's host setting from a host's accent colour (the
/// desktop's on Linux): the accent as it is, the highlight a light tint of
/// it as macOS makes its selection colour.
@Suite struct HostAccent {
    @Test func theHighlightIsALightTint() {
        // macOS's blue accent, #007AFF, and its selection colour, #B3D7FF.
        let c = hostAccentColors(0, 122 / 255.0, 1)
        #expect(c.accent == (0, 0x7A7A, 0xFFFF))
        #expect(c.hilite.0 >> 8 == 0xB3 && c.hilite.1 >> 8 == 0xD7 && c.hilite.2 == 0xFFFF)
        let white = hostAccentColors(1, 1, 1), black = hostAccentColors(0, 0, 0)
        #expect(white.hilite == (0xFFFF, 0xFFFF, 0xFFFF))
        #expect(black.hilite.0 == 45875 && black.accent == (0, 0, 0))
        // Out of range clamps.
        #expect(hostAccentColors(2, -1, 0.5).accent == (0xFFFF, 0, 32768))
    }
}
