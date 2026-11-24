// Apple Events from macOS to the classic program, and its replies back.
//
// Every event the program's bundle receives (AppleScript's `get word 1 of
// document 1`, `set`, `count`, `make new`, `delete`, `whose` filters) is
// turned into the Apple Event Manager's flattened form (aem.c: 'BRec' and
// 'BLst' containers of keyword, type, length and data) and queued for the
// program; its reply comes back the same way and is turned into the host
// reply.  Descriptors on the host keep numbers in the host's byte order
// and text as Unicode; the guest's are big-endian and MacRoman, files are
// FSSpecs and aliases.  So each descriptor is converted:
//   - records of any type (object specifiers 'obj ', ranges 'rang',
//     comparisons 'cmpd' and logical terms 'logi' of whose clauses,
//     insertion locations 'insl', styled text 'STXT' and the rest) and
//     lists, item by item, keeping their types;
//   - text ('utxt', 'utf8', 'TEXT', 'cstr', 'pstr', 'itxt') as MacRoman
//     'TEXT' with Mac line ends; back as Unicode text ('STXT' and 'itxt'
//     as their text, in their script's encoding);
//   - numbers, booleans, dates ('ldt '), points, rectangles, colours,
//     four-character codes (types, enumerations, properties, keywords,
//     ordinals) byte-swapped; 'exte' and 'fixd' back as reals;
//   - files (file URLs, aliases, bookmarks, FSRefs) as host paths, which
//     the guest makes FSSpecs or aliases on Blue Box's volumes ('bbfp');
//     back as file URLs (or aliases).
// The reply's error number and message come back as keyErrorNumber and
// keyErrorString.

#if os(macOS)
import Foundation
import ForkStore
import Toolbox

public enum ClassicAppleEvents {
    static let recordTag: UInt32 = 0x4252_6563 // 'BRec'
    static let listTag: UInt32 = 0x424C_7374 // 'BLst'

    // MARK: Host to guest

    /// A host Apple Event as the guest's Apple Event Manager takes it from
    /// another process.
    public static func flatten(event: NSAppleEventDescriptor, wantsReply: Bool) -> [UInt8] {
        var attrs: [(UInt32, UInt32, [UInt8])] = []
        attrs.append((code("evcl"), code("type"), be32(event.eventClass)))
        attrs.append((code("evid"), code("type"), be32(event.eventID)))
        attrs.append((code("addr"), code("sign"), be32(code("MACS")))) // from outside, as from the Finder
        attrs.append((code("rtid"), code("shor"), be16(UInt16(bitPattern: event.returnID))))
        attrs.append((code("esrc"), code("shor"), be16(3))) // kAELocalProcess
        if wantsReply { attrs.append((code("repq"), code("bool"), [1])) }
        // What the guest's handlers may ask of the event: its interaction
        // level, timeout, considerations and subject.
        for key in ["inte", "timo", "csig", "cons", "subj", "tran"] {
            if let a = event.attributeDescriptor(forKeyword: code(key)) {
                let (t, d) = encode(a)
                attrs.append((code(key), t, d))
            }
        }
        var params: [(UInt32, UInt32, [UInt8])] = []
        let n = event.numberOfItems
        if n > 0 {
            for i in 1...n {
                guard let item = event.atIndex(i) else { continue }
                let (t, d) = encode(item)
                params.append((event.keywordForDescriptor(at: i), t, d))
            }
        }
        var out = be32(recordTag) + be32(UInt32(attrs.count)) + be32(UInt32(params.count))
        for (k, t, d) in attrs + params { entry(&out, k, t, d) }
        return out
    }

    private static func entry(_ out: inout [UInt8], _ key: UInt32, _ type: UInt32, _ data: [UInt8]) {
        out += be32(key) + be32(type) + be32(UInt32(data.count)) + data
        if data.count & 1 != 0 { out.append(0) }
    }

