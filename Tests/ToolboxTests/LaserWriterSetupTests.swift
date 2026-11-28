import CCore
import Foundation
import Testing
import Toolbox

/// A small PPD of our own (not one of Apple's), with Mac line endings: a
/// product to find it by, three papers (Legal ruled out by the smaller
/// memory), an installable option and its query, a tray, two-sided
/// printing and two resolutions.
let testPPD = [
    "*PPD-Adobe: \"4.3\"", "*% a test printer", "*FormatVersion: \"4.3\"", "*Product: \"(Test LW)\"",
    "*PSVersion: \"(47.0) 3\"", "*NickName: \"Test LaserWriter\"", "*ShortNickName: \"Test LW\"",
    "*LanguageLevel: \"2\"", "*ColorDevice: False", "*FreeVM: \"400000\"",
    "*OpenGroup: InstallableOptions/Options Installed",
    "*OpenUI *InstalledMemory/Memory Configuration: PickOne", "*DefaultInstalledMemory: 2Meg",
    "*InstalledMemory 2Meg/2 MB: \"\"", "*InstalledMemory 8Meg/8 MB: \"\"",
    "*?InstalledMemory: \"", "  (2Meg) = flush", "\"", "*End", "*CloseUI: *InstalledMemory",
    "*CloseGroup: InstallableOptions",
    "*UIConstraints: *InstalledMemory 2Meg *PageSize Legal", "*UIConstraints: *PageSize Legal *InstalledMemory 2Meg",
    "*OpenUI *PageSize/Paper: PickOne", "*OrderDependency: 30 AnySetup *PageSize", "*DefaultPageSize: A4",
    "*PageSize Letter/US Letter: \"letter-code\"", "*PageSize A4/A4 Letter: \"a4-code\"",
    "*PageSize Legal/US Legal: \"legal-code\"", "*CloseUI: *PageSize",
    "*ImageableArea Letter: \"18 18 594 774\"", "*ImageableArea A4: \"10 10 585 832\"",
    "*ImageableArea Legal: \"18 18 594 990\"", "*PaperDimension Letter: \"612 792\"",
    "*PaperDimension A4: \"595 842\"", "*PaperDimension Legal: \"612 1008\"",
    "*OpenUI *Duplex/Two-Sided: PickOne", "*OrderDependency: 50 AnySetup *Duplex", "*DefaultDuplex: None",
    "*Duplex None/Off: \"duplex-none\"", "*Duplex DuplexNoTumble/Long Edge: \"duplex-long\"", "*CloseUI: *Duplex",
    "*OpenUI *InputSlot/Paper Source: PickOne", "*OrderDependency: 20 AnySetup *InputSlot",
    "*DefaultInputSlot: Upper", "*InputSlot Upper/Upper Tray: \"slot-upper\"",
    "*InputSlot Lower/Lower Tray: \"slot-lower\"", "*CloseUI: *InputSlot",
    "*DefaultResolution: 600dpi", "*OpenUI *Resolution: PickOne", "*OrderDependency: 10 AnySetup *Resolution",
    "*Resolution 300dpi: \"res300\"", "*Resolution 600dpi: \"res600\"", "*CloseUI: *Resolution",
    "*Font Courier: Standard \"(001.000)\" Standard ROM", "*Font Times-Roman: Standard \"(001.000)\" Standard ROM",
].joined(separator: "\r") + "\r"

/// The Printer Descriptions folder, with the test PPD in it (and one for
/// another printer).
func installPPDs() -> String {
    var dir = [CChar](repeating: 0, count: 1024)
    #expect(lw_ppd_folder(&dir, dir.count))
    let folder = String(cString: dir)
    FileManager.default.createFile(atPath: folder + "/Test LW PPD", contents: Data(testPPD.utf8))
    let other = testPPD.replacingOccurrences(of: "(Test LW)", with: "(Other LW)")
    FileManager.default.createFile(atPath: folder + "/Other LW PPD", contents: Data(other.utf8))
    return folder
}

