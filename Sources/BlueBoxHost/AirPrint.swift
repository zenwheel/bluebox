// AirPrint printers for the Chooser: found on the local network by Bonjour
// (_ipp._tcp and _ipps._tcp, with AirPrint's TXT keys), and printed to over
// IPP (IPP.swift) without a print queue set up on the host.
//
// Discovery is behind PrinterDiscovery so that tests (and hand checks
// without a printer) use a list of their own: BLUEBOX_AIRPRINT_FAKE names
// a JSON file of printers (FakePrinterDiscovery), which then stands for the
// network.  The real one (BonjourPrinterDiscovery) browses only once the
// Chooser's AirPrint device asks; on macOS that first browse is what asks
// the user for Local Network permission.  On Linux the same code browses
// through Avahi's Bonjour compatibility library (libdns_sd.so.1), opened at
// run time; without it (or Avahi's daemon) there is no AirPrint list.

import Foundation
import Toolbox
#if canImport(dnssd)
import dnssd
#elseif os(Linux)
import Glibc

// dns_sd.h's calls, as Avahi's compatibility library has them (its own
// copy of Apple's header: the same types and callbacks).
typealias DNSServiceRef = OpaquePointer
typealias DNSServiceFlags = UInt32
typealias DNSServiceErrorType = Int32
let kDNSServiceErr_NoError: DNSServiceErrorType = 0
let kDNSServiceFlagsAdd = 0x2
typealias DNSServiceBrowseReply = @convention(c) (DNSServiceRef?, DNSServiceFlags, UInt32, DNSServiceErrorType,
                                                  UnsafePointer<CChar>?, UnsafePointer<CChar>?, UnsafePointer<CChar>?,
                                                  UnsafeMutableRawPointer?) -> Void
typealias DNSServiceResolveReply = @convention(c) (DNSServiceRef?, DNSServiceFlags, UInt32, DNSServiceErrorType,
                                                   UnsafePointer<CChar>?, UnsafePointer<CChar>?, UInt16, UInt16,
                                                   UnsafePointer<UInt8>?, UnsafeMutableRawPointer?) -> Void

/// libdns_sd.so.1 (libavahi-compat-libdnssd1), loaded once; nil without it.
enum AvahiDNSSD {
    typealias Browse = @convention(c) (UnsafeMutablePointer<DNSServiceRef?>?, DNSServiceFlags, UInt32,
                                       UnsafePointer<CChar>?, UnsafePointer<CChar>?, DNSServiceBrowseReply?,
                                       UnsafeMutableRawPointer?) -> DNSServiceErrorType
    typealias Resolve = @convention(c) (UnsafeMutablePointer<DNSServiceRef?>?, DNSServiceFlags, UInt32,
                                        UnsafePointer<CChar>?, UnsafePointer<CChar>?, UnsafePointer<CChar>?,
                                        DNSServiceResolveReply?, UnsafeMutableRawPointer?) -> DNSServiceErrorType
    typealias SockFD = @convention(c) (DNSServiceRef?) -> Int32
    typealias Process = @convention(c) (DNSServiceRef?) -> DNSServiceErrorType
    typealias Deallocate = @convention(c) (DNSServiceRef?) -> Void
    struct Calls {
        let browse: Browse, resolve: Resolve, sockFD: SockFD, process: Process, deallocate: Deallocate
    }
    static let calls: Calls? = {
        setenv("AVAHI_COMPAT_NOWARN", "1", 0) // its notice that a program uses the compatibility layer
        guard let h = dlopen("libdns_sd.so.1", RTLD_NOW) ?? dlopen("libdns_sd.so", RTLD_NOW) else { return nil }
        func sym<T>(_ name: String, _: T.Type) -> T? { dlsym(h, name).map { unsafeBitCast($0, to: T.self) } }
        guard let b = sym("DNSServiceBrowse", Browse.self), let r = sym("DNSServiceResolve", Resolve.self),
              let f = sym("DNSServiceRefSockFD", SockFD.self), let p = sym("DNSServiceProcessResult", Process.self),
              let d = sym("DNSServiceRefDeallocate", Deallocate.self) else { return nil }
        return Calls(browse: b, resolve: r, sockFD: f, process: p, deallocate: d)
    }()
}

func DNSServiceBrowse(_ ref: UnsafeMutablePointer<DNSServiceRef?>, _ flags: DNSServiceFlags, _ interface: UInt32,
                      _ type: String, _ domain: UnsafePointer<CChar>?, _ reply: DNSServiceBrowseReply,
                      _ ctx: UnsafeMutableRawPointer?) -> DNSServiceErrorType {
    guard let c = AvahiDNSSD.calls else { return -65563 } // kDNSServiceErr_ServiceNotRunning
    return c.browse(ref, flags, interface, type, domain, reply, ctx)
}

func DNSServiceResolve(_ ref: UnsafeMutablePointer<DNSServiceRef?>, _ flags: DNSServiceFlags, _ interface: UInt32,
                       _ name: String, _ type: String, _ domain: String, _ reply: DNSServiceResolveReply,
                       _ ctx: UnsafeMutableRawPointer?) -> DNSServiceErrorType {
    guard let c = AvahiDNSSD.calls else { return -65563 }
    return c.resolve(ref, flags, interface, name, type, domain, reply, ctx)
}

