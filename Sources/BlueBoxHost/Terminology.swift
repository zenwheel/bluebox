// A classic program's scripting terminology ('aete') as a macOS scripting
// definition (sdef), for the bundle `bluebox install` makes: Script
// Editor shows it as the program's dictionary and osascript compiles
// `tell application "Scriptable Text Editor" to get word 1 of document 1`
// with it.
//
// The 'aete' format is Inside Macintosh: Interapplication Communication's
// (chapter 8, "The Apple Event Terminology Extension"); each part maps to
// the sdef as the Open Scripting Architecture's own conversion maps it:
// suites with their events (commands) and parameters, classes with their
// properties and elements (and the elements' key forms as accessors),
// plural names from the class entries marked plural, inheritance from the
// 'c@#^' property, enumerations, and the flags (optional, list,
// enumerated, read-write).  A suite named and left empty stands for the
// system's suite of that ID ('aeut'): Blue Box's own standard terminology
// (Generators/stdterms.py) fills it in.

import Foundation
import Toolbox

public struct Terminology: Equatable, Sendable {
    public struct Parameter: Equatable, Sendable {
        public var name: String, key: UInt32, type: UInt32, flags: UInt16, description: String
    }
    public struct Event: Equatable, Sendable {
        public var name: String, description: String, eventClass: UInt32, eventID: UInt32
        public var replyType: UInt32, replyDescription: String, replyFlags: UInt16
        public var directType: UInt32, directDescription: String, directFlags: UInt16
        public var parameters: [Parameter]
    }
    public struct Property: Equatable, Sendable {
        public var name: String, code: UInt32, type: UInt32, flags: UInt16, description: String
    }
    public struct Element: Equatable, Sendable {
        public var type: UInt32, keyForms: [UInt32]
    }
    public struct Class: Equatable, Sendable {
        public var name: String, code: UInt32, description: String
        public var properties: [Property], elements: [Element]
    }
    public struct Comparison: Equatable, Sendable {
        public var name: String, code: UInt32, description: String
    }
    public struct Enumerator: Equatable, Sendable {
        public var name: String, code: UInt32, description: String
    }
    public struct Enumeration: Equatable, Sendable {
        public var code: UInt32, enumerators: [Enumerator]
    }
    public struct Suite: Equatable, Sendable {
        public var name: String, description: String, code: UInt32, level: Int16, version: Int16
        public var events: [Event], classes: [Class], comparisons: [Comparison], enumerations: [Enumeration]
        public var isEmpty: Bool { events.isEmpty && classes.isEmpty && comparisons.isEmpty && enumerations.isEmpty }
    }

    public var majorVersion: UInt8, minorVersion: UInt8, language: Int16, script: Int16
    public var suites: [Suite]

    // Flags (AEUserTermTypes.h): bit 15 is the high bit.
    public static let optional: UInt16 = 0x8000
    public static let listOfItems: UInt16 = 0x4000
    public static let enumerated: UInt16 = 0x2000
    public static let readWrite: UInt16 = 0x1000
    public static let plural: UInt16 = 0x0001

    /// An 'aete' (or 'aeut') resource; nil if it is cut short.
    public init?(_ bytes: [UInt8]) {
        var r = Reader(bytes: bytes)
        guard let major = r.u8(), let minor = r.u8(), let language = r.i16(), let script = r.i16(),
              let count = r.count() else { return nil }
        majorVersion = major
        minorVersion = minor
        self.language = language
        self.script = script
        r.encoding = Terminology.encoding(script: script)
        suites = []
        for _ in 0..<count {
            guard let suite = r.suite() else { return nil }
            suites.append(suite)
        }
    }

    public init(language: Int16 = 0, script: Int16 = 0, suites: [Suite]) {
        majorVersion = 1
        minorVersion = 0
        self.language = language
        self.script = script
        self.suites = suites
    }

    /// The text encoding of a script code (the Mac encodings' numbers are
    /// their script codes).
    static func encoding(script: Int16) -> String.Encoding {
        #if canImport(Darwin)
        let cf = CFStringEncoding(UInt32(max(0, Int(script))))
        let ns = CFStringConvertEncodingToNSStringEncoding(cf)
        return ns == UInt(kCFStringEncodingInvalidId) ? .macOSRoman : String.Encoding(rawValue: ns)
        #else
        // Foundation elsewhere has none of the Mac encodings but Roman and
        // Japanese.
        return script == 1 ? .shiftJIS : .macOSRoman
        #endif
    }

