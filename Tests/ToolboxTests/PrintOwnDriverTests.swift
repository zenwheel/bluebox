import CCore
import CPU68K
import ForkStore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// A printer driver's own code printing (print-driver own): the
    /// Printing Manager calling its .XPrint driver and 'PDEF's as the
    /// System's did, and what Apple's StyleWriter driver needed besides of
    /// QuickDraw, TextEdit and the stand-in StyleWriter.
    @Suite(.serialized) struct PrintOwnDriver {
        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(bitPattern: Int16(v))) }
            return p
        }

        func string(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        /// 68k code in a block of its own.
        func code(_ words: [UInt16]) -> UInt32 {
            let p = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(p + UInt32(i * 2), w) }
            return p
        }

        func hi(_ v: UInt32) -> UInt16 { UInt16(v >> 16) }
        func lo(_ v: UInt32) -> UInt16 { UInt16(v & 0xFFFF) }

        /// A 1-bit GWorld, w by h, made current.
        func offscreen(_ w: Int, _ h: Int) {
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 1, rect(0, 0, h, w), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
        }

        /// The rows with black pixels in them.
        func inkedRows(_ w: Int, _ h: Int) -> [Int] {
            let c = tb_NewPtr(6, false, true)
            var rows: [Int] = []
            for v in 0..<h {
                for x in 0..<w {
                    tb_GetCPixel(Int16(x), Int16(v), c)
                    if rd16(c) == 0 && rd16(c + 2) == 0 { rows.append(v); break }
                }
            }
            return rows
        }

        /// A jump table of BRA.Ws to the bodies, the bodies after it.
        func table(_ entries: [Int], _ bodies: [[UInt16]]) -> [UInt16] {
            var offsets: [Int] = []
            var at = entries.count * 4
            for b in bodies {
                offsets.append(at)
                at += b.count * 2
            }
            var words: [UInt16] = []
            for (k, e) in entries.enumerated() { words += [0x6000, UInt16(offsets[e] - (k * 4 + 2))] }
            return words + bodies.flatMap { $0 }
        }

        /// A printer driver file in the Extensions folder: a .XPrint that
        /// says it is version $48 and keeps each Control call's csCode at
        /// `control`; PDEF 4's PrintDefault (iPrVersion $2A) and PrValidate
        /// (true); PDEF 0's PrOpenDoc ($12345678) and PrCloseDoc ($C1 at
        /// `closed`); PDEF 7's PrGeneral ($77 in iError).
        func driverFile(_ name: String, control: UInt32, closed: UInt32) throws -> String {
            let pop4: [UInt16] = [0x205F, 0x588F, 0x4ED0]                       // the arguments' 4 bytes off; return
            var xprint: [UInt16] = [0x0C00, 0, 0, 0, 26, 0, 36, 52, 60]       // flags, delay, mask, menu, routines
            xprint += [0x072E, 0x5850, 0x7269, 0x6E74]                         // ".XPrint"
            xprint += [0x137C, 0x0048, 0x0007, 0x7000, 0x4E75]                 // Open: version $48 in qFlags
            xprint += [0x33E8, 0x001A, hi(control), lo(control), 0x7000, 0x2F38, 0x08FC, 0x4E75] // Control: csCode; IODone
            xprint += [0x7000, 0x2F38, 0x08FC, 0x4E75]                         // Status
            xprint += [0x7000, 0x4E75]                                         // Close
            let printDefault: [UInt16] = [0x206F, 0x0004, 0x2050, 0x30BC, 0x002A] + pop4
            let validate: [UInt16] = [0x205F, 0x588F, 0x1EBC, 0x0001, 0x4ED0]
            let pdef4 = table([0, 2, 2, 2, 2, 2, 1, 2], [printDefault, validate, pop4])
            let openDoc: [UInt16] = [0x205F, 0x4FEF, 0x000C, 0x2EBC, 0x1234, 0x5678, 0x4ED0]
            let closeDoc: [UInt16] = [0x33FC, 0x00C1, hi(closed), lo(closed)] + pop4
            let openPage: [UInt16] = [0x205F, 0x508F, 0x4ED0]
            let pdef0 = table([0, 1, 2, 3], [openDoc, closeDoc, openPage, pop4])
            let pdef7 = table([0], [[0x206F, 0x0004, 0x317C, 0x0077, 0x0002] + pop4])
            var fork = buildFork([
                TestResource(type: "DRVR", id: -8192, name: ".XPrint", data: code68k(xprint)),
                TestResource(type: "PDEF", id: 0, data: code68k(pdef0)),
                TestResource(type: "PDEF", id: 4, data: code68k(pdef4)),
                TestResource(type: "PDEF", id: 7, data: code68k(pdef7)),
            ])
            let dir = URL(fileURLWithPath: testSystemFolder).appendingPathComponent("Extensions")
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            let path = dir.appendingPathComponent(name).path
            var f = mac_file()
            var empty: [UInt8] = []
            var err = [CChar](repeating: 0, count: 256)
            let ok = empty.withUnsafeMutableBufferPointer { e in
                fork.withUnsafeMutableBufferPointer { r -> Bool in
                    f.data = e.baseAddress; f.data_len = 0
                    f.rsrc = r.baseAddress; f.rsrc_len = r.count
                    let info: [UInt8] = Array("PREStest".utf8) + [UInt8](repeating: 0, count: 24)
                    withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: info) }
                    f.has_finder_info = true
                    return appledouble_write(path, &f, &err, err.count)
                }
            }
            #expect(ok)
            return path
        }

        /// With print-driver own and a driver file chosen, the Printing
        /// Manager's calls run the file's code: PrOpen opens its .XPrint as
        /// .Print (its version, its entry a handle), PDEF 4 has the record's
        /// defaults, PDEF 0 the document, PDEF 7 PrGeneral, PrCtlCall is a
        /// Control call to .XPrint; old printing glue's OpenResFile finds
        /// the file in Extensions; PrClose closes it.  QuickDraw GX is not
        /// offered.  With print-driver blue-box, Blue Box prints again.
        @Test func theDriversOwnCodeRuns() throws {
            machine_set_print_driver(true)
            defer { machine_set_print_driver(false); machine_set_printer("panel") }
            #expect(machine_set_printer("driver:TestWriter"))
            launchTestApp()
            _ = initToolbox()
            guestStack()
            #expect(!gestalt_exists(0x7164_6778)) // 'qdgx'
            #expect(!gestalt_exists(0x706D_6772)) // 'pmgr'
            let control = tb_NewPtr(4, true, true), closed = tb_NewPtr(4, true, true)
            let path = try driverFile("TestWriter", control: control, closed: closed)
            defer { try? FileManager.default.removeItem(atPath: path) }

            tb_PrOpen()
            #expect(tb_PrError() == 0)
            #expect(tb_PrDrvrVers() == 0x48)
            let dce = tb_PrDrvrDCE()
            #expect(dce != 0 && rd32(dce) != 0 && rd16(rd32(dce) + 4) & 0x0020 != 0) // a handle; opened
            let hp = tb_NewHandle(120, false, true)
            tb_PrintDefault(hp)
            #expect(rd16(rd32(hp)) == 0x2A)
            #expect(tb_PrValidate(hp) == 1)
            #expect(tb_PrOpenDoc(hp, 0, 0) == 0x1234_5678)
            tb_PrCtlCall(7, 0x0001_0000, 0, 0)
            #expect(rd16(control) == 7)
            tb_PrCloseDoc(0x1234_5678)
            #expect(rd16(closed) == 0xC1)
            let pd = tb_NewPtr(16, false, true)
            tb_PrGeneral(pd)
            #expect(rd16(pd + 2) == 0x77)
            let rn = tb_OpenResFile(string("TestWriter"))
            #expect(rn > 0 && tb_Get1Resource(Int32(bitPattern: 0x4452_5652), -8192) != 0) // 'DRVR'
            tb_CloseResFile(rn)
            tb_PrClose()
            #expect(rd16(0x952) == 0xFFFF)

            machine_set_print_driver(false)
            tb_PrOpen()
            #expect(tb_PrDrvrVers() == 7)
            tb_PrClose()
        }

        /// PrClose closes the driver's file through _CloseResFile, so a
        /// driver that patched it hears its file go: Apple's StyleWriter II
        /// takes down its own A5 world there, and kept it up, its next
        /// PrOpen jumped through a stale jump table.
        @Test func prCloseGoesThroughTheDriversCloseResFilePatch() throws {
            machine_set_print_driver(true)
            defer { machine_set_print_driver(false); machine_set_printer("panel") }
            #expect(machine_set_printer("driver:PatchWriter"))
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let control = tb_NewPtr(4, true, true), closed = tb_NewPtr(4, true, true)
            let path = try driverFile("PatchWriter", control: control, closed: closed)
            defer { try? FileManager.default.removeItem(atPath: path) }
            let heard = tb_NewPtr(4, true, true)
            let old = tb_GetTrapAddress(0xA99A, true, true)
            let patch = code([0x33EF, 0x0004, hi(heard), lo(heard),   // MOVE.W 4(SP),heard: the refnum
                              0x2F3C, hi(old), lo(old), 0x4E75])      // on to the old CloseResFile
            tb_SetTrapAddress(patch, 0xA99A, true, true)
            defer { tb_SetTrapAddress(old, 0xA99A, true, true) }

            tb_PrOpen()
            #expect(tb_PrError() == 0)
            let rn = rd16(0x952)
            #expect(Int16(bitPattern: rn) > 0)
            tb_PrClose()
            #expect(rd16(heard) == rn)
            #expect(rd16(0x952) == 0xFFFF)
            #expect(mm_heap_valid())
        }

        /// StdText scales the text by numer/denom, descenders and all (the
        /// StyleWriter driver draws its pages' text at five times the size).
        @Test func stdTextScales() {
            offscreen(200, 120)
            tb_TextFont(0)
            tb_TextSize(12)
            let y = string("y")
            tb_MoveTo(10, 60)
            let w = Int(tb_StringWidth(y))
            tb_StdText(1, y + 1, 0x0005_0005, 0x0001_0001)
            let rows = inkedRows(200, 120)
            #expect((rows.first ?? 0) <= 30 && (rows.last ?? 0) >= 70)
            let pen = tb_NewPtr(4, false, true)
            tb_GetPen(pen)
            #expect(Int(Int16(bitPattern: rd16(pen + 2))) == 10 + 5 * w)
        }

        /// StdTxMeas measures at the scaled size and hands back 1:1;
        /// GetFontInfo asks the port's own measuring procedure, and scales
        /// its answer by what that left in numer and denom.
        @Test func measuringIsScaled() {
            offscreen(40, 40)
            tb_TextFont(0)
            tb_TextSize(12)
            let info = tb_NewPtr(8, false, true), plain = tb_NewPtr(8, false, true)
            tb_GetFontInfo(plain)
            let nd = tb_NewPtr(8, false, true)
            wr32(nd, 0x0005_0005); wr32(nd + 4, 0x0001_0001)
            let a = string("ab")
            let w = Int(tb_StdTxMeas(2, a + 1, nd, nd + 4, info))
            #expect(w == 5 * Int(tb_StringWidth(a)))
            #expect(rd32(nd) == 0x0001_0001 && rd32(nd + 4) == 0x0001_0001)
            #expect(Int(Int16(bitPattern: rd16(info))) >= 4 * Int(Int16(bitPattern: rd16(plain))),
                    "ascent \(Int16(bitPattern: rd16(info))) at 60 points, \(Int16(bitPattern: rd16(plain))) at 12")

            // A txMeasProc saying ascent 50, descent 10, widMax 20,
            // leading 2, and numer 2:2.
            let proc = code([0x206F, 0x0004, 0x30BC, 0x0032, 0x317C, 0x000A, 0x0002, 0x317C, 0x0014, 0x0004,
                             0x317C, 0x0002, 0x0006, 0x206F, 0x000C, 0x20BC, 0x0002, 0x0002,
                             0x205F, 0x4FEF, 0x0012, 0x4257, 0x4ED0])
            let procs = tb_NewPtr(Int32(CQDProcs_SIZEOF), false, true)
            tb_SetStdProcs(procs)
            wr32(procs + UInt32(QDProcs_txMeasProc_off), proc)
            var port: UInt32 = 0
            let pp = tb_NewPtr(4, false, true)
            tb_GetPort(pp)
            port = rd32(pp)
            wr32(port + UInt32(GrafPort_grafProcs_off), procs)
            tb_GetFontInfo(info)
            #expect(rd16(info) == 100 && rd16(info + 2) == 20 && rd16(info + 4) == 40 && rd16(info + 6) == 4)
            wr32(port + UInt32(GrafPort_grafProcs_off), 0)
        }

        /// TextEdit draws its text through the port's own textProc, as a
        /// printer driver's (SimpleText's text reached the StyleWriter's so).
        @Test func textEditDrawsThroughTheTextProc() {
            offscreen(200, 60)
            let count = tb_NewPtr(4, true, true)
            let proc = code([0x5279, hi(count), lo(count), 0x205F, 0x4FEF, 0x000E, 0x4ED0])
            let procs = tb_NewPtr(Int32(CQDProcs_SIZEOF), false, true)
            tb_SetStdProcs(procs)
            wr32(procs + UInt32(QDProcs_textProc_off), proc)
            let pp = tb_NewPtr(4, false, true)
            tb_GetPort(pp)
            let port = rd32(pp)
            wr32(port + UInt32(GrafPort_grafProcs_off), procs)
            let r = rect(0, 0, 60, 200)
            let te = tb_TENew(r, r)
            let text = string("Hello")
            tb_TESetText(text + 1, 5, te)
            tb_TEUpdate(r, te)
            #expect(rd16(count) > 0)
            #expect(inkedRows(200, 60).isEmpty) // the procedure drew nothing
            wr32(port + UInt32(GrafPort_grafProcs_off), 0)
        }

        /// FMDefaultSize, the size a txSize of 0 is: 12 (Apple's
        /// StyleWriter driver divided by it).
        @Test func defaultFontSize() {
            launchTestApp()
            _ = initToolbox()
            #expect(rd8(0x987) == 12)
        }

        /// The stand-in StyleWriter as Apple's driver for the first
        /// StyleWriter talks to it: nothing back for the reset ('I') or
        /// go on ('S'), a rectangle's rows in a 'G' block each, a lone
        /// $C0 the row above again.
        @Test func standInTakesAppleDriversRows() {
            launchTestApp()
            stylewriter_reset()
            stylewriter_device_open("stylewriter:1")
            func send(_ b: [UInt8]) { b.withUnsafeBufferPointer { stylewriter_device_write($0.baseAddress, $0.count) } }
            func reply() -> [UInt8] {
                var b = [UInt8](repeating: 0, count: 64)
                let n = b.withUnsafeMutableBufferPointer { stylewriter_device_reply($0.baseAddress, 64) }
                return Array(b.prefix(Int(n)))
            }
            send([0x3F])
            #expect(reply() == Array("IJ10\r".utf8))
            send([0xFF, 0xFF, 0xFF, 0x49])
            #expect(reply().isEmpty)
            send([0xFF, 0xFF, 0xFF, 0x53])
            #expect(reply().isEmpty)
            send([0xFF, 0xFF, 0xFF, 0x42])
            #expect(reply() == [0xA0])
            stylewriter_device_close()

            let row: [UInt8] = [0x01, 0xF0, 0xBE, 0xBE, 0xBE, 0xBE, 0xBE, 0xB1] // 4 dots, 356 white bytes
            var bytes: [UInt8] = [0x52, 0, 0, 0, 0, 0x3F, 0x0B, 3, 0]      // rows 0 to 3, 2880 dots
            bytes += [0x47, UInt8(row.count), 0] + row + [0]
            bytes += [0x47, 1, 0, 0xC0, 0]                                  // the row above
            bytes += [0x47, 1, 0, 0x80, 0]                                  // blank
            bytes += [0x47, UInt8(row.count), 0] + row + [0]
            bytes += [0x0C]
            var w: Int32 = 0, rows: Int32 = 0, rb: Int32 = 0
            let bits = bytes.withUnsafeBufferPointer { stylewriter_decode($0.baseAddress, $0.count, "1", &w, &rows, &rb) }
            #expect(bits != nil)
            guard let bits else { return }
            defer { bb_free(bits) }
            #expect(rows >= 4)
            #expect((0..<4).map { bits[$0 * Int(rb)] } == [0xF0, 0xF0, 0x00, 0xF0])
        }
    }
}
