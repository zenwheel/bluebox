import Foundation
import BlueBoxHost
import ForkStore
#if canImport(SystemConfiguration)
import SystemConfiguration
#endif

/// Whether a host interface is Wi-Fi, which bridged EtherTalk can't use:
/// access points drop its frames.
func isWireless(_ name: String) -> Bool {
    #if canImport(SystemConfiguration)
    let all = SCNetworkInterfaceCopyAll() as? [SCNetworkInterface] ?? []
    return all.contains {
        SCNetworkInterfaceGetBSDName($0) as String? == name
            && SCNetworkInterfaceGetInterfaceType($0) as String? == kSCNetworkInterfaceTypeIEEE80211 as String
    }
    #else
    return false
    #endif
}

/// Per-application settings kept in the library (Settings.json), keyed by
/// the application's file name.  `bluebox run` applies them unless the
/// command line says otherwise; installed bundles run through it too.
/// The cpu setting that means a fat application runs its PowerPC code (as it
/// does without one; 68020 or 68040 runs its 68k code).
let powerPCSetting = 750

struct AppSettings: Codable {
    var depth: Int?
    var cpu: Int?
    var powerpc: String? /* g4 (with AltiVec) or g3, the PowerPC processor; unset: g4 */
    var fpu: Int? /* 0 (none), 68881, 68882 or 68040; unset: the processor's own */
    var addressing: Int? /* 24 or 32; unset: 24 for a program whose SIZE resource doesn't say 32-bit clean */
    var timing: String? /* fast or accurate (a compact Mac's speed, on any 68k processor); unset: fast, or accurate for a program known to need it */
    var scale: Double? /* host points per Mac pixel */
    var appearance: String? /* bw, native, or a theme's name */
    var highlight: String? /* host (the host's selection colour) or #RRGGBB */
    var appletalk: String? /* local, lan, lan:IF (an interface, e.g. en0), bridge:IF (EtherTalk), router:HOST[:PORT] (a hub) or off */
    var appletalkZone: String? /* the zone asked for on EtherTalk (the AppleTalk control panel's); unset: the router's default */
    var modemPort: String? /* what the modem port connects to (machine_set_serial's specs) */
    var printerPort: String?
    var printFolder: String? /* printed pages saved there as PDF files, without the print panel ("": the panel) */
    var printer: String? /* the Chooser's printer: panel, pdf (the print folder), host:NAME, laserwriter:NAME@ZONE, driver:FILE */
    var printDriver: String? /* own (a driver:FILE printer's own code prints) or blue-box; unset: blue-box */
    var userName: String? /* the Chooser's user name (the owner's, 'STR ' -16096); unset: the host account's full name */
    var appleShare: String? /* an AppleShare volume to mount (machine_mount_appleshare's spec; "": none) */
    var display: String? /* rootless, whole (the whole screen from the start, the host's menu bar over it) or screen (the whole Mac screen in one window, its own menu bar); unset: rootless, and whole is remembered when the program first takes the whole screen */
    var screen: String? /* the Mac screen's size, WxH (a period screen, scaled to fit the display when the program takes it whole), or display (the display's); unset: the display's, and 1024x768 is remembered when the program first takes the whole screen */
    var jit: Bool? /* translate the program's code to host code (--jit, --no-jit); unset: jitByDefault */
    var debugger: String? /* menu (the Debug menu), stop (and the program's Debugger calls open it), off; unset: the menu with the developer tools */
    var internet: InternetSettings? /* Internet Config's preferences */
    var keepSnapshots: Int? /* hibernated snapshots kept per program; unset: HibernatedSnapshots.defaultKeep */
    var keepSavePoints: Int? /* save points kept per program, apart; unset: HibernatedSnapshots.defaultKeepSavePoints */
    var raveEngine: String? /* ati (an ATI engine as well, for games that want one) or standard; unset: standard */
    var system: String? /* the system version programs see, e.g. 8.6 or 9.2.2; unset: 7.1 for 68k, 9.2.2 for PowerPC, or what a known program wants */
    var carbonLib: String? /* the CarbonLib version PowerPC programs see, e.g. 1.4; unset: 1.6, or what a known program wants */
    var graceArea: Int? /* bytes hidden after every heap block (0: none); unset: knownGraceAreas, else 16 */
    var quickTime: String? /* the QuickTime version programs see, e.g. 2.5; unset: 4.1.2, or what a known program wants */
    var camera: Bool? /* the host's camera as a video digitizer for QuickTime (windowed runs only); unset: off, the test pattern alone */
    var sharedHeap: Bool? /* share the system heap with the other runs that do (NewPtrSys blocks, Gestalt selectors pointing into them); unset: off */
    var extensions: [String]? /* INITs run at each launch, as --init: files, or names in the System Folder's Extensions; unset: none */
    var translateDocuments: Bool? /* documents given to it of kinds it doesn't open translated first (Easy Open); unset: on, or off for a known viewer */
    var powerMac: Bool? /* a 68k program runs on a Power Mac (Mixed Mode, PowerPC code beside its own); unset: on, off for a known program or a 68k processor or Mac chosen */
    var nativeDialogs: Bool? /* its modal dialogs that only say something shown as the host's alerts, as alerts are; unset: on */
    var folders: [String]? /* host folders granted to it, each a volume of its own on the classic desktop; unset: none */
    var placedWindows: String? /* Linux, rootless on Wayland: screen (its windows that belong together on the whole screen from the start) or rootless (never); unset: the whole screen once two such windows are shown, or screen for a known program */
    var stdFile: String? /* Standard File's dialogs: classic (drawn in the machine, as System 7 had them), native (the host's panels) or auto; unset: auto (classic for a program that reaches into the dialog), or what a known program wants */
    var speechVoices: String? /* classic voices mapped to the speech-dispatcher backend's (machine_set_speech_voices, as "Victoria=female2;Fred=English (America)+klatt"); unset: the profile table. BLUEBOX_SPEECH_VOICES overrides it */
    var isEmpty: Bool {
        depth == nil && cpu == nil && powerpc == nil && fpu == nil && addressing == nil && timing == nil && scale == nil && appearance == nil && highlight == nil && appletalk == nil
            && appletalkZone == nil && modemPort == nil && printerPort == nil && printFolder == nil && printer == nil && printDriver == nil
            && userName == nil
            && appleShare == nil && display == nil && screen == nil
            && jit == nil && debugger == nil
            && (internet?.isEmpty ?? true)
            && keepSnapshots == nil && keepSavePoints == nil && raveEngine == nil
            && system == nil && carbonLib == nil && graceArea == nil && quickTime == nil && camera == nil
            && extensions == nil && sharedHeap == nil && translateDocuments == nil && powerMac == nil
            && nativeDialogs == nil && folders == nil && placedWindows == nil && stdFile == nil && speechVoices == nil
    }
    /// What `bluebox set` says of them: each setting, this system's (on
    /// Linux macOS's own are left out, or said to be unused when a macOS
    /// home stored them).
    var summary: String { summary(linux: linuxBuild) }

