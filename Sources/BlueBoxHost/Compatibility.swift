// The compatibility matrix: which programs, by creator and version (and
// type or file name, or a desk accessory's name, where those are not
// enough), get which value of an option when neither their settings nor
// the run choose one, and why.
// A known program then works with no setting, as with the depth a game
// asks for.
//
// Each option's rows are a table below (knownDepthRequirements ...), each
// row with the program's name and the reason; compatibilityTables puts
// every table into the one matrix that `bluebox compat-matrix` prints and
// docs/OPTIONS.md is made from.  To add a program: a row in its option's
// table.  To add an option: its line in compatOptions, a table, the
// table's line in compatibilityTables, and where the run applies it.
// CompatibilityMatrixTests fails when a table is not in
// compatibilityTables, a row lacks a name or reason, or docs/OPTIONS.md
// is out of date (regenerate: bluebox compat-matrix --markdown >
// docs/OPTIONS.md).

import CCore
import Foundation
import ForkStore

// MARK: Rows

/// Versions of a program, by its 'vers' 1 resource's numeric version
/// (major, BCD minor and bug-fix digits): any (also a program with no
/// 'vers'), one ("1.1"), a range ("1.0-1.2") or one and later ("2.0-").
public struct VersionRange: Hashable, Sendable, ExpressibleByStringLiteral {
    public let low: UInt16?
    public let high: UInt16?
    public static let any = VersionRange(low: nil, high: nil)

    public init(low: UInt16?, high: UInt16?) {
        self.low = low
        self.high = high
    }

    /// "any", "1.1", "1.0-1.2" or "2.0-"; nil for anything else.
    public init?(text: String) {
        let t = text.trimmingCharacters(in: .whitespaces)
        if t == "any" || t.isEmpty {
            self = .any
            return
        }
        let parts = t.split(separator: "-", maxSplits: 1, omittingEmptySubsequences: false)
        guard let lo = parseVersion(String(parts[0])) else { return nil }
        if parts.count == 1 {
            self.init(low: lo, high: lo)
        } else if parts[1].isEmpty {
            self.init(low: lo, high: nil)
        } else if let hi = parseVersion(String(parts[1])), hi >= lo {
            self.init(low: lo, high: hi)
        } else {
            return nil
        }
    }

    public init(stringLiteral value: String) {
        guard let r = VersionRange(text: value) else { fatalError("not a version range: \(value)") }
        self = r
    }

    public var isAny: Bool { low == nil && high == nil }

    /// Whether a program of this version is in the range: any takes every
    /// program, a version or range only one whose 'vers' 1 is in it.
    public func contains(_ v: UInt16?) -> Bool {
        if isAny { return true }
        guard let v else { return false }
        return v >= (low ?? 0) && v <= (high ?? .max)
    }

    /// "any", "1.1", "1.0-1.2", "2.0-".
    public var text: String {
        if isAny { return "any" }
        let lo = low.map(versionString) ?? "0.0"
        if low == high { return lo }
        return "\(lo)-\(high.map(versionString) ?? "")"
    }

    /// How narrow it is, for picking the row that fits a program best.
    var specificity: Int { isAny ? 0 : low == high ? 2 : 1 }
}

/// What a row of a table knows a program by: its creator, the versions,
/// and, where programs share a creator and have no 'vers' to tell them
/// apart, its file type or name.  A bare creator (0x506F_C450) is one, for
/// every version.
public struct ProgramKey: Hashable, Sendable, ExpressibleByIntegerLiteral {
    public let creator: UInt32
    public let versions: VersionRange
    public let type: UInt32?
    /// The program's file name (any case), for one known by nothing else.
    public let name: String?

    public init(_ creator: UInt32, versions: VersionRange = .any, type: UInt32? = nil, name: String? = nil) {
        self.creator = creator
        self.versions = versions
        self.type = type
        self.name = name
    }

    public init(integerLiteral value: UInt32) { self.init(value) }

    public func matches(_ p: ProgramIdentity) -> Bool {
        creator == p.creator && versions.contains(p.version) && (type == nil || type == p.type)
            && (name == nil || name?.lowercased() == p.name.lowercased())
    }

    var specificity: Int { versions.specificity * 4 + (type == nil ? 0 : 2) + (name == nil ? 0 : 1) }

    /// The key as Swift source, as a table's row starts.
    public var source: String {
        let hex = String(format: "0x%04X_%04X", creator >> 16, creator & 0xFFFF)
        var args: [String] = []
        if !versions.isAny { args.append("versions: \"\(versions.text)\"") }
        if let type { args.append(String(format: "type: 0x%04X_%04X", type >> 16, type & 0xFFFF)) }
        if let name { args.append("name: \"\(name)\"") }
        return args.isEmpty ? hex : "ProgramKey(\(hex), \(args.joined(separator: ", ")))"
    }
}

/// The value a table gives a program: the row whose key fits it best (an
/// exact version over a range over any, a type or name over none).
public func lookup<V>(_ table: [ProgramKey: V], _ program: ProgramIdentity) -> V? {
    table.filter { $0.key.matches(program) }.max { $0.key.specificity < $1.key.specificity }?.value
}

/// Depths a program will run at, and the one to give it when the chosen
/// depth is not among them.
public struct DepthRequirement: Sendable {
    public let allowed: [Int]
    public let preferred: Int
    /// The program's name and why, for the matrix.
    public var program: String
    public var why: String

    public init(allowed: [Int], preferred: Int, program: String = "", why: String = "") {
        self.allowed = allowed
        self.preferred = preferred
        self.program = program
        self.why = why
    }
}

/// An option's value a program needs, with its name and why.  A bare
/// literal ("plus", 68000) is one too, so a row written as a table's
/// value alone still compiles (and the matrix's test asks for the rest).
public struct Known<Value: Sendable>: Sendable {
    public let value: Value
    public var program: String
    public var why: String

    public init(_ value: Value, program: String = "", why: String = "") {
        self.value = value
        self.program = program
        self.why = why
    }
}

extension Known: ExpressibleByUnicodeScalarLiteral, ExpressibleByExtendedGraphemeClusterLiteral,
                 ExpressibleByStringLiteral where Value == String {
    public init(stringLiteral value: String) { self.init(value) }
}

extension Known: ExpressibleByIntegerLiteral where Value == Int {
    public init(integerLiteral value: Int) { self.init(value) }
}

// MARK: The tables

