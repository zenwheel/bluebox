import BlueBoxHost
import CCore
#if canImport(CoreGraphics)
import CoreGraphics
#endif
import Foundation
import Testing
import Toolbox

/// An IPP printer on 127.0.0.1 for the tests: it answers Get-Printer-
/// Attributes with what it is given and records each Print-Job.  Nothing
/// is sent anywhere else.
final class IPPTestServer: @unchecked Sendable {
    let port: Int
    private let fd: Int32
    private var thread: Thread?
    private let lock = NSLock()
    private var stopped = false
    private var _requests: [IPPMessage] = []
    var attributes: [IPPAttribute]

    var requests: [IPPMessage] {
        lock.lock()
        defer { lock.unlock() }
        return _requests
    }
    var jobs: [IPPMessage] { requests.filter { $0.code == IPPOperation.printJob } }

    init(formats: [String] = ["application/pdf", "image/urf"], urf: [String] = ["W8", "SRGB24", "RS300", "DM1", "CP99"],
         media: [String] = ["na_letter_8.5x11in", "iso_a4_210x297mm", "na_legal_8.5x14in"]) {
        attributes = [
            IPPAttribute("printer-make-and-model", IPPTag.text, "Blue Box Test Printer"),
            IPPAttribute("printer-state", enumeration: 3),
            IPPAttribute("printer-state-reasons", IPPTag.keyword, "none"),
            IPPAttribute("document-format-supported", formats.map { .string(IPPTag.mimeMediaType, $0) }),
            IPPAttribute("media-supported", media.map { .string(IPPTag.keyword, $0) }),
            IPPAttribute("media-default", IPPTag.keyword, media[0]),
            IPPAttribute("sides-supported", IPPTag.keyword, "one-sided", "two-sided-long-edge", "two-sided-short-edge"),
            IPPAttribute("color-supported", boolean: true),
            IPPAttribute("urf-supported", urf.map { .string(IPPTag.keyword, $0) }),
            IPPAttribute("copies-supported", [.range(1, 99)]),
        ]
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        self.fd = fd
        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        addr.sin_port = 0
        _ = withUnsafePointer(to: &addr) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) } }
        listen(fd, 8)
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        _ = withUnsafeMutablePointer(to: &addr) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            getsockname(fd, $0, &len) } }
        port = Int(UInt16(bigEndian: addr.sin_port))
        let t = Thread { [unowned self] in self.serve() }
        thread = t
        t.start()
    }

    var uri: String { "ipp://127.0.0.1:\(port)/ipp/print" }

    func stop() {
        lock.lock()
        stopped = true
        lock.unlock()
        shutdown(fd, SHUT_RDWR)
        close(fd)
    }

    private func serve() {
        while true {
            let c = accept(fd, nil, nil)
            lock.lock()
            let done = stopped
            lock.unlock()
            // A signal (SIGCHLD from pdftoppm, which Rosetta's amd64 Linux
            // doesn't restart accept after) is no reason to stop serving.
            if c < 0, errno == EINTR, !done { continue }
            if c < 0 || done {
                if c >= 0 { close(c) }
                return
            }
            handle(c)
            close(c)
        }
    }

    private func readAll(_ c: Int32, until want: (Data) -> Bool) -> Data {
        var data = Data()
        var buf = [UInt8](repeating: 0, count: 65536)
        while !want(data) {
            let n = read(c, &buf, buf.count)
            if n < 0, errno == EINTR { continue }
            if n <= 0 { break }
            data.append(contentsOf: buf[0..<n])
        }
        return data
    }

    private func handle(_ c: Int32) {
        let sep = Data("\r\n\r\n".utf8)
        let data = readAll(c) { $0.range(of: sep) != nil }
        guard let end = data.range(of: sep) else { return }
        let head = String(decoding: data[..<end.lowerBound], as: UTF8.self).lowercased()
        var body = Data(data[end.upperBound...])
        if let cl = head.split(separator: "\r\n").first(where: { $0.hasPrefix("content-length:") }),
           let n = Int(cl.dropFirst(15).trimmingCharacters(in: .whitespaces)) {
            while body.count < n {
                let more = readAll(c) { !$0.isEmpty }
                if more.isEmpty { break }
                body.append(more)
            }
        } else if head.contains("transfer-encoding: chunked") {
            var raw = body
            while raw.range(of: Data("\r\n0\r\n\r\n".utf8)) == nil, !(raw.starts(with: Data("0\r\n\r\n".utf8))) {
                let more = readAll(c) { !$0.isEmpty }
                if more.isEmpty { break }
                raw.append(more)
            }
            body = Data()
            var i = raw.startIndex
            while let lineEnd = raw[i...].range(of: Data("\r\n".utf8)) {
                let size = Int(String(decoding: raw[i..<lineEnd.lowerBound], as: UTF8.self), radix: 16) ?? 0
                if size == 0 { break }
                body.append(raw[lineEnd.upperBound..<lineEnd.upperBound + size])
                i = lineEnd.upperBound + size + 2
            }
        }
        guard let req = try? IPPMessage(decoding: body) else { return }
        lock.lock()
        _requests.append(req)
        let jobID = Int32(_requests.filter { $0.code == IPPOperation.printJob }.count)
        lock.unlock()
        var reply = IPPMessage(code: 0, requestID: req.requestID, groups: [IPPGroup(IPPTag.operationAttributes, [
            IPPAttribute("attributes-charset", IPPTag.charset, "utf-8"),
            IPPAttribute("attributes-natural-language", IPPTag.naturalLanguage, "en"),
        ])])
        if req.code == IPPOperation.getPrinterAttributes {
            reply.groups.append(IPPGroup(IPPTag.printerAttributes, attributes))
        } else if req.code == IPPOperation.printJob {
            reply.groups.append(IPPGroup(IPPTag.jobAttributes, [IPPAttribute("job-id", integer: jobID),
                                                               IPPAttribute("job-state", enumeration: 3)]))
        } else {
            reply.code = 0x0501 // operation-not-supported
        }
        let out = reply.encoded()
        let http = Data(("HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nContent-Length: \(out.count)\r\n"
                         + "Connection: close\r\n\r\n").utf8) + out
        http.withUnsafeBytes { p in
            var at = 0
            while at < p.count {
                let n = write(c, p.baseAddress! + at, p.count - at)
                if n < 0, errno == EINTR { continue }
                if n <= 0 { break }
                at += n
            }
        }
    }
}