/// LaserWriter 8 Prefs taken away (an earlier test's setups with it), and
/// forgotten.
func forgetLaserWriterPrefs() {
    var dir = [CChar](repeating: 0, count: 1024)
    #expect(lw_ppd_folder(&dir, dir.count))
    let system = URL(fileURLWithPath: String(cString: dir)).deletingLastPathComponent().deletingLastPathComponent()
    let prefs = system.appendingPathComponent("Preferences")
    try? FileManager.default.removeItem(at: prefs.appendingPathComponent("LaserWriter 8 Prefs"))
    try? FileManager.default.removeItem(at: prefs.appendingPathComponent("._LaserWriter 8 Prefs"))
    lw_reset()
}

extension BlueBox {
    /// LaserWriter 8's Setup (PPDs: Auto Setup by asking the printer, the
    /// prefs, the dialogs' papers and options, the job's PostScript),
    /// Background Printing (spool files and the background step) and the
    /// ImageWriter on a serial port.
    @Suite struct LaserWriterSetup {
        nonisolated(unsafe) static var printed: [(pages: Int, ops: Int, destination: Int32, folder: String)] = []
        nonisolated(unsafe) static var notices: [String] = []

        func cstr<T>(_ t: T) -> String {
            withUnsafeBytes(of: t) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        }

        func load(_ text: String) -> UnsafeMutablePointer<ppd_file> {
            let p = UnsafeMutablePointer<ppd_file>.allocate(capacity: 1)
            let path = tempDir().appendingPathComponent("ppd-\(UUID().uuidString)").path
            FileManager.default.createFile(atPath: path, contents: Data(text.utf8))
            #expect(ppd_load(path, p))
            return p
        }


        func page(_ draw: ((UInt32) -> Void)? = nil, record: UInt32 = 0) {
            tb_PrOpen()
            let h = record != 0 ? record : tb_NewHandle(120, false, true)
            if record == 0 { tb_PrintDefault(h) }
            let port = tb_PrOpenDoc(h, 0, 0)
            tb_PrOpenPage(port, 0)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 10); wr16(r + 2, 10); wr16(r + 4, 100); wr16(r + 6, 200)
            tb_PaintRect(r)
            draw?(r)
            tb_PrClosePage(port)
            tb_PrCloseDoc(port)
            tb_PrClose()
        }

        func capture() {
            LaserWriterSetup.printed = []
            machine_set_print_handlers({ job, _ in
                guard let job else { return false }
                var ops = 0
                for p in 0..<Int(job.pointee.npages) { ops += Int(job.pointee.pages[p].nops) }
                let folder = withUnsafeBytes(of: job.pointee.folder) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
                LaserWriterSetup.printed.append((Int(job.pointee.npages), ops, job.pointee.destination, folder))
                return true
            }, nil, nil)
        }

        /// A PPD's names, papers (with their imageable areas), resolutions,
        /// options, installable options and the constraints between them.
        @Test func parsesAPPD() {
            launchTestApp()
            let p = load(testPPD)
            defer { p.deallocate() }
            #expect(cstr(p.pointee.nickname) == "Test LaserWriter")
            #expect(cstr(p.pointee.product) == "Test LW")
            #expect(cstr(p.pointee.psversion) == "47.0" && p.pointee.psrevision == 3)
            #expect(p.pointee.level == 2 && !p.pointee.color && p.pointee.freevm == 400000 && p.pointee.nfonts == 2)
            #expect(p.pointee.npapers == 3 && cstr(p.pointee.default_paper) == "A4")
            let a4 = ppd_find_paper(p, "A4")!
            #expect(a4.pointee.width == 595 && a4.pointee.height == 842 && a4.pointee.llx == 10 && a4.pointee.ury == 832)
            #expect(p.pointee.nres == 2 && p.pointee.default_res == 600)
            let mem = ppd_find_ui(p, "InstalledMemory")!
            #expect(mem.pointee.installable && mem.pointee.query && mem.pointee.nchoices == 2)
            #expect(cstr(mem.pointee.def) == "2Meg")
            let duplex = ppd_find_ui(p, "Duplex")!
            #expect(!duplex.pointee.installable && duplex.pointee.order == 50 && cstr(duplex.pointee.text) == "Two-Sided")
            #expect(ppd_find_choice(duplex, "DuplexNoTumble") == 1)
            #expect(ppd_constrained(p, "PageSize", "Legal", "InstalledMemory=2Meg\n"))
            #expect(!ppd_constrained(p, "PageSize", "Legal", "InstalledMemory=8Meg\n"))
            #expect(!ppd_constrained(p, "PageSize", "A4", "InstalledMemory=2Meg\n"))
            let code = ppd_value(p, "PageSize", "A4")!
            #expect(String(cString: code) == "a4-code")
            bb_free(code)
            let query = ppd_value(p, "?InstalledMemory", "")!
            #expect(String(cString: query).contains("(2Meg) = flush"))
            bb_free(query)
            // the generic one, for a printer without its own
            ppd_generic(p)
            #expect(p.pointee.generic && cstr(p.pointee.nickname) == "Generic" && p.pointee.npapers == 9)
            #expect(ppd_find_paper(p, "Letter") != nil && cstr(p.pointee.default_paper) == "Letter")
            // not a PPD
            let q = UnsafeMutablePointer<ppd_file>.allocate(capacity: 1)
            defer { q.deallocate() }
            #expect(!ppd_parse("%!PS", 4, q))
        }

