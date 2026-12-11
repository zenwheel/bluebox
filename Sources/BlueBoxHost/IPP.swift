// The Internet Printing Protocol (RFC 8010/8011), as much as printing to an
// AirPrint (IPP Everywhere) printer takes: messages encoded and decoded,
// sent over HTTP (ipp:// on port 631, ipps:// over TLS), Get-Printer-
// Attributes for what a printer can do and Print-Job with the document.
//
// Nothing here finds a printer or sets one up on the host: the URI comes
// from Bonjour (AirPrint.swift), and the job goes straight to the printer.

import Foundation
#if canImport(FoundationNetworking)
import FoundationNetworking
#endif
#if os(Linux)
import CCups
#endif

public enum IPPTag {
    // delimiters
    public static let operationAttributes: UInt8 = 0x01
    public static let jobAttributes: UInt8 = 0x02
    public static let endOfAttributes: UInt8 = 0x03
    public static let printerAttributes: UInt8 = 0x04
    public static let unsupportedAttributes: UInt8 = 0x05
    // out of band
    public static let unsupported: UInt8 = 0x10
    public static let unknown: UInt8 = 0x12
    public static let noValue: UInt8 = 0x13
    // values
    public static let integer: UInt8 = 0x21
    public static let boolean: UInt8 = 0x22
    public static let enumeration: UInt8 = 0x23
    public static let octetString: UInt8 = 0x30
    public static let dateTime: UInt8 = 0x31
    public static let resolution: UInt8 = 0x32
    public static let rangeOfInteger: UInt8 = 0x33
    public static let begCollection: UInt8 = 0x34
    public static let textWithLanguage: UInt8 = 0x35
    public static let nameWithLanguage: UInt8 = 0x36
    public static let endCollection: UInt8 = 0x37
    public static let text: UInt8 = 0x41
    public static let name: UInt8 = 0x42
    public static let keyword: UInt8 = 0x44
    public static let uri: UInt8 = 0x45
    public static let uriScheme: UInt8 = 0x46
    public static let charset: UInt8 = 0x47
    public static let naturalLanguage: UInt8 = 0x48
    public static let mimeMediaType: UInt8 = 0x49
    public static let memberAttrName: UInt8 = 0x4A
}

public enum IPPOperation {
    public static let printJob: UInt16 = 0x0002
    public static let validateJob: UInt16 = 0x0004
    public static let getJobAttributes: UInt16 = 0x0009
    public static let getPrinterAttributes: UInt16 = 0x000B
}

public enum IPPValue: Equatable, Sendable {
    case integer(Int32)
    case boolean(Bool)
    case enumeration(Int32)
    case string(UInt8, String)            // text, name, keyword, uri, charset, language, MIME type ...
    case octets(UInt8, Data)              // octetString, dateTime, the *WithLanguage forms, unknown tags
    case range(Int32, Int32)
    case resolution(Int32, Int32, UInt8)  // x, y, units (3 dpi, 4 dots per cm)
    case collection([IPPAttribute])
    case outOfBand(UInt8)

    public var string: String? { if case .string(_, let s) = self { return s }; return nil }
    public var int: Int32? {
        switch self {
        case .integer(let v), .enumeration(let v): return v
        default: return nil
        }
    }
    public var bool: Bool? { if case .boolean(let b) = self { return b }; return nil }
}

public struct IPPAttribute: Equatable, Sendable {
    public var name: String
    public var values: [IPPValue]
    public init(_ name: String, _ values: [IPPValue]) {
        self.name = name
        self.values = values
    }
    public init(_ name: String, _ tag: UInt8, _ strings: String...) {
        self.init(name, strings.map { .string(tag, $0) })
    }
    public init(_ name: String, integer: Int32) { self.init(name, [.integer(integer)]) }
    public init(_ name: String, enumeration: Int32) { self.init(name, [.enumeration(enumeration)]) }
    public init(_ name: String, boolean: Bool) { self.init(name, [.boolean(boolean)]) }
}

public struct IPPGroup: Equatable, Sendable {
    public var tag: UInt8
    public var attributes: [IPPAttribute]
    public init(_ tag: UInt8, _ attributes: [IPPAttribute]) {
        self.tag = tag
        self.attributes = attributes
    }
    public subscript(name: String) -> IPPAttribute? { attributes.first { $0.name == name } }
}

