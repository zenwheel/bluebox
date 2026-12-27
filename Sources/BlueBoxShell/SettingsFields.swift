// The shells' settings form as data: its sections, and in each its fields
// (a picker, a switch, a text field, a colour, a folder), each with its
// label, its help, its choices and how it reads and writes one field of
// AppSettings.  macOS's SettingsForm (Shell.swift, SwiftUI) and Linux's
// (ShellGTK.swift, GTK 4) both draw this, so a new option is a field in
// AppSettings and a field here.
//
// The fields depend on the settings they show (the router hub's text field
// is there only for a router; a port's value, only for the kinds that have
// one), so the form is asked for its sections each time it is drawn.

import Foundation
import BlueBoxHost

/// One choice of a picker: what it says, and the value it sets (nil leaves
/// the setting unset, inherited).
struct SettingChoice: Hashable {
    let label: String
    let value: String?
}

enum SettingControl {
    /// A picker of these choices.
    case choice([SettingChoice])
    /// On ("on") or off (nil).
    case toggle
    /// A line of text; the prompt is shown while it is empty.
    case text(prompt: String?)
    /// A colour, "#RRGGBB".
    case color
    /// A button that asks for a folder (SettingsFormModel.folderChosen).
    case folder(button: String)
}

struct SettingField: Identifiable {
    let id: String
    let label: String
    var help: String?
    let control: SettingControl
    /// The value the control shows: a choice's value, a toggle's "on" or
    /// nil, a text field's text.
    let get: (AppSettings) -> String?
    let set: (inout AppSettings, String?) -> Void
    /// A text field whose text is checked: shown red when this is false.
    var valid: ((AppSettings) -> Bool)?
    /// A choice that first wants a folder (printing to PDF without one):
    /// the form asks for it, and gives it to SettingsFormModel.folderChosen.
    var asksFolder: (AppSettings, String?) -> Bool = { _, _ in false }

    /// The index of the choice the settings have, if a picker.
    func selected(_ s: AppSettings) -> Int? {
        guard case .choice(let choices) = control else { return nil }
        let v = get(s)
        return choices.firstIndex { $0.value == v }
    }
}

struct SettingSection: Identifiable {
    let title: String
    var footer: String?
    let fields: [SettingField]
    var id: String { title }
}

/// The host's words for what it draws: macOS's own, or on Linux the desktop's.
#if os(Linux)
let hostFramesName = "Desktop window frames"
#else
let hostFramesName = "macOS window frames"
#endif

/// The settings form for the defaults or for one application: its sections
/// for the settings it shows.  "Default" (or for the defaults "Built-in")
/// leaves a setting unset, taken from the defaults or the built-in value.
struct SettingsFormModel {
    let themes: [String]
    /// The host's printers (by queue name).
    let printers: [String]
    let isDefault: Bool
    /// What an unset setting comes to: the defaults' values (for an
    /// application), or nothing (the built-in values, for the defaults).
    let fallback: AppSettings
    /// The compatibility matrix's values among the inherited ones, by
    /// option: the pickers say so.
    var known: [String: CompatRow] = [:]
    var interfaces: [NetworkInterface] = NetworkInterface.all()
    var serialDevices: [String] = hostSerialDevices()
    var userName: String = hostFullUserName()
    /// Linux's form: the settings only macOS's host can do (its window
    /// frames, its selection colour, scale 1.5, bridged EtherTalk) left
    /// out, as `bluebox set` refuses them there (settingRefusal).
    var linux: Bool = linuxBuild

    var inherit: String { isDefault ? "Built-in" : "Default" }

    /// ", known for Prince of Persia" after an inherited value the matrix gave.
    private func knownNote(_ option: String) -> String {
        known[option].map { ", known for \($0.program)" } ?? ""
    }

    /// A folder chosen for printing to PDF.
    func folderChosen(_ path: String, _ s: inout AppSettings) {
        s.printFolder = path
        s.printer = "pdf"
    }