    func summary(linux: Bool) -> String {
        /// A value Linux has no use for, as it is shown there.
        func here(_ name: String, _ value: String?, _ shown: String) -> String {
            guard linux, let value, settingRefusal(name, value, linux: true) != nil else { return shown }
            return "\(value) (macOS only: not used here)"
        }
        let macOnly = linux ? "" : "debugger \(debugger ?? "default (the Debug menu when the developer tools are installed)"), "
        let camera = linux ? "" : "camera \(self.camera.map { $0 ? "on" : "off" } ?? "default (off: the test pattern)"), "
        let placed = !linux ? "" : "placed-windows \(placedWindows ?? "default (on Wayland, the whole screen once windows that belong together show)"), "
        return "depth \(depth.map(String.init) ?? "default (32)"), "
            + "cpu \(cpu.map { $0 == powerPCSetting ? "ppc" : String($0) } ?? "default (ppc if fat, else 68040)"), "
            + "powerpc \(powerpc ?? "default (\(powerPCDefault))"), "
            + "fpu \(fpu.map { $0 == 0 ? "none" : String($0) } ?? "default (the processor's own)"), "
            + "addressing \(addressing.map(String.init) ?? "default (24 unless the program is 32-bit clean)"), "
            + "timing \(timing ?? "default (fast, or accurate for a program known to need it)"), "
            + "scale \(here("scale", scale.map { $0 == 1.5 ? "1.5" : String(Int($0)) }, scale.map { $0 == 1.5 ? "1.5" : String(Int($0)) } ?? "default")), "
            + "appearance \(here("appearance", appearance, appearance ?? "default (native in rootless windows, else bw)")), "
            + "highlight \(here("highlight", highlight, highlight ?? (linux ? "default (host: the desktop's accent colour)" : "default (host)"))), "
            + "appletalk \(here("appletalk", appletalk, appletalk ?? "default (local)")), "
            + "appletalk-zone \(appletalkZone.map { "\"\($0)\"" } ?? "default (the router's)"), modem-port \(modemPort ?? "default (modem)"), "
            + "printer-port \(printerPort ?? "default (none)"), "
            + "print-folder \(printFolder.map { $0.isEmpty ? "panel" : $0 } ?? "default (the print panel)"), "
            + "printer \(here("printer", printer, printer ?? "default (the print panel, or PDF files when there is a print folder)")), "
            + "print-driver \(printDriver ?? "default (blue-box: Blue Box prints for a chosen driver)"), "
            + "user-name \(userName.map { "\"\($0)\"" } ?? "default (this account's full name)"), "
            + "appleshare \(appleShare.map { $0.isEmpty ? "none" : $0 } ?? "default (none)"), "
            + "display \(display ?? "default (rootless, the whole screen when the program wants it)"), "
            + "screen \(screen ?? (linux ? "default (1024x768)" : "default (the display's)")), "
            + placed
            + "jit \(jit.map { $0 ? "on" : "off" } ?? "default (\(jitByDefault ? "on" : "off"))"), "
            + macOnly
            + "keep-snapshots \(keepSnapshots.map(String.init) ?? "default (\(HibernatedSnapshots.defaultKeep))"), "
            + "keep-save-points \(keepSavePoints.map(String.init) ?? "default (\(HibernatedSnapshots.defaultKeepSavePoints))"), "
            + "rave-engine \(raveEngine ?? "default (standard)"), "
            + "system \(system ?? "default (7.1 for 68k programs, 9.2.2 for PowerPC ones)"), "
            + "carbonlib \(carbonLib ?? "default (1.6)"), "
            + "quicktime \(quickTime ?? "default (4.1.2)"), "
            + camera
            + "grace-area \(graceArea.map(String.init) ?? "default (\(defaultGraceArea), or what the program is known to need)"), "
            + "shared-heap \(sharedHeap.map { $0 ? "on" : "off" } ?? "default (off)"), "
            + "extensions \(extensions.map { $0.map { "\"\($0)\"" }.joined(separator: ",") } ?? "default (none)"), "
            + "translate-documents \(translateDocuments.map { $0 ? "on" : "off" } ?? "default (on, or off for a known viewer)"), "
            + "power-mac \(powerMac.map { $0 ? "on" : "off" } ?? "default (on: a Power Mac, unless a 68k processor or Mac is chosen)"), "
            + "native-dialogs \(nativeDialogs.map { $0 ? "on" : "off" } ?? "default (on)"), "
            + "stdfile \(stdFile ?? "default (auto: classic for a program that reaches into the dialog, else the host's)"), "
            + "speech-voices \(speechVoices.map { "\"\($0)\"" } ?? "default (the profile table)"), "
            + "folders \(folders.map { $0.map { "\"\($0)\"" }.joined(separator: ",") } ?? "default (none)")"
            + (internet.map { $0.isEmpty ? "" : ", " + $0.summary } ?? "")
    }

    /// These settings, with any left unset taken from `fallback`.
    func over(_ fallback: AppSettings?) -> AppSettings {
        guard let f = fallback else { return self }
        return AppSettings(depth: depth ?? f.depth, cpu: cpu ?? f.cpu, powerpc: powerpc ?? f.powerpc, fpu: fpu ?? f.fpu,
                           addressing: addressing ?? f.addressing, timing: timing ?? f.timing, scale: scale ?? f.scale,
                           appearance: appearance ?? f.appearance, highlight: highlight ?? f.highlight,
                           appletalk: appletalk ?? f.appletalk, appletalkZone: appletalkZone ?? f.appletalkZone,
                           modemPort: modemPort ?? f.modemPort,
                           printerPort: printerPort ?? f.printerPort, printFolder: printFolder ?? f.printFolder,
                           printer: printer ?? f.printer, printDriver: printDriver ?? f.printDriver,
                           userName: userName ?? f.userName,
                           appleShare: appleShare ?? f.appleShare, display: display ?? f.display, screen: screen ?? f.screen,
                           jit: jit ?? f.jit,
                           debugger: debugger ?? f.debugger,
                           internet: internet.map { $0.over(f.internet) } ?? f.internet,
                           keepSnapshots: keepSnapshots ?? f.keepSnapshots,
                           keepSavePoints: keepSavePoints ?? f.keepSavePoints,
                           raveEngine: raveEngine ?? f.raveEngine,
                           system: system ?? f.system, carbonLib: carbonLib ?? f.carbonLib,
                           graceArea: graceArea ?? f.graceArea, quickTime: quickTime ?? f.quickTime,
                           camera: camera ?? f.camera, sharedHeap: sharedHeap ?? f.sharedHeap,
                           extensions: extensions ?? f.extensions,
                           translateDocuments: translateDocuments ?? f.translateDocuments,
                           powerMac: powerMac ?? f.powerMac, nativeDialogs: nativeDialogs ?? f.nativeDialogs,
                           folders: folders ?? f.folders, placedWindows: placedWindows ?? f.placedWindows,
                           stdFile: stdFile ?? f.stdFile, speechVoices: speechVoices ?? f.speechVoices)
    }
}