public struct IPPMessage: Equatable, Sendable {
    public var major: UInt8 = 2, minor: UInt8 = 0
    /// operation-id in a request, status-code in a response
    public var code: UInt16
    public var requestID: UInt32
    public var groups: [IPPGroup]
    public var data = Data()

    public init(code: UInt16, requestID: UInt32 = 1, groups: [IPPGroup] = [], data: Data = Data()) {
        self.code = code
        self.requestID = requestID
        self.groups = groups
        self.data = data
    }

    /// A request with the operation attributes every one starts with.
    public static func request(_ op: UInt16, printer: String, id: UInt32 = 1, more: [IPPAttribute] = []) -> IPPMessage {
        IPPMessage(code: op, requestID: id, groups: [IPPGroup(IPPTag.operationAttributes, [
            IPPAttribute("attributes-charset", IPPTag.charset, "utf-8"),
            IPPAttribute("attributes-natural-language", IPPTag.naturalLanguage, "en"),
            IPPAttribute("printer-uri", IPPTag.uri, printer),
        ] + more)])
    }

    public func group(_ tag: UInt8) -> IPPGroup? { groups.first { $0.tag == tag } }
    /// The first attribute of the name, in any group.
    public subscript(name: String) -> IPPAttribute? {
        for g in groups { if let a = g[name] { return a } }
        return nil
    }
    public var statusOK: Bool { code < 0x0100 }

    // ---- Encoding

    public func encoded() -> Data {
        var out = Data([major, minor, UInt8(code >> 8), UInt8(code & 0xFF)])
        out.append(be32(requestID))
        for g in groups {
            out.append(g.tag)
            for a in g.attributes { IPPMessage.encode(a, into: &out) }
        }
        out.append(IPPTag.endOfAttributes)
        out.append(data)
        return out
    }

    static func encode(_ a: IPPAttribute, into out: inout Data) {
        for (i, v) in a.values.enumerated() {
            encode(v, name: i == 0 ? a.name : "", into: &out)
        }
    }

    static func encode(_ v: IPPValue, name: String, into out: inout Data) {
        func header(_ tag: UInt8) {
            out.append(tag)
            let n = Array(name.utf8)
            out.append(be16(UInt16(n.count)))
            out.append(contentsOf: n)
        }
        func value(_ bytes: [UInt8]) {
            out.append(be16(UInt16(bytes.count)))
            out.append(contentsOf: bytes)
        }
        switch v {
        case .integer(let i): header(IPPTag.integer); value(Array(be32(UInt32(bitPattern: i))))
        case .enumeration(let i): header(IPPTag.enumeration); value(Array(be32(UInt32(bitPattern: i))))
        case .boolean(let b): header(IPPTag.boolean); value([b ? 1 : 0])
        case .string(let tag, let s): header(tag); value(Array(s.utf8))
        case .octets(let tag, let d): header(tag); value(Array(d))
        case .range(let lo, let hi):
            header(IPPTag.rangeOfInteger)
            value(Array(be32(UInt32(bitPattern: lo))) + Array(be32(UInt32(bitPattern: hi))))
        case .resolution(let x, let y, let u):
            header(IPPTag.resolution)
            value(Array(be32(UInt32(bitPattern: x))) + Array(be32(UInt32(bitPattern: y))) + [u])
        case .outOfBand(let tag): header(tag); value([])
        case .collection(let members):
            header(IPPTag.begCollection)
            value([])
            for m in members {
                out.append(IPPTag.memberAttrName)
                out.append(be16(0))
                value(Array(m.name.utf8))
                for mv in m.values { encode(mv, name: "", into: &out) }
            }
            out.append(IPPTag.endCollection)
            out.append(be16(0))
            out.append(be16(0))
        }
    }

    // ---- Decoding

    public enum DecodeError: Error { case truncated, badTag(UInt8) }