    /// A host descriptor as the guest keeps it: its type and data.
    public static func encode(_ d: NSAppleEventDescriptor) -> (UInt32, [UInt8]) {
        let type = d.descriptorType
        switch fourCC(type) {
        case "list":
            var out = be32(listTag) + be32(UInt32(max(0, d.numberOfItems)))
            if d.numberOfItems > 0 {
                for i in 1...d.numberOfItems {
                    let (t, data) = d.atIndex(i).map(encode) ?? (code("null"), [])
                    entry(&out, 0, t, data)
                }
            }
            return (type, out)
        case "STXT" where d.isRecordDescriptor: // styled text: its text, as classic programs take it
            if let text = d.forKeyword(code("ktxt")) { return encode(text) }
        case "utxt", "utf8", "TEXT", "cstr", "pstr", "itxt", "STXT":
            return (code("TEXT"), macRoman(d.stringValue ?? ""))
        case "furl", "fsrf", "alis", "bmrk", "fss ":
            if let url = d.fileURLValue {
                let original = ["alis", "bmrk"].contains(fourCC(type)) ? code("alis") : code("fss ")
                return (code("bbfp"), be32(original) + Array(url.path.utf8))
            }
        case "null": return (type, [])
        case "true", "fals": return (code("bool"), [type == code("true") ? 1 : 0])
        default: break
        }
        if d.isRecordDescriptor {
            // A record of any type: object specifiers, ranges, whose tests.
            var params: [(UInt32, UInt32, [UInt8])] = []
            if d.numberOfItems > 0 {
                for i in 1...d.numberOfItems {
                    guard let item = d.atIndex(i) else { continue }
                    let (t, data) = encode(item)
                    params.append((d.keywordForDescriptor(at: i), t, data))
                }
            }
            var out = be32(recordTag) + be32(0) + be32(UInt32(params.count))
            for (k, t, data) in params { entry(&out, k, t, data) }
            return (type, out)
        }
        return (type, swapped(type, [UInt8](d.data)))
    }

    /// Numbers and codes between the host's byte order and big-endian
    /// (the same swap both ways).
    static func swapped(_ type: UInt32, _ data: [UInt8]) -> [UInt8] {
        let unit: Int
        switch fourCC(type) {
        case "shor", "ushr", "QDpt", "qdrt", "cRGB", "tr16": unit = 2
        case "long", "magn", "sing", "type", "enum", "prop", "keyw", "abso", "sign", "kpid", "fixd", "psn ",
             "evcl", "evid", "enmr", "osax": unit = 4
        case "doub", "comp", "ldt ", "ucom": unit = 8
        default: return data
        }
        guard data.count % unit == 0, UInt16(1).littleEndian == 1 else { return data }
        var out = data
        var i = 0
        while i < out.count {
            out[i..<i + unit].reverse()
            i += unit
        }
        return out
    }

    // MARK: Guest to host

    /// A flattened descriptor's data (type and bytes) as a host descriptor.
    public static func decode(_ type: UInt32, _ data: ArraySlice<UInt8>) -> NSAppleEventDescriptor {
        let tag = data.count >= 8 ? rd32(data, data.startIndex) : 0
        if tag == listTag {
            let list = NSAppleEventDescriptor.list()
            for (_, t, d) in entries(data, record: false) { list.insert(decode(t, d), at: 0) }
            if type == code("list") { return list }
            return list.coerce(toDescriptorType: type) ?? list
        }
        if tag == recordTag && data.count >= 12 {
            if type == code("STXT") { // styled text: its text
                for (k, t, d) in entries(data, record: true) where k == code("ktxt") { return decode(t, d) }
            }
            let rec = NSAppleEventDescriptor.record()
            for (k, t, d) in entries(data, record: true) { rec.setDescriptor(decode(t, d), forKeyword: k) }
            if type == code("reco") { return rec }
            return rec.coerce(toDescriptorType: type) ?? rec
        }
        let bytes = [UInt8](data)
        switch fourCC(type) {
        case "TEXT", "cstr":
            var b = bytes
            if fourCC(type) == "cstr", let z = b.firstIndex(of: 0) { b = Array(b[..<z]) }
            return NSAppleEventDescriptor(string: fromMacRoman(b, script: 0))
        case "pstr":
            let n = bytes.first.map { min(Int($0), bytes.count - 1) } ?? 0
            return NSAppleEventDescriptor(string: fromMacRoman(Array(bytes.dropFirst().prefix(n)), script: 0))
        case "itxt" where bytes.count >= 4, "intl" where bytes.count >= 4: // script, language, text
            let script = Int16(bitPattern: UInt16(bytes[0]) << 8 | UInt16(bytes[1]))
            return NSAppleEventDescriptor(string: fromMacRoman(Array(bytes.dropFirst(4)), script: script))
        case "bbfp" where bytes.count >= 4:
            let original = rd32(data, data.startIndex)
            let path = String(decoding: bytes.dropFirst(4), as: UTF8.self)
            let url = NSAppleEventDescriptor(fileURL: URL(fileURLWithPath: path))
            if original == code("alis"), let alias = url.coerce(toDescriptorType: code("alis")) { return alias }
            return url
        case "exte" where bytes.count == 10 || bytes.count == 12:
            return NSAppleEventDescriptor(double: extended(bytes))
        case "fixd" where bytes.count == 4:
            return NSAppleEventDescriptor(double: Double(Int32(bitPattern: rd32(data, data.startIndex))) / 65536)
        case "bool" where bytes.count >= 1:
            return NSAppleEventDescriptor(boolean: bytes[0] != 0)
        case "true", "fals":
            return NSAppleEventDescriptor(boolean: type == code("true"))
        case "null":
            return NSAppleEventDescriptor.null()
        default:
            return NSAppleEventDescriptor(descriptorType: type, data: Data(swapped(type, bytes)))
                ?? NSAppleEventDescriptor.null()
        }
    }