/// The run's period screen, when it has one: a Mac screen of the size the
/// screen setting (or --screen with --rootless) gives, rather than the
/// display's.  Rootless, it is placed under the menu bar as a screen the
/// display's size is; with the whole display, scaled to fit it.
nonisolated(unsafe) var periodScreenSize: (Int32, Int32)?

/// The screen in a window is a period screen (--screen WxH, or the screen
/// setting's size): it keeps its size as a monitor's did, and resizing the
/// window scales it to fit (aspect kept, the rest black).  Without one the
/// screen follows the window (HostDelegate's requestScreenForWindow).
nonisolated(unsafe) var screenWindowPeriod = false

/// How a run with a window starts: rootless (each of the program's windows
/// a window of the host's, going to the whole screen if the program wants
/// it), on the whole screen from the start (the rootless host's: the Mac
/// screen over the whole display under the host's menu bar, as it is shown
/// once a program wants it), or the screen in a window (with the classic
/// menu bar).
enum DisplayStart: Equatable { case rootless, whole, screenWindow }

/// How a run with a window starts, as macOS's and Linux's runs decide it:
/// rootless with --rootless; the screen in a window when asked for
/// (--screen-window, --screen WxH) or set (display screen); the whole
/// screen with display whole (what a program that went there by itself
/// is remembered as); else the screen in a window for a known game's period
/// screen or the Finder (it draws the desktop; not with display rootless);
/// else, with nothing set, as a resumed run was shown (resumed: its
/// record's display); else rootless, the display setting's default.
func displayStart(rootlessGiven: Bool, screenWindowGiven: Bool, display: String?, finder: Bool,
                  knownScreen: Bool, resumed: String?) -> DisplayStart {
    if rootlessGiven { return .rootless }
    if screenWindowGiven || display == "screen" { return .screenWindow }
    if display == "whole" { return .whole }
    if knownScreen { return .screenWindow }
    if finder && display != "rootless" { return .screenWindow }
    guard display == nil else { return .rootless }
    switch resumed {
    case "screen": return .screenWindow
    case "whole": return .whole
    default: return .rootless
    }
}

/// The settings with the whole screen remembered, when a program with no
/// display setting of its own went there because it wants it: display
/// whole, so its next run opens there (not display screen, the screen in a
/// window, which is not what was shown).  nil when it has a display setting.
func rememberingWholeScreen(_ s: AppSettings) -> AppSettings? {
    guard s.display == nil else { return nil }
    var r = s
    r.display = "whole"
    return r
}

/// The PowerPC processor when neither the run (--powerpc) nor the settings
/// say: a G4, whose AltiVec unit the interpreter runs (ppc_vec.c).
let powerPCDefault = "g4"

/// Whether programs' code is translated (the JIT) when neither the run
/// (--jit, --no-jit, BLUEBOX_JIT) nor the settings say.
let jitByDefault = true

/// Internet Config's preferences, which every classic program that uses
/// Internet Config reads: who you are, your servers, and the proxies.  A
/// proxy is host:port, or "none" (off, over a default that has one).
struct InternetSettings: Codable, Equatable {
    var realName: String?
    var email: String?
    var organization: String?
    var mailAccount: String? /* user@host, the account mail is fetched from */
    var smtpHost: String?
    var newsHost: String?
    var homePage: String?
    var searchPage: String?
    var httpProxy: String?
    var ftpProxy: String?
    var gopherProxy: String?
    var socks: String?
    var noProxy: String? /* domains reached directly, comma-separated */
    var passiveFTP: Bool?

    /// The settings by their names in `bluebox set`, with Internet Config's key for each.
    nonisolated(unsafe) static let fields: [(name: String, key: String, path: WritableKeyPath<InternetSettings, String?>)] = [
        ("real-name", "RealName", \.realName), ("email", "Email", \.email),
        ("organization", "Organization", \.organization), ("mail-account", "MailAccount", \.mailAccount),
        ("smtp-host", "SMTPHost", \.smtpHost), ("news-host", "NNTPHost", \.newsHost),
        ("home-page", "WWWHomePage", \.homePage), ("search-page", "WebSearchPagePrefs", \.searchPage),
        ("http-proxy", "HTTPProxyHost", \.httpProxy), ("ftp-proxy", "FTPProxyHost", \.ftpProxy),
        ("gopher-proxy", "GopherProxy", \.gopherProxy), ("socks", "SocksHost", \.socks),
        ("no-proxy", "NoProxyDomains", \.noProxy),
    ]
    /// Each proxy's on/off key.
    static let proxySwitches: [String: String] = [
        "HTTPProxyHost": "UseHTTPProxy", "FTPProxyHost": "UseFTPProxy", "GopherProxy": "UseGopherProxy",
        "SocksHost": "UseSocks",
    ]