    /// Blue Box's standard suites (stdterms.h), as the system's 'aeut'.
    public static let standard: Terminology = {
        let bytes = Array(UnsafeBufferPointer(start: bb_standard_terminology_ptr(),
                                              count: Int(bb_standard_terminology_size)))
        return Terminology(bytes)!
    }()

    /// The program's suites with the empty ones filled from the standard
    /// suites of the same ID (the program's name and description kept).
    public func filledFromStandard() -> Terminology {
        var t = self
        let standard = Terminology.standard.suites
        t.suites = suites.map { suite in
            guard suite.isEmpty, var fill = standard.first(where: { $0.code == suite.code }) else { return suite }
            fill.name = suite.name.isEmpty ? fill.name : suite.name
            fill.description = suite.description.isEmpty ? fill.description : suite.description
            return fill
        }
        return t
    }
}

private struct Reader {
    let bytes: [UInt8]
    var at = 0
    var encoding = String.Encoding.macOSRoman

    init(bytes: [UInt8]) { self.bytes = bytes }

    mutating func u8() -> UInt8? {
        guard at < bytes.count else { return nil }
        defer { at += 1 }
        return bytes[at]
    }
    mutating func i16() -> Int16? {
        guard at + 2 <= bytes.count else { return nil }
        defer { at += 2 }
        return Int16(bitPattern: UInt16(bytes[at]) << 8 | UInt16(bytes[at + 1]))
    }
    mutating func u16() -> UInt16? { i16().map { UInt16(bitPattern: $0) } }
    mutating func count() -> Int? { i16().map { max(0, Int($0)) } }
    mutating func ostype() -> UInt32? {
        guard at + 4 <= bytes.count else { return nil }
        defer { at += 4 }
        return bytes[at..<at + 4].reduce(0) { $0 << 8 | UInt32($1) }
    }
    mutating func pstr() -> String? {
        guard let n = u8(), at + Int(n) <= bytes.count else { return nil }
        defer { at += Int(n) }
        let raw = bytes[at..<at + Int(n)]
        // MacRoman by Blue Box's own table: Foundation's elsewhere than
        // Darwin is another encoding under that name.
        if encoding == .macOSRoman { return macRomanString(raw) }
        return String(data: Data(raw), encoding: encoding) ?? macRomanString(raw)
    }
    mutating func align() { at += at & 1 }

    mutating func suite() -> Terminology.Suite? {
        guard let name = pstr(), let desc = pstr() else { return nil }
        align()
        guard let code = ostype(), let level = i16(), let version = i16(), let nevents = count() else { return nil }
        var suite = Terminology.Suite(name: name, description: desc, code: code, level: level, version: version,
                                      events: [], classes: [], comparisons: [], enumerations: [])
        for _ in 0..<nevents {
            guard let e = event() else { return nil }
            suite.events.append(e)
        }
        guard let nclasses = count() else { return nil }
        for _ in 0..<nclasses {
            guard let c = classEntry() else { return nil }
            suite.classes.append(c)
        }
        guard let ncomps = count() else { return nil }
        for _ in 0..<ncomps {
            guard let n = pstr() else { return nil }
            align()
            guard let c = ostype(), let d = pstr() else { return nil }
            align()
            suite.comparisons.append(.init(name: n, code: c, description: d))
        }
        guard let nenums = count() else { return nil }
        for _ in 0..<nenums {
            guard let c = ostype(), let n = count() else { return nil }
            var e = Terminology.Enumeration(code: c, enumerators: [])
            for _ in 0..<n {
                guard let name = pstr() else { return nil }
                align()
                guard let ic = ostype(), let d = pstr() else { return nil }
                align()
                e.enumerators.append(.init(name: name, code: ic, description: d))
            }
            suite.enumerations.append(e)
        }
        return suite
    }