    /// The entries of a flattened list or record (a record's parameters;
    /// its attributes are skipped).
    static func entries(_ data: ArraySlice<UInt8>, record: Bool) -> [(UInt32, UInt32, ArraySlice<UInt8>)] {
        let base = data.startIndex
        var at = base + (record ? 12 : 8)
        let nattr = record ? Int(rd32(data, base + 4)) : 0
        let count = nattr + Int(rd32(data, base + (record ? 8 : 4)))
        var out: [(UInt32, UInt32, ArraySlice<UInt8>)] = []
        for i in 0..<count {
            guard at + 12 <= data.endIndex else { break }
            let k = rd32(data, at), t = rd32(data, at + 4), n = Int(rd32(data, at + 8))
            guard at + 12 + n <= data.endIndex else { break }
            if i >= nattr { out.append((k, t, data[(at + 12)..<(at + 12 + n)])) }
            at += 12 + ((n + 1) & ~1)
        }
        return out
    }

    /// The program's reply (flattened, or nil if it was never handled)
    /// into the host's reply: its parameters (the result, the error
    /// number and message, the offending object), and the handler's
    /// error when it put none there.
    public static func fill(reply: NSAppleEventDescriptor, flat: [UInt8]?, error: Int16) {
        var hasError = false
        if let flat, flat.count >= 12, rd32(flat[...], 0) == recordTag {
            for (k, t, d) in entries(flat[...], record: true) {
                var value = decode(t, d)
                if k == code("errn"), let n = Int32(exactly: value.int32Value) {
                    hasError = n != 0
                    value = NSAppleEventDescriptor(int32: n)
                }
                reply.setParam(value, forKeyword: k)
            }
        }
        let err = flat == nil && error == 0 ? -1708 : Int32(error) // errAEEventNotHandled
        if err != 0 && !hasError { reply.setParam(NSAppleEventDescriptor(int32: err), forKeyword: code("errn")) }
    }

    // MARK: Helpers

    static func code(_ s: String) -> UInt32 { s.utf8.reduce(0) { $0 << 8 | UInt32($1) } }

    static func fourCC(_ c: UInt32) -> String {
        String(decoding: (0..<4).map { UInt8((c >> UInt32(24 - $0 * 8)) & 0xFF) }, as: UTF8.self)
    }