func DNSServiceRefSockFD(_ ref: DNSServiceRef) -> Int32 { AvahiDNSSD.calls?.sockFD(ref) ?? -1 }
@discardableResult
func DNSServiceProcessResult(_ ref: DNSServiceRef) -> DNSServiceErrorType { AvahiDNSSD.calls?.process(ref) ?? -65563 }
func DNSServiceRefDeallocate(_ ref: DNSServiceRef) { AvahiDNSSD.calls?.deallocate(ref) }
#endif
#if canImport(CoreGraphics)
import CoreGraphics
#endif

/// A printer Bonjour found: its service and TXT record.
public struct NetworkPrinter: Codable, Equatable, Sendable {
    public var name: String
    public var host: String
    public var port: Int
    public var secure: Bool
    public var txt: [String: String]

    public init(name: String, host: String, port: Int, secure: Bool = false, txt: [String: String] = [:]) {
        self.name = name
        self.host = host
        self.port = port
        self.secure = secure
        self.txt = txt
    }

    func key(_ k: String) -> String? { txt.first { $0.key.lowercased() == k.lowercased() }?.value }
    public var resourcePath: String { key("rp").map { $0.hasPrefix("/") ? $0 : "/" + $0 } ?? "/ipp/print" }
    public var uri: String {
        let h = host.hasSuffix(".") ? String(host.dropLast()) : host
        let bracketed = h.contains(":") && !h.hasPrefix("[") ? "[\(h)]" : h
        return "\(secure ? "ipps" : "ipp")://\(bracketed):\(port)\(resourcePath)"
    }
    public var make: String { key("ty") ?? key("product")?.trimmingCharacters(in: CharacterSet(charactersIn: "()")) ?? "" }
    public var location: String { key("note") ?? "" }
    public var formats: [String] { (key("pdl") ?? "").split(separator: ",").map { String($0) } }
    public var urf: [String] { (key("URF") ?? "").split(separator: ",").map { String($0) } }
    public var uuid: String { (key("UUID") ?? "").lowercased() }
    public var color: Bool { key("Color").map { $0 == "T" } ?? urf.contains { $0.hasPrefix("SRGB") } }
    public var duplex: Bool { key("Duplex").map { $0 == "T" } ?? urf.contains { $0.hasPrefix("DM") } }
    /// An AirPrint printer (not just any IPP one): it says URF.
    public var isAirPrint: Bool { key("URF") != nil }
}

public protocol PrinterDiscovery: AnyObject {
    /// Whether this is a stand-in for the network (tests, hand checks).
    var isFake: Bool { get }
    /// The printers found so far; the first call starts looking.
    func printers() -> [NetworkPrinter]
}

/// A list given: what tests and BLUEBOX_AIRPRINT_FAKE use.
public final class FakePrinterDiscovery: PrinterDiscovery, @unchecked Sendable {
    public var list: [NetworkPrinter]
    public var asked = 0
    public var isFake: Bool { true }
    public init(_ list: [NetworkPrinter]) { self.list = list }
    public convenience init?(file: String) {
        guard let d = FileManager.default.contents(atPath: file),
              let l = try? JSONDecoder().decode([NetworkPrinter].self, from: d) else { return nil }
        self.init(l)
    }
    public func printers() -> [NetworkPrinter] {
        asked += 1
        return list
    }
}

/// TXT record bytes as keys and values (each item a length, then key=value).
public func parseTXT(_ bytes: [UInt8]) -> [String: String] {
    var out: [String: String] = [:]
    var i = 0
    while i < bytes.count {
        let n = Int(bytes[i])
        i += 1
        guard i + n <= bytes.count else { break }
        let item = String(decoding: bytes[i..<i + n], as: UTF8.self)
        i += n
        if let eq = item.firstIndex(of: "=") {
            out[String(item[..<eq])] = String(item[item.index(after: eq)...])
        } else if !item.isEmpty {
            out[item] = ""
        }
    }
    return out
}

#if canImport(dnssd) || os(Linux)
/// Bonjour, through dns_sd: each service browsed is resolved for its host,
/// port and TXT record.  It stops looking when nothing has asked for a
/// while, and starts again when asked.
public final class BonjourPrinterDiscovery: PrinterDiscovery, @unchecked Sendable {
    public var isFake: Bool { false }
    private let lock = NSLock()
    private var found: [String: NetworkPrinter] = [:]   // "type/name"
    private var lastAsked = Date.distantPast
    private var running = false
    private var refs: [DNSServiceRef] = []
    private var resolving: [(DNSServiceRef, Box)] = []

    final class Box {
        weak var owner: BonjourPrinterDiscovery?
        let name: String, type: String
        init(_ o: BonjourPrinterDiscovery, _ n: String, _ t: String) {
            owner = o
            name = n
            type = t
        }
    }

    public init() {}