    var isEmpty: Bool { Self.fields.allSatisfy { self[keyPath: $0.path] == nil } && passiveFTP == nil }

    var summary: String {
        (Self.fields.compactMap { f in self[keyPath: f.path].map { "\(f.name) \($0)" } }
            + (passiveFTP.map { ["passive-ftp \($0 ? "on" : "off")"] } ?? [])).joined(separator: ", ")
    }

    func over(_ fallback: InternetSettings?) -> InternetSettings {
        guard let f = fallback else { return self }
        var s = self
        for field in Self.fields where s[keyPath: field.path] == nil { s[keyPath: field.path] = f[keyPath: field.path] }
        if s.passiveFTP == nil { s.passiveFTP = f.passiveFTP }
        return s
    }

    /// The preferences as Internet Config holds them: Pascal strings in
    /// MacRoman, Booleans as a byte, the no-proxy list as a STR#.
    var preferences: [(key: String, data: [UInt8])] {
        func pstring(_ s: String) -> [UInt8] {
            let bytes = Array((s.data(using: .macOSRoman, allowLossyConversion: true) ?? Data()).prefix(255))
            return [UInt8(bytes.count)] + bytes
        }
        var out: [(String, [UInt8])] = []
        for f in Self.fields {
            guard let v = self[keyPath: f.path]?.trimmingCharacters(in: .whitespaces) else { continue }
            if f.key == "NoProxyDomains" {
                let domains = v.split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
                out.append((f.key, [UInt8(domains.count >> 8), UInt8(domains.count & 0xFF)] + domains.flatMap(pstring)))
            } else if let use = Self.proxySwitches[f.key] {
                let off = v.isEmpty || v == "none"
                out.append((use, [off ? 0 : 1]))
                if !off { out.append((f.key, pstring(v))) }
            } else {
                out.append((f.key, pstring(v)))
            }
        }
        if let p = passiveFTP { out.append(("UsePassiveFTP", [p ? 1 : 0])) }
        return out
    }
}

// The programs known to need another value of an option (depth, machine,
// timing, screen ...) are BlueBoxHost's compatibility matrix
// (Compatibility.swift), with requiredDepth and the rest that the run
// applies them by.

/// The matrix's rows that apply to a program, by option, as a run applies
/// them over its own settings and the defaults: depth when it has none of
/// its own and the default is not one it runs at, timing over the
/// defaults', the rest only when neither sets the option.
func matrixValues(rows: [CompatRow], own: AppSettings?, defaults: AppSettings?) -> [String: CompatRow] {
    let saved = (own ?? AppSettings()).over(defaults)
    var out: [String: CompatRow] = [:]
    for r in rows where out[r.option] == nil {
        let applies: Bool
        switch r.option {
        case "depth": applies = own?.depth == nil && !(r.accepts ?? []).contains(String(saved.depth ?? 32))
        case "cpu", "machine": applies = saved.cpu == nil
        case "timing": applies = own?.timing == nil
        case "screen": applies = saved.screen == nil && saved.display != "rootless"
        case "addressing": applies = saved.addressing == nil && out["machine"] == nil
        case "rave-engine": applies = saved.raveEngine == nil
        case "system": applies = saved.system == nil
        case "carbonlib": applies = saved.carbonLib == nil
        case "quicktime": applies = saved.quickTime == nil
        case "grace-area": applies = saved.graceArea == nil
        case "translate-documents": applies = saved.translateDocuments == nil
        case "power-mac": applies = saved.powerMac == nil
        case "placed-windows": applies = saved.placedWindows == nil
        case "stdfile": applies = saved.stdFile == nil
        default: applies = true
        }
        if applies { out[r.option] = r }
    }
    return out
}

/// What unset settings come to for a program: the defaults, with the
/// matrix's values (matrixValues) over them.
func fallbackSettings(_ defaults: AppSettings?, matrix: [String: CompatRow]) -> AppSettings {
    var f = defaults ?? AppSettings()
    for (option, r) in matrix {
        switch option {
        case "depth": f.depth = Int(r.value)
        case "cpu": f.cpu = Int(r.value)
        case "timing": f.timing = r.value
        case "screen": f.screen = r.value
        case "addressing": f.addressing = Int(r.value)
        case "rave-engine": f.raveEngine = r.value
        case "system": f.system = r.value
        case "carbonlib": f.carbonLib = r.value
        case "quicktime": f.quickTime = r.value
        case "placed-windows": f.placedWindows = r.value
        case "stdfile": f.stdFile = r.value
        default: break
        }
    }
    return f
}

/// The matrix's values a program gets, said after its settings ("from the
/// compatibility matrix: depth 8 (refuses ...)"), or "" with none.
func matrixSummary(_ matrix: [String: CompatRow]) -> String {
    let order = compatOptions.map(\.name)
    let rows = matrix.values.sorted { (order.firstIndex(of: $0.option) ?? 99) < (order.firstIndex(of: $1.option) ?? 99) }
    guard !rows.isEmpty else { return "" }
    return "from the compatibility matrix (\(rows[0].program)): "
        + rows.map { "\($0.option) \($0.value) (\($0.why))" }.joined(separator: "; ")
}

/// The application file `bluebox set` (or report) names: a path, or a
/// name as bluebox apps lists it.
func applicationFile(_ app: String) -> String? {
    let sidecar = ((app as NSString).deletingLastPathComponent as NSString)
        .appendingPathComponent("._" + (app as NSString).lastPathComponent)
    let fm = FileManager.default
    return fm.fileExists(atPath: app) || fm.fileExists(atPath: sidecar) ? app : findListedApplication(app)
}