/// Programs, by creator, that refuse to run at depths they were not written
/// for ("Please set your monitor to 256 colors") and quit: a real Mac's
/// user switched the Monitors control panel first.  Applied only when the
/// application has no depth setting of its own and the default is not one
/// it accepts.
public let knownDepthRequirements: [ProgramKey: DepthRequirement] = [
    0x506F_C450: DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8, program: "Prince of Persia", why: asksForDepth), /* PoƒP */
    0x7344_3039: DepthRequirement(allowed: [4], preferred: 4, program: "Glypha II", why: asksForDepth), /* sD09 */
    0x474C_6564: DepthRequirement(allowed: [1, 4], preferred: 4, program: "Glider 4 Room Editor", why: asksForDepth), /* GLed */
    0x5370_6532: DepthRequirement(allowed: [1, 4, 8], preferred: 8, program: "Spectre 1.1, Spectre Supreme", why: asksForDepth), /* Spe2 */
    0x5370_6563: DepthRequirement(allowed: [1, 4, 8], preferred: 8, program: "Spectre 1.0", why: asksForDepth), /* Spec */
    0x534D_554E: DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8, program: "Super Munchers", why: asksForDepth), /* SMUN */
    0xA7BF_C2A2: DepthRequirement(allowed: [8], preferred: 8, program: "Solarian II", why: asksForDepth), /* ßø¬¢ */
    0x4449_4132: DepthRequirement(allowed: [8], preferred: 8, program: "Diamonds", why: asksForDepth), /* DIA2 */
    0x264D_696C: DepthRequirement(allowed: [8], preferred: 8, program: "Mille Bornes", why: asksForDepth), /* &Mil */
    0x4B49_5249: DepthRequirement(allowed: [8], preferred: 8, program: "S.C. Out", why: asksForDepth), /* KIRI */
    0x5375_B972: DepthRequirement(allowed: [8], preferred: 8, program: "SS II", why: asksForDepth), /* Suπr */
    0x5257_B93D: DepthRequirement(allowed: [8], preferred: 8, program: "Slider", why: asksForDepth), /* RWπ= */
    0xC66E_4CBA: DepthRequirement(allowed: [8], preferred: 8, program: "Space Gypsy", why: asksForDepth), /* ∆nL∫ */
    0x6368_5453: DepthRequirement(allowed: [8], preferred: 8, program: "Star Flick", why: asksForDepth), /* chTS */
    0x4D4B_444E: DepthRequirement(allowed: [8], preferred: 8, program: "SuperColumns", why: asksForDepth), /* MKDN */
    0x4352_5953: DepthRequirement(allowed: [8], preferred: 8, program: "Chrystar Demo", why: asksForDepth), /* CRYS */
    ProgramKey(0x3F3F_3F3F, name: "ToyBox 1.01"): DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8, /* ???? */
                                                                 program: "ToyBox 1.01", why: toyBoxBuffer),
    /* LEGA */
    0x4C45_4741: DepthRequirement(allowed: [1, 2, 4, 8, 16], preferred: 16, program: "The Legal Assistant 1.0w",
                                  why: "saves the screen in an offscreen pixmap whose 16-bit row bytes overflow at "
                                      + "1024 pixels in millions of colours, and CopyBits then writes from address 0 "
                                      + "over its own code"),
    /* BSFC */
    0x4253_4643: DepthRequirement(allowed: [16], preferred: 16, program: "BS's Flying Circus",
                                  why: "alert 130 (\"Couldn't switch monitor to a usable resolution\") and quits "
                                      + "at any depth but thousands of colours"),
    /* SAIL */
    0x5341_494C: DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8, program: "Sail Away",
                                  why: "depth × 3600 in 16-bit arithmetic overflows (TRAPV) above 8 bits"),
    /* ScJs */
    0x5363_4A73: DepthRequirement(allowed: [1, 2, 4, 8, 16], preferred: 8, program: "Space Joust",
                                  why: "depth × screen width in 16-bit arithmetic wraps at 32 bits on a 1024-wide "
                                      + "screen, and its offscreen bitmap then points at low memory"),
    /* Bozo */
    ProgramKey(0x426F_7A6F, versions: "1.1.2"): DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8,
                                  program: "Giffer 1.1.2",
                                  why: "its about box's animation takes Random() modulo 1 << pixel size, "
                                      + "which is 0 in 16-bit arithmetic at 32 bits (divide by zero)"),
    /* Psod */
    0x5073_6F64: DepthRequirement(allowed: [1, 2, 4, 8], preferred: 8, program: "Oh No! More Lemmings",
                                  why: "takes any depth above 1 for 8 bits, its sprites drawn a byte a pixel "
                                      + "into 32-bit buffers, past their ends"),
    /* Sierra's AGI interpreter for the Mac.  The 1987 builds (EMO1,
     * EMOS, EMOL) draw the game into the screen themselves, a bit a pixel
     * in the Plus's rows of 64 bytes (knownScreenRequirements gives them
     * its screen).  The 1988 ones (1.50 to 1.52) draw in 16 colours when
     * the screen is on a NuBus card, else a bit a pixel (knownAddressing). */
    0x454D_4F31: DepthRequirement(allowed: [1], preferred: 1, program: "King's Quest (Sierra AGI, 1987)", /* EMO1 */
                                  why: agiOneBit),
    0x454D_4F53: DepthRequirement(allowed: [1], preferred: 1, program: "Space Quest (Sierra AGI, 1987)", /* EMOS */
                                  why: agiOneBit),
    0x454D_4F4C: DepthRequirement(allowed: [1], preferred: 1, program: "Leisure Suit Larry 1 (Sierra AGI)", /* EMOL */
                                  why: agiOneBit),
    0x454D_4F32: DepthRequirement(allowed: [1, 4], preferred: 4, program: "King's Quest II (Sierra AGI 1.50)", /* EMO2 */
                                  why: agiColour),
    0x454D_4F33: DepthRequirement(allowed: [1, 4], preferred: 4, program: "King's Quest III (Sierra AGI 1.52)", /* EMO3 */
                                  why: agiColour),
    0x454D_4F50: DepthRequirement(allowed: [1, 4], preferred: 4, program: "Police Quest (Sierra AGI 1.50)", /* EMOP */
                                  why: agiColour),
    0x454D_4F56: DepthRequirement(allowed: [1, 4], preferred: 4, program: "Space Quest II (Sierra AGI 1.51)", /* EMOV */
                                  why: agiColour),
]

/// Why Sierra's AGI games have their depths.
let agiOneBit = "draws the game into the screen itself, a bit a pixel; at any other depth its pictures came out as "
    + "narrow stripes of coloured garbage"
let agiColour = "draws the game into the screen itself, in 16 colours on a colour card, else a bit a pixel; "
    + "at any other depth it says it \"only runs in 16-color, or 2-color mode\" (or drew garbage)"
let agiSlotScreen = "takes the screen for a colour card's, and draws in 16 colours, only when its address is in "
    + "NuBus slot space (above $F0000000), as a Mac II's card was in 32-bit mode; at Blue Box's 24-bit screen, "
    + "$B00000, it drew a bit a pixel into the colour screen, as garbage"

/// The reason most depth rows share.
let asksForDepth = "refuses other depths (\"set your monitor to 256 colors\") and quits"

/// Desk accessories that need a depth, by name (a desk accessory file's
/// creator is the Font/DA Mover's): written for the Mac Plus, they draw
/// on the screen directly, a bit a pixel.
public let knownDeskAccessoryDepths: [String: DepthRequirement] = [
    "Talking Moose": DepthRequirement(allowed: [1], preferred: 1, program: "Talking Moose",
                                      why: "draws itself into the screen, a bit a pixel, while it speaks"),
]

/// Desk accessories that need a processor, by name.
public let knownDeskAccessoryCPUs: [String: Known<Int>] = [
    "Talking Moose": Known(68000, program: "Talking Moose",
                           why: "its Quick Stop reads the interrupted PC and return address from a 68000's "
                               + "interrupt stack (a 68020's has a format word after the PC)"),
]

/// Fat applications whose PowerPC code fails where their 68k code runs, by
/// creator: they get a 68040, which runs the 68k code, unless a processor
/// is chosen.
public let knownCPUs: [ProgramKey: Known<Int>] = [
    ProgramKey(0x4870_4A50, versions: "1.0"): Known(68040, program: "WWWStat4Mac 1.0b3 (1995)", /* HpJP */
                       why: "its PowerPC prefs reader, at the end of the file, returns the last character "
                           + "read again from its stack; the trailing blank lines of the prefs it writes "
                           + "itself then never end the loop (its 68k code reads them)"),
]