    mutating func event() -> Terminology.Event? {
        guard let name = pstr(), let desc = pstr() else { return nil }
        align()
        guard let cls = ostype(), let id = ostype(), let rtype = ostype(), let rdesc = pstr() else { return nil }
        align()
        guard let rflags = u16(), let dtype = ostype(), let ddesc = pstr() else { return nil }
        align()
        guard let dflags = u16(), let n = count() else { return nil }
        var params: [Terminology.Parameter] = []
        for _ in 0..<n {
            guard let pname = pstr() else { return nil }
            align()
            guard let key = ostype(), let type = ostype(), let pdesc = pstr() else { return nil }
            align()
            guard let flags = u16() else { return nil }
            params.append(.init(name: pname, key: key, type: type, flags: flags, description: pdesc))
        }
        return .init(name: name, description: desc, eventClass: cls, eventID: id, replyType: rtype,
                     replyDescription: rdesc, replyFlags: rflags, directType: dtype, directDescription: ddesc,
                     directFlags: dflags, parameters: params)
    }

    mutating func classEntry() -> Terminology.Class? {
        guard let name = pstr() else { return nil }
        align()
        guard let code = ostype(), let desc = pstr() else { return nil }
        align()
        guard let nprops = count() else { return nil }
        var c = Terminology.Class(name: name, code: code, description: desc, properties: [], elements: [])
        for _ in 0..<nprops {
            guard let pname = pstr() else { return nil }
            align()
            guard let pc = ostype(), let type = ostype(), let pdesc = pstr() else { return nil }
            align()
            guard let flags = u16() else { return nil }
            c.properties.append(.init(name: pname, code: pc, type: type, flags: flags, description: pdesc))
        }
        guard let nelems = count() else { return nil }
        for _ in 0..<nelems {
            guard let type = ostype(), let nforms = count() else { return nil }
            var forms: [UInt32] = []
            for _ in 0..<nforms {
                guard let f = ostype() else { return nil }
                forms.append(f)
            }
            c.elements.append(.init(type: type, keyForms: forms))
        }
        return c
    }
}

// MARK: - Choosing a program's terminology

extension Terminology {
    /// The program's terminology: of its 'aete' resources, the one in
    /// English or the system's language (ID 0 is the default one), else
    /// the first that reads.
    public static func of(fork: ResourceFork) -> Terminology? {
        let all = fork.ids("aete").compactMap { id in fork["aete", id].flatMap(Terminology.init).map { (id, $0) } }
        if let english = all.first(where: { $0.1.language == 0 }) { return english.1 }
        if let first = all.first(where: { $0.0 == 0 }) { return first.1 }
        return all.first?.1
    }

    /// Several terminologies (a program's and its plug-ins', as GetAETE
    /// answers) as one.
    public static func merged(_ list: [Terminology]) -> Terminology? {
        guard var first = list.first else { return nil }
        for t in list.dropFirst() { first.suites += t.suites }
        return first
    }

    /// The 'scsz' resource's flags: kLaunchToGetTerminology (bit 15) says
    /// the terminology comes from the running program (GetAETE).
    public static func launchToGetTerminology(fork: ResourceFork) -> Bool {
        guard let id = fork.ids("scsz").first, let r = fork["scsz", id], r.count >= 2 else { return false }
        return r[0] & 0x80 != 0
    }
}

// MARK: - The scripting definition

/// The sdef's own names for the Apple Event Registry's types.
private let builtinTypes: [String: String] = [
    "TEXT": "text", "itxt": "text", "utxt": "text", "intl": "text", "STXT": "text", "cstr": "text",
    "long": "integer", "shor": "integer", "magn": "integer", "comp": "double integer",
    "doub": "real", "sing": "real", "exte": "real", "fixd": "real", "nmbr": "number",
    "bool": "boolean", "ldt ": "date", "alis": "alias", "fss ": "file", "file": "file", "fsrf": "file",
    "furl": "file", "list": "list", "reco": "record", "obj ": "specifier", "insl": "location specifier",
    "ctxt": "text", "char": "text", "****": "any", "type": "type", "enum": "constant", "prop": "property", "QDpt": "point",
    "qdrt": "rectangle", "cRGB": "RGB color", "PICT": "picture", "msng": "missing value",
]

/// Key forms as the sdef's accessors.
private let accessors: [String: String] = [
    "indx": "index", "abso": "index", "name": "name", "ID  ": "id", "rang": "range", "rele": "relative",
    "test": "test", "whos": "test",
]

private func codeString(_ c: UInt32) -> String {
    let bytes = (0..<4).map { UInt8((c >> UInt32(24 - $0 * 8)) & 0xFF) }
    return macRomanString(bytes)
}

