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
    var timing: String? /* fast or accurate (a 68000 at a compact Mac's speed); unset: fast, or accurate for a program known to need it */
    var scale: Double? /* host points per Mac pixel */
    var appearance: String? /* bw, native, or a theme's name */
    var highlight: String? /* host (the host's selection colour) or #RRGGBB */
    var appletalk: String? /* local, lan, lan:IF (an interface, e.g. en0), bridge:IF (EtherTalk), router:HOST[:PORT] (a hub) or off */
    var appletalkZone: String? /* the zone asked for on EtherTalk (the AppleTalk control panel's); unset: the router's default */
    var modemPort: String? /* what the modem port connects to (machine_set_serial's specs) */
    var printerPort: String?
    var printFolder: String? /* printed pages saved there as PDF files, without the print panel ("": the panel) */
    var printer: String? /* the Chooser's printer: panel, pdf (the print folder), host:NAME, laserwriter:NAME@ZONE, driver:FILE */
    var userName: String? /* the Chooser's user name (the owner's, 'STR ' -16096); unset: the host account's full name */
    var appleShare: String? /* an AppleShare volume to mount (machine_mount_appleshare's spec; "": none) */
    var display: String? /* rootless, or screen (the whole Mac screen in one window); chosen by itself when unset */
    var screen: String? /* the Mac screen's size, WxH (a period screen, scaled to fit the display when the program takes it whole), or display (the display's); unset: the display's, and 1024x768 is remembered when the program first takes the whole screen */
    var jit: Bool? /* translate the program's code to host code (--jit, --no-jit); unset: jitByDefault */
    var debugger: String? /* menu (the Debug menu), stop (and the program's Debugger calls open it), off; unset: the menu with the developer tools */
    var internet: InternetSettings? /* Internet Config's preferences */
    var keepSnapshots: Int? /* hibernated snapshots kept per program; unset: HibernatedSnapshots.defaultKeep */
    var keepSavePoints: Int? /* save points kept per program, apart; unset: HibernatedSnapshots.defaultKeepSavePoints */
    var raveEngine: String? /* ati (an ATI engine as well, for games that want one) or standard; unset: standard */
    var isEmpty: Bool {
        depth == nil && cpu == nil && powerpc == nil && fpu == nil && addressing == nil && timing == nil && scale == nil && appearance == nil && highlight == nil && appletalk == nil
            && appletalkZone == nil && modemPort == nil && printerPort == nil && printFolder == nil && printer == nil && userName == nil
            && appleShare == nil && display == nil && screen == nil
            && jit == nil && debugger == nil
            && (internet?.isEmpty ?? true)
            && keepSnapshots == nil && keepSavePoints == nil && raveEngine == nil
    }
    var summary: String {
        "depth \(depth.map(String.init) ?? "default (32)"), "
            + "cpu \(cpu.map { $0 == powerPCSetting ? "ppc" : String($0) } ?? "default (ppc if fat, else 68040)"), "
            + "powerpc \(powerpc ?? "default (\(powerPCDefault))"), "
            + "fpu \(fpu.map { $0 == 0 ? "none" : String($0) } ?? "default (the processor's own)"), "
            + "addressing \(addressing.map(String.init) ?? "default (24 unless the program is 32-bit clean)"), "
            + "timing \(timing ?? "default (fast, or accurate for a program known to need it)"), "
            + "scale \(scale.map { $0 == 1.5 ? "1.5" : String(Int($0)) } ?? "default"), "
            + "appearance \(appearance ?? "default (native in rootless windows, else bw)"), highlight \(highlight ?? "default (host)"), "
            + "appletalk \(appletalk ?? "default (local)"), "
            + "appletalk-zone \(appletalkZone.map { "\"\($0)\"" } ?? "default (the router's)"), modem-port \(modemPort ?? "default (modem)"), "
            + "printer-port \(printerPort ?? "default (none)"), "
            + "print-folder \(printFolder.map { $0.isEmpty ? "panel" : $0 } ?? "default (the print panel)"), "
            + "printer \(printer ?? "default (the print panel, or PDF files when there is a print folder)"), "
            + "user-name \(userName.map { "\"\($0)\"" } ?? "default (this account's full name)"), "
            + "appleshare \(appleShare.map { $0.isEmpty ? "none" : $0 } ?? "default (none)"), "
            + "display \(display ?? "default (rootless, the whole screen when the program wants it)"), "
            + "screen \(screen ?? "default (the display's)"), "
            + "jit \(jit.map { $0 ? "on" : "off" } ?? "default (\(jitByDefault ? "on" : "off"))"), "
            + "debugger \(debugger ?? "default (the Debug menu when the developer tools are installed)"), "
            + "keep-snapshots \(keepSnapshots.map(String.init) ?? "default (\(HibernatedSnapshots.defaultKeep))"), "
            + "keep-save-points \(keepSavePoints.map(String.init) ?? "default (\(HibernatedSnapshots.defaultKeepSavePoints))"), "
            + "rave-engine \(raveEngine ?? "default (standard)")"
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
                           printer: printer ?? f.printer, userName: userName ?? f.userName,
                           appleShare: appleShare ?? f.appleShare, display: display ?? f.display, screen: screen ?? f.screen,
                           jit: jit ?? f.jit,
                           debugger: debugger ?? f.debugger,
                           internet: internet.map { $0.over(f.internet) } ?? f.internet,
                           keepSnapshots: keepSnapshots ?? f.keepSnapshots,
                           keepSavePoints: keepSavePoints ?? f.keepSavePoints,
                           raveEngine: raveEngine ?? f.raveEngine)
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