/// Programs that need a compact Mac, by creator (PLAN M22): written for
/// the Plus, they draw on its 512×342 one-bit screen themselves, rows of
/// 64 bytes from ScrnBase, and on a bigger, deeper screen showed garbage,
/// or they time themselves by its speed and on a faster Mac divided by
/// zero or ran far too fast (those also get accurate timing,
/// knownAccurateTiming).  They run as that Mac unless a machine or
/// processor is chosen.  Wave 15 waits for the tick between frames and
/// PaintScroll scrolls with the mouse: the Plus's screen is all they need,
/// and they run at the host's speed.
public let knownMachineRequirements: [ProgramKey: Known<String>] = [
    0x3F7A_2422: Known("plus", program: "Wave 15 (1985)", why: plusScreen), /* ?z$" */
    0x5350_2020: Known("plus", program: "PaintScroll 1.0 (1986)", why: plusScreen), /* SP   */
    0x5348_4150: Known("plus", program: "Down Hill Racer (1986)", /* SHAP */
                       why: "times itself by the Plus: divides by the ticks a frame takes"),
    0x7364_3039: Known("se", program: "Glypha 3.0 (1990)", /* sd09 */
                       why: "Fastest, its default speed, is as fast as it draws"),
    0x4C55_4E52: Known("plus", program: "Lunar Rescue", /* LUNR */
                       why: "its offscreen bitmap is NewPtr(21888), the Plus's screen, drawn into with the "
                           + "screen's row bytes and rows"),
    0x5241_524D: Known("plus", program: "RobotArm", /* RARM */
                       why: "its offscreen bitmap's size is the screen's row bytes times its rows in 16 bits, "
                           + "NewPtr(0) on a 1024 by 768 screen"),
    0x4D4F_4CC6: Known("plus", program: "3D Molecules 0.1", /* MOL∆ */
                       why: "its offscreen bitmaps are NewPtr(21888), the Plus's screen, and the one it draws "
                           + "into is the screen's row bytes times its rows in 16 bits, NewPtr(0) on a "
                           + "1024 by 768 screen: EraseRect went over the heap"),
    0x5250_4D2A: Known("se", program: "Orion 1.82 (1988)", /* RPM* */
                       why: "takes the port InitWindows leaves current for a GrafPort; with Color QuickDraw "
                           + "that is the colour port, and the bitmap it builds from the pixel map's handle "
                           + "sent it clearing all of memory"),
    ProgramKey(0x4D50_4E54, name: "MacPaint"): Known("plus", program: "MacPaint 1.x (1984-85)", /* MPNT */
                       why: "on the default Mac it runs into its stack after ShieldCursor, its first stroke; "
                           + "MacPaint 2.0 (named so) runs on either"),
    ProgramKey(0x4D41_4341, name: "MacWrite"): Known("plus", program: "MacWrite 4.5 (1985)", /* MACA */
                       why: macWriteTrap4),
    ProgramKey(0x4D41_4341, name: "MacWrite 4.5"): Known("plus", program: "MacWrite 4.5 (1985)", /* MACA */
                       why: macWriteTrap4),
    ProgramKey(0x3F3F_3F3F, name: "MazeWars"): Known("plus", program: "MazeWars (1986)", /* ???? */
                       why: "its AppleTalk calls return through MOVE SR,-(SP) and RTE, a 68000's frame; a "
                           + "later processor's RTE takes a format word more, and it jumped to an address "
                           + "in a register it had just popped wrongly"),
    0x4C41_5A48: Known("plus", program: "LAZlife 2.0c (1987)", /* LAZH */
                       why: "on the big colour screen its Go writes past its blocks and runs into an F-line "
                           + "word"),
    0x4441_574B: Known("plus", program: "Blind Watchmaker (1987)", /* DAWK */
                       why: "its offscreen bitmaps are the screen's size, one bit deep; a 1024 by 768 screen's "
                           + "don't fit its heap, and its first CopyBits went through the nil one over the "
                           + "A-line vector"),
]

let macWriteTrap4 = "its TRAP #4 handler drops the status word and returns with RTS, a 68000's exception "
    + "frame; a later processor's has a format word more, and the return went to address $40 (MacWrite 4.6 "
    + "was the release for the Mac II)"

let toyBoxBuffer = "its offscreen buffer is a 400,000-byte pointer that CopyBits fills with the whole screen; "
    + "on a 1024 by 768 screen, or one in thousands or millions of colours, it ran over the heap"

let plusScreen = "draws on the Plus's 512×342 one-bit screen itself, rows of 64 bytes from ScrnBase"

/// Programs that need accurate timing, by creator: they time themselves by
/// a 68000's speed (Down Hill Racer divides by the ticks a frame takes) or
/// have no other limit on it (Glypha 3.0's and Pararena 1.x's Fastest,
/// their default speed, waits for nothing), and at the host's speed divided by zero or ran far
/// too fast.  They get it unless their own settings or the run choose a
/// timing (over the defaults' timing, as their machine is over the
/// defaults' processor).
public let knownAccurateTiming: [ProgramKey: Known<String>] = [
    0x5348_4150: Known("accurate", program: "Down Hill Racer (1986)", /* SHAP */
                       why: "divides by the ticks a frame takes, zero at the host's speed"),
    0x7364_3039: Known("accurate", program: "Glypha 3.0 (1990)", /* sd09 */
                       why: "Fastest, its default speed, waits for nothing and ran far too fast"),
    0x7364_3231: Known("accurate", program: "Pararena 1.x (1990-91)", /* sd21 */
                       why: "Fastest, its default speed, waits for nothing: about 27 frames a second on a Plus, "
                           + "60 or more at the host's speed"),
]

/// Programs that need the screen they were written for, by creator and the
/// version in their 'vers' 1 resource (major, BCD minor): they centre what
/// they draw on the screen but place part of it as if the screen were that
/// size, and on a bigger one drew it in the wrong place or not at all.
/// They get that screen, shown whole in a window, unless a size is chosen.
public let knownScreenRequirements: [ProgramKey: Known<String>] = [
    /* Every Spe2 1.x is a build of Spectre 1.1: the one known, 1.1d16,
     * has 01 01 in 'vers' 1 (1.0.1).  Its statistics are wrong at 800x600
     * and 1024x768 as well, and would be on a real Mac: the program adds
     * the panel's left edge to numbers already placed in the panel.
     * Spectre Supreme (2.0.4 and 2.0.5 demos) shares the creator but has
     * no statistics board; Spectre 1.0 and its demo are 'Spec' and right. */
    ProgramKey(0x5370_6532, versions: "1.0-1.9.9"): Known("640x480", program: "Spectre 1.1 (1.1d16)", /* Spe2 */
                                                     why: "the end-of-level statistics' numbers are drawn at the centred "
                                                         + "panel but also offset by the panel's own left edge, which is "
                                                         + "right only on a 640-wide screen"),
    /* CRYS: DrawBox builds a table of the screen's row offsets, a long a
     * row and one more, in its own code segment, in room for 480 rows. */
    0x4352_5953: Known("640x480", program: "Chrystar Demo",
                       why: "its table of the screen's rows, kept in its code, has room for 480; a taller screen's "
                           + "ran over the code after it and the program jumped into the wreck (an F-line stop)"),
    ProgramKey(0x3F3F_3F3F, name: "ToyBox 1.01"): Known("640x480", program: "ToyBox 1.01", why: toyBoxBuffer), /* ???? */
    /* EMOL: Sierra's AGI interpreter for the Mac, made for the compact
     * Mac's screen. */
    0x454D_4F4C: Known("512x342", program: "Leisure Suit Larry 1 (Sierra AGI)",
                       why: "on a bigger screen its close-ups (\"speak to girl\") draw past its globals into its "
                           + "jump table, and it jumped into the pixels; on 640x480 it stopped at its start"),
    /* EMO1, EMOS: the same interpreter's King's Quest and Space Quest. */
    0x454D_4F31: Known("512x342", program: "King's Quest (Sierra AGI, 1987)", why: agiPlusRows),
    0x454D_4F53: Known("512x342", program: "Space Quest (Sierra AGI, 1987)", why: agiPlusRows),
]

let agiPlusRows = "draws the game into the screen in rows of 64 bytes, the Plus's, whatever its row bytes: on a "
    + "wider screen the picture came out cut in two, over the menu bar"

/// Programs that want an ATI RAVE engine, by creator: they ask the
/// engine's vendor and use RAVE only with ATI's, or choose their full
/// view, textures and fog by it.  They get Blue Box's engine answering as
/// ATI's as well unless their own settings or the run choose an engine.
public let knownRAVEEngines: [ProgramKey: Known<String>] = [
    0x4253_4643: Known("ati", program: "BS's Flying Circus", /* BSFC */
                       why: "blends its trees, fire and smoke by their alpha only on ATI's engine; on others "
                           + "it leaves RAVE's premultiplied blending, and they draw in white or orange boxes"),
    0x4261_6C5A: Known("ati", program: "Bugdom", /* BalZ */
                       why: "its whole 640x358 view, normal textures and fog only with ATI's engine"),
    0x4E61_6E4F: Known("ati", program: "Nanosaur", /* NanO, Nanosaur Extreme too */
                       why: "fog only with ATI's engine, else its terrain ends at a hard edge, and alert 401"),
    0x546D_6247: Known("ati", program: "Tomb Raider (Gold)", /* TmbG */
                       why: "draws through RAVE only on ATI's engine, else in its own software"),
    0x546D_6232: Known("ati", program: "Tomb Raider II", /* Tmb2 */
                       why: "draws through RAVE only on ATI's engine, else in its own software"),
]