    public init(decoding bytes: Data) throws {
        let b = [UInt8](bytes)
        guard b.count >= 9 else { throw DecodeError.truncated }
        major = b[0]
        minor = b[1]
        code = UInt16(b[2]) << 8 | UInt16(b[3])
        requestID = UInt32(b[4]) << 24 | UInt32(b[5]) << 16 | UInt32(b[6]) << 8 | UInt32(b[7])
        groups = []
        var r = Reader(b: b, at: 8)
        var current: IPPGroup?
        while true {
            let tag = try r.byte()
            if tag == IPPTag.endOfAttributes {
                if let c = current { groups.append(c) }
                break
            }
            if tag < 0x10 { // a new group
                if let c = current { groups.append(c) }
                current = IPPGroup(tag, [])
                continue
            }
            let name = try r.string(Int(try r.u16()))
            let v = try IPPMessage.value(tag: tag, &r)
            if current == nil { current = IPPGroup(IPPTag.operationAttributes, []) }
            if name.isEmpty, let last = current!.attributes.indices.last {
                current!.attributes[last].values.append(v) // another value of the one before
            } else {
                current!.attributes.append(IPPAttribute(name, [v]))
            }
        }
        data = Data(b[r.at...])
    }

    struct Reader {
        let b: [UInt8]
        var at: Int
        mutating func byte() throws -> UInt8 {
            guard at < b.count else { throw DecodeError.truncated }
            at += 1
            return b[at - 1]
        }
        mutating func u16() throws -> UInt16 { UInt16(try byte()) << 8 | UInt16(try byte()) }
        mutating func bytes(_ n: Int) throws -> [UInt8] {
            guard n >= 0, at + n <= b.count else { throw DecodeError.truncated }
            at += n
            return Array(b[at - n..<at])
        }
        mutating func string(_ n: Int) throws -> String { String(decoding: try bytes(n), as: UTF8.self) }
    }

    static func int32(_ v: [UInt8], _ i: Int = 0) -> Int32 {
        guard v.count >= i + 4 else { return 0 }
        return Int32(bitPattern: UInt32(v[i]) << 24 | UInt32(v[i + 1]) << 16 | UInt32(v[i + 2]) << 8 | UInt32(v[i + 3]))
    }

    static func value(tag: UInt8, _ r: inout Reader) throws -> IPPValue {
        let v = try r.bytes(Int(try r.u16()))
        switch tag {
        case 0x10..<0x20: return .outOfBand(tag)
        case IPPTag.integer: return .integer(int32(v))
        case IPPTag.enumeration: return .enumeration(int32(v))
        case IPPTag.boolean: return .boolean(v.first.map { $0 != 0 } ?? false)
        case IPPTag.rangeOfInteger: return .range(int32(v), int32(v, 4))
        case IPPTag.resolution: return .resolution(int32(v), int32(v, 4), v.count > 8 ? v[8] : 3)
        case IPPTag.begCollection:
            var members: [IPPAttribute] = []
            while true {
                let t = try r.byte()
                _ = try r.bytes(Int(try r.u16())) // a member's own name is empty
                if t == IPPTag.endCollection {
                    _ = try r.bytes(Int(try r.u16()))
                    break
                }
                if t == IPPTag.memberAttrName {
                    members.append(IPPAttribute(try r.string(Int(try r.u16())), []))
                    continue
                }
                // a value of the member named last (or a stray one, kept)
                r.at -= 3
                let mt = try r.byte()
                _ = try r.bytes(Int(try r.u16()))
                let mv = try value(tag: mt, &r)
                if members.isEmpty { members.append(IPPAttribute("", [])) }
                members[members.count - 1].values.append(mv)
            }
            return .collection(members)
        case 0x40..<0x60 where tag != IPPTag.textWithLanguage && tag != IPPTag.nameWithLanguage:
            return .string(tag, String(decoding: v, as: UTF8.self))
        default: return .octets(tag, Data(v))
        }
    }
}

func be16(_ v: UInt16) -> Data { Data([UInt8(v >> 8), UInt8(v & 0xFF)]) }
func be32(_ v: UInt32) -> Data { Data([UInt8(v >> 24), UInt8(v >> 16 & 0xFF), UInt8(v >> 8 & 0xFF), UInt8(v & 0xFF)]) }

// ---------------------------------------------------------------------------
// Sending

public struct IPPError: Error, CustomStringConvertible {
    public let description: String
    public init(_ d: String) { description = d }
}