/// Depths a program will run at, and the one to give it when the chosen
/// depth is not among them.
struct DepthRequirement {
    let allowed: [Int]
    let preferred: Int
}

/// Programs, by creator, that refuse to run at depths they were not written
/// for ("Please set your monitor to 256 colors") and quit: a real Mac's
/// user switched the Monitors control panel first.  Applied only when the
/// application has no depth setting of its own and the default is not one
/// it accepts.
let knownDepthRequirements: [UInt32: DepthRequirement] = [
    0x506F_C450: DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8), /* PoƒP Prince of Persia */
    0x7344_3039: DepthRequirement(allowed: [4], preferred: 4),          /* sD09 Glypha II */
    0x474C_6564: DepthRequirement(allowed: [1, 4], preferred: 4),       /* GLed Glider 4 Room Editor */
    0x5370_6532: DepthRequirement(allowed: [1, 4, 8], preferred: 8),    /* Spe2 Spectre 1.1 */
    0x5370_6563: DepthRequirement(allowed: [1, 4, 8], preferred: 8),    /* Spec Spectre 1.0 */
    0x534D_554E: DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8), /* SMUN Super Munchers */
    0xA7BF_C2A2: DepthRequirement(allowed: [8], preferred: 8),          /* ßø¬¢ Solarian II */
    0x4449_4132: DepthRequirement(allowed: [8], preferred: 8),          /* DIA2 Diamonds */
    0x264D_696C: DepthRequirement(allowed: [8], preferred: 8),          /* &Mil Mille Bornes */
    0x4B49_5249: DepthRequirement(allowed: [8], preferred: 8),          /* KIRI S.C. Out */
    0x5375_B972: DepthRequirement(allowed: [8], preferred: 8),          /* Suπr SS II */
    0x5257_B93D: DepthRequirement(allowed: [8], preferred: 8),          /* RWπ= Slider */
    0xC66E_4CBA: DepthRequirement(allowed: [8], preferred: 8),          /* ∆nL∫ Space Gypsy */
    0x6368_5453: DepthRequirement(allowed: [8], preferred: 8),          /* chTS Star Flick */
    0x4D4B_444E: DepthRequirement(allowed: [8], preferred: 8),          /* MKDN SuperColumns */
    /* SAIL Sail Away: depth × 3600 in 16-bit arithmetic overflows (TRAPV) above 8 bits */
    0x5341_494C: DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8),
    /* ScJs Space Joust: depth × screen width in 16-bit arithmetic wraps at 32 bits on a
     * 1024-wide screen, and its offscreen bitmap then points at low memory */
    0x5363_4A73: DepthRequirement(allowed: [1, 2, 4, 8, 16], preferred: 8),
    /* Psod Oh No! More Lemmings: takes any depth above 1 for 8 bits, its
     * sprites drawn a byte a pixel into 32-bit buffers, past their ends */
    0x5073_6F64: DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8),
]

/// The depth a program with this creator needs when `depth` (nil: the
/// built-in 32) is not one it runs at, or nil.
func requiredDepth(creator: UInt32, over depth: Int?) -> Int? {
    guard let r = knownDepthRequirements[creator], !r.allowed.contains(depth ?? 32) else { return nil }
    return r.preferred
}

/// Desk accessories that need a depth, by name (a desk accessory file's
/// creator is the Font/DA Mover's): written for the Mac Plus, they draw
/// on the screen directly, a bit a pixel.
let knownDeskAccessoryDepths: [String: DepthRequirement] = [
    "Talking Moose": DepthRequirement(allowed: [1], preferred: 1), /* draws itself into the screen while it speaks */
]