#if canImport(CoreGraphics)
/// A one-page PDF with a black box on it.
func testPDF(size: CGSize = CGSize(width: 612, height: 792)) -> Data {
    let data = NSMutableData()
    var box = CGRect(origin: .zero, size: size)
    let ctx = CGContext(consumer: CGDataConsumer(data: data as CFMutableData)!, mediaBox: &box, nil)!
    ctx.beginPDFPage(nil)
    ctx.setFillColor(gray: 0, alpha: 1)
    ctx.fill(CGRect(x: 72, y: 72, width: 144, height: 72))
    ctx.endPDFPage()
    ctx.closePDF()
    return data as Data
}

/// The test page's pages for a raster printer: the host draws them from the PDF.
func testPages(size: CGSize = CGSize(width: 612, height: 792)) -> Raster.Pages? { nil }
#else
/// The same page as a Printing Manager job: a box 1 to 3 inches across,
/// 1 to 2 up from the bottom (Linux draws raster pages from the job; it
/// has no PDF renderer).
func testJob(size: CGSize) -> UnsafeMutablePointer<machine_print_job> {
    let w = Int16(size.width), h = Int16(size.height)
    let clip = UnsafeMutablePointer<mprect>.allocate(capacity: 1)
    clip.pointee = mprect(top: 0, left: 0, bottom: h, right: w)
    let op = UnsafeMutablePointer<machine_print_op>.allocate(capacity: 1)
    op.initialize(to: machine_print_op())
    op.pointee.kind = Int32(MACHINE_PRINT_RECT)
    op.pointee.verb = Int32(MACHINE_VERB_PAINT)
    op.pointee.r = mprect(top: h - 144, left: 72, bottom: h - 72, right: 216)
    op.pointee.mode = 8
    op.pointee.fg_black = true
    op.pointee.pattern = (255, 255, 255, 255, 255, 255, 255, 255)
    op.pointee.nclip = 1
    op.pointee.clip = clip
    let page = UnsafeMutablePointer<machine_print_page>.allocate(capacity: 1)
    page.pointee = machine_print_page(nops: 1, ops: op, setup: nil)
    let job = UnsafeMutablePointer<machine_print_job>.allocate(capacity: 1)
    job.initialize(to: machine_print_job())
    job.pointee.npages = 1
    job.pointee.pages = UnsafePointer(page)
    job.pointee.page = clip.pointee
    job.pointee.paper = clip.pointee
    job.pointee.hres = 72
    job.pointee.vres = 72
    job.pointee.copies = 1
    return job
}

/// A one-page PDF with a black box on it.
func testPDF(size: CGSize = CGSize(width: 612, height: 792)) -> Data {
    ClassicPrint.pdf(testJob(size: size))
}

