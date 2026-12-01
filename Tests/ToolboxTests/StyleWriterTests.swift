import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The StyleWriter on a serial port: the Chooser's StyleWriter sending
    /// its pages in lpstyl's protocol, and a port that is a StyleWriter,
    /// answering the driver and printing what it decodes.
    @Suite struct StyleWriter {
        nonisolated(unsafe) static var jobs: [(pages: Int, res: Int32, title: String, ink: [(Int, Int, Int, Int)])] = []

        /// A page with the rectangle (10,10)-(100,200) painted, as the
        /// LaserWriter tests print theirs.
        func page(record: UInt32 = 0) {
            tb_PrOpen()
            let h = record != 0 ? record : tb_NewHandle(120, false, true)
            if record == 0 { tb_PrintDefault(h) }
            let port = tb_PrOpenDoc(h, 0, 0)
            tb_PrOpenPage(port, 0)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 10); wr16(r + 2, 10); wr16(r + 4, 100); wr16(r + 6, 200)
            tb_PaintRect(r)
            tb_PrClosePage(port)
            tb_PrCloseDoc(port)
            tb_PrClose()
        }

        /// The first page a StyleWriter would print from the bytes: the
        /// inked dots' bounds (left, top, right, bottom; exclusive).
        func decoded(_ bytes: [UInt8], model: String = "2") -> (Int, Int, Int, Int)? {
            var w: Int32 = 0, rows: Int32 = 0, rb: Int32 = 0
            guard let bits = bytes.withUnsafeBufferPointer({ stylewriter_decode($0.baseAddress, $0.count, model, &w, &rows, &rb) })
            else { return nil }
            defer { bb_free(bits) }
            var l = Int.max, t = Int.max, r = 0, b = 0
            for y in 0..<Int(rows) {
                for x in 0..<Int(rb) * 8 where bits[y * Int(rb) + x / 8] & UInt8(0x80 >> (x & 7)) != 0 {
                    l = min(l, x); r = max(r, x + 1); t = min(t, y); b = max(b, y + 1)
                }
            }
            return r > 0 ? (l, t, r, b) : nil
        }

        /// Jobs the printer handed to the host: their pages, resolution,
        /// title and each page's inked bounds.
        func capture() {
            StyleWriter.jobs = []
            machine_set_print_handlers({ job, _ in
                guard let j = job?.pointee else { return false }
                var ink: [(Int, Int, Int, Int)] = []
                for p in 0..<Int(j.npages) {
                    var l = Int.max, t = Int.max, r = 0, b = 0
                    let pg = j.pages[p]
                    for k in 0..<Int(pg.nops) {
                        let op = pg.ops[k]
                        guard op.kind == Int32(MACHINE_PRINT_IMAGE), let px = op.image else { continue }
                        for y in 0..<Int(op.image_h) {
                            for x in 0..<Int(op.image_w) where px[(y * Int(op.image_w) + x) * 4 + 3] != 0 {
                                l = min(l, Int(op.r.left) + x); r = max(r, Int(op.r.left) + x + 1)
                                t = min(t, Int(op.r.top) + y); b = max(b, Int(op.r.top) + y + 1)
                            }
                        }
                    }
                    ink.append((l, t, r, b))
                }
                let title = withUnsafeBytes(of: j.title) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
                StyleWriter.jobs.append((Int(j.npages), j.hres, title, ink))
                return true
            }, nil, nil)
        }

        /// Rows are coded as lpstyl codes them (its encodescanline's bytes
        /// for this row), and decoded back.
        @Test func rowsCodedAsLpstyl() {
            launchTestApp()
            var row = [UInt8](repeating: 0, count: 360)
            for i in 10..<13 { row[i] = 0xFF }
            row[13] = 0x12; row[14] = 0x34
            for i in 15..<115 { row[i] = 0xFF }
            row[200] = 0x81
            var out = [UInt8](repeating: 0, count: 800)
            let n = stylewriter_encode_row(row, 360, 360, &out)
            #expect(Array(out.prefix(n)) == [0x8A, 0xC3, 0x02, 0x12, 0x34, 0xFE, 0xE6, 0xBE, 0x97, 0x01, 0x81, 0xBE, 0xBE, 0xA3])
            #expect(stylewriter_encode_row([UInt8](repeating: 0, count: 360), 360, 360, &out) == 1 && out[0] == 0x80)
            // A page of two blocks, the second row the first's difference:
            // 'R', the rectangle, 'G', the length, the rows, 0, the form feed.
            func block(_ top: Int, _ rows: [[UInt8]]) -> [UInt8] {
                var data: [UInt8] = []
                for r in rows {
                    var c = [UInt8](repeating: 0, count: 800)
                    let n = stylewriter_encode_row(r, 360, 360, &c)
                    data += c.prefix(n)
                }
                let bottom = top + rows.count - 1
                return [0x52, 0, 0, UInt8(top & 255), UInt8(top >> 8), 0x3F, 0x0B, UInt8(bottom & 255), UInt8(bottom >> 8), 0x47,
                        UInt8(data.count & 255), UInt8(data.count >> 8)] + data + [0]
            }
            var black = [UInt8](repeating: 0, count: 360)
            for i in 2..<4 { black[i] = 0xFF }
            let same = [UInt8](repeating: 0, count: 360) // (no change from the row above)
            let bytes = Array("nuA".utf8) + block(100, [black, same, same]) + block(300, [black]) + [12]
            let ink = decoded(bytes)
            #expect(ink?.0 == 16 && ink?.2 == 32 && ink?.1 == 100 && ink?.3 == 301, "\(String(describing: ink))")
            // The first StyleWriter's rows aren't differenced: the blank rows stay blank.
            #expect(decoded(Array("nuA".utf8) + block(100, [black, same]) + [12], model: "1")?.3 == 101)
        }

        /// The Chooser's StyleWriter on the printer port, to a file: its
        /// page in blocks of rows at 360 dots an inch, no questions asked
        /// (nothing can answer); Best draws the page again at 360.
        @Test func pagesSentOverThePort() throws {
            let out = tempDir().appendingPathComponent("sw-\(UUID().uuidString)").path
            #expect(machine_set_serial(1, "file:" + out))
            #expect(machine_set_printer("stylewriter:printer"))
            defer { machine_set_serial(1, "none"); machine_set_printer("panel") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            page()
            let bytes = [UInt8](try Data(contentsOf: URL(fileURLWithPath: out)))
            try? FileManager.default.removeItem(atPath: out)
            #expect(Array(bytes.prefix(4)) == Array("nuAR".utf8))
            #expect(bytes.last == 12)
            // the rectangle: a quarter inch in and half an inch down on the
            // paper, the printable area's a quarter inch each way
            let ink = decoded(bytes)
            #expect(ink.map { $0 == (50, 140, 1000, 590) } == true, "\(String(describing: ink))")
            // Best: the same page
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            wr8(rd32(h) + 87, UInt8(IW_BEST))
            page(record: h)
            let best = [UInt8](try Data(contentsOf: URL(fileURLWithPath: out)))
            try? FileManager.default.removeItem(atPath: out)
            #expect(decoded(best).map { $0 == (50, 140, 1000, 590) } == true)
        }

        /// A port that is a StyleWriter: it answers the driver ('?', its
        /// buffer), decodes the blocks and prints the page when the job
        /// is over, at 360 dots an inch; a Color StyleWriter's page starts
        /// with 'L' and its printable area is further left.
        @Test func aStyleWriterOnThePort() {
            #expect(machine_set_serial(1, "stylewriter"))
            #expect(!machine_set_serial(1, "stylewriter:3"))
            #expect(machine_set_printer("stylewriter:printer"))
            defer { machine_set_serial(1, "none"); machine_set_printer("panel"); machine_set_print_handlers(nil, nil, nil) }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            capture()
            page()
            #expect(StyleWriter.jobs.count == 1)
            if let j = StyleWriter.jobs.first {
                #expect(j.pages == 1 && j.res == 360 && j.title == "StyleWriter II")
                #expect(j.ink.first.map { $0 == (50, 140, 1000, 590) } == true, "\(j.ink)")
            }
            #expect(machine_set_serial(1, "stylewriter:2500"))
            launchTestApp()
            _ = initToolbox()
            guestStack()
            capture()
            page()
            #expect(StyleWriter.jobs.first?.title == "Color StyleWriter 2500")
            #expect(StyleWriter.jobs.first?.ink.first.map { $0 == (68, 140, 1018, 590) } == true)
        }
    }
}