    public func printers() -> [NetworkPrinter] {
        lock.lock()
        lastAsked = Date()
        let start = !running
        running = true
        let list = Array(found.values)
        lock.unlock()
        if start {
            let t = Thread { [weak self] in self?.loop() }
            t.name = "Bonjour printers"
            t.start()
        }
        return list
    }

    private func loop() {
        let ctx = Unmanaged.passUnretained(self).toOpaque()
        for type in ["_ipp._tcp", "_ipps._tcp"] {
            var ref: DNSServiceRef?
            if DNSServiceBrowse(&ref, 0, 0, type, nil, browseReply, ctx) == kDNSServiceErr_NoError, let ref {
                refs.append(ref)
            }
        }
        while true {
            lock.lock()
            let idle = Date().timeIntervalSince(lastAsked) > 30
            if idle { running = false }
            lock.unlock()
            if idle { break }
            let all = refs + resolving.map(\.0)
            var fds = fd_set()
            var top: Int32 = -1
            for r in all {
                let fd = DNSServiceRefSockFD(r)
                if fd >= 0 {
                    fdSet(fd, &fds)
                    top = max(top, fd)
                }
            }
            var tv = timeval(tv_sec: 0, tv_usec: 500_000)
            guard top >= 0, select(top + 1, &fds, nil, nil, &tv) > 0 else { continue }
            for r in all where fdIsSet(DNSServiceRefSockFD(r), &fds) {
                DNSServiceProcessResult(r)
            }
        }
        for r in refs { DNSServiceRefDeallocate(r) }
        for (r, _) in resolving { DNSServiceRefDeallocate(r) }
        refs = []
        resolving = []
        lock.lock()
        found = [:]
        lock.unlock()
    }

    fileprivate func browsed(_ name: String, _ type: String, _ domain: String, added: Bool) {
        let key = "\(type)/\(name)"
        guard added else {
            lock.lock()
            found[key] = nil
            lock.unlock()
            return
        }
        let box = Box(self, name, type)
        var ref: DNSServiceRef?
        let ctx = Unmanaged.passRetained(box).toOpaque()
        if DNSServiceResolve(&ref, 0, 0, name, type, domain, resolveReply, ctx) == kDNSServiceErr_NoError, let ref {
            resolving.append((ref, box))
        } else {
            Unmanaged<Box>.fromOpaque(ctx).release()
        }
    }

    fileprivate func resolved(_ box: Box, ref: DNSServiceRef?, host: String, port: UInt16, txt: [UInt8]) {
        let p = NetworkPrinter(name: box.name, host: host, port: Int(port), secure: box.type.hasPrefix("_ipps"),
                               txt: parseTXT(txt))
        lock.lock()
        found["\(box.type)/\(box.name)"] = p
        lock.unlock()
        if let i = resolving.firstIndex(where: { $0.1 === box }) {
            DNSServiceRefDeallocate(resolving[i].0)
            resolving.remove(at: i)
            Unmanaged<Box>.passUnretained(box).release()
        }
    }
}

private let browseReply: DNSServiceBrowseReply = { _, flags, _, err, name, type, domain, ctx in
    guard err == kDNSServiceErr_NoError, let ctx, let name, let type, let domain else { return }
    let me = Unmanaged<BonjourPrinterDiscovery>.fromOpaque(ctx).takeUnretainedValue()
    let t = String(cString: type).trimmingCharacters(in: CharacterSet(charactersIn: "."))
    me.browsed(String(cString: name), t, String(cString: domain), added: flags & DNSServiceFlags(kDNSServiceFlagsAdd) != 0)
}

private let resolveReply: DNSServiceResolveReply = { ref, _, _, err, _, host, port, txtLen, txt, ctx in
    guard let ctx else { return }
    let box = Unmanaged<BonjourPrinterDiscovery.Box>.fromOpaque(ctx).takeUnretainedValue()
    guard err == kDNSServiceErr_NoError, let host, let owner = box.owner else { return }
    let bytes = txt.map { Array(UnsafeBufferPointer(start: $0, count: Int(txtLen))) } ?? []
    owner.resolved(box, ref: ref, host: String(cString: host), port: UInt16(bigEndian: port), txt: bytes)
}

private func fdSet(_ fd: Int32, _ set: inout fd_set) {
    withUnsafeMutableBytes(of: &set) { p in
        let words = p.bindMemory(to: Int32.self)
        words[Int(fd) / 32] |= Int32(bitPattern: UInt32(1) << UInt32(fd % 32))
    }
}

private func fdIsSet(_ fd: Int32, _ set: inout fd_set) -> Bool {
    guard fd >= 0 else { return false }
    return withUnsafeMutableBytes(of: &set) { p in
        let words = p.bindMemory(to: Int32.self)
        return words[Int(fd) / 32] & Int32(bitPattern: UInt32(1) << UInt32(fd % 32)) != 0
    }
}
#endif