/// The test page's pages for a raster printer, drawn from its job.
func testPages(size: CGSize = CGSize(width: 612, height: 792)) -> Raster.Pages? {
    let job = testJob(size: size)
    return { dpi, color in
        ClassicPrint.raster(job, dpi: dpi, color: color).map {
            Raster.Page(points: $0.points, width: $0.width, height: $0.height, pixels: $0.pixels)
        }
    }
}
#endif

/// The lines a raster's run-length form stands for.
func decompressRaster(_ d: [UInt8], width: Int, height: Int, bpp: Int) -> [UInt8] {
    var out: [UInt8] = []
    var i = 0
    while out.count < width * height * bpp, i < d.count {
        let repeats = Int(d[i]) + 1
        i += 1
        var line: [UInt8] = []
        while line.count < width * bpp, i < d.count {
            let c = Int(d[i])
            i += 1
            if c < 128 {
                let px = Array(d[i..<i + bpp])
                i += bpp
                for _ in 0...c { line += px }
            } else {
                let n = 257 - c
                line += d[i..<i + n * bpp]
                i += n * bpp
            }
        }
        for _ in 0..<repeats { out += line }
    }
    return out
}

extension BlueBox {
    /// AirPrint: Bonjour's printers (a list standing for the network), IPP
    /// to a printer of our own on 127.0.0.1, and the Chooser's device.
    @Suite struct AirPrintTests {
        @Test func ippMessagesRoundTrip() throws {
            var m = IPPMessage.request(IPPOperation.printJob, printer: "ipp://x/ipp/print", id: 7, more: [
                IPPAttribute("requested-attributes", IPPTag.keyword, "media-supported", "sides-supported"),
            ])
            m.groups.append(IPPGroup(IPPTag.jobAttributes, [
                IPPAttribute("copies", integer: 3), IPPAttribute("color-supported", boolean: true),
                IPPAttribute("res", [.resolution(300, 600, 3)]), IPPAttribute("range", [.range(1, 99)]),
                IPPAttribute("media-col", [.collection([IPPAttribute("media-size-name", IPPTag.keyword, "iso_a4_210x297mm"),
                                                        IPPAttribute("media-source", IPPTag.keyword, "main")])]),
            ]))
            m.data = Data([1, 2, 3])
            let back = try IPPMessage(decoding: m.encoded())
            #expect(back == m)
            #expect(back["requested-attributes"]?.values.count == 2)
            #expect(back.data == Data([1, 2, 3]))
            #expect(throws: (any Error).self) { try IPPMessage(decoding: Data([2, 0, 0])) }
        }

        @Test func paperNamesAndSizes() {
            #expect(PWGMedia.size("na_letter_8.5x11in") == CGSize(width: 612, height: 792))
            let a4 = PWGMedia.size("iso_a4_210x297mm")!
            #expect(abs(a4.width - 595.28) < 0.1)
            #expect(PWGMedia.nearest(to: CGSize(width: 595, height: 842), in: ["na_letter_8.5x11in", "iso_a4_210x297mm"])
                    == "iso_a4_210x297mm")
            #expect(PWGMedia.nearest(to: CGSize(width: 792, height: 612), in: ["na_letter_8.5x11in"]) == "na_letter_8.5x11in")
            #expect(PWGMedia.nearest(to: CGSize(width: 300, height: 300), in: ["na_letter_8.5x11in"]) == nil)
            #expect(PWGMedia.name(for: CGSize(width: 612, height: 1008)) == "na_legal_8.5x14in")
        }

        @Test func txtRecordsAndConfiguredPrinters() {
            let txt: [UInt8] = [7] + Array("txtvers".utf8) + [12] + Array("rp=ipp/print".utf8) + [6] + Array("Color=".utf8)
            #expect(parseTXT(txt) == ["txtvers": "", "rp": "ipp/print", "Color": ""])
            let lpstat = """
            device for Office: dnssd://Office%20Printer._ipp._tcp.local./?uuid=ABCD-1234
            device for Old: usb://Brother/HL?serial=1
            """
            let set = configuredBonjourPrinters(lpstatV: lpstat)
            #expect(set.contains("Office Printer"))
            #expect(set.contains("abcd-1234"))
            #expect(set.count == 2)
        }