/// Programs whose SIZE resource's 32-bit clean flag is wrong, by creator:
/// ones that leave it clear but are not clean in 24-bit mode, and ones
/// that set it but keep flags in pointers' high bytes.
public let knownAddressing: [ProgramKey: Known<Int>] = [
    0x4341_5350: Known(32, program: "Russian Spell Check 6.65 (1997)", /* CASP */
                       why: "stores past a 64-byte block of its globals, over the next block's header: "
                           + "harmless in a 32-bit heap, over the block's size in a 24-bit one"),
    0x4D44_4D50: Known(32, program: "MacDump V2.1 (1990)", /* MDMP */
                       why: "has no SIZE resource, so it runs in 24-bit mode; a loop in its CODE 2 fills "
                           + "12 bytes past an 8-byte handle, over the next block's header before FSDispatch "
                           + "in a 24-bit heap, where the blocks abut; a 32-bit heap's slack keeps that "
                           + "header whole"),
    0x4649_4C49: Known(24, program: "File List+ 1.0b1 (1991)", /* FILI */
                       why: "its SIZE says 32-bit clean, but it keeps a flag in its dialog pointer's high "
                           + "byte; in 32-bit mode the dialog calls write through 0x08xxxxxx and over its "
                           + "stack"),
    ProgramKey(0x4D49_5052, versions: "2.3"): Known(24, program: "IPNetMonitor 68K 2.3a (1999)", /* MIPR */
                       why: "its Monitor window's StNewResource is a byte bigger than the room its "
                           + "FinishCreateSelf leaves, and its flag byte lands on the saved frame "
                           + "pointer's high byte; in 32-bit mode the window's FinishCreate then "
                           + "ran through 0x01xxxxxx and jumped to 0"),
    /* Sierra's AGI 1.50 to 1.52 (knownDepthRequirements has their depths) */
    0x454D_4F32: Known(32, program: "King's Quest II (Sierra AGI 1.50)", why: agiSlotScreen), /* EMO2 */
    0x454D_4F33: Known(32, program: "King's Quest III (Sierra AGI 1.52)", why: agiSlotScreen), /* EMO3 */
    0x454D_4F50: Known(32, program: "Police Quest (Sierra AGI 1.50)", why: agiSlotScreen), /* EMOP */
    0x454D_4F56: Known(32, program: "Space Quest II (Sierra AGI 1.51)", why: agiSlotScreen), /* EMOV */
]

/// Programs that refuse the system version Blue Box says (7.1 to 68k
/// programs, Mac OS 9.2.2 to PowerPC ones) and take another, by creator.
/// An alert refusing the version names the setting to try.
public let knownSystemVersions: [ProgramKey: Known<String>] = [
    ProgramKey(0x522A_6368, name: "BBEdit Lite 6.1 for OS X"): Known("10.1", program: "BBEdit Lite 6.1 for OS X", /* R*ch */
                       why: "a Carbon program that \"requires Mac OS X\" and quits below it; as 10.1 it runs on "
                           + "CarbonLib's calls (its Mac OS 9 copy beside it is another program)"),
    0x674C_61A7: Known("10.1", program: "GestLabXCapt 1.0", /* gLa§ */
                       why: "\"GestLabXCapt requires Mac OS X\" and quits; as 10.1 it captures the screen and asks "
                           + "where to save it"),
    ProgramKey(0x5063_436F, name: "PcConverter X"): Known("10.1", program: "PcConverter X 2.1.0", /* PcCo */
                       why: "\"this version of PcConverter requires MacOS X\"; as 10.1 its menus walk (the PcConverter "
                           + "beside it, the same creator, is the Mac OS 9 one)"),
    ProgramKey(0x6E70_6474, versions: "7.5-"): Known("8.1", program: "Note Pad 7.5 (Mac OS 8.1's)", /* npdt */
                       why: "Mac OS 8.1's Note Pad stops with \"requires System 7.5\" below it"),
    ProgramKey(0x7362_6B74, versions: "7.5-"): Known("8.1", program: "Scrapbook 7.5 (Mac OS 8.1's)", /* sbkt */
                       why: "Mac OS 8.1's Scrapbook stops with \"requires System 7.5\" below it"),
    0x666E_6466: Known("8.1", program: "Find File 1.1.3 (Mac OS 8.1's)", /* fndf */
                       why: "below 7.5 it warns it \"was not designed to work on earlier systems\" and then "
                           + "reports error -5550"),
    0x7072_6663: Known("8.1", program: "Apple System Profiler 1.2.1 (Mac OS 8.1's)", /* prfc */
                       why: "\"requires Mac OS version 7.5.2 or later\" and quits"),
    0x4833_6A44: Known("7.5", program: "T-Minus Ten 2.0", /* H3jD */
                       why: "below System 7.5 ('sysv' $0711) it throws its \"requires System 7.5\" error at "
                           + "start-up, and its error report calls through a bad callback (CHK at $4038)"),
]

/// Programs drawn in a look of their own when no appearance is chosen.
public let knownAppearances: [ProgramKey: Known<String>] = [
    ProgramKey(0x4D41_4353, versions: "8.0-", type: 0x464E_4452): Known("platinum", program: "Finder 8.0 to 9.2", /* MACS */
                       why: "Mac OS 8's and 9's Finders were drawn in the Appearance Manager's Platinum, "
                           + "which their windows, list views and About This Computer are laid out for"),
]

/// Carbon programs that refuse CarbonLib 1.6, the version Blue Box says,
/// and take an older one, by creator.
public let knownCarbonLibVersions: [ProgramKey: Known<String>] = [
    0x4348_416E: Known("1.4", program: "Live Channel Lite", /* CHAn */
                       why: "\"Version 1.1 to 1.4 required\" of CarbonLib; it then wants an ATI Rage card"),
]

/// Programs that refuse QuickTime 4.1.2, the version Blue Box says, and
/// take an older one, by creator (and name, for Director projectors, which
/// all share theirs).
public let knownQuickTimeVersions: [ProgramKey: Known<String>] = [
    ProgramKey(0x504A_3933, name: "Wall4"): Known("2.5", program: "Beyond The Wall (1996)", /* PJ93 */
                                               why: "its check refuses any QuickTime whose version has a bug-fix digit "
                                                   + "(4.1.2, 3.0.2): \"Your computer needs QuickTime 2.0 (or greater)\""),
    ProgramKey(0x504A_3933, name: "Wall5"): Known("2.5", program: "Beyond The Wall (1996)", /* PJ93 */
                                               why: "its check refuses any QuickTime whose version has a bug-fix digit "
                                                   + "(4.1.2, 3.0.2): \"Your computer needs QuickTime 2.0 (or greater)\""),
    ProgramKey(0x504A_3933, name: "Wall8"): Known("2.5", program: "Beyond The Wall (1996)", /* PJ93 */
                                               why: "its check refuses any QuickTime whose version has a bug-fix digit "
                                                   + "(4.1.2, 3.0.2): \"Your computer needs QuickTime 2.0 (or greater)\""),
]

/// Programs that open any kind of document ('****') and want each as it
/// is, not translated by Easy Open first, by creator.  For a program not
/// here given a translated copy, the log names the setting.
public let knownTranslateDocuments: [ProgramKey: Known<String>] = [
    0x4456_4656: Known("off", program: "DataViz FileView 9.0 (1997)", /* DVFV */
                       why: "a viewer of any file: it shows a document's own text, kind and creator and what "
                           + "MacLinkPlus makes of it, which a translated copy (a GIF made a Windows metafile) hides"),
]

/// 68k programs and whether they want a Power Mac under them (power-mac:
/// Mixed Mode, the Code Fragment Manager, the PowerPC code of what they
/// use), by creator; "off" for one that wants a 68k Mac.  Unlisted, a 68k
/// program runs on a Power Mac unless a 68k processor or Mac is chosen.
public let knownPowerMac: [ProgramKey: Known<String>] = [:]

/// Programs whose windows belong together at the places they give them
/// (several without title bars), shown rootless on Wayland, which can't
/// put the host's windows there, on the whole screen from the start
/// ("screen") rather than once the second such window shows; "rootless"
/// for one that should stay rootless all the same.  Linux only.
public let knownPlacedWindows: [ProgramKey: Known<String>] = [
    0x4252_4B4C: Known("screen", program: "Brickles", /* BRKL */
                       why: "its field and three score boxes are four windows without title bars side by side; on "
                           + "Wayland each went where the desktop put it, the scores away from the field"),
]