/// A code as the sdef writes it: its characters, or 0x and hex digits
/// when they are not plain ASCII.
private func sdefCode(_ c: UInt32) -> String {
    let bytes = (0..<4).map { UInt8((c >> UInt32(24 - $0 * 8)) & 0xFF) }
    if bytes.allSatisfy({ $0 >= 0x20 && $0 < 0x7F }) { return xml(String(decoding: bytes, as: UTF8.self)) }
    return String(format: "0x%08X", c)
}

private func xml(_ s: String) -> String {
    var out = ""
    for ch in s.unicodeScalars {
        switch ch {
        case "&": out += "&amp;"
        case "<": out += "&lt;"
        case ">": out += "&gt;"
        case "\"": out += "&quot;"
        case "\r", "\n", "\t": out += " "
        default: out += ch.value < 0x20 || ch.value == 0x7F ? "" : String(ch)
        }
    }
    return out
}

extension Terminology {
    /// Whether the program answers Do Script ('misc'/'dosc') by its own
    /// account.
    public var hasDoScript: Bool {
        suites.contains { $0.events.contains { $0.eventClass == 0x6D69_7363 && $0.eventID == 0x646F_7363 } }
    }

    /// The sdef for the bundle.  Empty standard suites are filled in.
    public func sdef(title: String) -> String {
        var w = SdefWriter(terminology: filledFromStandard(), title: title)
        let sdef = w.write()
        return sdef.contains("<suite ") ? sdef : Terminology.minimalSdef(title: title) // an empty 'aete'

    }

    /// The sdef of a program that says nothing of its terms: the Required
    /// Suite's events, which every program that takes Apple Events
    /// handles, and Do Script, which goes to the program as it is.
    public static func minimalSdef(title: String) -> String {
        var t = Terminology(suites: [])
        if var reqd = standard.suites.first(where: { $0.code == 0x7265_7164 }) { // 'reqd'
            reqd.events = reqd.events.filter { $0.eventClass == 0x6165_7674 } // 'aevt'
            t.suites.append(reqd)
        }
        if let misc = standard.suites.first(where: { $0.code == 0x6D69_7363 }) { // 'misc'
            var classic = misc
            classic.name = "Classic Suite"
            classic.description = "Apple Events for the classic application."
            classic.events = misc.events.filter { $0.eventID == 0x646F_7363 } // 'dosc'
            classic.events = classic.events.map {
                var e = $0
                e.description = "Send the classic application a script to run."
                e.directType = 0x5445_5854 // 'TEXT'
                e.directDescription = "The script, in the application's own language."
                e.replyType = 0x5445_5854
                e.replyDescription = "The application's result."
                return e
            }
            t.suites.append(classic)
        }
        var w = SdefWriter(terminology: t, title: title)
        return w.write()
    }
}

private struct SdefWriter {
    let terminology: Terminology
    let title: String
    var classNames: [UInt32: String] = [:]
    var pluralNames: [UInt32: String] = [:]
    var enumNames: [UInt32: String] = [:]
    var typeNames: [UInt32: String] = [:] // the Type Names suite's
    var valueTypes: [UInt32: String] = [:] // codes named here, declared at the end

    init(terminology raw: Terminology, title: String) {
        let terminology = SdefWriter.withTerms(raw)
        self.terminology = terminology
        self.title = title
        for suite in terminology.suites {
            for c in suite.classes {
                let isPlural = c.properties.contains { $0.code == 0x6340_2321 && $0.flags & Terminology.plural != 0 }
                if suite.code == 0x7470_6E6D { // 'tpnm': names of types, not classes
                    if typeNames[c.code] == nil { typeNames[c.code] = c.name }
                } else if isPlural {
                    if pluralNames[c.code] == nil { pluralNames[c.code] = c.name }
                } else if classNames[c.code] == nil, !c.name.isEmpty {
                    classNames[c.code] = c.name
                }
            }
            for e in suite.enumerations where enumNames[e.code] == nil && e.enumerators.contains(where: { !$0.name.isEmpty }) {
                enumNames[e.code] = enumName(e.code)
            }
        }
        // Codes the program uses without naming them: the standard
        // suites' names (a 'cwor' is a word, a 'docu' a document), and
        // AppleScript's for its item and script classes.
        for suite in Terminology.standard.suites {
            for c in suite.classes where typeNames[c.code] == nil {
                let isPlural = c.properties.contains { $0.code == 0x6340_2321 }
                if !isPlural { typeNames[c.code] = c.name }
            }
        }
        if typeNames[0x636F_626A] == nil { typeNames[0x636F_626A] = "item" } // 'cobj'
        if typeNames[0x7363_7074] == nil { typeNames[0x7363_7074] = "script" } // 'scpt'

    }