        /// One entry a printer, ipps preferred; IPP printers that aren't
        /// AirPrint, and those the host has set up, left out.
        @Test func listsDiscoveredPrinters() {
            let air: [String: String] = ["URF": "W8,SRGB24,RS300", "ty": "Acme Jet", "note": "Hall", "rp": "ipp/print",
                                         "Duplex": "T", "Color": "F"]
            let fake = FakePrinterDiscovery([
                NetworkPrinter(name: "Zeta", host: "zeta.local.", port: 631, txt: air),
                NetworkPrinter(name: "Zeta", host: "zeta.local.", port: 443, secure: true, txt: air),
                NetworkPrinter(name: "Alpha", host: "alpha.local.", port: 631, txt: air.merging(["UUID": "U-1"]) { $1 }),
                NetworkPrinter(name: "Plain IPP", host: "p.local.", port: 631, txt: ["rp": "ipp"]),
                NetworkPrinter(name: "Set Up", host: "s.local.", port: 631, txt: air),
            ])
            AirPrint.install(fake)
            AirPrint.configured = { ["Set Up"] }
            defer {
                AirPrint.install(nil)
                AirPrint.configured = { [] }
            }
            let l = AirPrint.listed()
            #expect(l.map(\.name) == ["Alpha", "Zeta"])
            #expect(l[1].uri == "ipps://zeta.local:443/ipp/print")
            #expect(l[1].make == "Acme Jet" && l[1].location == "Hall" && l[1].duplex && !l[1].color)
            AirPrint.configured = { ["u-1"] }
            #expect(AirPrint.listed().map(\.name) == ["Set Up", "Zeta"])
            // as the Chooser sees them
            AirPrint.configured = { [] }
            var out = [machine_net_printer](repeating: machine_net_printer(), count: 8)
            let n = out.withUnsafeMutableBufferPointer { machine_airprint_printers($0.baseAddress, 8) }
            #expect(n == 3)
            let name = withUnsafeBytes(of: out[0].name) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
            #expect(name == "Alpha")
        }

        @Test func asksAPrinterWhatItCanDo() throws {
            let server = IPPTestServer()
            defer { server.stop() }
            let caps = try IPPClient(uri: server.uri).printerAttributes()
            #expect(caps.makeAndModel == "Blue Box Test Printer")
            #expect(caps.state == "idle")
            #expect(caps.formats.contains("application/pdf"))
            #expect(caps.media.count == 3 && caps.mediaDefault == "na_letter_8.5x11in")
            #expect(caps.duplex && caps.color && caps.copiesMax == 99)
            let req = server.requests.first!
            #expect(req.code == IPPOperation.getPrinterAttributes)
            #expect(req["printer-uri"]?.values.first?.string == server.uri)
        }

        /// A PDF goes as it is, with the job's copies, paper and sides.
        @Test func printsAPDFOverIPP() throws {
            let server = IPPTestServer()
            defer { server.stop() }
            let p = NetworkPrinter(name: "Test", host: "127.0.0.1", port: server.port,
                                   txt: ["rp": "ipp/print", "URF": "W8", "pdl": "application/pdf"])
            let pdf = testPDF(size: CGSize(width: 595, height: 842))
            let id = try AirPrint.print(pdf: pdf, to: p, title: "note.txt", copies: 2,
                                        options: "sides=two-sided-long-edge;print-color-mode=monochrome",
                                        paper: CGSize(width: 595, height: 842))
            #expect(id == 1)
            let job = try #require(server.jobs.first)
            #expect(job["document-format"]?.values.first?.string == "application/pdf")
            #expect(job["job-name"]?.values.first?.string == "note.txt")
            #expect(job["copies"]?.values.first?.int == 2)
            #expect(job["media"]?.values.first?.string == "iso_a4_210x297mm")
            #expect(job["sides"]?.values.first?.string == "two-sided-long-edge")
            #expect(job["print-color-mode"]?.values.first?.string == "monochrome")
            #expect(job.data == pdf)
        }

        /// A printer that takes only Apple raster: the pages as URF.
        @Test func printsAppleRasterWhenThereIsNoPDF() throws {
            let server = IPPTestServer(formats: ["image/urf"], urf: ["W8", "RS100"])
            defer { server.stop() }
            let p = NetworkPrinter(name: "Raster", host: "127.0.0.1", port: server.port, txt: ["rp": "ipp/print", "URF": "W8"])
            try AirPrint.print(pdf: testPDF(), to: p, title: "", copies: 1, options: "", paper: CGSize(width: 612, height: 792),
                               pages: testPages())
            let job = try #require(server.jobs.first)
            #expect(job["document-format"]?.values.first?.string == "image/urf")
            #expect(job["job-name"]?.values.first?.string == "Untitled")
            let d = [UInt8](job.data)
            #expect(Array(d[0..<8]) == Array("UNIRAST".utf8) + [0])
            #expect(d[11] == 1) // one page
            let hd = Array(d[12..<44])
            #expect(hd[0] == 8 && hd[1] == 0) // 8-bit grey
            func u32(_ i: Int) -> Int { Int(hd[i]) << 24 | Int(hd[i + 1]) << 16 | Int(hd[i + 2]) << 8 | Int(hd[i + 3]) }
            #expect(u32(12) == 850 && u32(16) == 1100 && u32(20) == 100)
            let px = decompressRaster(Array(d[44...]), width: 850, height: 1100, bpp: 1)
            #expect(px.count == 850 * 1100)
            // the box: 1 to 3 inches across, 1 to 2 up from the bottom
            #expect(px[(1100 - 150) * 850 + 150] < 32)
            #expect(px[100 * 850 + 100] > 224)
        }