/// An RGB highlight colour from "#RRGGBB" as 16-bit components.
func parseHighlight(_ s: String) -> (UInt16, UInt16, UInt16)? {
    guard s.hasPrefix("#"), s.count == 7, let v = UInt32(s.dropFirst(), radix: 16) else { return nil }
    func c(_ shift: UInt32) -> UInt16 { UInt16((v >> shift) & 0xFF) * 0x101 }
    return (c(16), c(8), c(0))
}

/// The settings every application gets unless its own say otherwise, kept
/// under this key (bluebox set --default ...).
let defaultSettingsKey = "*"

func defaultSettings() -> AppSettings? { loadSettings(defaultLibrary())[defaultSettingsKey] }

func settingsPath(_ library: String) -> String {
    (library as NSString).appendingPathComponent("Settings.json")
}

func loadSettings(_ library: String) -> [String: AppSettings] {
    guard let data = FileManager.default.contents(atPath: settingsPath(library)),
          let all = try? JSONDecoder().decode([String: AppSettings].self, from: data) else { return [:] }
    return all
}

func saveSettings(_ all: [String: AppSettings], library: String) {
    let enc = JSONEncoder()
    enc.outputFormatting = [.prettyPrinted, .sortedKeys]
    guard let data = try? enc.encode(all) else { fail("could not encode settings") }
    try? FileManager.default.createDirectory(atPath: library, withIntermediateDirectories: true)
    guard FileManager.default.createFile(atPath: settingsPath(library), contents: data) else {
        fail("could not write \(settingsPath(library))")
    }
}

/// The settings key for an application given by path or by name.
func settingsKey(_ app: String) -> String { (app as NSString).lastPathComponent }

/// An exported application's program has the settings it was exported
/// with under those its runs have kept since.
func settings(for app: String) -> AppSettings? {
    let own = loadSettings(defaultLibrary())[settingsKey(app)]
    guard let baked = exportedSettings(for: app) else { return own }
    return (own ?? AppSettings()).over(baked)
}

/// bluebox set <app>|--default [depth 1|2|4|8|16|32|default] [cpu 68020|68040|ppc|default]
///     [timing fast|accurate|default] [scale 1|1.5|2|3|default] [appearance bw|native|<theme>|default] [highlight host|#RRGGBB|default]
///     [appletalk local|lan|lan:IF|bridge:IF|router:HOST[:PORT]|off|default] [appletalk-zone <zone>|default] [modem-port <spec>|default] [printer-port <spec>|default]
///     [print-folder <folder>|panel|default] [printer <spec>|default] [print-driver own|blue-box|default] [user-name <name>|default]
///     [appleshare <spec>|none|default] [display rootless|whole|screen|default] [screen WxH|display|default]
///     [jit on|off|default] [keep-snapshots N|default] [keep-save-points N|default] [rave-engine ati|standard|default]
///     [grace-area N|default] [camera on|off|default] [translate-documents on|off|default] [power-mac on|off|default]
///     [native-dialogs on|off|default] [placed-windows screen|rootless|default] [stdfile classic|native|auto|default]
///     [speech-voices <map>|default]
///     [real-name|email|organization|mail-account|smtp-host|news-host|home-page|search-page <text>|default]
///     [http-proxy|ftp-proxy|gopher-proxy|socks <host:port>|none|default] [no-proxy <domains>|default]
///     [passive-ftp on|off|default]
func setCommand(_ args: [String]) {
    var rest = args
    var library = defaultLibrary()
    if let i = rest.firstIndex(of: "--library"), i + 1 < rest.count {
        library = rest[i + 1]
        rest.removeSubrange(i...i + 1)
    }
    guard let app = rest.first else { usage() }
    if app == "--list" {
        print(settingListText())
        return
    }
    let key = app == "--default" ? defaultSettingsKey : settingsKey(app)
    var all = loadSettings(library)
    var s = all[key] ?? AppSettings()
    var pairs = Array(rest.dropFirst())
    // The matrix's values for it, said after its own (not for --default).
    let matrixNote = {
        guard key != defaultSettingsKey, let file = applicationFile(app) else { return "" }
        let m = matrixSummary(matrixValues(rows: knownRows(application: file), own: all[key], defaults: all[defaultSettingsKey]))
        return m.isEmpty ? "" : "\n  " + m
    }
    if pairs.isEmpty {
        print("\(key): \(s.summary)\(matrixNote())")
        return
    }
    while pairs.count >= 2 {
        let (name, value) = (pairs[0], pairs[1])
        pairs.removeFirst(2)
        do {
            try applySetting(name, value, to: &s) { print($0) }
        } catch {
            fail(error.message)
        }
    }
    if !pairs.isEmpty { usage() }
    all[key] = s.isEmpty ? nil : s
    saveSettings(all, library: library)
    print("\(key): \(s.summary)\(matrixNote())")
}

/// `bluebox set --list`: this system's settings, one a line, with the
/// values each takes (VALUE where it is text, a number or a name; a
/// prefix such as host: takes a name after it).
func settingListText(linux: Bool = linuxBuild) -> String {
    settingSpecs(linux: linux).map { spec in
        var values = spec.values.map { $0.hasSuffix(":") ? $0 + "NAME" : $0 }
        let named = spec.values.filter { $0 != "default" }
        if named.isEmpty || ["system", "carbonlib", "quicktime", "keep-snapshots", "keep-save-points", "grace-area",
                             "appearance", "highlight", "screen", "extensions", "print-folder", "appletalk-zone",
                             "modem-port", "printer-port", "appleshare", "user-name", "speech-voices"].contains(spec.name) {
            values.insert("VALUE", at: values.firstIndex(of: "default") ?? values.endIndex)
        }
        return spec.name + " " + values.joined(separator: "|")
    }.joined(separator: "\n")
}

/// Why a setting's value was refused, in the words `bluebox set` says it.
struct SettingError: Error {
    let message: String
    init(_ message: String) { self.message = message }
}

/// One setting of `bluebox set` (its name and value as the command line
/// takes them; "default" unsets it) applied to `s`, or why the value is
/// refused; `note` hears what was made of a value (a screen size rounded
/// to a Mac screen's shape).  The shell's scripting sets them so too.
/// What the Chooser's printer setting may be (for the messages that name them).
let printerForms = "panel, pdf, host:NAME, airprint:NAME, laserwriter:NAME@ZONE, imagewriter:PORT, "
    + "lq-imagewriter:PORT, stylewriter:PORT (PORT modem or printer) or driver:FILE"

