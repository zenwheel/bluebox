// BlueBoxSDKSwift: Swift conveniences over Blue Box's native SDK (docs/SDK.md,
// "The Swift overlay").  The C API stays as it is, re-exported; these only
// make it shorter to call from Swift.

@_exported import BlueBoxSDK

#if !canImport(Darwin)
/// Darwin brings a `Boolean *` in as a pointer to DarwinBoolean; the SDK's
/// Boolean is C's bool elsewhere (BlueBoxSDK.h), a plain Bool, so the same
/// code reads `var ok: DarwinBoolean = false; ... ok.boolValue` on both.
public typealias DarwinBoolean = Bool
public extension Bool {
    var boolValue: Bool { self }
}
#endif

// MARK: - Pascal strings

/// A Pascal string of `s` (MacRoman, at most 255 bytes) as the bytes a
/// `ConstStr255Param` or `StringPtr` takes: `SetWTitle(w, pascal("Hello"))`.
/// The array is 256 bytes long, so a call may also write a `Str255` back
/// into it.
public func pascal(_ s: String) -> [UInt8] {
    let bytes = macRoman(s)
    var p = [UInt8](repeating: 0, count: 256)
    p[0] = UInt8(bytes.count)
    p.replaceSubrange(1 ... bytes.count, with: bytes)
    return p
}

/// `s` as a `Str255` value, for a record's field.
public func str255(_ s: String) -> Str255 {
    var out: Str255 = (0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    let p = pascal(s)
    withUnsafeMutableBytes(of: &out) { $0.copyBytes(from: p) }
    return out
}

/// Calls `body` with a Pascal string of `s` that lasts for the call.
public func withPascalString<R>(_ s: String, _ body: (ConstStr255Param) throws -> R) rethrows -> R {
    let p = pascal(s)
    return try p.withUnsafeBufferPointer { try body($0.baseAddress!) }
}

extension String {
    /// A Pascal string's text (MacRoman).
    public init(pascal p: UnsafePointer<UInt8>) {
        let n = Int(p[0])
        self = String(macRoman: Array(UnsafeBufferPointer(start: p + 1, count: n)))
    }

    public init(pascal s: Str255) {
        var copy = s
        self = withUnsafeBytes(of: &copy) { raw in
            String(macRoman: Array(raw[1 ..< 1 + Int(raw[0])]))
        }
    }

    init(macRoman bytes: [UInt8]) {
        var u = String.UnicodeScalarView()
        for b in bytes {
            u.append(Unicode.Scalar(b < 0x80 ? UInt32(b) : UInt32(macRomanHigh[Int(b) - 0x80]))!)
        }
        self = String(u)
    }
}

/// MacRoman's characters from 0x80 up (no Foundation here: on macOS it
/// would bring Carbon's classic names in beside the SDK's).
let macRomanHigh: [UInt16] = [
    0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
    0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
    0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
    0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
    0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
    0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
    0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
    0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
    0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
    0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
    0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
    0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
    0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
    0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
    0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
]

let macRomanFromScalar: [UInt32: UInt8] = {
    var d: [UInt32: UInt8] = [:]
    for (i, c) in macRomanHigh.enumerated() { d[UInt32(c)] = UInt8(0x80 + i) }
    return d
}()

/// `s` in MacRoman (a character it lacks as '?'), at most 255 bytes.
func macRoman(_ s: String) -> [UInt8] {
    var out: [UInt8] = []
    for u in s.unicodeScalars {
        if out.count == 255 { break }
        out.append(u.value < 0x80 ? UInt8(u.value) : macRomanFromScalar[u.value] ?? 0x3F)
    }
    return out
}

// MARK: - Four-character codes

/// A four-character code (an OSType, ResType, DescType ...) from its text:
/// `fourCC("TEXT")`.
public func fourCC(_ s: String) -> OSType {
    let b = Array(macRoman(s).prefix(4)) + [UInt8](repeating: 0x20, count: max(0, 4 - s.utf8.count))
    return OSType(b[0]) << 24 | OSType(b[1]) << 16 | OSType(b[2]) << 8 | OSType(b[3])
}

/// A four-character code's text.
public func fourCCString(_ code: OSType) -> String {
    String(macRoman: [UInt8(code >> 24 & 0xFF), UInt8(code >> 16 & 0xFF), UInt8(code >> 8 & 0xFF), UInt8(code & 0xFF)])
}