        /// A PDF file with no job behind it (`bluebox airprint print FILE`)
        /// to a printer that takes only Apple raster: its pages drawn by the
        /// host (CoreGraphics; on Linux poppler's pdftoppm), its size read.
        @Test func printsAPDFFileAsRaster() throws {
            #expect(Raster.pageSize(pdf: testPDF(size: CGSize(width: 595, height: 842)))
                    == CGSize(width: 595, height: 842))
            let server = IPPTestServer(formats: ["image/urf"], urf: ["W8", "RS100"])
            defer { server.stop() }
            let p = NetworkPrinter(name: "Raster", host: "127.0.0.1", port: server.port, txt: ["rp": "ipp/print", "URF": "W8"])
            try AirPrint.print(pdf: testPDF(), to: p, title: "", copies: 1, options: "", paper: CGSize(width: 612, height: 792))
            let d = [UInt8](try #require(server.jobs.first).data)
            #expect(Array(d[0..<8]) == Array("UNIRAST".utf8) + [0])
            let hd = Array(d[12..<44])
            func u32(_ i: Int) -> Int { Int(hd[i]) << 24 | Int(hd[i + 1]) << 16 | Int(hd[i + 2]) << 8 | Int(hd[i + 3]) }
            #expect(u32(12) == 850 && u32(16) == 1100 && u32(20) == 100)
            let px = decompressRaster(Array(d[44...]), width: 850, height: 1100, bpp: 1)
            #expect(px.count == 850 * 1100)
            #expect(px[(1100 - 150) * 850 + 150] < 32)   // in the box
            #expect(px[100 * 850 + 100] > 224)           // above it
        }

        @Test func rasterLinesCompressAndComeBack() {
            var px: [UInt8] = []
            for y in 0..<5 { for x in 0..<300 { px.append(y < 2 ? 255 : UInt8((x * 7 + y) & 0xFF)) } }
            let c = Raster.compress(px, width: 300, height: 5, bpp: 1)
            #expect(c.count < px.count + 40)
            #expect(decompressRaster([UInt8](c), width: 300, height: 5, bpp: 1) == px)
            let rgb: [UInt8] = (0..<(7 * 3 * 3)).map { UInt8($0 / 6) }
            let c3 = Raster.compress(rgb, width: 7, height: 3, bpp: 3)
            #expect(decompressRaster([UInt8](c3), width: 7, height: 3, bpp: 3) == rgb)
            #expect(Raster.resolution(urf: ["W8", "RS300-600-1200"]) == 600)
        }

        /// A PWG raster job's page header says the page.
        @Test func printsPWGRaster() throws {
            let server = IPPTestServer(formats: ["image/pwg-raster"], urf: [])
            server.attributes.append(IPPAttribute("pwg-raster-document-resolution-supported", [.resolution(150, 150, 3)]))
            server.attributes.append(IPPAttribute("pwg-raster-document-type-supported", IPPTag.keyword, "sgray_8", "srgb_8"))
            defer { server.stop() }
            let p = NetworkPrinter(name: "PWG", host: "127.0.0.1", port: server.port, txt: ["rp": "ipp/print", "URF": "W8"])
            try AirPrint.print(pdf: testPDF(), to: p, title: "x", copies: 1, options: "", paper: CGSize(width: 612, height: 792),
                               pages: testPages())
            let d = [UInt8](try #require(server.jobs.first).data)
            #expect(Array(d[0..<4]) == Array("RaS2".utf8))
            func u32(_ i: Int) -> Int { Int(d[4 + i]) << 24 | Int(d[5 + i]) << 16 | Int(d[6 + i]) << 8 | Int(d[7 + i]) }
            #expect(u32(372) == 1275 && u32(376) == 1650 && u32(388) == 24 && u32(400) == 19)
            #expect(String(cString: Array(d[4 + 1732..<4 + 1796]) + [0]) == "na_letter_8.5x11in")
        }
    }
}