    /// A name as the sdef's terms are written (NMTOKENS: letters,
    /// digits, '.', '-', '_' and ':', in words): Adobe's plug-ins' localized
    /// names ("$$$/AETE/Extrude/Size=&Size") as their English text, '/' as
    /// '-', other marks left out.
    static func term(_ raw: String) -> String {
        var s = raw
        if s.hasPrefix("$$$/"), let eq = s.firstIndex(of: "=") { s = String(s[s.index(after: eq)...]) }
        s = s.replacingOccurrences(of: "&", with: "")
        var out = ""
        for ch in s.unicodeScalars {
            if isNameChar(ch) {
                out.unicodeScalars.append(ch)
            } else if ch == "/" {
                out += "-"
            } else if ch == " " || ch == "\t" {
                out += " "
            }
        }
        return out.split(separator: " ").joined(separator: " ")
    }

    /// XML's name characters (XML 1.0, fifth edition), which NMTOKENS
    /// are made of.
    static func isNameChar(_ c: Unicode.Scalar) -> Bool {
        switch c.value {
        case 0x30...0x39, 0x41...0x5A, 0x61...0x7A, 0x2D, 0x2E, 0x3A, 0x5F, 0xB7, 0xC0...0xD6, 0xD8...0xF6,
             0xF8...0x37D, 0x37F...0x1FFF, 0x200C...0x200D, 0x203F...0x2040, 0x2070...0x218F, 0x2C00...0x2FEF,
             0x3001...0xD7FF, 0xF900...0xFDCF, 0xFDF0...0xFFFD, 0x10000...0xEFFFF:
            return true
        default:
            return false
        }
    }

    /// The terminology with every name made a term.
    static func withTerms(_ t: Terminology) -> Terminology {
        var t = t
        for i in t.suites.indices {
            t.suites[i].name = term(t.suites[i].name)
            for j in t.suites[i].events.indices {
                t.suites[i].events[j].name = term(t.suites[i].events[j].name)
                for k in t.suites[i].events[j].parameters.indices {
                    t.suites[i].events[j].parameters[k].name = term(t.suites[i].events[j].parameters[k].name)
                }
            }
            for j in t.suites[i].classes.indices {
                t.suites[i].classes[j].name = term(t.suites[i].classes[j].name)
                for k in t.suites[i].classes[j].properties.indices {
                    t.suites[i].classes[j].properties[k].name = term(t.suites[i].classes[j].properties[k].name)
                }
            }
            for j in t.suites[i].enumerations.indices {
                for k in t.suites[i].enumerations[j].enumerators.indices {
                    t.suites[i].enumerations[j].enumerators[k].name = term(t.suites[i].enumerations[j].enumerators[k].name)
                }
            }
        }
        return t
    }

    /// A code as part of a term: its characters, or its hex digits.
    private func codeTerm(_ code: UInt32) -> String {
        let s = SdefWriter.term(codeString(code)).replacingOccurrences(of: " ", with: "")
        return s.count == codeString(code).trimmingCharacters(in: .whitespaces).count && !s.isEmpty
            ? s : String(format: "%08X", code)
    }

    private func enumName(_ code: UInt32) -> String {
        let s = codeString(code).trimmingCharacters(in: .whitespaces)
        let plain = s.unicodeScalars.allSatisfy { ($0.properties.isAlphabetic && SdefWriter.isNameChar($0)) || $0 == " " }
        return plain && !s.isEmpty && builtinTypes.values.firstIndex(of: s) == nil ? s : "enum_" + codeTerm(code)
    }

    /// A type's name in the sdef.
    private mutating func typeName(_ code: UInt32, enumerated: Bool) -> String {
        if enumerated, let e = enumNames[code] { return e }
        if let c = classNames[code] { return c }
        if let b = builtinTypes[codeString(code)] { return b }
        if let e = enumNames[code] { return e }
        if let v = valueTypes[code] { return v }
        let name = typeNames[code].flatMap { n in
            classNames.values.contains(n) || builtinTypes.values.contains(n) || valueTypes.values.contains(n) ? nil : n
        } ?? "type_" + codeTerm(code)
        valueTypes[code] = name
        return name
    }