/// The Bonjour names (and UUIDs) of printers the host already has a queue
/// for, from `lpstat -v`'s device URIs (dnssd://NAME._ipp._tcp.local./?uuid=...).
public func configuredBonjourPrinters(lpstatV: String) -> Set<String> {
    var out = Set<String>()
    for line in lpstatV.split(separator: "\n") {
        guard let r = line.range(of: "dnssd://") else { continue }
        let uri = line[r.upperBound...].trimmingCharacters(in: .whitespaces)
        let host = uri.split(separator: "/", maxSplits: 1).first.map(String.init) ?? ""
        if let svc = host.range(of: "._ipp") {
            let name = String(host[..<svc.lowerBound])
            out.insert(name.removingPercentEncoding ?? name)
        }
        if let u = uri.range(of: "uuid=") {
            out.insert(String(uri[u.upperBound...].prefix { $0 != "&" }).lowercased())
        }
    }
    return out
}

public enum AirPrint {
    public nonisolated(unsafe) static var discovery: PrinterDiscovery?
    /// The Bonjour names and UUIDs of printers the host has set up (they
    /// are the Printer device's, printed through the host's queue).
    public nonisolated(unsafe) static var configured: () -> Set<String> = { [] }
    public nonisolated(unsafe) static var userName = NSUserName()

    /// The discovery a run uses: BLUEBOX_AIRPRINT_FAKE's list, else Bonjour
    /// (when the run may use the network: windowed runs), else none.
    public static func systemDiscovery(network: Bool) -> PrinterDiscovery? {
        if let f = ProcessInfo.processInfo.environment["BLUEBOX_AIRPRINT_FAKE"], !f.isEmpty {
            return FakePrinterDiscovery(file: f)
        }
        #if canImport(dnssd)
        return network ? BonjourPrinterDiscovery() : nil
        #elseif os(Linux)
        return network && AvahiDNSSD.calls != nil ? BonjourPrinterDiscovery() : nil
        #else
        return nil
        #endif
    }

    /// The AirPrint printers to list: one each (ipps preferred to ipp),
    /// those the host has set up left out.
    public static func listed() -> [NetworkPrinter] {
        guard let d = discovery else { return [] }
        let skip = configured()
        var by: [String: NetworkPrinter] = [:]
        for p in d.printers() where p.isAirPrint {
            if skip.contains(p.name) || (!p.uuid.isEmpty && skip.contains(p.uuid)) { continue }
            if let had = by[p.name], had.secure || !p.secure { continue }
            by[p.name] = p
        }
        return by.values.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
    }

    public static func printer(named name: String) -> NetworkPrinter? {
        if let p = listed().first(where: { $0.name == name }) { return p }
        // just started looking: give Bonjour a moment to resolve it
        for _ in 0..<30 {
            Thread.sleep(forTimeInterval: 0.1)
            if let p = listed().first(where: { $0.name == name }) { return p }
        }
        return nil
    }

    /// The C side's hooks (machine_set_airprint_host).
    public static func install(_ d: PrinterDiscovery?) {
        discovery = d
        guard d != nil else {
            machine_set_airprint_host(nil, nil, nil)
            return
        }
        machine_set_airprint_host({ out, max, _ in
            guard let out else { return 0 }
            let list = AirPrint.listed().prefix(Int(max))
            for (i, p) in list.enumerated() {
                var e = machine_net_printer()
                AirPrint.copy(p.name, into: &e.name)
                AirPrint.copy(p.make, into: &e.make)
                AirPrint.copy(p.location, into: &e.location)
                AirPrint.copy(p.uri, into: &e.uri)
                e.color = p.color
                e.duplex = p.duplex
                out[i] = e
            }
            return Int32(list.count)
        }, { name, out, _ in
            guard let name, let out else { return false }
            var info = machine_net_printer_info()
            defer { out.pointee = info }
            guard let p = AirPrint.printer(named: String(cString: name)) else {
                AirPrint.copy("it is no longer on the network", into: &info.error)
                return false
            }
            do {
                let caps = try IPPClient(uri: p.uri).printerAttributes()
                AirPrint.copy(caps.makeAndModel.isEmpty ? p.make : caps.makeAndModel, into: &info.make_model)
                AirPrint.copy(caps.state, into: &info.state)
                AirPrint.copy(caps.formats.joined(separator: ", "), into: &info.formats)
                withUnsafeMutableBytes(of: &info.papers) { raw in
                    let rows = caps.media.prefix(32)
                    for (i, m) in rows.enumerated() {
                        let bytes = Array(m.utf8.prefix(47)) + [0]
                        for (k, b) in bytes.enumerated() { raw[i * 48 + k] = b }
                    }
                }
                info.npapers = Int32(min(caps.media.count, 32))
                AirPrint.copy(caps.mediaDefault, into: &info.paper_default)
                info.color = caps.color
                info.duplex = caps.duplex
                return true
            } catch {
                AirPrint.copy("\(error)", into: &info.error)
                return false
            }
        }, nil)
    }

    static func copy<T>(_ s: String, into field: inout T) {
        withUnsafeMutableBytes(of: &field) { raw in
            let n = raw.count - 1
            var bytes = Array(s.utf8.prefix(n))
            // not in the middle of a character
            while let last = bytes.last, last & 0xC0 == 0x80 { bytes.removeLast() }
            if let last = bytes.last, last >= 0xC0 { bytes.removeLast() }
            raw.copyBytes(from: bytes + [0])
        }
    }