        /// Auto Setup: the printer asked over PAP says its product, which
        /// finds its PPD in the Printer Descriptions folder; the installable
        /// options' queries say what is installed.  The choice is kept in
        /// LaserWriter 8 Prefs, and the jobs then have the PPD's paper and
        /// PostScript.
        @Test func autoSetupFindsThePPD() {
            #expect(machine_set_appletalk("local"))
            defer { machine_set_printer("panel") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let folder = installPPDs()
            defer {
                try? FileManager.default.removeItem(atPath: folder + "/Test LW PPD")
                try? FileManager.default.removeItem(atPath: folder + "/Other LW PPD")
            }
            forgetLaserWriterPrefs()
            let lw = PAPStub()
            defer { lw.thread.finish() }
            lw.queryAnswer += "InstalledMemory=8Meg\n"
            var c = lw_config()
            var err = [CChar](repeating: 0, count: 300)
            let nbp = "Test LW:LaserWriter@*"
            #expect(!lw_get_config(nbp, &c)) // no setup yet
            #expect(lw_auto_setup(nbp, &c, &err, err.count), "\(String(cString: err))")
            #expect(cstr(c.ppd) == "Test LW PPD")
            #expect(cstr(c.installed) == "InstalledMemory=8Meg\n")
            lw_put_config(nbp, &c)
            lw_reset()
            var back = lw_config()
            #expect(lw_get_config(nbp, &back) && cstr(back.ppd) == "Test LW PPD" && back.set_up)
            // Printing to it: A4 (the PPD's default) and its code in the job.
            #expect(machine_set_printer("laserwriter:Test LW@*"))
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            let paper = (Int16(bitPattern: rd16(rd32(h) + 22)) - Int16(bitPattern: rd16(rd32(h) + 18)))
            #expect(paper == 595)
            // PrGeneral's resolutions: the screen's and the PPD's
            let rsl = tb_NewPtr(128, false, true)
            wr16(rsl, 4)
            tb_PrGeneral(rsl)
            #expect(rd16(rsl + 18) == 3 && rd16(rsl + 12) == 600)
            page(record: h)
            lw.lock.lock()
            let ps = String(decoding: lw.job, as: UTF8.self)
            lw.lock.unlock()
            #expect(ps.contains("%%BeginFeature: *PageSize A4\na4-code\n%%EndFeature\n} stopped cleartomark"))
            #expect(!ps.contains("legal-code") && !ps.contains("duplex"))
            #expect(!ps.contains("/setpagedevice where {pop << /PageSize"))
        }

        /// The Print dialog's Cover Page (a page of its own saying who
        /// printed what), and Save as File's formats: PostScript, EPS (the
        /// first page, as Encapsulated PostScript) and PDF.
        @Test func coverPageAndFileFormats() throws {
            #expect(machine_set_appletalk("local"))
            defer { machine_set_printer("panel") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let folder = installPPDs()
            defer { try? FileManager.default.removeItem(atPath: folder + "/Test LW PPD") }
            var c = lw_config()
            withUnsafeMutableBytes(of: &c.ppd) { $0.copyBytes(from: Array("Test LW PPD".utf8) + [0]) }
            lw_put_config("Test LW:LaserWriter@*", &c)
            #expect(machine_set_printer("laserwriter:Test LW@*"))
            let dir = tempDir().path
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            lw_job_choose_extras(Int32(LW_COVER_FIRST), Int32(LW_FILE_PS), dir + "/job.ps")
            page(record: h)
            let ps = try String(contentsOfFile: dir + "/job.ps", encoding: .isoLatin1)
            #expect(ps.hasPrefix("%!PS-Adobe-3.0\n") && ps.contains("%%Pages: 2"))
            #expect(ps.contains("User: ") && ps.contains("Application: "))
            if let cover = ps.range(of: "User: "), let second = ps.range(of: "%%Page: 2 2") {
                #expect(cover.lowerBound < second.lowerBound) // the first page
            }
            lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_EPS), dir + "/job.eps")
            page(record: h)
            let eps = try String(contentsOfFile: dir + "/job.eps", encoding: .isoLatin1)
            #expect(eps.hasPrefix("%!PS-Adobe-3.0 EPSF-3.0\n") && eps.contains("%%Pages: 1"))
            capture()
            defer { machine_set_print_handlers(nil, nil, nil) }
            lw_job_choose_extras(Int32(LW_COVER_LAST), Int32(LW_FILE_PDF), dir + "/job.pdf")
            page(record: h)
            #expect(LaserWriterSetup.printed.count == 1)
            #expect(LaserWriterSetup.printed.first?.destination == Int32(MACHINE_PRINT_TO_PDF))
            #expect(LaserWriterSetup.printed.first?.folder == dir + "/job.pdf")
            #expect(LaserWriterSetup.printed.first?.pages == 2)
        }