/// What a printer says it can do (Get-Printer-Attributes).
public struct PrinterCapabilities: Equatable, Sendable {
    public var makeAndModel = ""
    public var state = ""
    public var formats: [String] = []
    public var media: [String] = []
    public var mediaDefault = ""
    public var sides: [String] = []
    public var color = false
    public var urf: [String] = []
    public var pwgResolutions: [Int] = []
    public var pwgTypes: [String] = []
    public var copiesMax = 1

    public init() {}

    public init(_ m: IPPMessage) {
        func strings(_ n: String) -> [String] { m[n]?.values.compactMap(\.string) ?? [] }
        makeAndModel = strings("printer-make-and-model").first ?? strings("printer-info").first ?? ""
        let st = m["printer-state"]?.values.first?.int ?? 0
        let reasons = strings("printer-state-reasons").filter { $0 != "none" }
        state = (st == 3 ? "idle" : st == 4 ? "printing" : st == 5 ? "stopped" : "unknown")
            + (reasons.isEmpty ? "" : " (" + reasons.joined(separator: ", ") + ")")
        formats = strings("document-format-supported")
        media = strings("media-supported")
        mediaDefault = strings("media-default").first ?? ""
        sides = strings("sides-supported")
        color = m["color-supported"]?.values.first?.bool ?? strings("print-color-mode-supported").contains("color")
        urf = strings("urf-supported")
        pwgResolutions = m["pwg-raster-document-resolution-supported"]?.values.compactMap {
            if case .resolution(let x, _, let u) = $0 { return u == 4 ? Int(Double(x) * 2.54) : Int(x) }
            return nil
        } ?? []
        pwgTypes = strings("pwg-raster-document-type-supported")
        if case .range(_, let hi)? = m["copies-supported"]?.values.first { copiesMax = Int(hi) }
    }

    public var duplex: Bool { sides.contains { $0.hasPrefix("two-sided") } }

    public static let requested = [
        "printer-make-and-model", "printer-info", "printer-state", "printer-state-reasons",
        "document-format-supported", "media-supported", "media-default", "sides-supported",
        "color-supported", "print-color-mode-supported", "urf-supported", "copies-supported",
        "pwg-raster-document-resolution-supported", "pwg-raster-document-type-supported",
    ]
}

public final class IPPClient: NSObject, URLSessionDelegate, @unchecked Sendable {
    public let uri: String
    public var timeout: TimeInterval = 30
    private var nextID: UInt32 = 1

    public init(uri: String) { self.uri = uri }

    /// The printer's URI as HTTP: ipp: is http: (port 631 when none is
    /// given), ipps: is https:.
    public var httpURL: URL? {
        guard var c = URLComponents(string: uri) else { return nil }
        switch c.scheme?.lowercased() {
        case "ipp": c.scheme = "http"
        case "ipps": c.scheme = "https"
        case "http", "https": break
        default: return nil
        }
        if c.port == nil { c.port = 631 }
        if c.path.isEmpty { c.path = "/ipp/print" }
        return c.url
    }

    /// AirPrint printers' certificates are their own (self-signed), as
    /// CUPS takes them: the connection is encrypted, not authenticated.
    public func urlSession(_ session: URLSession, didReceive challenge: URLAuthenticationChallenge,
                           completionHandler: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
        #if canImport(Security)
        if challenge.protectionSpace.authenticationMethod == NSURLAuthenticationMethodServerTrust,
           let trust = challenge.protectionSpace.serverTrust {
            completionHandler(.useCredential, URLCredential(trust: trust))
            return
        }
        #endif
        completionHandler(.performDefaultHandling, nil)
    }

    /// One request and its answer (blocks; not on the main thread).
    public func send(_ request: IPPMessage) throws -> IPPMessage {
        guard let url = httpURL else { throw IPPError("\(uri) is not a printer's address") }
        var req = request
        req.requestID = nextID
        nextID += 1
        #if os(Linux)
        // FoundationNetworking (curl) can't be told to take a printer's own
        // certificate: ipps goes through libcups, which takes it as CUPS does.
        if url.scheme == "https" { return try IPPMessage(decoding: CUPSTransport.send(req.encoded(), to: url, timeout: timeout)) }
        #endif
        var http = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
        http.httpMethod = "POST"
        http.setValue("application/ipp", forHTTPHeaderField: "Content-Type")
        http.httpBody = req.encoded()
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = timeout
        let session = URLSession(configuration: config, delegate: self, delegateQueue: nil)
        defer { session.finishTasksAndInvalidate() }
        let done = DispatchSemaphore(value: 0)
        nonisolated(unsafe) var result: (Data?, URLResponse?, Error?) = (nil, nil, nil)
        session.dataTask(with: http) { d, r, e in
            result = (d, r, e)
            done.signal()
        }.resume()
        done.wait()
        if let e = result.2 { throw IPPError(e.localizedDescription) }
        if let h = result.1 as? HTTPURLResponse, h.statusCode != 200 {
            throw IPPError("the printer answered HTTP \(h.statusCode)")
        }
        guard let body = result.0 else { throw IPPError("the printer gave no answer") }
        return try IPPMessage(decoding: body)
    }