    /// The job's IPP attributes from its options ("sides=...;print-color-mode=...").
    public static func jobAttributes(options: String, copies: Int, paper: CGSize, caps: PrinterCapabilities?) -> [IPPAttribute] {
        var attrs: [IPPAttribute] = []
        if copies > 1 { attrs.append(IPPAttribute("copies", integer: Int32(min(copies, max(caps?.copiesMax ?? 999, 1))))) }
        var opts: [String: String] = [:]
        for kv in options.split(separator: ";") {
            let p = kv.split(separator: "=", maxSplits: 1)
            if p.count == 2 { opts[String(p[0])] = String(p[1]) }
        }
        if let s = opts["sides"], caps.map({ $0.sides.contains(s) }) ?? true {
            attrs.append(IPPAttribute("sides", IPPTag.keyword, s))
        }
        if let c = opts["print-color-mode"] { attrs.append(IPPAttribute("print-color-mode", IPPTag.keyword, c)) }
        let media = opts["media"] ?? caps.flatMap { PWGMedia.nearest(to: paper, in: $0.media) } ?? PWGMedia.name(for: paper)
        attrs.append(IPPAttribute("media", IPPTag.keyword, media))
        return attrs
    }

    /// The document as the printer takes it: PDF when it says so, else
    /// Apple raster (image/urf) or PWG raster made from the pages (from
    /// the PDF where the host can draw one, else by pages(dpi, color)).
    public static func document(_ pdf: Data, caps: PrinterCapabilities?, txt: NetworkPrinter?, options: String,
                                copies: Int, pages: Raster.Pages? = nil) throws -> (Data, String) {
        let formats = (caps?.formats.isEmpty == false ? caps!.formats : txt?.formats) ?? []
        let mono = options.contains("print-color-mode=monochrome")
        let twoSided = options.contains("sides=two-sided")
        if formats.contains("application/pdf") || formats.isEmpty { return (pdf, "application/pdf") }
        let pages = pages ?? Raster.pages(pdf: pdf)
        if formats.contains("image/urf") {
            let urf = caps?.urf.isEmpty == false ? caps!.urf : txt?.urf ?? []
            let dpi = Raster.resolution(urf: urf)
            let color = !mono && urf.contains { $0.hasPrefix("SRGB") }
            if let pages, let d = Raster.encode(pages(dpi, color), dpi: dpi, color: color, format: .urf,
                                                 duplex: twoSided, copies: copies) {
                return (d, "image/urf")
            }
        }
        if formats.contains("image/pwg-raster") {
            let res = caps?.pwgResolutions.first ?? 300
            let color = !mono && (caps?.pwgTypes.contains("srgb_8") ?? false)
            if let pages, let d = Raster.encode(pages(res, color), dpi: res, color: color, format: .pwg,
                                                 duplex: twoSided, copies: copies) {
                return (d, "image/pwg-raster")
            }
        }
        throw IPPError("the printer takes none of the formats Blue Box can send (\(formats.joined(separator: ", ")))")
    }

    /// A PDF printed on an AirPrint printer: its capabilities asked, the
    /// format chosen, Print-Job sent.  The job's ID.
    @discardableResult
    public static func print(pdf: Data, to p: NetworkPrinter, title: String, copies: Int, options: String,
                             paper: CGSize, pages: Raster.Pages? = nil) throws -> Int32 {
        let client = IPPClient(uri: p.uri)
        let caps = try? client.printerAttributes()
        let (doc, format) = try document(pdf, caps: caps, txt: p, options: options, copies: copies, pages: pages)
        let attrs = jobAttributes(options: options, copies: format == "application/pdf" ? copies : 1, paper: paper,
                                  caps: caps)
        return try client.printJob(doc, format: format, name: title.isEmpty ? "Untitled" : title, user: userName,
                                   attributes: attrs)
    }

    /// A Printing Manager job for MACHINE_PRINT_TO_AIRPRINT.  Headless runs
    /// print only to a stand-in printer on this machine (tests, hand checks).
    public static func print(_ job: UnsafePointer<machine_print_job>, headless: Bool = false) -> Bool {
        let name = withUnsafeBytes(of: job.pointee.printer) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let title = withUnsafeBytes(of: job.pointee.title) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let options = withUnsafeBytes(of: job.pointee.options) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        guard let p = printer(named: name) else {
            FileHandle.standardError.write(Data("bluebox: the AirPrint printer “\(name)” is not on the network\n".utf8))
            return false
        }
        if headless, !(discovery?.isFake ?? false) || !isLoopback(p.host) {
            FileHandle.standardError.write(Data("bluebox: \(job.pointee.npages) page(s) not printed: a headless run prints only to PDF files\n".utf8))
            return false
        }
        let pdf = ClassicPrint.pdf(job)
        let j = job.pointee
        let sx = j.hres > 0 ? 72 / CGFloat(j.hres) : 1, sy = j.vres > 0 ? 72 / CGFloat(j.vres) : 1
        let paper = CGSize(width: CGFloat(j.paper.right - j.paper.left) * sx, height: CGFloat(j.paper.bottom - j.paper.top) * sy)
        do {
            #if canImport(CoreGraphics)
            let pages: Raster.Pages? = nil         // drawn from the PDF
            #else
            let pages: Raster.Pages? = { dpi, color in   // drawn again from the job (no PDF rasterizer here)
                ClassicPrint.raster(job, dpi: dpi, color: color).map { Raster.Page(points: $0.points, width: $0.width,
                                                                                    height: $0.height, pixels: $0.pixels) }
            }
            #endif
            let id = try print(pdf: pdf, to: p, title: title, copies: Int(j.copies), options: options, paper: paper,
                               pages: pages)
            Swift.print("printed \(j.npages) page(s) on the AirPrint printer “\(name)” (job \(id))")
            return true
        } catch {
            FileHandle.standardError.write(Data("bluebox: could not print on “\(name)”: \(error)\n".utf8))
            return false
        }
    }