    func sections(_ settings: AppSettings) -> [SettingSection] {
        [SettingSection(title: "Display", fields: display(settings)),
         SettingSection(title: "Machine", fields: machine(settings)),
         SettingSection(title: "Folders and extensions",
                        footer: "Granted folders are host folders the classic Mac may see and change, each a disk of its own "
                            + "on its desktop and in its Open and Save dialogs; elsewhere the host stays out of sight. "
                            + "Extensions load their startup code (INITs) as the program starts: names in the System "
                            + "Folder's Extensions folder, which the System Folder page lists.",
                        fields: files(settings)),
         SettingSection(title: "Network and ports", fields: network(settings)),
         SettingSection(title: "Printing", fields: printing(settings)),
         SettingSection(title: "Speech", fields: speech(settings)),
         SettingSection(title: "Internet", footer: "Internet Config's preferences: programs that use Internet Config "
                            + "(Internet Explorer, Netscape 4, Fetch, mail and news readers) read them instead of asking. "
                            + "Programs that keep their own settings still use those.",
                        fields: [
                            internetField("Real name", \.realName),
                            internetField("Email address", \.email, example: "you@example.com"),
                            internetField("Organization", \.organization),
                            internetField("Mail account", \.mailAccount, example: "user@pop.example.com"),
                            internetField("Outgoing mail (SMTP)", \.smtpHost, example: "smtp.example.com"),
                            internetField("News server (NNTP)", \.newsHost, example: "news.example.com"),
                            internetField("Home page", \.homePage, example: "http://…"),
                            internetField("Search page", \.searchPage, example: "http://…"),
                        ]),
         SettingSection(title: "Proxies", fields: [
             internetField("Web proxy (HTTP)", \.httpProxy, example: "host:port", proxy: true),
             internetField("FTP proxy", \.ftpProxy, example: "host:port", proxy: true),
             internetField("Gopher proxy", \.gopherProxy, example: "host:port", proxy: true),
             internetField("SOCKS server", \.socks, example: "host:1080", proxy: true),
             internetField("No proxy for", \.noProxy, example: "local.lan, example.com"),
             SettingField(id: "passiveFTP", label: "Passive FTP", control: .choice([
                 SettingChoice(label: "\(inherit) (\(fallback.internet?.passiveFTP.map { $0 ? "on" : "off" } ?? "the program's choice"))",
                               value: nil),
                 SettingChoice(label: "On", value: "true"),
                 SettingChoice(label: "Off", value: "false"),
             ]), get: { $0.internet?.passiveFTP.map { String($0) } }, set: { s, v in
                 var i = s.internet ?? InternetSettings()
                 i.passiveFTP = v.flatMap(Bool.init)
                 s.internet = i.isEmpty ? nil : i
             }),
         ])]
    }

    // MARK: Display

    private func display(_ settings: AppSettings) -> [SettingField] {
        var out = [
            SettingField(id: "scale", label: "Scale", control: .choice(
                [SettingChoice(label: "\(inherit) (\(Self.scaleName(fallback.scale ?? 1)))", value: nil)]
                    + [1.0, 1.5, 2.0, 3.0].map { SettingChoice(label: Self.scaleName($0), value: String($0)) }),
                get: { $0.scale.map { String($0) } }, set: { $0.scale = $1.flatMap(Double.init) }),
            SettingField(id: "depth", label: "Screen depth", control: .choice(
                [SettingChoice(label: "\(inherit) (\(Self.depthName(fallback.depth ?? 32).lowercased())\(knownNote("depth")))",
                               value: nil)]
                    + [1, 2, 4, 8, 16, 32].map { SettingChoice(label: Self.depthName($0), value: String($0)) }),
                get: { $0.depth.map { String($0) } }, set: { $0.depth = $1.flatMap { Int($0) } }),
            SettingField(id: "appearance", label: "Appearance", control: .choice(
                [SettingChoice(label: "\(inherit) (\(Self.appearanceName(fallback.appearance ?? (["screen", "whole"].contains(settings.display ?? fallback.display) ? "bw" : "native")).lowercased()))",
                               value: nil),
                 SettingChoice(label: "Black and white", value: "bw")]
                    + [SettingChoice(label: hostFramesName, value: "native")]
                    + [SettingChoice(label: "Platinum", value: "platinum")]
                    + themes.map { SettingChoice(label: "Theme: \($0)", value: $0) }),
                get: { $0.appearance }, set: { $0.appearance = $1 }),
            SettingField(id: "display", label: "Display",
                         help: "Rootless: each classic window is a window of its own. The whole screen: the Mac's screen "
                             + "over the whole display, under \(linux ? "a menu bar of the program's menus" : "the menu bar"), "
                             + "for programs that draw on the screen outside their windows (games, mostly). In a window: the "
                             + "Mac's screen with its own menu bar in one window. By default a program is rootless until it "
                             + "shows it wants the whole screen, which then becomes its setting, so it opens there next time.",
                         control: .choice([
                             SettingChoice(label: "\(inherit) (\(Self.displayName(fallback.display).lowercased()))", value: nil),
                             SettingChoice(label: Self.displayName("rootless"), value: "rootless"),
                             SettingChoice(label: Self.displayName("whole"), value: "whole"),
                             SettingChoice(label: Self.displayName("screen"), value: "screen"),
                         ]), get: { $0.display }, set: { $0.display = $1 }),
            SettingField(id: "screen", label: "Screen size",
                         help: "The Mac screen's size. A period size (what classic games were written for) is drawn far faster "
                             + "on a large display: rootless, the windows are placed under the menu bar as usual; when the "
                             + "program takes the whole screen it is scaled up to fit the display. "
                             + (linux ? "By default 1024×768."
                                 : "By default the display's size, and 1024×768 once a program first takes the whole screen."),
                         control: .choice(
                             [SettingChoice(label: "\(inherit) (\(fallback.screen == nil && linux ? "1024×768" : Self.screenName(fallback.screen))\(knownNote("screen")))", value: nil),
                              SettingChoice(label: Self.screenName("display"), value: "display")]
                                 + Self.screenSizes(including: settings.screen).map { SettingChoice(label: Self.screenName($0), value: $0) }),
                         get: { $0.screen }, set: { $0.screen = $1 }),
            // The highlight colour: the host's (macOS's selection colour, the
            // desktop's accent colour on Linux), or one of your own.
            SettingField(id: "highlight", label: "Highlight colour",
                         help: linux ? "The desktop's accent colour (GNOME's Appearance settings, through the settings "
                             + "portal), lightened as a selection is, and followed as it changes; Mac OS's own lavender "
                             + "where the desktop has none." : nil,
                         control: .choice(
                [SettingChoice(label: "\(inherit) (\(Self.highlightName(fallback.highlight ?? "host", linux: linux)))", value: nil),
                 SettingChoice(label: Self.hostHighlight(linux: linux), value: "host"),
                 SettingChoice(label: "Custom", value: "custom")]
            ), get: { s in s.highlight.map { $0 == "host" ? "host" : "custom" } }, set: { s, v in
                switch v {
                case nil: s.highlight = nil
                case "host"?: s.highlight = "host"
                default: if s.highlight == nil || s.highlight == "host" { s.highlight = "#CCCCFF" }
                }
            }),
        ]
        if let h = settings.highlight, h != "host" {
            out.append(SettingField(id: "highlightColour", label: "Custom colour", control: .color,
                                    get: { $0.highlight }, set: { $0.highlight = $1 }))
        }
        if linux {
            // Wayland can't put a rootless program's windows where it gives them.
            let shown = fallback.placedWindows.map { $0 == "screen" ? "the whole screen" : "rootless" }
                ?? "the whole screen once two show"
            out.append(SettingField(id: "placedWindows", label: "Windows placed together",
                                    help: "On Wayland, rootless: a program whose windows belong together at the places "
                                        + "it gives them (several without title bars, as a game's field and score boxes) "
                                        + "is shown on the whole screen, as Wayland can't keep them where the program "
                                        + "put them. By default it goes there when the second such window shows.",
                                    control: .choice([
                                        SettingChoice(label: "\(inherit) (\(shown)\(knownNote("placed-windows")))", value: nil),
                                        SettingChoice(label: "The whole screen from the start", value: "screen"),
                                        SettingChoice(label: "Rootless", value: "rootless"),
                                    ]), get: { $0.placedWindows }, set: { $0.placedWindows = $1 }))
        }
        return out
    }