        /// The Print dialog: copies typed, its options' defaults chosen;
        /// the Page Setup dialog: the scale as the record's resolution.
        @Test func printAndPageSetupDialogs() {
            #expect(machine_set_appletalk("local"))
            defer { machine_set_printer("panel") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let folder = installPPDs()
            defer { try? FileManager.default.removeItem(atPath: folder + "/Test LW PPD") }
            var c = lw_config()
            withUnsafeMutableBytes(of: &c.ppd) { $0.copyBytes(from: Array("Test LW PPD".utf8) + [0]) }
            lw_put_config("Test LW:LaserWriter@*", &c)
            #expect(machine_set_printer("laserwriter:Test LW@*"))
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            // Page Setup: 50% typed over the scale, OK
            for ch in "50\r" {
                machine_post_key(Int32(ch.asciiValue!), 0, 0, 1, 0)
                machine_post_key(Int32(ch.asciiValue!), 0, 0, 0, 0)
            }
            #expect(tb_PrStlDialog(h) == 1)
            #expect(rd16(rd32(h) + 4) == 144 && rd16(rd32(h) + 6) == 144)
            #expect(rd32(rd32(h) + 82) == fourCC("bbLW"))
            // Print: two copies
            for ch in "2\r" {
                machine_post_key(Int32(ch.asciiValue!), 0, 0, 1, 0)
                machine_post_key(Int32(ch.asciiValue!), 0, 0, 0, 0)
            }
            #expect(tb_PrJobDialog(h) == 1)
            #expect(rd16(rd32(h) + 66) == 2)
            let lw = PAPStub()
            defer { lw.thread.finish() }
            page(record: h)
            lw.lock.lock()
            let ps = String(decoding: lw.job, as: UTF8.self)
            lw.lock.unlock()
            #expect(ps.contains("*Duplex None\nduplex-none"))
            #expect(ps.contains("*Resolution 600dpi\nres600"))
            #expect(ps.contains("/#copies 2 def"))
            // the resolution's code before the paper's, as the PPD orders them
            if let r = ps.range(of: "res600"), let a = ps.range(of: "a4-code") { #expect(r.lowerBound < a.lowerBound) }
            // Cancel: no
            machine_post_key(27, 0x35, 0, 1, 0)
            machine_post_key(27, 0x35, 0, 0, 0)
            #expect(tb_PrJobDialog(h) == 0)
        }

        /// Background Printing on: the job goes to PrintMonitor Documents as
        /// a spool file, the program goes on, and the background step prints
        /// it where it was to go, deletes it and says so through the
        /// Notification Manager.
        /// PrintMonitor: the queue listed, Stop Printing holding it (into a
        /// later run), a job postponed or put off to a time, one
        /// cancelled; its window lists what waits.
        @Test func printMonitorControlsTheQueue() throws {
            let pdfs = tempDir().appendingPathComponent("pdfs-\(UUID().uuidString)").path
            try FileManager.default.createDirectory(atPath: pdfs, withIntermediateDirectories: true)
            #expect(machine_set_printer("pdf"))
            machine_set_print_folder(pdfs)
            defer { machine_set_printer("panel"); machine_set_print_folder("") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            capture()
            defer { machine_set_print_handlers(nil, nil, nil) }
            lw_set_background(true)
            defer { lw_set_background(false); spool_set_stopped(false) }
            spool_drain() // none left from another test
            LaserWriterSetup.printed = []
            spool_set_stopped(true)
            page()
            page()
            page()
            wr32(UInt32(LM_Ticks), rd32(UInt32(LM_Ticks)) &+ 60)
            spool_idle()
            spool_drain()
            #expect(LaserWriterSetup.printed.isEmpty && spool_pending() == 3) // stopped
            spool_reset()
            #expect(spool_stopped()) // kept, for the next run
            spool_set_stopped(false)
            var q = [spool_entry](repeating: spool_entry(), count: 8)
            #expect(spool_list(&q, 8) == 3)
            func path(_ e: spool_entry) -> String { withUnsafeBytes(of: e.path) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) } }
            spool_set_print_time(path(q[0]), 0xFFFF_FFFF) // postponed
            let now = tb_NewPtr(4, false, true)
            tb_GetDateTime(now)
            spool_set_print_time(path(q[1]), rd32(now) + 3600) // in an hour
            #expect(spool_cancel(path(q[2])))
            spool_drain()
            #expect(LaserWriterSetup.printed.isEmpty && spool_pending() == 2)
            #expect(spool_list(&q, 8) == 2 && q[0].print_at == 0xFFFF_FFFF)
            // its window lists them (its file put into Apple Menu Items, as the
            // first Apple menu does)
            _ = da_install_into(testSystemFolder)
            let s = tb_NewPtr(32, false, true)
            guestPString("\0PrintMonitor", at: s)
            let rn = tb_OpenDeskAcc(s)
            #expect(printmonitor_rows() == 2)
            if let shot = ProcessInfo.processInfo.environment["BLUEBOX_TEST_SHOT"] {
                let w = tb_FrontWindow()
                let ev = tb_NewPtr(16, false, true)
                wr16(ev, 6)
                wr32(ev + 2, w)
                _ = tb_SystemEvent(ev)
                _ = machine_screenshot("\(shot)-printmonitor.png")
            }
            tb_CloseDeskAcc(rn)
            spool_set_print_time(path(q[1]), 0) // now
            spool_drain()
            #expect(LaserWriterSetup.printed.count == 1 && spool_pending() == 1)
            spool_set_print_time(path(q[0]), 0)
            spool_drain()
            #expect(LaserWriterSetup.printed.count == 2 && spool_pending() == 0)
        }

        @Test func backgroundPrintingSpoolsAndPrints() throws {
            let pdfs = tempDir().appendingPathComponent("pdfs-\(UUID().uuidString)").path
            try FileManager.default.createDirectory(atPath: pdfs, withIntermediateDirectories: true)
            #expect(machine_set_printer("pdf"))
            machine_set_print_folder(pdfs)
            defer { machine_set_printer("panel"); machine_set_print_folder("") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            LaserWriterSetup.notices = []
            machine_set_notification_handler({ _, text, _, _ in
                if let text { LaserWriterSetup.notices.append(String(cString: text)) }
            }, nil)
            defer { machine_set_notification_handler(nil, nil) }
            capture()
            defer { machine_set_print_handlers(nil, nil, nil) }
            lw_set_background(true)
            defer { lw_set_background(false) }
            page { _ in
                tb_MoveTo(20, 60)
                let s = tb_NewPtr(16, false, true)
                guestPString("Spooled", at: s)
                tb_DrawString(s)
            }
            #expect(LaserWriterSetup.printed.isEmpty) // not yet: spooled
            #expect(spool_pending() == 1)
            // the program waits for an event, a while after
            wr32(UInt32(LM_Ticks), rd32(UInt32(LM_Ticks)) &+ 60)
            spool_idle()
            #expect(LaserWriterSetup.printed.count == 1)
            #expect(LaserWriterSetup.printed.first?.pages == 1 && (LaserWriterSetup.printed.first?.ops ?? 0) >= 2)
            #expect(LaserWriterSetup.printed.first?.destination == Int32(MACHINE_PRINT_TO_PDF))
            #expect(LaserWriterSetup.printed.first?.folder == pdfs)
            #expect(spool_pending() == 0)
            notify_pump()
            #expect(LaserWriterSetup.notices.contains { $0.contains("has finished printing") })
            // Two, then the program quits: both printed then.
            page()
            page()
            #expect(spool_pending() == 2 && LaserWriterSetup.printed.count == 1)
            spool_drain()
            #expect(LaserWriterSetup.printed.count == 3 && spool_pending() == 0)
            // The print panel isn't spooled: its choices are made now.
            #expect(machine_set_printer("panel"))
            page()
            #expect(LaserWriterSetup.printed.count == 4 && spool_pending() == 0)
        }

        /// The ImageWriter on the printer port: its page as bands of
        /// graphics (ESC G), set up as the driver set it, a form feed after
        /// the page, through the port to a host file; spooled too.
        @Test func imageWriterOnThePrinterPort() throws {
            let out = tempDir().appendingPathComponent("iw-\(UUID().uuidString)").path
            #expect(machine_set_serial(1, "file:" + out))
            #expect(machine_set_printer("imagewriter:printer"))
            defer { machine_set_serial(1, "none"); machine_set_printer("panel") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            page()
            let bytes = [UInt8](try Data(contentsOf: URL(fileURLWithPath: out)))
            #expect(Array(bytes.prefix(8)) == [27, 0x6E, 27, 0x54, 0x31, 0x36, 27, 0x3E]) // ESC n, ESC T16, ESC >
            #expect(bytes.last == 12) // the form feed
            // The rectangle (10,10)-(100,200) in the page's first bands: 190 columns of dots.
            let text = String(decoding: bytes, as: UTF8.self)
            #expect(text.contains("\u{1B}G0"))
            let g = bytes.indices.first { bytes[$0] == 27 && bytes[$0 + 1] == 0x47 }!
            let count = Int(String(decoding: bytes[(g + 2)..<(g + 6)], as: UTF8.self))!
            #expect(count >= 190 && count <= 210)
            // its first band rows 8 to 15, the rectangle from row 10: the low
            // bit the top dot, so 0xFC; the next band all eight
            #expect(bytes[(g + 6)..<(g + 6 + count)].contains(0xFC))
            #expect(bytes.filter { $0 == 0xFF }.count >= 190)
            // Spooled with Background Printing, its bitmaps kept until printed.
            lw_set_background(true)
            defer { lw_set_background(false) }
            try? FileManager.default.removeItem(atPath: out)
            page()
            #expect(spool_pending() == 1 && !FileManager.default.fileExists(atPath: out))
            spool_drain()
            let again = [UInt8](try Data(contentsOf: URL(fileURLWithPath: out)))
            #expect(again == bytes)
        }
    }
}
