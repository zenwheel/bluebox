// A printed PDF read back for the printing tests, on either host: PDFKit
// on macOS; on Linux poppler's pdfinfo and pdftotext (in the Linux image,
// scripts/linux/Dockerfile), run on a copy in a temporary folder.

import BlueBoxHost
import Foundation
#if canImport(PDFKit)
import PDFKit
#endif

struct PrintedPDF {
    let data: Data
    let pageCount: Int
    /// Each page's media box, in points.
    let boxes: [CGRect]
    /// Each page's text, as the host's PDF reader extracts it.
    let texts: [String]

    init?(data: Data) {
        self.data = data
        #if canImport(PDFKit)
        guard let doc = PDFDocument(data: data) else { return nil }
        pageCount = doc.pageCount
        boxes = (0..<doc.pageCount).map { doc.page(at: $0)?.bounds(for: .mediaBox) ?? .zero }
        texts = (0..<doc.pageCount).map { doc.page(at: $0)?.string ?? "" }
        #else
        guard data.starts(with: Array("%PDF".utf8)) else { return nil }
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("bluebox-pdftest-\(UUID().uuidString)")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let file = dir.appendingPathComponent("p.pdf")
        guard (try? data.write(to: file)) != nil,
              let info = PrintedPDF.run("/usr/bin/pdfinfo", ["-box", "-f", "1", "-l", "9999", file.path]) else { return nil }
        // "Pages:          1" and "Page    1 MediaBox:     0.00     0.00   612.00   792.00"
        var count = 0
        var boxes: [CGRect] = []
        for line in info.split(separator: "\n") {
            let f = line.split(separator: " ", omittingEmptySubsequences: true)
            if f.first == "Pages:", f.count > 1 { count = Int(f[1]) ?? 0 }
            if f.count == 7, f[0] == "Page", f[2] == "MediaBox:" {
                let v = f[3...].compactMap { Double($0) }
                if v.count == 4 { boxes.append(CGRect(x: v[0], y: v[1], width: v[2] - v[0], height: v[3] - v[1])) }
            }
        }
        if count == 1, boxes.isEmpty, let f = info.split(separator: "\n").first(where: { $0.hasPrefix("MediaBox:") }) {
            let v = f.split(separator: " ").dropFirst().compactMap { Double($0) }
            if v.count == 4 { boxes.append(CGRect(x: v[0], y: v[1], width: v[2] - v[0], height: v[3] - v[1])) }
        }
        pageCount = count
        self.boxes = boxes
        texts = (0..<count).map { i in
            PrintedPDF.run("/usr/bin/pdftotext", ["-f", "\(i + 1)", "-l", "\(i + 1)", "-layout", file.path, "-"]) ?? ""
        }
        #endif
    }

    func text(_ page: Int) -> String? { page < texts.count ? texts[page] : nil }
    func mediaBox(_ page: Int) -> CGRect? { page < boxes.count ? boxes[page] : nil }

    /// Where a word is on the first page, in points from the page's top
    /// left, y down (as QuickDraw's): the box the host's reader gives
    /// for its glyphs.
    func wordBox(_ word: String) -> CGRect? {
        #if canImport(PDFKit)
        guard let doc = PDFDocument(data: data), let page = doc.page(at: 0),
              let sel = doc.findString(word, withOptions: []).first else { return nil }
        let b = sel.bounds(for: page), h = page.bounds(for: .mediaBox).height
        return CGRect(x: b.minX, y: h - b.maxY, width: b.width, height: b.height)
        #else
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("bluebox-pdftest-\(UUID().uuidString)")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let file = dir.appendingPathComponent("p.pdf")
        guard (try? data.write(to: file)) != nil,
              let html = PrintedPDF.run("/usr/bin/pdftotext", ["-f", "1", "-l", "1", "-bbox", file.path, "-"]) else { return nil }
        // <word xMin="72.000000" yMin="91.000000" xMax="120.000000" yMax="103.000000">Hello,</word>
        for line in html.split(separator: "\n") where line.contains(">\(word)</word>") {
            func attr(_ n: String) -> Double? {
                guard let r = line.range(of: n + "=\"") else { return nil }
                return Double(line[r.upperBound...].prefix { $0 != "\"" })
            }
            guard let x0 = attr("xMin"), let y0 = attr("yMin"), let x1 = attr("xMax"), let y1 = attr("yMax") else { continue }
            return CGRect(x: x0, y: y0, width: x1 - x0, height: y1 - y0)
        }
        return nil
        #endif
    }

    #if !canImport(PDFKit)
    static func run(_ tool: String, _ args: [String]) -> String? {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: tool)
        p.arguments = args
        let out = Pipe()
        p.standardOutput = out
        p.standardError = FileHandle.nullDevice
        guard (try? p.run()) != nil else { return nil }
        let data = out.fileHandleForReading.readToEndRetrying()
        p.waitUntilExit()
        return p.terminationStatus == 0 ? String(decoding: data, as: UTF8.self) : nil
    }
    #endif
}