    // MARK: Machine

    private func machine(_ settings: AppSettings) -> [SettingField] {
        let cpuInherited = known["machine"].map { "as a Mac \($0.value == "se" ? "SE" : "Plus"), known for \($0.program)" }
            ?? fallback.cpu.map(Self.cpuName).map { $0 + knownNote("cpu") } ?? "PowerPC for fat applications, else 68040"
        let timingKnown = settings.timing == nil ? known["timing"].map { " (known for \($0.program))" } ?? "" : ""
        let fallback = fallback
        return [
            SettingField(id: "cpu", label: "Processor", control: .choice(
                [SettingChoice(label: "\(inherit) (\(cpuInherited))", value: nil)]
                    + [68040, 68030, 68020, 68000, powerPCSetting].map { SettingChoice(label: Self.cpuName($0), value: String($0)) }),
                get: { $0.cpu.map { String($0) } }, set: { $0.cpu = $1.flatMap { Int($0) } }),
            SettingField(id: "powerpc", label: "PowerPC",
                         help: "The processor PowerPC code runs on: a G4, with the AltiVec vector unit programs check for "
                             + "and take their fast paths with, or a G3 without it, for a program whose G4 path misbehaves.",
                         control: .choice([
                             SettingChoice(label: "\(inherit) (\(Self.powerPCName(fallback.powerpc ?? powerPCDefault)))", value: nil),
                             SettingChoice(label: Self.powerPCName("g4"), value: "g4"),
                             SettingChoice(label: Self.powerPCName("g3"), value: "g3"),
                         ]), get: { $0.powerpc }, set: { $0.powerpc = $1 }),
            SettingField(id: "raveEngine", label: "3D engine",
                         help: "QuickDraw 3D's RAVE engines: Blue Box's own, or an ATI 3D Rage Pro engine as well (Blue Box's, "
                             + "answering as ATI's), for games that want ATI's: Bugdom and Nanosaur then have their fog and "
                             + "larger 3D view.",
                         control: .choice([
                             SettingChoice(label: "\(inherit) (\(fallback.raveEngine == "ati" ? "with ATI's" : "Blue Box's"))", value: nil),
                             SettingChoice(label: "Blue Box's", value: "standard"),
                             SettingChoice(label: "With ATI's", value: "ati"),
                         ]), get: { $0.raveEngine }, set: { $0.raveEngine = $1 }),
            SettingField(id: "fpu", label: "Floating point",
                         help: "The FPU: the 68040's is inside it; a 68020 or 68030 had a 68881 or 68882 beside it, or "
                             + "none. By default a 68030 has a 68882 and a 68020 or 68000 none.",
                         control: .choice(
                             [SettingChoice(label: "\(inherit) (\(fallback.fpu.map(Self.fpuName) ?? "the processor's own"))", value: nil)]
                                 + [0, 68881, 68882, 68040].map { SettingChoice(label: Self.fpuName($0), value: String($0)) }),
                         get: { $0.fpu.map { String($0) } }, set: { $0.fpu = $1.flatMap { Int($0) } }),
            SettingField(id: "addressing", label: "Addressing",
                         help: "24-bit addressing ignores the top byte of every address, as a Mac without 32-bit mode did, "
                             + "for programs that keep flags there; the program then has about 7 MB. A 68000 always has it.",
                         control: .choice([
                             SettingChoice(label: "\(inherit) (\(fallback.addressing.map { "\($0)-bit" + knownNote("addressing") } ?? "24-bit unless the program is 32-bit clean"))",
                                           value: nil),
                             SettingChoice(label: "24-bit", value: "24"),
                             SettingChoice(label: "32-bit", value: "32"),
                         ]), get: { $0.addressing.map { String($0) } }, set: { $0.addressing = $1.flatMap { Int($0) } }),
            SettingField(id: "timing", label: "Accurate timing\(timingKnown)",
                         help: "A compact Mac's speed: a 68000's clock cycles counted at 7.8336 MHz and QuickDraw's "
                             + "drawing taking ROM QuickDraw's time, on any 68k processor, for games that time themselves "
                             + "by the Plus or wait for nothing (Down Hill Racer, Glypha 3.0 and Pararena 1.x have it "
                             + "unless it is turned off). Off, a 68000 runs at this Mac's speed, still a 68000. PowerPC "
                             + "code has no cycle model: it changes nothing for it.",
                         control: .toggle,
                         get: { ($0.timing ?? fallback.timing) == "accurate" ? "on" : nil },
                         set: { s, v in
                             // Back to unset when it matches what it would inherit.
                             let on = v != nil, inherited = fallback.timing == "accurate"
                             s.timing = on == inherited ? nil : (on ? "accurate" : "fast")
                         }),
            SettingField(id: "jit", label: "Translate code (JIT)",
                         help: "Translate the program's 68k or PowerPC code to this Mac's own as it runs, up to ten times "
                             + "faster than interpreting it. On unless turned off here. The translations are kept between runs.",
                         control: .choice([
                             SettingChoice(label: "\(inherit) (\((fallback.jit ?? jitByDefault) ? "on" : "off"))", value: nil),
                             SettingChoice(label: "On", value: "true"),
                             SettingChoice(label: "Off", value: "false"),
                         ]), get: { $0.jit.map { String($0) } }, set: { $0.jit = $1.flatMap(Bool.init) }),
            SettingField(id: "keepSnapshots", label: "Hibernated snapshots kept",
                         help: "Each time it hibernates a new snapshot is added; beyond this many, the oldest go to the Trash.",
                         control: .choice(
                             [SettingChoice(label: "\(inherit) (\(fallback.keepSnapshots ?? HibernatedSnapshots.defaultKeep))", value: nil)]
                                 + [1, 3, 5, 10, 20].map { SettingChoice(label: "\($0)", value: String($0)) }),
                         get: { $0.keepSnapshots.map { String($0) } }, set: { $0.keepSnapshots = $1.flatMap { Int($0) } }),
            SettingField(id: "keepSavePoints", label: "Save points kept",
                         help: "Each save point (Control-Option-Command-S) is kept apart from the hibernated snapshots; beyond this "
                             + "many, the oldest go to the Trash.",
                         control: .choice(
                             [SettingChoice(label: "\(inherit) (\(fallback.keepSavePoints ?? HibernatedSnapshots.defaultKeepSavePoints))",
                                            value: nil)]
                                 + [1, 3, 5, 10, 20].map { SettingChoice(label: "\($0)", value: String($0)) }),
                         get: { $0.keepSavePoints.map { String($0) } }, set: { $0.keepSavePoints = $1.flatMap { Int($0) } }),
        ]
    }

    // MARK: Network and ports

    static let appleTalkHelp: String =
        "LocalTalk over UDP (multicast): copies on this Mac find each other, or, on the local network "
        + "through the interface chosen, other Macs, emulators and AppleTalk routers that speak LToUDP. "
        + "EtherTalk bridged onto a wired interface reaches real Macs, file servers and routers (Wi-Fi "
        + "interfaces aren't offered: access points drop its frames); it "
        + "asks for an administrator password each time AppleTalk opens, for a moment's access to "
        + "the interface's raw frames."

    static let appleTalkHelpLinux: String =
        "LocalTalk over UDP (multicast): copies on this computer find each other, or, on the local network "
        + "through the interface chosen, other Macs' emulators and AppleTalk routers that speak LToUDP. "
        + "A router's hub reaches networks that carry no multicast. (EtherTalk bridged onto a wired "
        + "interface is macOS's own.)"

    private func network(_ settings: AppSettings) -> [SettingField] {
        var choices = [SettingChoice(label: "\(inherit) (\(Self.appletalkName(fallback.appletalk ?? "local").lowercased()))", value: nil)]
        choices += ["local", "lan", "off"].map { SettingChoice(label: Self.appletalkName($0), value: $0) }
        choices += interfaces.map { SettingChoice(label: "Local network through \($0.label)", value: "lan:" + $0.name) }
        if !linux {
            choices += interfaces.filter { !isWireless($0.name) }.map {
                SettingChoice(label: "EtherTalk bridged onto \($0.name) (asks for a password)", value: "bridge:" + $0.name)
            }
        }
        choices.append(SettingChoice(label: "Through a router's hub (a tailnet or the internet)",
                                     value: settings.appletalk.map { $0.hasPrefix("router:") ? $0 : "router:" } ?? "router:"))
        // An interface from the settings that isn't up now (or bridged
        // EtherTalk, a macOS home's, on Linux).
        if linux, let a = settings.appletalk, a.hasPrefix("bridge:") {
            choices.append(SettingChoice(label: "\(a) (macOS only: not used here)", value: a))
        } else if let a = settings.appletalk, a.hasPrefix("lan:") || a.hasPrefix("bridge:"),
           !interfaces.contains(where: { a.hasSuffix(":" + $0.name) }) {
            choices.append(SettingChoice(label: "\(a) (not connected)", value: a))
        } else if let a = settings.appletalk, a.hasPrefix("bridge:"), isWireless(String(a.dropFirst(7))) {
            choices.append(SettingChoice(label: "\(a) (Wi-Fi, which drops EtherTalk: not used)", value: a))
        }
        var out = [SettingField(id: "appletalk", label: "AppleTalk", help: linux ? Self.appleTalkHelpLinux : Self.appleTalkHelp,
                                control: .choice(choices),
                                get: { $0.appletalk }, set: { $0.appletalk = $1 })]
        if let a = settings.appletalk, a.hasPrefix("router:") {
            out.append(SettingField(id: "router", label: "Router hub (host or host:port)",
                                    help: "The router's LToUDP hub, by name or address (port 1955 unless given): AppleTalk reaches it by "
                                        + "unicast, for networks that carry no multicast, such as a Tailscale tailnet.",
                                    control: .text(prompt: "e.g. pi.tailnet-name.ts.net"),
                                    get: { s in s.appletalk.map { String($0.dropFirst(7)) } },
                                    set: { s, v in s.appletalk = "router:" + (v ?? "").trimmingCharacters(in: .whitespaces) }))
        }
        out += PortSpec.fields(id: "modemPort", label: "Modem port", spec: settings.modemPort, inherit: inherit,
                               inherited: fallback.modemPort ?? "modem", devices: serialDevices, path: \.modemPort)
        out += PortSpec.fields(id: "printerPort", label: "Printer port", spec: settings.printerPort, inherit: inherit,
                               inherited: fallback.printerPort ?? "none", devices: serialDevices, path: \.printerPort)
        out.append(SettingField(id: "userName", label: "User name",
                                help: "The Chooser's user name: the name file servers and other Macs on the network know you by.",
                                control: .text(prompt: fallback.userName ?? userName),
                                get: { $0.userName ?? "" }, set: { s, v in
                                    let v = String((v ?? "").prefix(31))
                                    s.userName = v.isEmpty ? nil : v
                                }))
        out.append(SettingField(id: "appleShare", label: "AppleShare volume",
                                help: "A file server's volume, mounted as a disk while the program runs: tcp:host/Volume reaches it over "
                                    + "TCP/IP, atalk:Server:AFPServer@*/Volume over AppleTalk (with AppleTalk on). Add user:password@ "
                                    + "before the server to log in; without it you are a guest.",
                                control: .text(prompt: fallback.appleShare.map { $0.isEmpty ? "none" : $0 }
                                                   ?? "tcp:host/Volume or atalk:Server:AFPServer@*/Volume"),
                                get: { $0.appleShare ?? "" }, set: { s, v in
                                    let v = (v ?? "").trimmingCharacters(in: .whitespaces)
                                    s.appleShare = v.isEmpty ? nil : v
                                }))
        return out
    }

    // MARK: Speech

    /// The classic voices mapped to the speech-dispatcher backend's (Linux's
    /// host speech, speech_speechd.c): a free line kept as typed.  macOS's
    /// own voices are chosen by name instead, so the mapping is the
    /// speech-dispatcher backend's; BLUEBOX_SPEECH_VOICES overrides it.
    private func speech(_ settings: AppSettings) -> [SettingField] {
        [SettingField(id: "speechVoices", label: "Speech voices",
                      help: "How the classic voices (Fred, Victoria, Whisper…) map to the voices speech-dispatcher has, "
                          + "for programs that speak: pairs separated by semicolons, each a classic voice, \"=\", and a "
                          + "speech-dispatcher voice type (male1…child_female), \"+\" and a synthesizer variant, or a voice "
                          + "by name, e.g. \"Victoria=female2;Fred=English (America)+klatt\". Left empty, a built-in profile "
                          + "table chooses. The BLUEBOX_SPEECH_VOICES environment variable overrides this.",
                      control: .text(prompt: fallback.speechVoices.map { "\(inherit): \($0)" } ?? "the profile table"),
                      get: { $0.speechVoices ?? "" }, set: { s, v in
                          let v = (v ?? "").trimmingCharacters(in: .whitespaces)
                          s.speechVoices = v.isEmpty ? nil : v
                      })]
    }

    // MARK: Folders and extensions

    /// A list setting as a line of text, its items separated by commas,
    /// kept as typed (a comma just typed stays; the items are trimmed where
    /// they are used).
    static func listText(_ list: [String]?) -> String { (list ?? []).joined(separator: ",") }
    static func listValue(_ text: String?) -> [String]? {
        guard let text, !text.trimmingCharacters(in: .whitespaces).isEmpty else { return nil }
        return text.split(separator: ",", omittingEmptySubsequences: false).map(String.init)
    }

    private func files(_ settings: AppSettings) -> [SettingField] {
        [SettingField(id: "folders", label: "Granted folders",
                      help: "Host folders, separated by commas (~ is your home folder): each is a disk of its own in the "
                          + "classic Mac while the program runs.",
                      control: .text(prompt: fallback.folders.map { "\(inherit): " + Self.listText(listItems($0)) } ?? "~/Documents/Classic"),
                      get: { Self.listText($0.folders) }, set: { s, v in s.folders = Self.listValue(v) },
                      valid: { s in grantedVolumes(s.folders ?? []).allSatisfy { $0.missing == nil } }),
         SettingField(id: "extensions", label: "Extensions",
                      help: "Extensions whose startup code loads as the program starts, by their names in the System Folder's "
                          + "Extensions folder (or files), separated by commas.",
                      control: .text(prompt: fallback.extensions.map { "\(inherit): " + Self.listText(listItems($0)) } ?? "none"),
                      get: { Self.listText($0.extensions) }, set: { s, v in s.extensions = Self.listValue(v) })]
    }

    // MARK: Printing

    private func printing(_ settings: AppSettings) -> [SettingField] {
        let current = settings.printer ?? (settings.printFolder.map { $0.isEmpty ? "panel" : "pdf" })
        var choices = [
            SettingChoice(label: "\(inherit) (\(Self.describePrinter(fallback.printer, fallback.printFolder)))", value: nil),
            SettingChoice(label: "The print panel", value: "panel"),
            SettingChoice(label: Self.describePrinter("pdf", settings.printFolder) + (current == "pdf" ? "" : "…"), value: "pdf"),
        ]
        choices += printers.map { SettingChoice(label: $0.replacingOccurrences(of: "_", with: " "), value: "host:" + $0) }
        if let c = current, c.hasPrefix("laserwriter:") || c.hasPrefix("driver:") || c.hasPrefix("imagewriter:")
            || c.hasPrefix("lq-imagewriter:") || c.hasPrefix("stylewriter:") || c.hasPrefix("airprint:")
            || (c.hasPrefix("host:") && !printers.contains(String(c.dropFirst(5)))) {
            choices.append(SettingChoice(label: Self.describePrinter(c, settings.printFolder), value: c))
        }
        var printer = SettingField(id: "printer", label: "Printed pages",
                                   help: "Where a program's printing goes, as its Chooser chooses: the print panel, one of "
                                       + (linux ? "this computer's printers (CUPS's queues)" : "this Mac's printers")
                                       + " (no panel), or a PDF file in a folder, named after the document and the time. LaserWriters on "
                                       + "AppleTalk and AirPrint printers are chosen in the Chooser, in the Apple menu.",
                                   control: .choice(choices),
                                   get: { s in s.printer ?? (s.printFolder.map { $0.isEmpty ? "panel" : "pdf" }) },
                                   set: { s, v in
                                       switch v {
                                       case nil: s.printer = nil; s.printFolder = nil
                                       case "pdf"?: if !(s.printFolder ?? "").isEmpty { s.printer = "pdf" }
                                       case let v?: s.printer = v
                                       }
                                   })
        printer.asksFolder = { s, v in v == "pdf" && (s.printFolder ?? "").isEmpty }
        var out = [printer]
        if current == "pdf" {
            out.append(SettingField(id: "printFolder", label: "", control: .folder(button: "Choose Folder…"),
                                    get: { $0.printFolder }, set: { s, v in
                                        if let v { s.printFolder = v; s.printer = "pdf" }
                                    }))
        }
        out.append(SettingField(id: "printDriver", label: "Printer driver",
                                help: "Who prints for a printer driver in the System Folder chosen in the Chooser (Apple's StyleWriter "
                                    + "for a StyleWriter, or another driver file): Blue Box, as it prints for the Chooser's own "
                                    + "devices, or the driver's own code (its .XPrint driver and PDEFs, as the System's Printing "
                                    + "Manager ran them; QuickDraw GX is then not offered).",
                                control: .choice([
                                    SettingChoice(label: "\(inherit) (\(fallback.printDriver == "own" ? "the driver's own" : "Blue Box's"))", value: nil),
                                    SettingChoice(label: "Blue Box's", value: "blue-box"),
                                    SettingChoice(label: "The driver's own", value: "own"),
                                ]), get: { $0.printDriver }, set: { $0.printDriver = $1 }))
        return out
    }

    /// What a printer setting (with its folder) means, in words.
    static func describePrinter(_ printer: String?, _ folder: String?) -> String {
        let p = printer ?? ((folder ?? "").isEmpty ? "panel" : "pdf")
        if p == "pdf" { return "saved as PDF in \((folder ?? "").isEmpty ? "a folder" : abbreviatingHome(folder!))" }
        if p.hasPrefix("host:") { return "printed on \(p.dropFirst(5).replacingOccurrences(of: "_", with: " "))" }
        if p.hasPrefix("laserwriter:") { return "printed on the LaserWriter \(p.dropFirst(12).split(separator: "@").first ?? "")" }
        if p.hasPrefix("airprint:") { return "printed on the AirPrint printer \(p.dropFirst(9))" }
        if p.hasPrefix("driver:") { return "the print panel (\(p.dropFirst(7)) chosen)" }
        for (prefix, name) in [("imagewriter:", "ImageWriter"), ("lq-imagewriter:", "LQ ImageWriter")] where p.hasPrefix(prefix) {
            return "printed on the \(name) on the \(p.dropFirst(prefix.count)) port"
        }
        if p.hasPrefix("stylewriter:") { return "the print panel (StyleWriter chosen)" }
        return "the print panel"
    }

    // MARK: Internet

    /// One Internet Config preference as a text field: empty takes the
    /// default's value, shown as the prompt.  A proxy can be "none", which
    /// turns it off over a default that has one.
    private func internetField(_ label: String, _ path: WritableKeyPath<InternetSettings, String?>,
                               example: String? = nil, proxy: Bool = false) -> SettingField {
        let inherited = fallback.internet?[keyPath: path]
        return SettingField(
            id: "internet." + label, label: label,
            help: proxy ? "host:port, or none to turn it off" + (isDefault ? "" : " for this application") + "."
                : "Leave empty for " + (isDefault ? "none." : "the default's."),
            control: .text(prompt: inherited.map { "\(inherit): \($0)" } ?? (proxy ? "none (\(example ?? "host:port"))" : example ?? "")),
            get: { $0.internet?[keyPath: path] ?? "" },
            set: { s, v in
                let v = (v ?? "").trimmingCharacters(in: .whitespaces)
                var i = s.internet ?? InternetSettings()
                i[keyPath: path] = v.isEmpty ? nil : v
                s.internet = i.isEmpty ? nil : i
            },
            valid: { s in
                let value = s.internet?[keyPath: path]
                return !proxy || value == nil || value == "none" || validHostPort(value!)
            })
    }

    // MARK: Names

    static func appletalkName(_ a: String) -> String {
        switch a {
        case "lan": return "On the local network (automatic interface)"
        case let b where b.hasPrefix("bridge:"): return "EtherTalk bridged onto \(b.dropFirst(7))"
        case let l where l.hasPrefix("lan:"): return "Local network through \(l.dropFirst(4))"
        case let r where r.hasPrefix("router:"): return "Through the router hub \(r.dropFirst(7))"
        case "off": return "Off"
        default: return "This Mac only"
        }
    }

    static func displayName(_ d: String?) -> String {
        switch d {
        case "rootless": return "Rootless windows"
        case "whole": return "The whole screen"
        case "screen": return "The whole screen in a window"
        default: return "Rootless, or the whole screen when wanted"
        }
    }

    static func screenName(_ s: String?) -> String {
        switch s {
        case nil: return "the display's"
        case "display": return "The display's"
        case let v?: return v.replacingOccurrences(of: "x", with: "×")
        }
    }

    /// Mac screens' own sizes, and one set otherwise.
    static func screenSizes(including set: String?) -> [String] {
        let sizes = ["512x342", "640x480", "832x624", "1024x768", "1152x870", "1280x1024", "1600x1200"]
        guard let set, set != "display", !sizes.contains(set) else { return sizes }
        return sizes + [set]
    }

    static func scaleName(_ v: Double) -> String { v == 1.5 ? "1.5×" : "\(Int(v))×" }
    static func cpuName(_ m: Int) -> String {
        switch m {
        case powerPCSetting: return "PowerPC (fat applications)"
        case 68000: return "68000, a Mac SE (68k code)"
        case 68020: return "68020, a Mac II (68k code)"
        case 68030: return "68030, a Mac IIci (68k code)"
        default: return "68040, a Quadra 800 (68k code)"
        }
    }
    static func powerPCName(_ p: String) -> String { p == "g3" ? "G3 (no AltiVec)" : "G4 (with AltiVec)" }
    static func fpuName(_ f: Int) -> String {
        f == 0 ? "None" : f == 68040 ? "The 68040's own" : "\(f)"
    }
    static func appearanceName(_ a: String) -> String {
        switch a {
        case "bw", "classic": return "Black and white"
        case "native": return hostFramesName
        case "platinum": return "Platinum"
        default: return "Theme: \(a)"
        }
    }
    static func highlightName(_ h: String, linux: Bool = linuxBuild) -> String {
        guard h == "host" else { return h }
        let name = hostHighlight(linux: linux)
        return name.prefix(1).lowercased() + name.dropFirst()
    }
    /// The highlight colour's host setting, in words: on Linux the desktop's accent colour.
    static func hostHighlight(linux: Bool = linuxBuild) -> String {
        linux ? "The desktop's accent colour" : "macOS's selection colour"
    }

    static func depthName(_ d: Int) -> String {
        switch d {
        case 1: return "Black and white"
        case 2: return "4 colours"
        case 4: return "16 colours"
        case 8: return "256 colours"
        case 16: return "Thousands of colours"
        default: return "Millions of colours"
        }
    }
}

/// What a serial port connects to: a kind, and for some kinds a value
/// (a port number, host:port, or a device), kept as the spec that
/// `bluebox run --modem-port` takes.
enum PortSpec {
    enum Kind: String, CaseIterable { case modem, answer, tcp, listen, pty, device, stylewriter, none }

    static func kind(_ spec: String?) -> Kind? {
        guard let s = spec else { return nil }
        if s == "modem" { return .modem }
        if s.hasPrefix("modem:") { return .answer }
        if s.hasPrefix("tcp:") { return .tcp }
        if s.hasPrefix("listen:") { return .listen }
        if s == "pty" { return .pty }
        if s.hasPrefix("/") { return .device }
        if s == "stylewriter" || s.hasPrefix("stylewriter:") { return .stylewriter }
        return Kind.none /* "nothing", not unset */
    }

    static func value(_ spec: String?) -> String {
        guard let s = spec, let k = kind(s) else { return "" }
        switch k {
        case .answer: return String(s.dropFirst(6))
        case .tcp: return String(s.dropFirst(4))
        case .listen: return String(s.dropFirst(7))
        case .device: return s
        case .stylewriter: return s.hasPrefix("stylewriter:") ? String(s.dropFirst(12)) : "2"
        default: return ""
        }
    }

    /// The spec for a kind and its value (a default value when it has none).
    static func spec(_ k: Kind?, _ v: String, devices: [String]) -> String? {
        guard let k else { return nil }
        switch k {
        case .modem: return "modem"
        case .answer: return "modem:" + (v.isEmpty ? "2323" : v)
        case .tcp: return "tcp:" + (v.isEmpty ? "localhost:23" : v)
        case .listen: return "listen:" + (v.isEmpty ? "2323" : v)
        case .pty: return "pty"
        #if os(Linux)
        case .device: return v.hasPrefix("/") ? v : (devices.first ?? "/dev/ttyUSB0")
        #else
        case .device: return v.hasPrefix("/") ? v : (devices.first ?? "/dev/cu.usbserial")
        #endif
        case .stylewriter: return v.isEmpty || v == "2" ? "stylewriter" : "stylewriter:" + v
        case .none: return "none"
        }
    }

    static func name(_ k: Kind) -> String {
        switch k {
        case .modem: return "Modem (dials over the internet)"
        case .answer: return "Modem that answers calls on a port"
        case .tcp: return "TCP connection to a host"
        case .listen: return "TCP connection from a host"
        case .pty: return "Pseudo-terminal"
        case .device: return "Serial device"
        case .stylewriter: return "StyleWriter (prints what it is sent)"
        case .none: return "Nothing"
        }
    }

    static func describe(_ s: String) -> String {
        if s == "modem" { return "modem" }
        if s == "none" { return "nothing" }
        if s == "pty" { return "pseudo-terminal" }
        return s
    }

    static let styleWriters = [("1", "StyleWriter"), ("2", "StyleWriter II"), ("1200", "StyleWriter 1200"),
                               ("1500", "Color StyleWriter 1500"), ("2200", "Color StyleWriter 2200"),
                               ("2400", "Color StyleWriter 2400"), ("2500", "Color StyleWriter 2500")]

    /// A port's picker, and after it the field for its value when its kind has one.
    static func fields(id: String, label: String, spec: String?, inherit: String, inherited: String, devices: [String],
                       path: WritableKeyPath<AppSettings, String?>) -> [SettingField] {
        var out = [SettingField(id: id, label: label, control: .choice(
            [SettingChoice(label: "\(inherit) (\(describe(inherited)))", value: nil)]
                + Kind.allCases.map { SettingChoice(label: name($0), value: $0.rawValue) }),
            get: { kind($0[keyPath: path])?.rawValue },
            set: { s, v in s[keyPath: path] = self.spec(v.flatMap(Kind.init(rawValue:)), value(s[keyPath: path]), devices: devices) })]
        let k = kind(spec)
        let valueSet: (inout AppSettings, String?) -> Void = { s, v in
            s[keyPath: path] = self.spec(kind(s[keyPath: path]), v ?? "", devices: devices)
        }
        let valueGet: (AppSettings) -> String? = { value($0[keyPath: path]) }
        switch k {
        case .answer?, .listen?:
            out.append(SettingField(id: id + ".value", label: "Port", control: .text(prompt: nil), get: valueGet, set: valueSet))
        case .tcp?:
            out.append(SettingField(id: id + ".value", label: "Host:port", control: .text(prompt: nil), get: valueGet, set: valueSet))
        case .device?:
            let v = value(spec)
            out.append(SettingField(id: id + ".value", label: "Device",
                                    control: .choice(Array(Set(devices + [v])).sorted().map { SettingChoice(label: $0, value: $0) }),
                                    get: valueGet, set: valueSet))
        case .stylewriter?:
            out.append(SettingField(id: id + ".value", label: "Model",
                                    control: .choice(styleWriters.map { SettingChoice(label: $0.1, value: $0.0) }),
                                    get: valueGet, set: valueSet))
        default: break
        }
        return out
    }
}