    public static func isLoopback(_ host: String) -> Bool {
        let h = host.lowercased().trimmingCharacters(in: CharacterSet(charactersIn: "[]."))
        return h == "localhost" || h == "::1" || h.hasPrefix("127.")
    }
}

/// Raster documents for printers that don't take PDF: Apple raster
/// (image/urf, "UNIRAST") and PWG raster ("RaS2"), 8-bit grey or sRGB, each
/// line in the PackBits-like run-length form both use.
public enum Raster {
    public enum Format { case urf, pwg }

    /// A page drawn on white: its size in points, in dots, and its pixels,
    /// rows top first (3 bytes a pixel in colour, else 1).
    public struct Page {
        public var points: CGSize
        public var width: Int, height: Int
        public var pixels: [UInt8]
        public init(points: CGSize, width: Int, height: Int, pixels: [UInt8]) {
            self.points = points
            self.width = width
            self.height = height
            self.pixels = pixels
        }
    }

    /// The pages at a resolution, in colour or grey.
    public typealias Pages = (_ dpi: Int, _ color: Bool) -> [Page]

    /// The best resolution URF's RS key offers up to 600 dpi (300 if none).
    public static func resolution(urf: [String]) -> Int {
        guard let rs = urf.first(where: { $0.hasPrefix("RS") }) else { return 300 }
        let all = rs.dropFirst(2).split(separator: "-").compactMap { Int($0) }
        return all.filter { $0 <= 600 }.max() ?? all.min() ?? 300
    }