    static func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8(v >> 16 & 0xFF), UInt8(v >> 8 & 0xFF), UInt8(v & 0xFF)] }
    static func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }

    static func rd32(_ d: ArraySlice<UInt8>, _ at: Int) -> UInt32 {
        guard at + 4 <= d.endIndex else { return 0 }
        return UInt32(d[at]) << 24 | UInt32(d[at + 1]) << 16 | UInt32(d[at + 2]) << 8 | UInt32(d[at + 3])
    }

    /// Text as MacRoman, with Mac line ends.
    static func macRoman(_ s: String) -> [UInt8] {
        let utf8 = s.replacingOccurrences(of: "\r\n", with: "\r").replacingOccurrences(of: "\n", with: "\r")
        var out = [UInt8](repeating: 0, count: utf8.utf8.count + 1)
        let n = utf8.withCString { utf8_to_macroman($0, &out, out.count) }
        return Array(out.prefix(n))
    }

    /// Text in a script's encoding (MacRoman for Roman) as a string.
    static func fromMacRoman(_ b: [UInt8], script: Int16) -> String {
        if script > 0 {
            let enc = CFStringConvertEncodingToNSStringEncoding(CFStringEncoding(UInt32(script)))
            if enc != UInt(kCFStringEncodingInvalidId), let s = String(data: Data(b), encoding: String.Encoding(rawValue: enc)) {
                return s
            }
        }
        var out = [CChar](repeating: 0, count: b.count * 3 + 1)
        let n = macroman_to_utf8(b, b.count, &out, out.count)
        return String(decoding: out.prefix(n).map { UInt8(bitPattern: $0) }, as: UTF8.self)
    }

    /// SANE's 80-bit extended (the 68881's 96-bit form has two bytes of
    /// padding after the exponent) as a Double.
    static func extended(_ b: [UInt8]) -> Double {
        let mant = b.count == 12 ? Array(b[4..<12]) : Array(b[2..<10])
        let sign = b[0] & 0x80 != 0
        let exp = Int(UInt16(b[0] & 0x7F) << 8 | UInt16(b[1]))
        let m = mant.reduce(UInt64(0)) { $0 << 8 | UInt64($1) }
        if exp == 0 && m == 0 { return sign ? -0.0 : 0 }
        if exp == 0x7FFF { return m << 1 == 0 ? (sign ? -.infinity : .infinity) : .nan }
        let v = Double(m) * pow(2.0, Double(exp - 16383 - 63))
        return sign ? -v : v
    }
}

// MARK: - Sending to the program

/// An event on its way to the program, its host reply waiting.
public final class ClassicAppleEventCall: @unchecked Sendable {
    private let lock = NSLock()
    private var done = false
    private let finish: ([UInt8]?, Int16) -> Void
    private let queue: DispatchQueue

    /// finish is called once, on `queue`: with the program's reply
    /// (flattened, nil if it was never handled) and error, or (nil,
    /// errAETimeout) if it never came in time.
    public init(queue: DispatchQueue = .main, finish: @escaping ([UInt8]?, Int16) -> Void) {
        self.queue = queue
        self.finish = finish
    }

    fileprivate func answer(_ flat: [UInt8]?, _ err: Int16) {
        lock.lock()
        let first = !done
        done = true
        lock.unlock()
        guard first else { return }
        queue.async { self.finish(flat, err) }
    }
}

extension ClassicAppleEvents {
    /// The seconds a sender waits for a reply: the event's timeout
    /// attribute in ticks (kAEDefaultTimeout, -1: about two minutes, as
    /// macOS waits; kNoTimeOut, -2: for ever, nil).
    /// How long after its timeout an unanswered event is given up on.
    nonisolated(unsafe) public static var timeoutGrace: TimeInterval = 5

    public static func timeout(of event: NSAppleEventDescriptor) -> TimeInterval? {
        let ticks = event.attributeDescriptor(forKeyword: code("timo"))?.int32Value ?? -1
        if ticks == -2 { return nil }
        return ticks <= 0 ? 120 : TimeInterval(ticks) / 60
    }

    /// Queue a host event for the program running in this process; the
    /// reply (if wanted) comes to `call` when the program has handled the
    /// event, or later if it suspended it (AESuspendTheCurrentEvent ...
    /// AEResumeTheCurrentEvent), or errAETimeout after the event's
    /// timeout and a few seconds.
    public static func send(_ event: NSAppleEventDescriptor, call: ClassicAppleEventCall?) {
        let flat = flatten(event: event, wantsReply: call != nil)
        guard let call else {
            flat.withUnsafeBufferPointer { machine_send_flat_apple_event($0.baseAddress, UInt32($0.count), nil, nil) }
            return
        }
        let ctx = Unmanaged.passRetained(call).toOpaque()
        flat.withUnsafeBufferPointer {
            machine_send_flat_apple_event($0.baseAddress, UInt32($0.count), { ctx, data, len, err in
                let call = Unmanaged<ClassicAppleEventCall>.fromOpaque(ctx!).takeRetainedValue()
                call.answer(data.map { Array(UnsafeBufferPointer(start: $0, count: Int(len))) }, err)
            }, ctx)
        }
        if let seconds = timeout(of: event) {
            DispatchQueue.global().asyncAfter(deadline: .now() + seconds + timeoutGrace) { call.answer(nil, -1712) }
        }
    }
}
#endif