/// Programs and the Standard File dialogs they want (stdfile): "classic"
/// for one that needs System 7's own dialog in the machine though it
/// installs no hook (it reads the dialog's state some other way), "native"
/// for one whose hook is better left to the host's panel.  Unlisted, a
/// program gets the classic dialog when it reaches into it (auto).
public let knownStdFile: [ProgramKey: Known<String>] = [:]

/// The grace area every heap block gets after its data when nothing says
/// otherwise (memmgr.c's GRACE_DEFAULT).
public let defaultGraceArea = 16

/// Programs that write further past the ends of their heap blocks than the
/// default grace area covers, and the grace area that keeps the next
/// block's header whole.  A program not here whose heap is damaged after
/// a block in use is told which to try.
public let knownGraceAreas: [ProgramKey: Known<Int>] = [
    0x4669_7245: Known(32, program: "Firefall Demo 1.0b (1995)", /* FirE */
                       why: "its demo's 'snd ' resources are empty, and it writes a sample rate 28 bytes into each"),
    0x4D44_4D50: Known(32, program: "MacDump V2.1 (1990)", /* MDMP */
                       why: "a loop in its CODE 2 fills 12 bytes past an 8-byte handle; in 32-bit mode the "
                           + "default 16-byte grace is just consumed, so the wider grace keeps clear margin "
                           + "off the next block's header"),
]

// MARK: The options

/// An option the matrix gives values of.
public struct CompatOption: Sendable {
    /// Its name, as `bluebox set` takes it.
    public let name: String
    /// Whether it is a setting (bluebox set APP name value); otherwise only
    /// the run's --name chooses it.
    public let isSetting: Bool
    /// When a known value applies.
    public let applies: String
    /// The table its rows are in (none yet: nil).
    public let table: String?
    /// A row of that table as Swift source, from a key, value, program and why.
    public let row: @Sendable (_ key: String, _ value: String, _ program: String, _ why: String) -> String
}

/// A table row's value part: Known(value, program:, why:).
private func knownRow(quoted: Bool) -> @Sendable (String, String, String, String) -> String {
    { key, value, program, why in
        "\(key): Known(\(quoted ? swiftString(value) : value), program: \(swiftString(program)), why: \(swiftString(why))),"
    }
}

/// Every option the matrix knows, in the order it is shown.
public let compatOptions: [CompatOption] = [
    CompatOption(name: "depth", isSetting: true,
                 applies: "when neither the program's setting nor --depth chooses one and the default's (32) is not one it runs at",
                 table: "knownDepthRequirements",
                 row: { key, value, program, why in
                     "\(key): DepthRequirement(allowed: [\(value)], preferred: \(value), program: \(swiftString(program)), "
                         + "why: \(swiftString(why))),"
                 }),
    CompatOption(name: "machine", isSetting: false,
                 applies: "unless a machine or processor is chosen (--machine, --cpu, or a cpu setting)",
                 table: "knownMachineRequirements", row: knownRow(quoted: true)),
    CompatOption(name: "cpu", isSetting: true, applies: "unless a processor is chosen (--cpu or a cpu setting)",
                 table: "knownCPUs", row: knownRow(quoted: false)),
    CompatOption(name: "timing", isSetting: true,
                 applies: "unless the program's own setting or --timing chooses one (over the defaults')",
                 table: "knownAccurateTiming", row: knownRow(quoted: true)),
    CompatOption(name: "screen", isSetting: true,
                 applies: "unless a screen size is set or given, the display setting is rootless, or it resumes",
                 table: "knownScreenRequirements", row: knownRow(quoted: true)),
    CompatOption(name: "addressing", isSetting: true,
                 applies: "unless addressing or a machine is chosen (instead of what the SIZE resource says)",
                 table: "knownAddressing", row: knownRow(quoted: false)),
    CompatOption(name: "grace-area", isSetting: true,
                 applies: "unless a grace-area setting or --grace-area chooses one (else 16 bytes)",
                 table: "knownGraceAreas", row: knownRow(quoted: false)),
    CompatOption(name: "rave-engine", isSetting: true, applies: "unless a rave-engine setting or --rave-engine chooses one",
                 table: "knownRAVEEngines", row: knownRow(quoted: true)),
    CompatOption(name: "system", isSetting: true,
                 applies: "unless a system setting or --gestalt sysv= chooses one (7.1 for 68k programs, 9.2.2 for PowerPC ones)",
                 table: "knownSystemVersions", row: knownRow(quoted: true)),
    CompatOption(name: "appearance", isSetting: true,
                 applies: "unless an appearance setting or --appearance chooses one (bw on the whole screen, native rootless)",
                 table: "knownAppearances", row: knownRow(quoted: true)),
    CompatOption(name: "carbonlib", isSetting: true,
                 applies: "unless a carbonlib setting or --gestalt cbon= chooses one (1.6)",
                 table: "knownCarbonLibVersions", row: knownRow(quoted: true)),
    CompatOption(name: "quicktime", isSetting: true,
                 applies: "unless a quicktime setting or --gestalt qtim= chooses one (4.1.2)",
                 table: "knownQuickTimeVersions", row: knownRow(quoted: true)),
    CompatOption(name: "translate-documents", isSetting: true,
                 applies: "unless a translate-documents setting chooses (on: documents of kinds it doesn't open translated first)",
                 table: "knownTranslateDocuments", row: knownRow(quoted: true)),
    CompatOption(name: "power-mac", isSetting: true,
                 applies: "unless a power-mac setting, --power-mac or --no-power-mac chooses, or a 68k processor or Mac is (on, the default: a 68k program runs on a Power Mac, Mixed Mode and PowerPC code beside its own; off: a 68k Mac)",
                 table: "knownPowerMac", row: knownRow(quoted: true)),
    CompatOption(name: "placed-windows", isSetting: true,
                 applies: "on Linux, rootless on Wayland, unless a placed-windows setting chooses (else the whole screen once two windows without title bars show)",
                 table: "knownPlacedWindows", row: knownRow(quoted: true)),
    CompatOption(name: "stdfile", isSetting: true,
                 applies: "unless a stdfile setting chooses (else auto: System 7's classic dialog for a program that installs a dialog hook or filter or has its own dialog, the host's panels for the rest)",
                 table: "knownStdFile", row: knownRow(quoted: true)),
]

/// A string as a Swift literal.
func swiftString(_ s: String) -> String {
    "\"" + s.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"") + "\""
}

// MARK: The matrix

/// One cell of the matrix: a program, how it is known, and the value of
/// one option it gets.
public struct CompatRow: Sendable, Equatable {
    public let program: String
    /// How the program is known (nil for a desk accessory, known by name).
    public let key: ProgramKey?
    /// A desk accessory's name, for a desk accessory (whatever its file's creator).
    public let deskAccessory: String?
    public let option: String
    /// The value, as `bluebox set` (or the run's --option) takes it.
    public let value: String
    /// The values it already runs at, when only others get this one.
    public let accepts: [String]?
    public let why: String

    public init(program: String, key: ProgramKey? = nil, deskAccessory: String? = nil,
                option: String, value: String, accepts: [String]? = nil, why: String) {
        self.program = program
        self.key = key
        self.deskAccessory = deskAccessory
        self.option = option
        self.value = value
        self.accepts = accepts
        self.why = why
    }

    /// The creator as its four characters (MacRoman).
    public var creatorText: String? { key.map { fourCharacters($0.creator) } }
    /// The versions it is for: "any", "1.1", "1.0-1.2".
    public var versionText: String { key?.versions.text ?? "any" }
    /// How the program is known: "'Spe2' 1.1", "'PoƒP'", "desk accessory "Talking Moose"".
    public var identity: String {
        if let d = deskAccessory { return "desk accessory \"\(d)\"" }
        guard let key else { return "" }
        var parts = ["'\(fourCharacters(key.creator))'"]
        if !key.versions.isAny { parts.append(key.versions.text) }
        if let t = key.type { parts.append("type '\(fourCharacters(t))'") }
        if let n = key.name { parts.append("named \"\(n)\"") }
        return parts.joined(separator: " ")
    }