    /// A PDF's pages drawn by the host (CoreGraphics; on Linux poppler's
    /// pdftoppm, a program of its own, when it is installed), or nil where it
    /// has no PDF renderer (a print job's pages are then drawn again from
    /// the job).
    public static func pages(pdf: Data) -> Pages? {
        #if canImport(CoreGraphics)
        guard let provider = CGDataProvider(data: pdf as CFData), let doc = CGPDFDocument(provider),
              doc.numberOfPages > 0 else { return nil }
        return { dpi, color in
            var out: [Page] = []
            for i in 1...doc.numberOfPages {
                guard let page = doc.page(at: i) else { return [] }
                let box = page.getBoxRect(.mediaBox)
                let w = Int((box.width * CGFloat(dpi) / 72).rounded()), h = Int((box.height * CGFloat(dpi) / 72).rounded())
                guard w > 0, h > 0, let px = render(page, box: box, width: w, height: h, color: color) else { return [] }
                out.append(Page(points: box.size, width: w, height: h, pixels: px))
            }
            return out
        }
        #else
        guard let tool = popplerTool("pdftoppm"), pdf.starts(with: Array("%PDF".utf8)) else { return nil }
        return { dpi, color in
            let dir = FileManager.default.temporaryDirectory
                .appendingPathComponent("bluebox-raster-\(getpid())-\(UInt32.random(in: 0...UInt32.max))")
            guard (try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)) != nil else { return [] }
            defer { try? FileManager.default.removeItem(at: dir) }
            let file = dir.appendingPathComponent("doc.pdf")
            guard (try? pdf.write(to: file)) != nil,
                  run(tool, ["-r", String(dpi)] + (color ? [] : ["-gray"]) + [file.path, dir.appendingPathComponent("p").path])
                  != nil
            else { return [] }
            // p-1.ppm (or p-01.pgm ...): one a page, in order
            let names = ((try? FileManager.default.contentsOfDirectory(atPath: dir.path)) ?? [])
                .filter { $0.hasPrefix("p-") }.sorted()
            var out: [Page] = []
            for name in names {
                guard let d = FileManager.default.contents(atPath: dir.appendingPathComponent(name).path),
                      let (w, h, px) = pnm(d, channels: color ? 3 : 1) else { return [] }
                out.append(Page(points: CGSize(width: Double(w) * 72 / Double(dpi), height: Double(h) * 72 / Double(dpi)),
                                width: w, height: h, pixels: px))
            }
            return out
        }
        #endif
    }

    #if !canImport(CoreGraphics)
    /// One of poppler's programs (poppler-utils) on the PATH, or nil.
    static func popplerTool(_ name: String) -> String? {
        let path = ProcessInfo.processInfo.environment["PATH"] ?? "/usr/bin:/bin"
        return (path.split(separator: ":").map { "\($0)/\(name)" } + ["/usr/bin/\(name)"])
            .first { FileManager.default.isExecutableFile(atPath: $0) }
    }

    /// The program run to its end: what it wrote, or nil when it failed.
    static func run(_ tool: String, _ args: [String]) -> Data? {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: tool)
        p.arguments = args
        let out = Pipe()
        p.standardOutput = out
        p.standardError = FileHandle.nullDevice
        guard (try? p.run()) != nil else { return nil }
        let data = out.fileHandleForReading.readDataToEndOfFile()
        p.waitUntilExit()
        return p.terminationStatus == 0 ? data : nil
    }

    /// A binary PNM (P6 colour, P5 grey, 8 bits) as width, height and pixels.
    static func pnm(_ d: Data, channels: Int) -> (Int, Int, [UInt8])? {
        let b = [UInt8](d)
        var i = 2
        func number() -> Int? {
            while i < b.count, b[i] == 0x23 || b[i] <= 0x20 { // spaces, and comments to the line's end
                if b[i] == 0x23 { while i < b.count, b[i] != 0x0A { i += 1 } }
                i += 1
            }
            var n = 0, any = false
            while i < b.count, b[i] >= 0x30, b[i] <= 0x39 { n = n * 10 + Int(b[i] - 0x30); i += 1; any = true }
            return any ? n : nil
        }
        guard b.count > 2, b[0] == 0x50, b[1] == (channels == 3 ? 0x36 : 0x35),
              let w = number(), let h = number(), let max = number(), max == 255 else { return nil }
        i += 1 // the one space before the pixels
        guard w > 0, h > 0, b.count - i >= w * h * channels else { return nil }
        return (w, h, Array(b[i..<i + w * h * channels]))
    }
    #endif

    /// A PDF's first page's size in points (its media box), or nil when the
    /// host can't read it (Linux asks poppler's pdfinfo).
    public static func pageSize(pdf: Data) -> CGSize? {
        #if canImport(CoreGraphics)
        guard let provider = CGDataProvider(data: pdf as CFData) else { return nil }
        return CGPDFDocument(provider)?.page(at: 1)?.getBoxRect(.mediaBox).size
        #else
        guard let tool = popplerTool("pdfinfo") else { return nil }
        let file = FileManager.default.temporaryDirectory
            .appendingPathComponent("bluebox-pdfinfo-\(getpid())-\(UInt32.random(in: 0...UInt32.max)).pdf")
        guard (try? pdf.write(to: file)) != nil else { return nil }
        defer { try? FileManager.default.removeItem(at: file) }
        guard let info = run(tool, ["-f", "1", "-l", "1", file.path]) else { return nil }
        // "Page size:      612 x 792 pts (letter)", or "Page    1 size: ..." with -f
        for line in String(decoding: info, as: UTF8.self).split(separator: "\n") where line.hasPrefix("Page") && line.contains("size:") {
            let words = line[line.range(of: "size:")!.upperBound...].split(separator: " ")
            if words.count >= 3, let w = Double(words[0]), let h = Double(words[2]) { return CGSize(width: w, height: h) }
        }
        return nil
        #endif
    }

    public static func encode(pdf: Data, dpi: Int, color: Bool, format: Format, duplex: Bool = false,
                              copies: Int = 1) -> Data? {
        guard let pages = pages(pdf: pdf) else { return nil }
        return encode(pages(dpi, color), dpi: dpi, color: color, format: format, duplex: duplex, copies: copies)
    }

    public static func encode(_ pages: [Page], dpi: Int, color: Bool, format: Format, duplex: Bool = false,
                              copies: Int = 1) -> Data? {
        guard !pages.isEmpty else { return nil }
        var out = Data()
        if format == .urf {
            out.append(contentsOf: Array("UNIRAST".utf8) + [0])
            out.append(be32(UInt32(pages.count)))
        } else {
            out.append(contentsOf: Array("RaS2".utf8))
        }
        let bpp = color ? 3 : 1
        for page in pages {
            let w = page.width, h = page.height
            guard w > 0, h > 0, page.pixels.count == w * h * bpp else { return nil }
            if format == .urf {
                var hd = [UInt8](repeating: 0, count: 32)
                hd[0] = UInt8(bpp * 8)
                hd[1] = color ? 1 : 0       // sRGB, sGray
                hd[2] = duplex ? 3 : 1      // long edge, simplex
                hd[3] = 4                   // normal quality
                put32(&hd, 12, UInt32(w))
                put32(&hd, 16, UInt32(h))
                put32(&hd, 20, UInt32(dpi))
                out.append(contentsOf: hd)
            } else {
                out.append(pwgHeader(width: w, height: h, dpi: dpi, color: color,
                                     box: CGRect(origin: .zero, size: page.points), duplex: duplex,
                                     copies: copies, pages: pages.count))
            }
            out.append(compress(page.pixels, width: w, height: h, bpp: bpp))
        }
        return out
    }

    static func put32(_ b: inout [UInt8], _ at: Int, _ v: UInt32) {
        b[at] = UInt8(v >> 24)
        b[at + 1] = UInt8(v >> 16 & 0xFF)
        b[at + 2] = UInt8(v >> 8 & 0xFF)
        b[at + 3] = UInt8(v & 0xFF)
    }

    #if canImport(CoreGraphics)
    /// The page drawn on white, rows top first, bpp bytes a pixel.
    static func render(_ page: CGPDFPage, box: CGRect, width w: Int, height h: Int, color: Bool) -> [UInt8]? {
        let space = color ? CGColorSpace(name: CGColorSpace.sRGB)! : CGColorSpaceCreateDeviceGray()
        let info = color ? CGImageAlphaInfo.noneSkipLast.rawValue : CGImageAlphaInfo.none.rawValue
        let comps = color ? 4 : 1
        guard let ctx = CGContext(data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * comps,
                                  space: space, bitmapInfo: info) else { return nil }
        ctx.setFillColor(gray: 1, alpha: 1)
        ctx.fill(CGRect(x: 0, y: 0, width: w, height: h))
        ctx.scaleBy(x: CGFloat(w) / box.width, y: CGFloat(h) / box.height)
        ctx.translateBy(x: -box.minX, y: -box.minY)
        ctx.drawPDFPage(page)
        guard let data = ctx.data else { return nil }
        let src = data.bindMemory(to: UInt8.self, capacity: w * h * comps)
        if !color { return Array(UnsafeBufferPointer(start: src, count: w * h)) }
        var out = [UInt8](repeating: 0, count: w * h * 3)
        for p in 0..<(w * h) {
            out[p * 3] = src[p * 4]
            out[p * 3 + 1] = src[p * 4 + 1]
            out[p * 3 + 2] = src[p * 4 + 2]
        }
        return out
    }
    #endif

    /// Lines repeated (a count byte, less one), each line's pixels as runs
    /// (0...127: the next pixel that many times plus one) and literals
    /// (129...255: 257 less that many pixels follow).
    public static func compress(_ px: [UInt8], width w: Int, height h: Int, bpp: Int) -> Data {
        var out = Data()
        let row = w * bpp
        var y = 0
        while y < h {
            let line = px[(y * row)..<((y + 1) * row)]
            var repeats = 0
            while y + repeats + 1 < h, repeats < 255,
                  px[((y + repeats + 1) * row)..<((y + repeats + 2) * row)] == line { repeats += 1 }
            out.append(UInt8(repeats))
            let base = y * row
            func pixel(_ x: Int) -> ArraySlice<UInt8> { px[(base + x * bpp)..<(base + x * bpp + bpp)] }
            var x = 0
            while x < w {
                var run = 1
                while x + run < w, run < 128, pixel(x + run) == pixel(x) { run += 1 }
                if run > 1 || x + 1 == w {
                    out.append(UInt8(run - 1))
                    out.append(contentsOf: pixel(x))
                    x += run
                    continue
                }
                var lit = 1
                while x + lit < w, lit < 128, x + lit + 1 >= w || pixel(x + lit) != pixel(x + lit + 1) { lit += 1 }
                if lit == 1 { // one pixel before a run: a run of one
                    out.append(0)
                    out.append(contentsOf: pixel(x))
                    x += 1
                    continue
                }
                out.append(UInt8(257 - lit))
                for k in 0..<lit { out.append(contentsOf: pixel(x + k)) }
                x += lit
            }
            y += repeats + 1
        }
        return out
    }

    /// PWG 5102.4's page header (CUPS's cups_page_header2_t, 1796 bytes).
    static func pwgHeader(width w: Int, height h: Int, dpi: Int, color: Bool, box: CGRect, duplex: Bool, copies: Int,
                          pages: Int) -> Data {
        var b = [UInt8](repeating: 0, count: 1796)
        func str(_ at: Int, _ s: String) { for (i, c) in s.utf8.prefix(63).enumerated() { b[at + i] = c } }
        func u32(_ at: Int, _ v: Int) { put32(&b, at, UInt32(truncatingIfNeeded: v)) }
        str(0, "PwgRaster")                         // MediaClass
        u32(272, duplex ? 1 : 0)                    // Duplex
        u32(276, dpi); u32(280, dpi)                // HWResolution
        u32(340, copies)                            // NumCopies
        u32(352, Int(box.width.rounded())); u32(356, Int(box.height.rounded())) // PageSize, points
        u32(372, w); u32(376, h)                    // cupsWidth, cupsHeight
        u32(384, 8)                                 // cupsBitsPerColor
        u32(388, color ? 24 : 8)                    // cupsBitsPerPixel
        u32(392, w * (color ? 3 : 1))               // cupsBytesPerLine
        u32(396, 0)                                 // cupsColorOrder: chunky
        u32(400, color ? 19 : 18)                   // cupsColorSpace: sRGB, sGray
        u32(420, color ? 3 : 1)                     // cupsNumColors
        u32(452, pages)                             // cupsInteger[0]: TotalPageCount
        u32(456, 1); u32(460, 1)                    // CrossFeedTransform, FeedTransform
        str(1732, PWGMedia.name(for: box.size))     // cupsPageSizeName
        return Data(b)
    }
}