    /// The type attribute, or a list's <type> element.
    private mutating func typeAttributes(_ code: UInt32, flags: UInt16) -> (attr: String, inner: String) {
        let name = xml(typeName(code, enumerated: flags & Terminology.enumerated != 0))
        if flags & Terminology.listOfItems != 0 { return ("", "<type type=\"\(name)\" list=\"yes\"/>") }
        return (" type=\"\(name)\"", "")
    }

    mutating func write() -> String {
        var out = """
            <?xml version="1.0" encoding="UTF-8"?>
            <!DOCTYPE dictionary SYSTEM "file://localhost/System/Library/DTDs/sdef.dtd">
            <!-- From the classic program's 'aete' (language \(terminology.language), script \(terminology.script)), \
            by bluebox install. -->
            <dictionary title="\(xml(title)) Terminology">

            """
        var seenCommands: [String: String] = [:] // code -> name first given
        var seenClasses: Set<UInt32> = []
        var seenEnums: Set<UInt32> = []
        for suite in terminology.suites {
            var body = ""
            for e in suite.events {
                let code = sdefCode(e.eventClass) + sdefCode(e.eventID)
                let rawCode = codeString(e.eventClass) + codeString(e.eventID)
                if let first = seenCommands[rawCode] {
                    if first != e.name, !e.name.isEmpty {
                        body += "    <command name=\"\(xml(e.name))\" code=\"\(code)\" hidden=\"yes\"/>\n"
                    }
                    continue
                }
                guard !e.name.isEmpty else { continue }
                seenCommands[rawCode] = e.name
                body += command(e, code: code)
            }
            for c in suite.classes {
                let isPlural = c.properties.contains { $0.code == 0x6340_2321 && $0.flags & Terminology.plural != 0 }
                if isPlural || c.name.isEmpty || suite.code == 0x7470_6E6D { continue }
                if seenClasses.contains(c.code) {
                    let extra = classBody(c)
                    if !extra.isEmpty, let name = classNames[c.code] {
                        body += "    <class-extension extends=\"\(xml(name))\">\n\(extra)    </class-extension>\n"
                    }
                    continue
                }
                seenClasses.insert(c.code)
                body += classElement(c)
            }
            for e in suite.enumerations
            where !seenEnums.contains(e.code) && e.enumerators.contains(where: { !$0.name.isEmpty }) {
                seenEnums.insert(e.code)
                body += "    <enumeration name=\"\(xml(enumNames[e.code] ?? ""))\" code=\"\(sdefCode(e.code))\">\n"
                var names: Set<String> = []
                for item in e.enumerators where !item.name.isEmpty && names.insert(item.name).inserted {
                    body += "      <enumerator name=\"\(xml(item.name))\" code=\"\(sdefCode(item.code))\""
                        + description(item.description) + "/>\n"
                }
                body += "    </enumeration>\n"
            }
            // Comparison operators have no sdef form: AppleScript has its
            // own (=, contains, starts with ...), which send these codes.
            let hidden = suite.code == 0x7470_6E6D ? " hidden=\"yes\"" : ""
            if body.isEmpty { continue }
            let name = suite.name.isEmpty ? codeString(suite.code) : suite.name
            out += "  <suite name=\"\(xml(name))\" code=\"\(sdefCode(suite.code))\"\(description(suite.description))\(hidden)>\n"
            out += body
            out += "  </suite>\n"
        }
        if !valueTypes.isEmpty {
            out += "  <suite name=\"Type Names\" code=\"tpnm\" hidden=\"yes\">\n"
            for (code, name) in valueTypes.sorted(by: { $0.value < $1.value }) {
                out += "    <value-type name=\"\(xml(name))\" code=\"\(sdefCode(code))\" hidden=\"yes\"/>\n"
            }
            out += "  </suite>\n"
        }
        out += "</dictionary>\n"
        return out
    }

    private func description(_ s: String) -> String {
        s.isEmpty ? "" : " description=\"\(xml(s))\""
    }