/// Why a setting's value is refused on this system though it is one of
/// `bluebox set`'s: on Linux those only macOS's host can do (nil: taken).
/// "default" always is, so a value a macOS home stored can be unset; one
/// left stored is ignored there.
func settingRefusal(_ name: String, _ value: String, linux: Bool = linuxBuild) -> String? {
    guard linux, value != "default" else { return nil }
    switch name {
    case "camera":
        return "camera is macOS only (QuickTime's digitizer of the host's camera is AVFoundation's); "
            + "on Linux the test pattern stands in"
    case "appletalk" where value.hasPrefix("bridge:"):
        return "appletalk bridge:IF (EtherTalk, bridged through macOS's packet filter) is macOS only; "
            + "on Linux local, lan, lan:IF, router:HOST[:PORT] or off"
    default:
        return nil
    }
}

/// The settings applySetting takes (a test checks that each is accepted).
let settingNames: [String] = [
    "depth", "cpu", "powerpc", "fpu", "timing", "addressing", "scale", "appearance", "highlight", "appletalk",
    "appletalk-zone", "modem-port", "printer-port", "print-folder", "printer", "print-driver", "user-name", "appleshare", "display",
    "screen", "jit", "debugger", "keep-snapshots", "keep-save-points", "rave-engine", "system", "carbonlib",
    "quicktime", "camera", "shared-heap", "extensions", "grace-area", "translate-documents", "power-mac",
    "native-dialogs", "folders", "placed-windows", "stdfile", "speech-voices",
] + InternetSettings.fields.map(\.name) + ["passive-ftp"]