    public func printerAttributes() throws -> PrinterCapabilities {
        let req = IPPMessage.request(IPPOperation.getPrinterAttributes, printer: uri, more: [
            IPPAttribute("requested-attributes", PrinterCapabilities.requested.map { .string(IPPTag.keyword, $0) }),
        ])
        var answer = try send(req)
        if answer.code == 0x0503 { // server-error-version-not-supported: IPP/1.1
            var old = req
            old.major = 1
            old.minor = 1
            answer = try send(old)
        }
        guard answer.statusOK else { throw IPPError(IPPClient.statusText(answer)) }
        return PrinterCapabilities(answer)
    }

    /// Print-Job: the document in the format given, with the job's
    /// attributes; the job's ID.
    @discardableResult
    public func printJob(_ document: Data, format: String, name: String, user: String,
                         attributes: [IPPAttribute] = []) throws -> Int32 {
        var req = IPPMessage.request(IPPOperation.printJob, printer: uri, more: [
            IPPAttribute("requesting-user-name", IPPTag.name, user),
            IPPAttribute("job-name", IPPTag.name, name),
            IPPAttribute("document-format", IPPTag.mimeMediaType, format),
        ])
        if !attributes.isEmpty { req.groups.append(IPPGroup(IPPTag.jobAttributes, attributes)) }
        req.data = document
        var answer = try send(req)
        if answer.code == 0x0503 {
            req.major = 1
            req.minor = 1
            answer = try send(req)
        }
        guard answer.statusOK else { throw IPPError(IPPClient.statusText(answer)) }
        return answer["job-id"]?.values.first?.int ?? 0
    }

    static func statusText(_ m: IPPMessage) -> String {
        let said = m["status-message"]?.values.first?.string
        let known: [UInt16: String] = [
            0x0400: "the printer didn't understand the job", 0x0401: "the printer refused the job",
            0x0402: "the printer wants a user name and password", 0x0406: "the printer isn't there",
            0x040A: "the printer can't take the document's format", 0x040B: "the printer can't take one of the job's settings",
            0x0500: "the printer had an internal error", 0x0503: "the printer can't speak this version of IPP",
            0x0506: "the printer isn't taking jobs now", 0x0507: "the printer is busy",
        ]
        return said ?? known[m.code] ?? String(format: "the printer answered status 0x%04X", m.code)
    }
}

// ---------------------------------------------------------------------------
// Paper: PWG self-describing media names ("na_letter_8.5x11in",
// "iso_a4_210x297mm") and the job's paper.

public enum PWGMedia {
    /// A media name's size in points, if it says one.
    public static func size(_ name: String) -> CGSize? {
        guard let dims = name.split(separator: "_").last else { return nil }
        let unit: Double
        var d = String(dims)
        if d.hasSuffix("in") { unit = 72; d.removeLast(2) } else if d.hasSuffix("mm") { unit = 72 / 25.4; d.removeLast(2) } else { return nil }
        let wh = d.split(separator: "x")
        guard wh.count == 2, let w = Double(wh[0]), let h = Double(wh[1]) else { return nil }
        return CGSize(width: w * unit, height: h * unit)
    }

    /// The printer's media nearest the paper (within 1/8 inch, either way
    /// round), else nil.
    public static func nearest(to paper: CGSize, in media: [String]) -> String? {
        var best: (String, Double)?
        for m in media {
            guard let s = size(m) else { continue }
            let d1 = abs(s.width - paper.width) + abs(s.height - paper.height)
            let d2 = abs(s.width - paper.height) + abs(s.height - paper.width)
            let d = min(d1, d2)
            if d <= 18, best == nil || d < best!.1 { best = (m, d) }
        }
        return best?.0
    }