    /// Whether the row is about this program.
    public func matches(_ p: ProgramIdentity) -> Bool {
        if let d = deskAccessory { return p.deskAccessories.contains(d) }
        return key?.matches(p) ?? false
    }
}

/// A table of the matrix: its name in the source, and its rows.
public struct CompatTable: Sendable {
    public let name: String
    public let rows: [CompatRow]
}

/// Every table of known programs, as the matrix's rows.  A new table's
/// line goes here (CompatibilityMatrixTests checks every known... table is).
public let compatibilityTables: [CompatTable] = [
    CompatTable(name: "knownDepthRequirements", rows: knownDepthRequirements.map { k, r in
        CompatRow(program: r.program, key: k, option: "depth", value: String(r.preferred),
                  accepts: r.allowed.map(String.init), why: r.why)
    }),
    CompatTable(name: "knownDeskAccessoryDepths", rows: knownDeskAccessoryDepths.map { n, r in
        CompatRow(program: r.program, deskAccessory: n, option: "depth", value: String(r.preferred),
                  accepts: r.allowed.map(String.init), why: r.why)
    }),
    CompatTable(name: "knownCPUs", rows: knownCPUs.map { key, k in
        CompatRow(program: k.program, key: key, option: "cpu", value: String(k.value), why: k.why)
    }),
    CompatTable(name: "knownDeskAccessoryCPUs", rows: knownDeskAccessoryCPUs.map { n, k in
        CompatRow(program: k.program, deskAccessory: n, option: "cpu", value: String(k.value), why: k.why)
    }),
    CompatTable(name: "knownMachineRequirements", rows: knownMachineRequirements.map { key, k in
        CompatRow(program: k.program, key: key, option: "machine", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownAccurateTiming", rows: knownAccurateTiming.map { key, k in
        CompatRow(program: k.program, key: key, option: "timing", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownScreenRequirements", rows: knownScreenRequirements.map { key, k in
        CompatRow(program: k.program, key: key, option: "screen", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownAddressing", rows: knownAddressing.map { key, k in
        CompatRow(program: k.program, key: key, option: "addressing", value: String(k.value), why: k.why)
    }),
    CompatTable(name: "knownSystemVersions", rows: knownSystemVersions.map { key, k in
        CompatRow(program: k.program, key: key, option: "system", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownAppearances", rows: knownAppearances.map { key, k in
        CompatRow(program: k.program, key: key, option: "appearance", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownCarbonLibVersions", rows: knownCarbonLibVersions.map { key, k in
        CompatRow(program: k.program, key: key, option: "carbonlib", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownQuickTimeVersions", rows: knownQuickTimeVersions.map { key, k in
        CompatRow(program: k.program, key: key, option: "quicktime", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownTranslateDocuments", rows: knownTranslateDocuments.map { key, k in
        CompatRow(program: k.program, key: key, option: "translate-documents", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownPowerMac", rows: knownPowerMac.map { key, k in
        CompatRow(program: k.program, key: key, option: "power-mac", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownRAVEEngines", rows: knownRAVEEngines.map { key, k in
        CompatRow(program: k.program, key: key, option: "rave-engine", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownGraceAreas", rows: knownGraceAreas.map { key, k in
        CompatRow(program: k.program, key: key, option: "grace-area", value: String(k.value), why: k.why)
    }),
    CompatTable(name: "knownPlacedWindows", rows: knownPlacedWindows.map { key, k in
        CompatRow(program: k.program, key: key, option: "placed-windows", value: k.value, why: k.why)
    }),
    CompatTable(name: "knownStdFile", rows: knownStdFile.map { key, k in
        CompatRow(program: k.program, key: key, option: "stdfile", value: k.value, why: k.why)
    }),
]

/// The whole matrix: every table's rows, by program, then by option in
/// compatOptions' order.
public let compatibilityMatrix: [CompatRow] = compatibilityTables.flatMap(\.rows).sorted { a, b in
    let order = { (r: CompatRow) in compatOptions.firstIndex { $0.name == r.option } ?? compatOptions.count }
    return (a.program.lowercased(), order(a), a.identity) < (b.program.lowercased(), order(b), b.identity)
}

// MARK: Programs

/// What the matrix knows a program by: its file's creator, type and name,
/// its 'vers' 1 version, and the desk accessories it holds.
public struct ProgramIdentity: Sendable, Equatable {
    public var creator: UInt32
    public var type: UInt32
    public var name: String
    public var version: UInt16?
    public var deskAccessories: [String]

    public init(creator: UInt32, type: UInt32 = 0x4150_504C, name: String = "", version: UInt16? = nil,
                deskAccessories: [String] = []) {
        self.creator = creator
        self.type = type
        self.name = name
        self.version = version
        self.deskAccessories = deskAccessories
    }

    /// The program in an AppleDouble file, or nil when it can't be read.
    public init?(path: String) {
        var mf = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        bb_hold_begin() // its tracked blocks, held from a restore on the machine's thread
        defer { bb_hold_end() }
        guard appledouble_read(path, &mf, &err, err.count) else { return nil }
        defer { mac_file_free(&mf) }
        creator = mac_file_creator(&mf)
        type = mac_file_type(&mf)
        name = (path as NSString).lastPathComponent
        version = programVersion(fork: mf.rsrc, length: mf.rsrc_len)
        deskAccessories = deskAccessoryNames(fork: mf.rsrc, length: mf.rsrc_len)
    }

    public var creatorText: String { fourCharacters(creator) }
    public var typeText: String { fourCharacters(type) }
    public var versionText: String? { version.map(versionString) }
}

/// The matrix's rows for a program: for each option, the row that fits
/// it best.
public func knownRows(for program: ProgramIdentity) -> [CompatRow] {
    let all = compatibilityMatrix.filter { $0.matches(program) }
    return all.filter { r in
        // A desk accessory's row, or the most specific key's, for its option.
        r.key == nil || !all.contains { $0.option == r.option && ($0.key?.specificity ?? 99) > r.key!.specificity }
    }
}

/// The matrix's rows for the program at a path (none when it can't be read).
public func knownRows(application path: String) -> [CompatRow] {
    ProgramIdentity(path: path).map(knownRows(for:)) ?? []
}

/// The depth a program needs when `depth` (nil: the built-in 32) is not
/// one it runs at, or nil.
public func requiredDepth(program p: ProgramIdentity, over depth: Int?) -> Int? {
    for name in p.deskAccessories {
        if let r = knownDeskAccessoryDepths[name], !r.allowed.contains(depth ?? 32) { return r.preferred }
    }
    guard let r = lookup(knownDepthRequirements, p), !r.allowed.contains(depth ?? 32) else { return nil }
    return r.preferred
}

/// The depth the program at `path` (or a desk accessory in it) needs when
/// `depth` is not one it runs at, or nil.
public func requiredDepth(application path: String, over depth: Int?) -> Int? {
    ProgramIdentity(path: path).flatMap { requiredDepth(program: $0, over: depth) }
}

/// The processor the program needs (its 68k code's, knownCPUs), or a desk
/// accessory in the file, or nil.
public func requiredCPU(application path: String) -> Int? {
    guard let p = ProgramIdentity(path: path) else { return nil }
    return lookup(knownCPUs, p)?.value ?? p.deskAccessories.lazy.compactMap { knownDeskAccessoryCPUs[$0]?.value }.first
}

public func requiresAccurateTiming(application path: String) -> Bool {
    ProgramIdentity(path: path).flatMap { lookup(knownAccurateTiming, $0) }?.value == "accurate"
}

public func requiredMachine(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownMachineRequirements, $0)?.value }
}

public func requiredScreen(application path: String) -> (Int32, Int32)? {
    guard let p = ProgramIdentity(path: path), let v = lookup(knownScreenRequirements, p)?.value,
          let s = ScreenSetting(v), case let .size(w, h) = s else { return nil }
    return (w, h)
}

/// The addressing a program needs over what its SIZE resource says, or nil.
public func requiredAddressing(application path: String) -> Int? {
    ProgramIdentity(path: path).flatMap { lookup(knownAddressing, $0)?.value }
}

/// The appearance a known program gets when none is chosen, or nil.
public func requiredAppearance(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownAppearances, $0)?.value }
}

/// The system and CarbonLib versions a known program takes, or nil.
public func requiredSystemVersion(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownSystemVersions, $0)?.value }
}

public func requiredCarbonLibVersion(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownCarbonLibVersions, $0)?.value }
}

public func requiredQuickTimeVersion(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownQuickTimeVersions, $0)?.value }
}