    private mutating func command(_ e: Terminology.Event, code: String) -> String {
        var s = "    <command name=\"\(xml(e.name))\" code=\"\(code)\"\(description(e.description))>\n"
        if e.directType != 0x6E75_6C6C { // 'null': none
            let (attr, inner) = typeAttributes(e.directType, flags: e.directFlags)
            let opt = e.directFlags & Terminology.optional != 0 ? " optional=\"yes\"" : ""
            s += "      <direct-parameter\(attr)\(opt)\(description(e.directDescription))"
            s += inner.isEmpty ? "/>\n" : ">\(inner)</direct-parameter>\n"
        }
        var names: Set<String> = []
        for p in e.parameters where !p.name.isEmpty && names.insert(p.name).inserted {
            let (attr, inner) = typeAttributes(p.type, flags: p.flags)
            let opt = p.flags & Terminology.optional != 0 ? " optional=\"yes\"" : ""
            s += "      <parameter name=\"\(xml(p.name))\" code=\"\(sdefCode(p.key))\"\(attr)\(opt)"
                + description(p.description)
            s += inner.isEmpty ? "/>\n" : ">\(inner)</parameter>\n"
        }
        if e.replyType != 0x6E75_6C6C {
            let (attr, inner) = typeAttributes(e.replyType, flags: e.replyFlags)
            s += "      <result\(attr)\(description(e.replyDescription))"
            s += inner.isEmpty ? "/>\n" : ">\(inner)</result>\n"
        }
        return s + "    </command>\n"
    }

    private mutating func classElement(_ c: Terminology.Class) -> String {
        var attrs = "name=\"\(xml(c.name))\" code=\"\(sdefCode(c.code))\"\(description(c.description))"
        if let plural = pluralNames[c.code], plural != c.name { attrs += " plural=\"\(xml(plural))\"" }
        if let parent = c.properties.first(where: { $0.code == 0x6340_235E }) { // 'c@#^': inherits
            let name = typeName(parent.type, enumerated: false)
            if name != c.name { attrs += " inherits=\"\(xml(name))\"" }
        }
        let body = classBody(c)
        return body.isEmpty ? "    <class \(attrs)/>\n" : "    <class \(attrs)>\n\(body)    </class>\n"
    }

    private mutating func classBody(_ c: Terminology.Class) -> String {
        var s = ""
        var elements: Set<UInt32> = []
        for e in c.elements where elements.insert(e.type).inserted {
            let name = xml(typeName(e.type, enumerated: false))
            var forms: [String] = []
            for f in e.keyForms {
                if let a = accessors[codeString(f)], !forms.contains(a) { forms.append(a) }
            }
            if forms.isEmpty {
                s += "      <element type=\"\(name)\"/>\n"
            } else {
                s += "      <element type=\"\(name)\">"
                    + forms.map { "<accessor style=\"\($0)\"/>" }.joined() + "</element>\n"
            }
        }
        var names: Set<String> = []
        for p in c.properties where !p.name.isEmpty && p.code != 0x6340_2321 && p.code != 0x6340_235E {
            guard names.insert(p.name).inserted else { continue }
            let (attr, inner) = typeAttributes(p.type, flags: p.flags)
            let access = p.flags & Terminology.readWrite != 0 ? "" : " access=\"r\""
            s += "      <property name=\"\(xml(p.name))\" code=\"\(sdefCode(p.code))\"\(attr)\(access)"
                + description(p.description)
            s += inner.isEmpty ? "/>\n" : ">\(inner)</property>\n"
        }
        return s
    }
}

#if os(macOS)
extension Terminology {
    /// The terminology in a program's flattened reply to Get AETE
    /// ('ascr'/'gdte'): its direct object, one 'aete' or a list of them
    /// (the program's and its plug-ins'), merged.
    public static func list(flattened reply: [UInt8]) -> Terminology? {
        guard reply.count >= 12, ClassicAppleEvents.rd32(reply[...], 0) == ClassicAppleEvents.recordTag else { return nil }
        let aete = ClassicAppleEvents.code("aete")
        for (k, t, d) in ClassicAppleEvents.entries(reply[...], record: true) where k == ClassicAppleEvents.code("----") {
            if t == aete { return Terminology([UInt8](d)) }
            if d.count >= 8, ClassicAppleEvents.rd32(d, d.startIndex) == ClassicAppleEvents.listTag {
                let items = ClassicAppleEvents.entries(d, record: false).filter { $0.1 == aete }
                return merged(items.compactMap { Terminology([UInt8]($0.2)) })
            }
        }
        return nil
    }
}
#endif