func applySetting(_ name: String, _ value: String, to s: inout AppSettings, linux: Bool = linuxBuild,
                  note: (String) -> Void = { _ in }) throws(SettingError) {
    if let why = settingRefusal(name, value, linux: linux) { throw SettingError(why) }
    switch name {
    case "depth":
        if value == "default" {
            s.depth = nil
        } else if let d = Int(value), [1, 2, 4, 8, 16, 32].contains(d) {
            s.depth = d
        } else {
            throw SettingError("depth expects 1, 2, 4, 8, 16, 32 or default")
        }
    case "cpu":
        if value == "default" {
            s.cpu = nil
        } else if value == "ppc" || value == "powerpc" {
            s.cpu = powerPCSetting /* a fat application runs its PowerPC code */
        } else if let m = Int(value), [68000, 68020, 68030, 68040].contains(m) {
            s.cpu = m
        } else {
            throw SettingError("cpu expects 68000, 68020, 68030, 68040, ppc or default")
        }
    case "powerpc":
        if value == "default" {
            s.powerpc = nil
        } else if ["g3", "g4"].contains(value) {
            s.powerpc = value
        } else {
            throw SettingError("powerpc expects g3, g4 or default")
        }
    case "fpu":
        if value == "default" {
            s.fpu = nil
        } else if let f = parseFPU(value) {
            s.fpu = f
        } else {
            throw SettingError("fpu expects none, 68881, 68882, 68040 or default")
        }
    case "timing":
        if value == "default" {
            s.timing = nil
        } else if ["fast", "accurate"].contains(value) {
            s.timing = value
        } else {
            throw SettingError("timing expects fast, accurate or default")
        }
    case "addressing":
        if value == "default" {
            s.addressing = nil
        } else if let b = Int(value), [24, 32].contains(b) {
            s.addressing = b
        } else {
            throw SettingError("addressing expects 24, 32 or default")
        }
    case "scale":
        if value == "default" {
            s.scale = nil
        } else if let v = Double(value), [1, 1.5, 2, 3].contains(v) {
            s.scale = v
        } else {
            throw SettingError("scale expects 1, 1.5, 2, 3 or default")
        }
    case "appearance":
        s.appearance = value == "default" ? nil : value
    case "highlight":
        if value == "default" {
            s.highlight = nil
        } else if value == "host" || parseHighlight(value) != nil {
            s.highlight = value
        } else {
            throw SettingError("highlight expects host, #RRGGBB or default")
        }
    case "appletalk":
        if value == "default" {
            s.appletalk = nil
        } else if value.hasPrefix("bridge:") && isWireless(String(value.dropFirst(7))) {
            throw SettingError("appletalk: \(value.dropFirst(7)) is Wi-Fi, which drops EtherTalk; bridge onto a wired interface")
        } else if ["local", "lan", "off"].contains(value) || (value.hasPrefix("lan:") && value.count > 4)
                    || (value.hasPrefix("bridge:") && value.count > 7) || (value.hasPrefix("router:") && value.count > 7) {
            s.appletalk = value
        } else {
            throw SettingError("appletalk expects local, lan, lan:IF (e.g. lan:en0), bridge:IF, router:HOST[:PORT], off or default")
        }
    case "appletalk-zone":
        s.appletalkZone = value == "default" ? nil : String(value.prefix(32))
    case "modem-port", "printer-port":
        let spec: String? = value == "default" ? nil : value
        if let spec, !validSerialSpec(spec) {
            throw SettingError("\(name) expects modem, modem:PORT, tcp:HOST:PORT, listen:PORT, pty, a device, none or default")
        }
        if name == "modem-port" { s.modemPort = spec } else { s.printerPort = spec }
    case "print-folder":
        if value == "default" {
            s.printFolder = nil
        } else if value == "panel" {
            s.printFolder = ""
        } else {
            var isDir: ObjCBool = false
            let path = (value as NSString).expandingTildeInPath
            guard FileManager.default.fileExists(atPath: path, isDirectory: &isDir), isDir.boolValue else {
                throw SettingError("print-folder expects an existing folder, panel or default")
            }
            s.printFolder = (path as NSString).standardizingPath
        }
    case "printer":
        if value == "default" {
            s.printer = nil
        } else if validPrinter(value) {
            s.printer = value
        } else {
            throw SettingError("printer expects \(printerForms) (default puts it back)")
        }
    case "print-driver":
        guard ["own", "blue-box", "default"].contains(value) else { throw SettingError("print-driver expects own, blue-box or default") }
        s.printDriver = value == "default" ? nil : value
    case "user-name":
        s.userName = value == "default" ? nil : String(value.prefix(31))
    case "appleshare":
        if value == "default" {
            s.appleShare = nil
        } else if value == "none" {
            s.appleShare = ""
        } else if value.hasPrefix("tcp:") || value.hasPrefix("atalk:"), value.contains("/") {
            s.appleShare = value
        } else {
            throw SettingError("appleshare expects tcp:[user[:pass]@]host/Volume, atalk:[user[:pass]@]Server:AFPServer[@zone]/Volume, none or default")
        }
    case "display":
        guard ["rootless", "whole", "screen", "default"].contains(value) else {
            throw SettingError("display expects rootless, whole, screen or default")
        }
        s.display = value == "default" ? nil : value
    case "screen":
        if value == "default" {
            s.screen = nil
        } else if let v = ScreenSetting(value) {
            s.screen = v.text
            if v.text != value.lowercased() {
                note("screen \(value) made \(v.text), a Mac screen's shape (a whole number of 64 wide, 2 high)")
            }
        } else {
            throw SettingError("screen expects WxH (512x342 to 4096x4096, e.g. 1024x768), display or default")
        }
    case "jit":
        guard ["on", "off", "default"].contains(value) else { throw SettingError("jit expects on, off or default") }
        s.jit = value == "default" ? nil : value == "on"
    case "debugger":
        guard ["menu", "stop", "off", "default"].contains(value) else { throw SettingError("debugger expects menu, stop, off or default") }
        s.debugger = value == "default" ? nil : value
    case "keep-snapshots":
        if value == "default" {
            s.keepSnapshots = nil
        } else if let n = Int(value), n >= 1 {
            s.keepSnapshots = n
        } else {
            throw SettingError("keep-snapshots expects a number of snapshots (1 or more) or default")
        }
    case "keep-save-points":
        if value == "default" {
            s.keepSavePoints = nil
        } else if let n = Int(value), n >= 1 {
            s.keepSavePoints = n
        } else {
            throw SettingError("keep-save-points expects a number of save points (1 or more) or default")
        }
    case "rave-engine", "raveengine":
        guard ["ati", "standard", "default"].contains(value) else { throw SettingError("rave-engine expects ati, standard or default") }
        s.raveEngine = value == "default" ? nil : value
    case "system":
        guard value == "default" || systemVersionValue(value) != nil else {
            throw SettingError("system expects a version from 6.0 to 9.2.2 (e.g. 8.6 or 9.0.4), 10.0 to 10.4.9, or default")
        }
        s.system = value == "default" ? nil : value
    case "carbonlib":
        guard value == "default" || carbonLibVersionValue(value) != nil else {
            throw SettingError("carbonlib expects a version from 1.0 to 1.6 (e.g. 1.4 or 1.2.5) or default")
        }
        s.carbonLib = value == "default" ? nil : value
    case "quicktime":
        guard value == "default" || quickTimeVersionValue(value) != nil else {
            throw SettingError("quicktime expects a version from 1.0 to 4.1.2 (e.g. 2.5 or 3.0) or default")
        }
        s.quickTime = value == "default" ? nil : value
    case "camera":
        guard ["on", "off", "default"].contains(value) else { throw SettingError("camera expects on, off or default") }
        s.camera = value == "default" ? nil : value == "on"
    case "shared-heap":
        guard ["on", "off", "default"].contains(value) else { throw SettingError("shared-heap expects on, off or default") }
        s.sharedHeap = value == "default" ? nil : value == "on"
    case "extensions":
        // INITs for this program's every run: files, or names in the
        // System Folder's Extensions folder, separated by commas.
        let names = value.split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
        s.extensions = value == "default" || value == "none" || names.isEmpty ? nil : names
    case "folders":
        // Host folders granted to the program's runs, each mounted as a
        // volume, separated by commas.
        let paths = value.split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
        s.folders = value == "default" || value == "none" || paths.isEmpty ? nil : paths
    case "grace-area", "gracearea":
        if value == "default" {
            s.graceArea = nil
        } else if let n = Int(value), (0...128).contains(n) {
            s.graceArea = n
        } else {
            throw SettingError("grace-area expects a number of bytes (0 to 128) or default")
        }
    case "translate-documents":
        guard ["on", "off", "default"].contains(value) else { throw SettingError("translate-documents expects on, off or default") }
        s.translateDocuments = value == "default" ? nil : value == "on"
    case "power-mac":
        guard ["on", "off", "default"].contains(value) else { throw SettingError("power-mac expects on, off or default") }
        s.powerMac = value == "default" ? nil : value == "on"
    case "native-dialogs":
        guard ["on", "off", "default"].contains(value) else { throw SettingError("native-dialogs expects on, off or default") }
        s.nativeDialogs = value == "default" ? nil : value == "on"
    case "placed-windows":
        guard ["screen", "rootless", "default"].contains(value) else {
            throw SettingError("placed-windows expects screen, rootless or default")
        }
        s.placedWindows = value == "default" ? nil : value
    case "stdfile":
        guard ["classic", "native", "auto", "default"].contains(value) else {
            throw SettingError("stdfile expects classic, native, auto or default")
        }
        s.stdFile = value == "default" ? nil : value
    case "speech-voices", "speechvoices":
        // Classic voices mapped to the speech-dispatcher backend's, as
        // "Victoria=female2;Fred=English (America)+klatt".
        let v = value.trimmingCharacters(in: .whitespaces)
        s.speechVoices = value == "default" || v.isEmpty ? nil : v
    case "passive-ftp":
        guard ["on", "off", "default"].contains(value) else { throw SettingError("passive-ftp expects on, off or default") }
        var i = s.internet ?? InternetSettings()
        i.passiveFTP = value == "default" ? nil : value == "on"
        s.internet = i.isEmpty ? nil : i
    case let n where InternetSettings.fields.contains { $0.name == n }:
        let field = InternetSettings.fields.first { $0.name == n }!
        if InternetSettings.proxySwitches[field.key] != nil, !["default", "none"].contains(value), !validHostPort(value) {
            throw SettingError("\(name) expects host:port, none or default")
        }
        var i = s.internet ?? InternetSettings()
        i[keyPath: field.path] = value == "default" ? nil : value
        s.internet = i.isEmpty ? nil : i
    default:
        throw SettingError("unknown setting \(name) (settings: \(settingSpecs(linux: linux).map(\.name).joined(separator: ", ")))")
    }
}