/// Whether a known program has the documents it is given translated
/// ("on", "off"), or nil.
public func requiredTranslateDocuments(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownTranslateDocuments, $0)?.value }
}

/// Whether a known program's windows that belong together go on the whole
/// screen from the start on Wayland ("screen") or stay rootless, or nil.
public func requiredPlacedWindows(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownPlacedWindows, $0)?.value }
}

/// The Standard File dialogs a known program wants ("classic", "native"), or nil.
public func requiredStdFile(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownStdFile, $0)?.value }
}

/// Whether a known 68k program runs on a Power Mac ("on", "off"), or nil.
public func requiredPowerMac(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownPowerMac, $0)?.value }
}

/// A version as Gestalt gives it ('sysv', 'cbon'): "9.0.4" is 0x0904, "8.6"
/// 0x0860; nil for one not of that form.
public func gestaltVersion(_ s: String) -> UInt32? {
    let parts = s.split(separator: ".", omittingEmptySubsequences: false).map { Int($0) }
    guard (1...3).contains(parts.count), parts.allSatisfy({ $0 != nil }) else { return nil }
    let n = parts.map { $0! }
    guard n[0] >= 0 && n[0] <= 99, n.dropFirst().allSatisfy({ (0...9).contains($0) }) else { return nil }
    // The major version in BCD: Mac OS X 10.1 is 0x1010.
    let major = n[0] < 10 ? UInt32(n[0]) : UInt32(n[0] / 10) << 4 | UInt32(n[0] % 10)
    return major << 8 | UInt32(n.count > 1 ? n[1] : 0) << 4 | UInt32(n.count > 2 ? n[2] : 0)
}

/// The system versions a run can say (sysv): System 6.0 to Mac OS 9.2.2,
/// and Mac OS X 10.0 to 10.4.9 for Carbon programs made for it alone (whose
/// calls CarbonLib has; the X-only ones they weak-link stay missing).
public func systemVersionValue(_ s: String) -> UInt32? {
    guard let v = gestaltVersion(s), (v >= 0x0600 && v <= 0x0922) || (v >= 0x1000 && v <= 0x1049) else { return nil }
    return v
}

/// The CarbonLib versions a run can say (cbon): 1.0 to 1.6, the last.
public func carbonLibVersionValue(_ s: String) -> UInt32? {
    guard let v = gestaltVersion(s), v >= 0x0100 && v <= 0x0160 else { return nil }
    return v
}

/// The QuickTime versions a run can say, as Gestalt's 'qtim' gives them
/// (the version in the high word, a final release's stage below): 1.0 to
/// 4.1.2, Blue Box's own; "2.5" is 0x02508000.
public func quickTimeVersionValue(_ s: String) -> UInt32? {
    guard let v = gestaltVersion(s), v >= 0x0100 && v <= 0x0412 else { return nil }
    return v << 16 | 0x8000
}

/// The RAVE engines a program known to want ATI's gets ("ati"), or nil.
public func requiredRAVEEngine(application path: String) -> String? {
    ProgramIdentity(path: path).flatMap { lookup(knownRAVEEngines, $0)?.value }
}

public func requiredGraceArea(application path: String) -> Int? {
    ProgramIdentity(path: path).flatMap { lookup(knownGraceAreas, $0)?.value }
}

/// The major and BCD minor version from a resource fork's 'vers' 1.
func programVersion(fork: UnsafePointer<UInt8>?, length: Int) -> UInt16? {
    guard let fork, length > 0 else { return nil }
    var idx = rsrc_index()
    var err = [CChar](repeating: 0, count: 256)
    bb_hold_begin() // its tracked blocks, held from a restore on the machine's thread
    defer { bb_hold_end() }
    guard rsrc_parse(fork, length, &idx, &err, err.count) else { return nil }
    defer { rsrc_index_free(&idx) }
    for i in 0..<idx.count where idx.entries[i].type == 0x7665_7273 && idx.entries[i].id == 1 {
        var e = idx.entries[i]
        guard e.data_len >= 2, let d = rsrc_data(fork, &idx, &e) else { return nil }
        return UInt16(d[0]) << 8 | UInt16(d[1])
    }
    return nil
}

func fourCharacters(_ c: UInt32) -> String {
    macRomanString([UInt8(c >> 24), UInt8(c >> 16 & 0xFF), UInt8(c >> 8 & 0xFF), UInt8(c & 0xFF)])
}

/// A 'vers' version (major in BCD, then BCD minor and bug-fix digits) as
/// "1.1" or "1.0.2".
public func versionString(_ v: UInt16) -> String {
    let major = Int(v >> 12) * 10 + Int(v >> 8 & 0xF)
    let minor = Int(v >> 4 & 0xF), fix = Int(v & 0xF)
    return fix == 0 ? "\(major).\(minor)" : "\(major).\(minor).\(fix)"
}

/// "1.1" or "1.0.2" as a 'vers' version, or nil.
public func parseVersion(_ s: String) -> UInt16? {
    let parts = s.split(separator: ".", omittingEmptySubsequences: false).map { Int($0) }
    guard (1...3).contains(parts.count), parts.allSatisfy({ $0 != nil }) else { return nil }
    let n = parts.map { $0! }
    guard n[0] < 100, n.dropFirst().allSatisfy({ $0 < 10 }) else { return nil }
    let major = UInt16(n[0] / 10) << 4 | UInt16(n[0] % 10)
    return major << 8 | UInt16(n.count > 1 ? n[1] : 0) << 4 | UInt16(n.count > 2 ? n[2] : 0)
}

// MARK: Hints

/// The command that gives the program (by its settings key, the file's
/// name) this value of the option: `bluebox set "App" depth 8`, or for an
/// option only a run chooses, `bluebox run "App" --machine plus`.
public func optionCommand(app: String, option: String, value: String) -> String {
    let name = (app as NSString).lastPathComponent
    let quoted = name.allSatisfy { $0.isLetter || $0.isNumber || "._-".contains($0) } ? name : "\"\(name)\""
    let isSetting = compatOptions.first { $0.name == option }?.isSetting ?? true
    return isSetting ? "bluebox set \(quoted) \(option) \(value)" : "bluebox run \(quoted) --\(option) \(value)"
}

/// What a stop or log message says when a program hits something another
/// value of an option would fix: why, and the command to try.  Every
/// option's detector says it so (the C side's records it with
/// tb_option_hint, and the host says it when the run ends).
public func optionHint(app: String, option: String, value: String, why: String) -> String {
    "\(why); try `\(optionCommand(app: app, option: option, value: value))`"
}

// MARK: Reports

/// A compatibility report: what a person found a program needs, in a form
/// a row of the matrix is made from (bluebox report prints one; an
/// importer turns it into the row in `row`).
public struct CompatReport: Codable, Equatable, Sendable {
    /// One option a run gets, and where its value comes from: "setting"
    /// (the program's), "defaults" (every program's), "matrix" or "built-in".
    public struct Option: Codable, Equatable, Sendable {
        public var name: String
        public var value: String
        public var from: String
        public init(name: String, value: String, from: String) {
            self.name = name
            self.value = value
            self.from = from
        }
    }

    public var program: String
    public var file: String
    public var creator: String
    /// The creator as eight hex digits, unambiguous whatever the characters.
    public var creatorCode: String
    public var type: String
    public var typeCode: String
    /// 'vers' 1's numeric version ("1.1"), nil without one.
    public var version: String?
    public var deskAccessories: [String]
    /// What is reported: the option and value it needs, and why.
    public var option: String?
    public var value: String?
    public var reason: String?
    public var blueBoxVersion: String
    /// The options it runs with now.
    public var options: [Option]
    /// The matrix's rows it already has, as text.
    public var known: [String]
    /// Its last stop (Blue Box.log) and the hint said then, if any.
    public var lastStop: String?
    public var hint: String?
    /// The matrix row (Swift source for the option's table) the report
    /// makes, when it names an option and value.
    public var row: String?