    /// The PWG name for a paper with none on the printer's list.
    public static func name(for paper: CGSize) -> String {
        let known: [(String, CGSize)] = [
            ("na_letter_8.5x11in", CGSize(width: 612, height: 792)), ("na_legal_8.5x14in", CGSize(width: 612, height: 1008)),
            ("iso_a4_210x297mm", CGSize(width: 595.28, height: 841.89)), ("iso_a5_148x210mm", CGSize(width: 419.53, height: 595.28)),
            ("iso_b5_176x250mm", CGSize(width: 498.9, height: 708.66)), ("na_ledger_11x17in", CGSize(width: 792, height: 1224)),
            ("na_number-10_4.125x9.5in", CGSize(width: 297, height: 684)),
        ]
        if let k = nearest(to: paper, in: known.map(\.0)) { return k }
        let w = paper.width / 72, h = paper.height / 72
        return String(format: "custom_%.2fx%.2fin_%.2fx%.2fin", w, h, w, h)
    }
}

#if os(Linux)
/// An encoded IPP request sent over libcups's HTTP (TLS with the printer's
/// own certificate taken, trust on first use, as CUPS's ipp backend takes
/// it): the request's attributes read into an ipp_t, the document after
/// them written as the request's data, the answer written back as bytes.
enum CUPSTransport {
    final class Bytes {
        var data: [UInt8]
        var at = 0
        init(_ d: [UInt8] = []) { data = d }
    }

    static func send(_ body: Data, to url: URL, timeout: TimeInterval) throws -> Data {
        guard let host = url.host else { throw IPPError("\(url) has no host") }
        let resource = url.path.isEmpty ? "/ipp/print" : url.path
        guard let http = httpConnect2(host, Int32(url.port ?? 631), nil, Int32(AF_UNSPEC), HTTP_ENCRYPTION_ALWAYS, 1,
                                      Int32(timeout * 1000), nil) else {
            throw IPPError("could not reach \(host): \(String(cString: cupsLastErrorString()))")
        }
        defer { httpClose(http) }
        let input = Bytes([UInt8](body))
        guard let request = ippNew() else { throw IPPError("out of memory") }
        let read = ippReadIO(Unmanaged.passUnretained(input).toOpaque(), { ctx, buf, n in
            let b = Unmanaged<Bytes>.fromOpaque(ctx!).takeUnretainedValue()
            let k = min(n, b.data.count - b.at)
            if k > 0, let buf { b.data.withUnsafeBufferPointer { buf.update(from: $0.baseAddress! + b.at, count: k) } }
            b.at += k
            return k
        }, 1, nil, request)
        guard read == IPP_STATE_DATA else {
            ippDelete(request)
            throw IPPError("the request could not be read back for CUPS")
        }
        let document = Array(input.data[input.at...])
        let response: OpaquePointer?
        if document.isEmpty {
            response = cupsDoRequest(http, request, resource) // frees the request
        } else {
            defer { ippDelete(request) }
            guard cupsSendRequest(http, request, resource, document.count) == HTTP_STATUS_CONTINUE,
                  document.withUnsafeBufferPointer({ d in
                      d.withMemoryRebound(to: CChar.self) { cupsWriteRequestData(http, $0.baseAddress, $0.count) }
                  }) == HTTP_STATUS_CONTINUE else {
                throw IPPError(String(cString: cupsLastErrorString()))
            }
            response = cupsGetResponse(http, resource)
        }
        guard let response else { throw IPPError(String(cString: cupsLastErrorString())) }
        defer { ippDelete(response) }
        let output = Bytes()
        ippSetState(response, IPP_STATE_IDLE)
        guard ippWriteIO(Unmanaged.passUnretained(output).toOpaque(), { ctx, buf, n in
            guard let buf else { return 0 }
            Unmanaged<Bytes>.fromOpaque(ctx!).takeUnretainedValue().data.append(contentsOf: UnsafeBufferPointer(start: buf, count: n))
            return n
        }, 1, nil, response) == IPP_STATE_DATA else { throw IPPError("CUPS's answer could not be read") }
        return Data(output.data)
    }
}
#endif