func requiredDepth(application path: String, over depth: Int?) -> Int? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    for name in deskAccessoryNames(fork: mf.rsrc, length: mf.rsrc_len) {
        if let r = knownDeskAccessoryDepths[name], !r.allowed.contains(depth ?? 32) { return r.preferred }
    }
    return requiredDepth(creator: mac_file_creator(&mf), over: depth)
}

/// Desk accessories that need a processor, by name: the Talking Moose's
/// Quick Stop reads the interrupted PC and return address from a 68000's
/// interrupt stack (a 68020's has a format word after the PC).
let knownDeskAccessoryCPUs: [String: Int] = [
    "Talking Moose": 68000,
]

func requiredCPU(application path: String) -> Int? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    return deskAccessoryNames(fork: mf.rsrc, length: mf.rsrc_len).lazy.compactMap { knownDeskAccessoryCPUs[$0] }.first
}

/// Programs that need a compact Mac, by creator (PLAN M22): written for
/// the Plus, they draw on its 512×342 one-bit screen themselves, rows of
/// 64 bytes from ScrnBase, and on a bigger, deeper screen showed garbage,
/// or they time themselves by its speed and on a faster Mac divided by
/// zero or ran far too fast (those also get accurate timing,
/// knownAccurateTiming).  They run as that Mac unless a machine or
/// processor is chosen.  Wave 15 waits for the tick between frames and
/// PaintScroll scrolls with the mouse: the Plus's screen is all they need,
/// and they run at the host's speed.
let knownMachineRequirements: [UInt32: String] = [
    0x3F7A_2422: "plus", /* ?z$" Wave 15 (1985) */
    0x5350_2020: "plus", /* SP   PaintScroll 1.0 (1986) */
    0x5348_4150: "plus", /* SHAP Down Hill Racer (1986): divides by the ticks a frame takes */
    0x7364_3039: "se",   /* sd09 Glypha 3.0 (1990): Fastest, its default speed, is as fast as it draws */
    /* LUNR Lunar Rescue: its offscreen bitmap is NewPtr(21888), the Plus's
     * screen, drawn into with the screen's row bytes and rows */
    0x4C55_4E52: "plus",
    /* RARM RobotArm: its offscreen bitmap's size is the screen's row bytes
     * times its rows in 16 bits, NewPtr(0) on a 1024 by 768 screen */
    0x5241_524D: "plus",
    /* RPM* Orion 1.82 (1988): takes the port InitWindows leaves current for
     * a GrafPort and its portBits for the screen's; with Color QuickDraw
     * that is the colour port, and the bitmap it builds from the pixel
     * map's handle sent it clearing all of memory */
    0x5250_4D2A: "se",
]

/// Programs that need accurate timing, by creator: they time themselves by
/// a 68000's speed (Down Hill Racer divides by the ticks a frame takes) or
/// have no other limit on it (Glypha 3.0's Fastest, its default speed,
/// waits for nothing), and at the host's speed divided by zero or ran far
/// too fast.  They get it unless their own settings or the run choose a
/// timing (over the defaults' timing, as their machine is over the
/// defaults' processor).
let knownAccurateTiming: Set<UInt32> = [
    0x5348_4150, /* SHAP Down Hill Racer (1986) */
    0x7364_3039, /* sd09 Glypha 3.0 (1990) */
]

func requiresAccurateTiming(application path: String) -> Bool {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return false }
    defer { mac_file_free(&mf) }
    return knownAccurateTiming.contains(mac_file_creator(&mf))
}

func requiredMachine(application path: String) -> String? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    return knownMachineRequirements[mac_file_creator(&mf)]
}

/// Programs that need the screen they were written for, by creator and the
/// version in their 'vers' 1 resource (major, BCD minor): they centre what
/// they draw on the screen but place part of it as if the screen were that
/// size, and on a bigger one drew it in the wrong place or not at all.
/// They get that screen, shown whole in a window, unless a size is chosen.
let knownScreenRequirements: [(creator: UInt32, version: UInt16, size: (Int32, Int32))] = [
    /* Spe2 Spectre 1.1 (1.1d16): the end-of-level statistics' numbers are
     * drawn in a rectangle at the centred panel but also offset by the
     * panel's own left edge, which is right only on a 640-wide screen.
     * Spectre 1.0 and Supreme (2.0) share the creator and are right. */
    (0x5370_6532, 0x0101, (640, 480)),
]