    public init(program p: ProgramIdentity, name: String, option: String?, value: String?, reason: String?,
                blueBoxVersion: String, options: [Option], lastStop: String?, hint: String?) {
        program = name
        file = p.name
        creator = p.creatorText
        creatorCode = String(format: "%08X", p.creator)
        type = p.typeText
        typeCode = String(format: "%08X", p.type)
        version = p.versionText
        deskAccessories = p.deskAccessories
        self.option = option
        self.value = value
        self.reason = reason
        self.blueBoxVersion = blueBoxVersion
        self.options = options
        known = knownRows(for: p).map { "\($0.option) \($0.value): \($0.why)" }
        self.lastStop = lastStop
        self.hint = hint
        row = option.flatMap { o in value.map { compatRowSource(program: p, name: name, option: o, value: $0, why: reason ?? "") } }
    }
}

/// The source line of a matrix row for a program: keyed by its creator and
/// its version (when it has a 'vers' 1), in the option's table.
public func compatRowSource(program p: ProgramIdentity, name: String, option: String, value: String, why: String) -> String {
    let key = ProgramKey(p.creator, versions: p.version.map { VersionRange(low: $0, high: $0) } ?? .any).source
    guard let o = compatOptions.first(where: { $0.name == option }) else { return "// no option \(option)" }
    let line = o.row(key, value, name, why) + " /* '\(p.creatorText)' */"
    return (o.table.map { "// \($0)\n" } ?? "// (a new table for \(option))\n") + line
}

/// The matrix row a report makes, from its fields (as an importer has
/// them, the option, value and reason perhaps edited on the issue), or nil
/// without an option and value or with a creator that isn't eight hex digits.
public func compatRowSource(report r: CompatReport) -> String? {
    guard let option = r.option, let value = r.value, !option.isEmpty, !value.isEmpty,
          r.creatorCode.count == 8, let creator = UInt32(r.creatorCode, radix: 16) else { return nil }
    let version = r.version.flatMap { $0 == "none" ? nil : parseVersion($0) }
    let p = ProgramIdentity(creator: creator, type: UInt32(r.typeCode, radix: 16) ?? 0x4150_504C, name: r.file,
                            version: version)
    return compatRowSource(program: p, name: r.program, option: option, value: value, why: r.reason ?? "")
}

// MARK: Showing it

/// The matrix as text, for `bluebox compat-matrix`: each program's rows,
/// or only those given.
public func compatibilityText(_ rows: [CompatRow] = compatibilityMatrix) -> String {
    var out = ""
    var last: String?
    for r in rows {
        let head = "\(r.program) (\(r.identity), version \(r.versionText))"
        if head != last {
            out += head + "\n"
            last = head
        }
        let accepts = r.accepts.map { " (when not at \($0.joined(separator: ", ")))" } ?? ""
        out += "  \(r.option) \(r.value)\(accepts): \(r.why)\n"
    }
    return out
}

/// docs/OPTIONS.md: the options and the matrix as Markdown tables.
public func compatibilityMarkdown() -> String {
    func cell(_ s: String) -> String { s.replacingOccurrences(of: "|", with: "\\|") }
    var out = """
    # Known programs' options

    <!-- Generated from Sources/BlueBoxHost/Compatibility.swift by `bluebox compat-matrix --markdown`; \
    do not edit. Regenerate: .build/release/bluebox compat-matrix --markdown > docs/OPTIONS.md -->

    Some programs need a value of an option other than Blue Box's default: a game that refuses to run \
    in millions of colours, one written for a Mac Plus's screen or speed.  The programs Blue Box knows \
    get that value with no setting, by their creator and version (the 'vers' 1 resource's; "any" is \
    every version, and a program without one), or a desk accessory's name.  Their own setting \
    (`bluebox set`) or the run's option still wins; `bluebox set <app>` and the shell say when a value \
    comes from here.  A program not listed that stops for want of another value says which (`try \
    bluebox set ...`) when it stops, and `bluebox report <app> <option> <value> --why <text>` prints \
    a report of it, with the row it would make.

    ## Options

    | Option | Set with | A known value applies |
    | --- | --- | --- |

    """
    for o in compatOptions {
        let how = o.isSetting ? "`bluebox set <app> \(o.name) <value>`" : "`bluebox run <app> --\(o.name) <value>`"
        out += "| \(o.name) | \(how) | \(cell(o.applies)) |\n"
    }
    out += """

    ## Programs

    | Program | Creator | Version | Option | Value | Why |
    | --- | --- | --- | --- | --- | --- |

    """
    for r in compatibilityMatrix {
        var known = r.deskAccessory.map { "desk accessory \"\($0)\"" } ?? r.creatorText.map { "`\($0)`" } ?? ""
        if let t = r.key?.type { known += " type `\(fourCharacters(t))`" }
        if let n = r.key?.name { known += " named \"\(n)\"" }
        let accepts = r.accepts.map { " (when not at \($0.joined(separator: ", ")))" } ?? ""
        out += "| \(cell(r.program)) | \(cell(known)) | \(r.versionText) | \(r.option) | \(r.value)\(accepts) | \(cell(r.why)) |\n"
    }
    return out
}

// MARK: Reporting on GitHub

/// Where compatibility reports go: the Blue Box repository's issues, through
/// the compat-report issue form (.github/ISSUE_TEMPLATE/compat-report.yml).
public let compatReportRepository = "zenwheel/bluebox"
public let compatReportTemplate = "compat-report.yml"
/// The longest new-issue URL made: GitHub refuses much past 8 KB.
public let compatReportURLLimit = 8000

extension CompatReport {
    /// The report as JSON, keys sorted (what the issue form's JSON field
    /// holds and scripts/compat-reports.sh reads).
    public var json: String {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
        return (try? enc.encode(self)).flatMap { String(data: $0, encoding: .utf8) } ?? "{}"
    }

    /// The issue's title: "Prince of Persia 1.1 needs depth 8".
    public var issueTitle: String {
        "\(program)\(version.map { " " + $0 } ?? "")"
            + (option.map { o in " needs \(o)\(value.map { " " + $0 } ?? "")" } ?? ": compatibility report")
    }
}

/// The URL of a new issue prefilled with the report, each issue form field
/// by its id.  The JSON copy drops what it can (the known rows, then the
/// options) to keep the URL within compatReportURLLimit, and the free text
/// is cut last.
public func compatIssueURL(_ report: CompatReport, whatHappened: String = "") -> URL {
    // Query values encoded for GitHub: everything but unreserved characters.
    let allowed = CharacterSet(charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~")
    func make(_ r: CompatReport, _ text: String) -> String {
        let fields: [(String, String)] = [
            ("template", compatReportTemplate), ("labels", "compat-report"), ("title", r.issueTitle),
            ("program", r.program), ("creator", r.creator), ("creator-code", r.creatorCode), ("type", r.type),
            ("version", r.version ?? "none"), ("option", r.option ?? ""), ("value", r.value ?? ""),
            ("reason", r.reason ?? ""), ("bluebox-version", r.blueBoxVersion),
            ("stop", [r.lastStop, r.hint].compactMap { $0 }.joined(separator: "\n")),
            ("what-happened", text), ("report-json", r.json),
        ]
        let query = fields.filter { !$0.1.isEmpty }.map { k, v in
            "\(k)=\(v.addingPercentEncoding(withAllowedCharacters: allowed) ?? "")"
        }.joined(separator: "&")
        return "https://github.com/\(compatReportRepository)/issues/new?\(query)"
    }
    var r = report, text = whatHappened
    var url = make(r, text)
    if url.count > compatReportURLLimit { r.known = []; url = make(r, text) }
    if url.count > compatReportURLLimit { r.options = r.options.filter { $0.from != "built-in" }; url = make(r, text) }
    if url.count > compatReportURLLimit { r.options = []; url = make(r, text) }
    while url.count > compatReportURLLimit, !text.isEmpty {
        text = String(text.dropLast(max(1, (url.count - compatReportURLLimit) / 3 + 1)))
        url = make(r, text)
    }
    return URL(string: url)!
}