/// A program's settings as `bluebox set` names them and takes their
/// values, in its order (those set only): what applySetting reads back.
func settingPairs(_ s: AppSettings) -> [(name: String, value: String)] {
    let onOff = { (b: Bool) in b ? "on" : "off" }
    var out: [(name: String, value: String)] = []
    func add(_ name: String, _ value: String?) { if let value { out.append((name, value)) } }
    add("depth", s.depth.map(String.init))
    add("cpu", s.cpu.map { $0 == powerPCSetting ? "ppc" : String($0) })
    add("powerpc", s.powerpc)
    add("fpu", s.fpu.map { $0 == 0 ? "none" : String($0) })
    add("timing", s.timing)
    add("addressing", s.addressing.map(String.init))
    add("scale", s.scale.map { $0 == $0.rounded() ? String(Int($0)) : String($0) })
    add("appearance", s.appearance)
    add("highlight", s.highlight)
    add("appletalk", s.appletalk)
    add("appletalk-zone", s.appletalkZone)
    add("modem-port", s.modemPort)
    add("printer-port", s.printerPort)
    add("print-folder", s.printFolder.map { $0.isEmpty ? "panel" : $0 })
    add("printer", s.printer)
    add("print-driver", s.printDriver)
    add("user-name", s.userName)
    add("appleshare", s.appleShare.map { $0.isEmpty ? "none" : $0 })
    add("display", s.display)
    add("screen", s.screen)
    add("jit", s.jit.map(onOff))
    add("debugger", s.debugger)
    add("keep-snapshots", s.keepSnapshots.map(String.init))
    add("keep-save-points", s.keepSavePoints.map(String.init))
    add("rave-engine", s.raveEngine)
    add("system", s.system)
    add("carbonlib", s.carbonLib)
    add("quicktime", s.quickTime)
    add("camera", s.camera.map(onOff))
    add("shared-heap", s.sharedHeap.map(onOff))
    add("extensions", s.extensions.map { $0.joined(separator: ", ") })
    add("grace-area", s.graceArea.map(String.init))
    add("translate-documents", s.translateDocuments.map(onOff))
    add("power-mac", s.powerMac.map(onOff))
    add("native-dialogs", s.nativeDialogs.map(onOff))
    add("folders", s.folders.map { $0.joined(separator: ", ") })
    add("placed-windows", s.placedWindows)
    add("stdfile", s.stdFile)
    for f in InternetSettings.fields { add(f.name, s.internet?[keyPath: f.path]) }
    add("passive-ftp", s.internet?.passiveFTP.map(onOff))
    return out
}

/// A printer as the Chooser chooses one (machine_set_printer's specs).
func validPrinter(_ s: String) -> Bool {
    let serial = ["imagewriter:", "lq-imagewriter:", "stylewriter:"].flatMap { [$0 + "modem", $0 + "printer"] }
    return (["panel", "pdf"] + serial).contains(s) || (s.hasPrefix("host:") && s.count > 5)
        || (s.hasPrefix("airprint:") && s.count > 9)
        || (s.hasPrefix("driver:") && s.count > 7) || (s.hasPrefix("laserwriter:") && s.dropFirst(12).contains("@"))
}

/// What the Chooser changed, kept where the run's setting came from: the
/// program's own settings when it has that setting, else the defaults.
func keepChooserSetting(app: String, key: String, value: String) {
    let library = defaultLibrary()
    var all = loadSettings(library)
    let mine = settingsKey(app)
    var own = all[mine] ?? AppSettings()
    var defaults = all[defaultSettingsKey] ?? AppSettings()
    func update(_ path: WritableKeyPath<AppSettings, String?>, _ v: String) {
        if own[keyPath: path] != nil { own[keyPath: path] = v } else { defaults[keyPath: path] = v }
    }
    switch key {
    case "user-name": update(\.userName, value)
    case "printer": update(\.printer, value)
    case "print-folder": update(\.printFolder, value)
    case "appletalk": update(\.appletalk, value)
    default: return
    }
    all[mine] = own.isEmpty ? nil : own
    all[defaultSettingsKey] = defaults.isEmpty ? nil : defaults
    saveSettings(all, library: library)
}

/// A proxy's address: host, or host:port (port 1–65535).
func validHostPort(_ s: String) -> Bool {
    let parts = s.split(separator: ":", omittingEmptySubsequences: false)
    guard let host = parts.first, !host.isEmpty, !host.contains(" "), parts.count <= 2 else { return false }
    return parts.count == 1 || (Int(parts[1]).map { (1...65535).contains($0) } ?? false)
}

/// Whether a serial port spec is one machine_set_serial takes.
func validSerialSpec(_ s: String) -> Bool {
    let num = { (t: Substring) in Int(t).map { $0 > 0 && $0 < 65536 } ?? false }
    if ["modem", "pty", "none"].contains(s) || s.hasPrefix("/") || (s.hasPrefix("file:") && s.count > 5) { return true }
    if s == "stylewriter" { return true }
    if s.hasPrefix("stylewriter:") { return ["1", "2", "1200", "1500", "2200", "2400", "2500"].contains(String(s.dropFirst(12))) }
    if s.hasPrefix("modem:") { return num(s.dropFirst(6)) }
    if s.hasPrefix("listen:") { return num(s.dropFirst(7)) }
    if s.hasPrefix("tcp:") {
        let rest = s.dropFirst(4)
        guard let c = rest.lastIndex(of: ":") else { return false }
        return !rest[..<c].isEmpty && num(rest[rest.index(after: c)...])
    }
    return false
}

/// An FPU by its setting's name: none (0), 68881, 68882 or 68040 (the 68040's own).
func parseFPU(_ value: String) -> Int? {
    switch value {
    case "none", "0": return 0
    case "68881", "68882", "68040": return Int(value)
    case "040": return 68040
    default: return nil
    }
}