func requiredScreen(application path: String) -> (Int32, Int32)? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    let creator = mac_file_creator(&mf)
    let known = knownScreenRequirements.filter { $0.creator == creator }
    guard !known.isEmpty, let version = programVersion(fork: mf.rsrc, length: mf.rsrc_len) else { return nil }
    return known.first { $0.version == version }?.size
}

/// The major and BCD minor version from a resource fork's 'vers' 1.
private func programVersion(fork: UnsafePointer<UInt8>?, length: Int) -> UInt16? {
    guard let fork, length > 0 else { return nil }
    var idx = rsrc_index()
    var err = [CChar](repeating: 0, count: 256)
    guard rsrc_parse(fork, length, &idx, &err, err.count) else { return nil }
    defer { rsrc_index_free(&idx) }
    for i in 0..<idx.count where idx.entries[i].type == 0x7665_7273 && idx.entries[i].id == 1 {
        var e = idx.entries[i]
        guard e.data_len >= 2, let d = rsrc_data(fork, &idx, &e) else { return nil }
        return UInt16(d[0]) << 8 | UInt16(d[1])
    }
    return nil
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
///     [print-folder <folder>|panel|default] [printer <spec>|default] [user-name <name>|default]
///     [appleshare <spec>|none|default] [display rootless|screen|default] [screen WxH|display|default]
///     [jit on|off|default] [keep-snapshots N|default] [keep-save-points N|default] [rave-engine ati|standard|default]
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
    let key = app == "--default" ? defaultSettingsKey : settingsKey(app)
    var all = loadSettings(library)
    var s = all[key] ?? AppSettings()
    var pairs = Array(rest.dropFirst())
    if pairs.isEmpty {
        print("\(key): \(s.summary)")
        return
    }
    while pairs.count >= 2 {
        let (name, value) = (pairs[0], pairs[1])
        pairs.removeFirst(2)
        switch name {
        case "depth":
            if value == "default" {
                s.depth = nil
            } else if let d = Int(value), [1, 2, 4, 8, 16, 32].contains(d) {
                s.depth = d
            } else {
                fail("depth expects 1, 2, 4, 8, 16, 32 or default")
            }
        case "cpu":
            if value == "default" {
                s.cpu = nil
            } else if value == "ppc" || value == "powerpc" {
                s.cpu = powerPCSetting /* a fat application runs its PowerPC code */
            } else if let m = Int(value), [68000, 68020, 68030, 68040].contains(m) {
                s.cpu = m
            } else {
                fail("cpu expects 68000, 68020, 68030, 68040, ppc or default")
            }
        case "powerpc":
            if value == "default" {
                s.powerpc = nil
            } else if ["g3", "g4"].contains(value) {
                s.powerpc = value
            } else {
                fail("powerpc expects g3, g4 or default")
            }
        case "fpu":
            if value == "default" {
                s.fpu = nil
            } else if let f = parseFPU(value) {
                s.fpu = f
            } else {
                fail("fpu expects none, 68881, 68882, 68040 or default")
            }
        case "timing":
            if value == "default" {
                s.timing = nil
            } else if ["fast", "accurate"].contains(value) {
                s.timing = value
            } else {
                fail("timing expects fast, accurate or default")
            }
        case "addressing":
            if value == "default" {
                s.addressing = nil
            } else if let b = Int(value), [24, 32].contains(b) {
                s.addressing = b
            } else {
                fail("addressing expects 24, 32 or default")
            }
        case "scale":
            if value == "default" {
                s.scale = nil
            } else if let v = Double(value), [1, 1.5, 2, 3].contains(v) {
                s.scale = v
            } else {
                fail("scale expects 1, 1.5, 2, 3 or default")
            }
        case "appearance":
            s.appearance = value == "default" ? nil : value
        case "highlight":
            if value == "default" {
                s.highlight = nil
            } else if value == "host" || parseHighlight(value) != nil {
                s.highlight = value
            } else {
                fail("highlight expects host, #RRGGBB or default")
            }
        case "appletalk":
            if value == "default" {
                s.appletalk = nil
            } else if value.hasPrefix("bridge:") && isWireless(String(value.dropFirst(7))) {
                fail("appletalk: \(value.dropFirst(7)) is Wi-Fi, which drops EtherTalk; bridge onto a wired interface")
            } else if ["local", "lan", "off"].contains(value) || (value.hasPrefix("lan:") && value.count > 4)
                        || (value.hasPrefix("bridge:") && value.count > 7) || (value.hasPrefix("router:") && value.count > 7) {
                s.appletalk = value
            } else {
                fail("appletalk expects local, lan, lan:IF (e.g. lan:en0), bridge:IF, router:HOST[:PORT], off or default")
            }
        case "appletalk-zone":
            s.appletalkZone = value == "default" ? nil : String(value.prefix(32))
        case "modem-port", "printer-port":
            let spec: String? = value == "default" ? nil : value
            if let spec, !validSerialSpec(spec) {
                fail("\(name) expects modem, modem:PORT, tcp:HOST:PORT, listen:PORT, pty, a device, none or default")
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
                    fail("print-folder expects an existing folder, panel or default")
                }
                s.printFolder = (path as NSString).standardizingPath
            }
        case "printer":
            if value == "default" {
                s.printer = nil
            } else if validPrinter(value) {
                s.printer = value
            } else {
                fail("printer expects panel, pdf, host:NAME, laserwriter:NAME@ZONE, imagewriter:modem, imagewriter:printer, driver:FILE or default")
            }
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
                fail("appleshare expects tcp:[user[:pass]@]host/Volume, atalk:[user[:pass]@]Server:AFPServer[@zone]/Volume, none or default")
            }
        case "display":
            guard ["rootless", "screen", "default"].contains(value) else { fail("display expects rootless, screen or default") }
            s.display = value == "default" ? nil : value
        case "screen":
            if value == "default" {
                s.screen = nil
            } else if let v = ScreenSetting(value) {
                s.screen = v.text
                if v.text != value.lowercased() {
                    print("screen \(value) made \(v.text), a Mac screen's shape (a whole number of 64 wide, 2 high)")
                }
            } else {
                fail("screen expects WxH (512x342 to 4096x4096, e.g. 1024x768), display or default")
            }
        case "jit":
            guard ["on", "off", "default"].contains(value) else { fail("jit expects on, off or default") }
            s.jit = value == "default" ? nil : value == "on"
        case "debugger":
            guard ["menu", "stop", "off", "default"].contains(value) else { fail("debugger expects menu, stop, off or default") }
            s.debugger = value == "default" ? nil : value
        case "keep-snapshots":
            if value == "default" {
                s.keepSnapshots = nil
            } else if let n = Int(value), n >= 1 {
                s.keepSnapshots = n
            } else {
                fail("keep-snapshots expects a number of snapshots (1 or more) or default")
            }
        case "keep-save-points":
            if value == "default" {
                s.keepSavePoints = nil
            } else if let n = Int(value), n >= 1 {
                s.keepSavePoints = n
            } else {
                fail("keep-save-points expects a number of save points (1 or more) or default")
            }
        case "rave-engine", "raveengine":
            guard ["ati", "standard", "default"].contains(value) else { fail("rave-engine expects ati, standard or default") }
            s.raveEngine = value == "default" ? nil : value
        case "passive-ftp":
            guard ["on", "off", "default"].contains(value) else { fail("passive-ftp expects on, off or default") }
            var i = s.internet ?? InternetSettings()
            i.passiveFTP = value == "default" ? nil : value == "on"
            s.internet = i.isEmpty ? nil : i
        case let n where InternetSettings.fields.contains { $0.name == n }:
            let field = InternetSettings.fields.first { $0.name == n }!
            if InternetSettings.proxySwitches[field.key] != nil, !["default", "none"].contains(value), !validHostPort(value) {
                fail("\(name) expects host:port, none or default")
            }
            var i = s.internet ?? InternetSettings()
            i[keyPath: field.path] = value == "default" ? nil : value
            s.internet = i.isEmpty ? nil : i
        default:
            fail("unknown setting \(name) (settings: depth, cpu, scale, appearance, highlight, appletalk, appletalk-zone, "
                 + "modem-port, printer-port, print-folder, printer, user-name, appleshare, display, screen, jit, keep-snapshots, "
                 + "keep-save-points, rave-engine, "
                 + InternetSettings.fields.map(\.name).joined(separator: ", ") + ", passive-ftp)")
        }
    }
    if !pairs.isEmpty { usage() }
    all[key] = s.isEmpty ? nil : s
    saveSettings(all, library: library)
    print("\(key): \(s.summary)")
}

/// A printer as the Chooser chooses one (machine_set_printer's specs).
func validPrinter(_ s: String) -> Bool {
    ["panel", "pdf", "imagewriter:modem", "imagewriter:printer"].contains(s) || (s.hasPrefix("host:") && s.count > 5)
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
