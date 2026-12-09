import CCore
import ForkStore
import Foundation
import Testing
import Toolbox
#if canImport(AppKit)
import BlueBoxHost
#endif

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
    _ = FileManager.default.createFile(atPath: folder + "/Test LW PPD", contents: Data(testPPD.utf8))
    let other = testPPD.replacingOccurrences(of: "(Test LW)", with: "(Other LW)")
    _ = FileManager.default.createFile(atPath: folder + "/Other LW PPD", contents: Data(other.utf8))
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
            _ = FileManager.default.createFile(atPath: path, contents: Data(text.utf8))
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

        /// Layout and Color Matching on the recorded pages: four a sheet in
        /// a grid (across, or down first; right to left), each made half
        /// as big, a border round each, pictures made black and white or
        /// grey; ColorSync's intent as the job's option, PostScript Color
        /// Matching's as its PostScript.
        @Test func layoutAndColorMatchingOnThePages() {
            var job = machine_print_job()
            job.page = mprect(top: 0, left: 0, bottom: 720, right: 576)
            job.paper = mprect(top: -36, left: -18, bottom: 756, right: 594)
            job.vres = 72; job.hres = 72
            let clip = UnsafeMutablePointer<mprect>.allocate(capacity: 1)
            clip.pointee = job.page
            let px = UnsafeMutablePointer<UInt8>.allocate(capacity: 16)
            for i in 0..<4 { px[4 * i] = 255; px[4 * i + 1] = UInt8(i * 60); px[4 * i + 2] = 0; px[4 * i + 3] = 255 }
            var ops = [machine_print_op](repeating: machine_print_op(), count: 5)
            for i in 0..<5 {
                ops[i].kind = Int32(i == 4 ? MACHINE_PRINT_IMAGE : MACHINE_PRINT_RECT)
                ops[i].verb = Int32(MACHINE_VERB_PAINT)
                ops[i].r = mprect(top: 0, left: 0, bottom: 720, right: 576)
                ops[i].nclip = 1; ops[i].clip = clip
                if i == 4 { ops[i].image = px; ops[i].image_w = 2; ops[i].image_h = 2 }
            }
            let opsp = UnsafeMutablePointer<machine_print_op>.allocate(capacity: 5)
            opsp.initialize(from: ops, count: 5)
            let pages = UnsafeMutablePointer<machine_print_page>.allocate(capacity: 5)
            for i in 0..<5 { pages[i] = machine_print_page(nops: i == 4 ? 2 : 1, ops: i == 4 ? opsp + 3 : opsp + i, setup: nil) }
            func lay(_ per: Int32, down: Bool = false, rtl: Bool = false, border: Int32 = Int32(LW_BORDER_NONE),
                     color: Int32 = Int32(LW_COLOR_COLOR)) -> [[machine_print_op]] {
                var l = lw_layout()
                l.per_sheet = per; l.down_first = down; l.right_to_left = rtl; l.border = border; l.color = color
                // (kept: the ops returned point into it)
                guard let k = print_lay_out(&job, pages, 5, &l) else { return [] }
                var n: Int32 = 0
                let sheets = print_laid_out_pages(k, &n)!
                return (0..<Int(n)).map { s in (0..<Int(sheets[s].nops)).map { sheets[s].ops[$0] } }
            }
            let four = lay(4)
            #expect(four.count == 2 && four[0].count == 4 && four[1].count == 2)
            // half size, across first: the second page at the top right
            #expect(four[0][0].r.right == 288 && four[0][0].r.bottom == 360)
            #expect(four[0][1].r.left == 288 && four[0][1].r.top == 0)
            #expect(four[0][2].r.left == 0 && four[0][2].r.top == 360)
            #expect(four[0][1].nclip == 1 && four[0][1].clip[0].left == 288)
            let down = lay(4, down: true)
            #expect(down[0][1].r.left == 0 && down[0][1].r.top == 360)
            let rtl = lay(4, rtl: true)
            #expect(rtl[0][0].r.left == 288)
            // two a sheet: turned a quarter (bigger so: 62.5%, not half), one
            // above the other, the page's top to the sheet's right
            let two = lay(2)
            #expect(two.count == 3 && two[0][0].r.top == 0 && two[0][0].r.left == 63)
            #expect(two[0][0].r.right - two[0][0].r.left == 450 && two[0][0].r.bottom - two[0][0].r.top == 360)
            #expect(two[0][1].r.top == 360 && two[0][1].r.left == 63)
            // a border round each small page: two frames for a double line
            let bordered = lay(4, border: Int32(LW_BORDER_DOUBLE_THIN))
            #expect(bordered[0].count == 12)
            #expect(bordered[0][1].kind == Int32(MACHINE_PRINT_RECT) && bordered[0][1].verb == Int32(MACHINE_VERB_FRAME))
            #expect(bordered[0][2].r.top == bordered[0][1].r.top + 3)
            // the picture's pixels grey, or black and white
            let gray = lay(1, color: Int32(LW_COLOR_GRAY))
            let g = gray[4][1]
            #expect(g.image != px && g.image![0] == g.image![1] && g.image![1] == g.image![2])
            let bw = lay(1, color: Int32(LW_COLOR_BW))
            #expect((0..<4).allSatisfy { bw[4][1].image![4 * $0] == 0 || bw[4][1].image![4 * $0] == 255 })
            var l = lw_layout()
            l.per_sheet = 1; l.color = Int32(LW_COLOR_COLORSYNC); l.intent = Int32(LW_INTENT_SATURATION)
            #expect(String(cString: lw_color_option(&l)) == "rendering-intent=saturation")
            l.color = Int32(LW_COLOR_POSTSCRIPT); l.intent = Int32(LW_INTENT_PERCEPTUAL)
            let ps = lw_color_features(&l)!
            #expect(String(cString: ps).contains("/Perceptual findcolorrendering pop /ColorRendering findresource setcolorrendering"))
            bb_free(ps)
        }

        /// The Print dialog's panels: it opens on the one last shown; the
        /// Layout panel's Right to Left; the job printed four pages a sheet
        /// through the PostScript, with PostScript Color Matching's code.
        @Test func printDialogPanels() throws {
            #expect(machine_set_appletalk("local"))
            defer { machine_set_printer("panel"); lw_job_set_panel(0) }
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
            var sw: Int32 = 0, sh: Int32 = 0
            machine_screen_size(&sw, &sh)
            let dl = (Int(sw) - 480) / 2, dt = max(40, (Int(sh) - 210) / 3)
            lw_job_set_panel(Int32(LW_PANEL_LAYOUT))
            machine_post_mouse(Int32(dl + 290), Int32(dt + 112), 1) // Right to Left
            machine_post_mouse(Int32(dl + 290), Int32(dt + 112), 0)
            machine_post_key(13, 0x24, 0, 1, 0)
            machine_post_key(13, 0x24, 0, 0, 0)
            #expect(tb_PrJobDialog(h) == 1)
            var l = lw_layout()
            _ = lw_job_layout(&l)
            #expect(l.right_to_left && l.per_sheet == 1)
            lw_job_done()
            // four a sheet and PostScript Color Matching, to a PostScript file
            let dir = tempDir().path
            l.per_sheet = 4; l.right_to_left = false; l.color = Int32(LW_COLOR_POSTSCRIPT); l.intent = Int32(LW_INTENT_SATURATION)
            lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/four.ps")
            lw_job_choose_layout(&l)
            tb_PrOpen()
            let port = tb_PrOpenDoc(h, 0, 0)
            let r = tb_NewPtr(8, false, true)
            wr16(r, 10); wr16(r + 2, 10); wr16(r + 4, 100); wr16(r + 6, 200)
            for _ in 0..<5 {
                tb_PrOpenPage(port, 0)
                tb_PaintRect(r)
                tb_PrClosePage(port)
            }
            tb_PrCloseDoc(port)
            tb_PrClose()
            let ps = try String(contentsOfFile: dir + "/four.ps", encoding: .isoLatin1)
            #expect(ps.contains("%%Pages: 2"))
            #expect(ps.contains("/Saturation findcolorrendering"))
            // the dialog opens on the panel last shown
            lw_job_set_panel(Int32(LW_PANEL_COLOR))
            machine_post_key(27, 0x35, 0, 1, 0)
            machine_post_key(27, 0x35, 0, 0, 0)
            #expect(tb_PrJobDialog(h) == 0)
        }

        /// The PostScript a test made, kept where BLUEBOX_TEST_PS says (to
        /// check it with a PostScript interpreter by hand).
        func keep(_ path: String) {
            guard let to = ProcessInfo.processInfo.environment["BLUEBOX_TEST_PS"] else { return }
            let dest = to + "/" + URL(fileURLWithPath: path).lastPathComponent
            try? FileManager.default.removeItem(atPath: dest)
            try? FileManager.default.copyItem(atPath: path, toPath: dest)
        }

        /// A LaserWriter set up with the test PPD (in colour, or not), the
        /// Print dialog's other choices back to their defaults.
        func colorLaserWriter(color: Bool = true) -> String {
            let folder = installPPDs()
            let ppd = testPPD.replacingOccurrences(of: "*ColorDevice: False", with: "*ColorDevice: \(color ? "True" : "False")")
            _ = FileManager.default.createFile(atPath: folder + "/Color LW PPD", contents: Data(ppd.utf8))
            var c = lw_config()
            withUnsafeMutableBytes(of: &c.ppd) { $0.copyBytes(from: Array("Color LW PPD".utf8) + [0]) }
            lw_put_config("Color LW:LaserWriter@*", &c)
            #expect(machine_set_printer("laserwriter:Color LW@*"))
            var o = lw_options()
            lw_job_set_options(&o)
            return folder
        }

        #if canImport(AppKit) // the page is printed by the host's renderer (CoreGraphics)
        /// ColorSync Color Matching to a printer profile chosen in the Color
        /// Matching panel: the colours drawn and the pictures' pixels are
        /// matched from the system profile to the printer's (CMYK here: the
        /// host's Generic CMYK Profile copied into ColorSync Profiles), the
        /// PostScript sends the device's colours, the PDF says they are in
        /// the profile; PostScript Color Matching with it sends a colour
        /// rendering made from it and the colours in the system profile's
        /// CIE-based space.
        @Test func colorMatchingToAPrinterProfile() throws {
            let cmyk = "/System/Library/ColorSync/Profiles/Generic CMYK Profile.icc"
            guard FileManager.default.fileExists(atPath: cmyk) else { return }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let profiles = URL(fileURLWithPath: String(cString: fm_system_folder_host())).appendingPathComponent("ColorSync Profiles")
            try FileManager.default.createDirectory(at: profiles, withIntermediateDirectories: true)
            let mine = profiles.appendingPathComponent("Test CMYK")
            try? FileManager.default.removeItem(at: mine)
            try FileManager.default.copyItem(atPath: cmyk, toPath: mine.path)
            defer { try? FileManager.default.removeItem(at: mine) }
            var path = [CChar](repeating: 0, count: 1024)
            #expect(lw_profile_path("Test CMYK", &path, path.count))

            var job = machine_print_job()
            job.page = mprect(top: 0, left: 0, bottom: 720, right: 576)
            job.paper = mprect(top: -36, left: -18, bottom: 756, right: 594)
            job.vres = 72; job.hres = 72
            withUnsafeMutableBytes(of: &job.profile) { $0.copyBytes(from: path.map { UInt8(bitPattern: $0) }.prefix(1023)) }
            let clip = UnsafeMutablePointer<mprect>.allocate(capacity: 1)
            clip.pointee = job.page
            let px = UnsafeMutablePointer<UInt8>.allocate(capacity: 16)
            for i in 0..<4 { px[4 * i] = 255; px[4 * i + 1] = 0; px[4 * i + 2] = 0; px[4 * i + 3] = 255 }
            let ops = UnsafeMutablePointer<machine_print_op>.allocate(capacity: 2)
            ops.initialize(repeating: machine_print_op(), count: 2)
            ops[0].kind = Int32(MACHINE_PRINT_RECT); ops[0].verb = Int32(MACHINE_VERB_PAINT)
            ops[0].r = mprect(top: 10, left: 10, bottom: 100, right: 100)
            ops[0].mode = 8; ops[0].pattern = (255, 255, 255, 255, 255, 255, 255, 255)
            ops[0].has_rgb = true; ops[0].fg_rgb = (0xFFFF, 0, 0); ops[0].bk_rgb = (0xFFFF, 0xFFFF, 0xFFFF)
            ops[1].kind = Int32(MACHINE_PRINT_IMAGE); ops[1].r = mprect(top: 200, left: 10, bottom: 300, right: 110)
            ops[1].image = px; ops[1].image_w = 2; ops[1].image_h = 2
            for i in 0..<2 { ops[i].nclip = 1; ops[i].clip = clip }
            let pages = UnsafeMutablePointer<machine_print_page>.allocate(capacity: 1)
            pages[0] = machine_print_page(nops: 2, ops: ops, setup: nil)
            var l = lw_layout()
            l.per_sheet = 1; l.color = Int32(LW_COLOR_COLORSYNC); l.intent = Int32(LW_INTENT_RELATIVE)
            withUnsafeMutableBytes(of: &l.profile) { $0.copyBytes(from: Array("Test CMYK".utf8) + [0]) }
            guard let k = print_lay_out(&job, pages, 1, &l) else { Issue.record("not laid out"); return }
            defer { print_layout_free(k) }
            var n: Int32 = 0
            let sheet = print_laid_out_pages(k, &n)!
            let red = sheet[0].ops[0], pic = sheet[0].ops[1]
            #expect(red.dev_space == fourCC("CMYK") && pic.dev_space == fourCC("CMYK"))
            // red on a CMYK press: magenta and yellow, little cyan
            #expect(red.fg_dev.1 > 0xA000 && red.fg_dev.2 > 0xA000 && red.fg_dev.0 < 0x4000)
            #expect(pic.image_dev != nil && pic.image_dev![1] > 0xA0 && pic.image_dev![0] < 0x40)
            #expect(cstr(job.profile) == String(cString: path))
            // the PostScript: the device's colours
            var laid = job
            laid.pages = UnsafePointer(sheet)
            laid.npages = n
            laid.color_ps = true
            var len = 0
            let ps = String(cString: machine_postscript(&laid, &len)!)
            #expect(ps.contains("setcmykcolor") && ps.contains("false 4 colorimage"))
            let out = tempDir().path
            try? ps.write(toFile: out + "/cmyk.ps", atomically: true, encoding: .isoLatin1)
            keep(out + "/cmyk.ps")
            // a printer without colour: grey
            laid.color_ps = false
            let grey = String(cString: machine_postscript(&laid, &len)!)
            #expect(!grey.contains("setcmykcolor") && grey.contains("setgray"))
            // the PDF: the device's colours in the profile's space
            let pdf = ClassicPrint.pdf(&laid)
            #expect(pdf.count > 200)
            // PostScript Color Matching: a rendering made from the profile, the colours CIE-based
            l.color = Int32(LW_COLOR_POSTSCRIPT)
            let crd = String(cString: lw_color_features(&l)!)
            #expect(crd.contains("/RenderTable [17 17 17") && crd.contains("/ProfileCRD exch /ColorRendering defineresource"))
            let csa = lw_color_space(&l)
            #expect(csa != nil && String(cString: csa!).contains("CIEBasedABC"))
            // the whole of it in a job
            laid.color_ps = true
            laid.ps_level = 2
            laid.ps_color_space = UnsafePointer(csa)
            laid.features = UnsafePointer(lw_color_features(&l))
            for i in 0..<Int(n) { for k in 0..<Int(sheet[i].nops) { sheet[i].ops[k].dev_space = 0; sheet[i].ops[k].image_dev = nil } }
            let pscm = String(cString: machine_postscript(&laid, &len)!)
            #expect(pscm.contains("bbCS setcolorspace"))
            try? pscm.write(toFile: out + "/pscm.ps", atomically: true, encoding: .isoLatin1)
            keep(out + "/pscm.ps")
        }
        #endif

        /// The colours a program draws in are recorded for the printer: an
        /// old port's RGBForeColor as asked (not the nearest of the eight old
        /// colours), so a colour LaserWriter prints them, a black and white
        /// one their greys.
        @Test func colorsReachThePrinter() throws {
            #expect(machine_set_appletalk("local"))
            defer { machine_set_printer("panel") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let folder = colorLaserWriter()
            defer { try? FileManager.default.removeItem(atPath: folder + "/Color LW PPD") }
            let dir = tempDir().path
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/color.ps")
            page({ r in
                let c = tb_NewPtr(6, false, true)
                wr16(c, 0x2000); wr16(c + 2, 0x8000); wr16(c + 4, 0xC000)
                tb_RGBForeColor(c)
                tb_PaintRect(r)
            }, record: h)
            keep(dir + "/color.ps")
            let ps = try String(contentsOfFile: dir + "/color.ps", encoding: .isoLatin1)
            #expect(ps.contains("0.125 0.500 0.750 setrgbcolor"))
            _ = colorLaserWriter(color: false)
            lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/grey.ps")
            page({ r in
                let c = tb_NewPtr(6, false, true)
                wr16(c, 0x2000); wr16(c + 2, 0x8000); wr16(c + 4, 0xC000)
                tb_RGBForeColor(c)
                tb_PaintRect(r)
            }, record: h)
            let grey = try String(contentsOfFile: dir + "/grey.ps", encoding: .isoLatin1)
            #expect(!grey.contains("setrgbcolor") && grey.contains("0.416 setgray"))
        }

        /// The Print dialog's other panels applied: Background Printing's
        /// foreground and print times, Cover Page's paper source, General's
        /// first page from another tray and Collated, Save as File's level,
        /// binary data and EPS previews, Job Logging's error report and job
        /// documentation, Page Setup's PostScript Options.
        @Test func printDialogPanelsApplied() throws {
            #expect(machine_set_appletalk("local"))
            defer { machine_set_printer("panel"); var o = lw_options(); lw_job_set_options(&o) }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let folder = colorLaserWriter()
            defer { try? FileManager.default.removeItem(atPath: folder + "/Color LW PPD") }
            let dir = tempDir().appendingPathComponent("panels-\(UUID().uuidString)").resolvingSymlinksInPath().path
            try FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            func pages(_ n: Int, copies: Int = 1) {
                wr16(rd32(h) + 66, UInt16(copies))
                tb_PrOpen()
                let port = tb_PrOpenDoc(h, 0, 0)
                let r = tb_NewPtr(8, false, true)
                wr16(r, 10); wr16(r + 2, 10); wr16(r + 4, 100); wr16(r + 6, 200)
                for _ in 0..<n {
                    tb_PrOpenPage(port, 0)
                    tb_PaintRect(r)
                    tb_PrClosePage(port)
                }
                tb_PrCloseDoc(port)
                tb_PrClose()
            }
            // the cover page and the first page from the lower tray, the rest
            // from the upper (the PPD's default); two copies collated; an
            // error report and the job's documentation
            var o = lw_options()
            withUnsafeMutableBytes(of: &o.cover_slot) { $0.copyBytes(from: Array("Lower".utf8) + [0]) }
            withUnsafeMutableBytes(of: &o.first_slot) { $0.copyBytes(from: Array("Lower".utf8) + [0]) }
            o.collate = true
            o.errors = Int32(LW_ERRORS_DETAIL)
            o.job_log = true
            o.job_copy = true
            withUnsafeMutableBytes(of: &o.log_folder) { $0.copyBytes(from: Array((dir + "/docs").utf8) + [0]) }
            lw_job_set_options(&o)
            lw_job_choose_extras(Int32(LW_COVER_FIRST), Int32(LW_FILE_PS), dir + "/job.ps")
            pages(2, copies: 2)
            keep(dir + "/job.ps")
            let ps = try String(contentsOfFile: dir + "/job.ps", encoding: .isoLatin1)
            #expect(ps.contains("%%Pages: 6") && !ps.contains("/#copies")) // (cover and two pages) twice
            #expect(ps.contains("BlueBoxErrorHandler") && ps.contains("/handleerror"))
            let setups = ps.components(separatedBy: "%%BeginPageSetup").dropFirst().map { String($0.prefix(200)) }
            #expect(setups.count == 6 && setups[0].contains("slot-lower") && setups[1].contains("slot-lower") &&
                    setups[2].contains("slot-upper"))
            let log = try String(contentsOfFile: dir + "/docs/Untitled Log", encoding: .utf8)
            #expect(log.contains("Document: Untitled") && log.contains("Result: saved"))
            #expect(FileManager.default.fileExists(atPath: dir + "/docs/Untitled.ps"))
            // Save as File: Level 1, binary
            o = lw_options()
            o.ps_level = 1
            o.binary = true
            lw_job_set_options(&o)
            lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/l1.ps")
            page({ _ in
                // a picture's pixels, for the binary data
                let bits = tb_NewPtr(8, true, true)
                let bm = tb_NewPtr(14, true, true)
                wr32(bm, bits); wr16(bm + 4, 2); wr16(bm + 6, 0); wr16(bm + 8, 0); wr16(bm + 10, 4); wr16(bm + 12, 16)
                let src = tb_NewPtr(8, false, true), dst = tb_NewPtr(8, false, true)
                wr16(src, 0); wr16(src + 2, 0); wr16(src + 4, 4); wr16(src + 6, 16)
                wr16(dst, 300); wr16(dst + 2, 10); wr16(dst + 4, 340); wr16(dst + 6, 170)
                tb_CopyBits(bm, qd_port() + UInt32(GrafPort_portBits_off), src, dst, 0, 0)
            }, record: h)
            keep(dir + "/l1.ps")
            let l1 = try String(contentsOfFile: dir + "/l1.ps", encoding: .isoLatin1)
            #expect(l1.contains("%%LanguageLevel: 1") && l1.contains("%%DocumentData: Binary"))
            #expect(l1.contains("%%BeginBinary:") && l1.contains("readstring"))
            // EPS with a Mac Standard Preview: 'PICT' 256 in its resource fork
            lw_job_set_options(&o)
            lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_EPS_STANDARD), dir + "/p.eps")
            page(record: h)
            let eps = try String(contentsOfFile: dir + "/p.eps", encoding: .isoLatin1)
            #expect(eps.hasPrefix("%!PS-Adobe-3.0 EPSF-3.0"))
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(dir + "/p.eps", &f, &err, err.count))
            var idx = rsrc_index()
            #expect(f.rsrc != nil && rsrc_parse(f.rsrc, f.rsrc_len, &idx, &err, err.count))
            #expect((0..<idx.count).contains { idx.entries[$0].type == fourCC("PICT") && idx.entries[$0].id == 256 })
            rsrc_index_free(&idx)
            mac_file_free(&f)
            // Background Printing: the foreground though the Chooser's is on;
            // on hold, urgent
            lw_set_background(true)
            defer { lw_set_background(false) }
            spool_drain()
            o = lw_options()
            o.print_in = Int32(LW_PRINT_IN_FOREGROUND)
            lw_job_set_options(&o)
            var job = machine_print_job()
            #expect(!spool_wanted(&job))
            o.print_in = Int32(LW_PRINT_IN_CHOOSER)
            lw_job_set_options(&o)
            #expect(spool_wanted(&job))
            // Page Setup's PostScript Options: mirrored, inverted
            wr32(rd32(h) + 82, fourCC("bbLW"))
            wr16(rd32(h) + 116, 0x8000 | 1 | 4)
            o = lw_options()
            o.print_in = Int32(LW_PRINT_IN_FOREGROUND)
            lw_job_set_options(&o)
            lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/flip.ps")
            page(record: h)
            keep(dir + "/flip.ps")
            let flip = try String(contentsOfFile: dir + "/flip.ps", encoding: .isoLatin1)
            #expect(flip.contains("-1 1 scale") && flip.contains("{1 exch sub} settransfer"))
        }

        /// Fonts the printer hasn't go with the job: Geneva's outline, with
        /// Substitute Fonts off, as Type 42 for a Level 2 printer and as a
        /// Type 3 font with Never generate Type 42; with it on, Helvetica.
        @Test func fontsAreDownloaded() throws {
            #expect(machine_set_appletalk("local"))
            defer { machine_set_printer("panel"); var o = lw_options(); lw_job_set_options(&o) }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            let folder = colorLaserWriter()
            defer { try? FileManager.default.removeItem(atPath: folder + "/Color LW PPD") }
            let dir = tempDir().path
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            func text(_ to: String) throws -> String {
                lw_job_choose_extras(Int32(LW_COVER_NONE), Int32(LW_FILE_PS), dir + "/" + to)
                page({ _ in
                    tb_TextFont(3) // Geneva
                    tb_TextSize(12)
                    tb_MoveTo(20, 300)
                    let s = tb_NewPtr(16, false, true)
                    guestPString("Geneva", at: s)
                    tb_DrawString(s)
                }, record: h)
                keep(dir + "/" + to)
                return try String(contentsOfFile: dir + "/" + to, encoding: .isoLatin1)
            }
            let substituted = try text("sub.ps")
            #expect(substituted.contains("/Helvetica-Mac") && !substituted.contains("FontType 42"))
            wr32(rd32(h) + 82, fourCC("bbLW"))
            wr16(rd32(h) + 116, 0x8000 | 8) // Substitute Fonts off
            var o = lw_options()
            o.font_inclusion = Int32(LW_FONTS_ALL)
            lw_job_set_options(&o)
            let t42 = try text("t42.ps")
            #expect(t42.contains("/FontType 42 def") && t42.contains("/sfnts [") && t42.contains("/FontName /Geneva def"))
            #expect(t42.contains("/Geneva 12 F")) // the text in it, not re-encoded
            o.never_type42 = true
            lw_job_set_options(&o)
            let t3 = try text("t3.ps")
            #expect(t3.contains("/FontType 3 def") && t3.contains("setcachedevice") && t3.contains(" c\n"))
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

        /// The serial printers' own dialogs and qualities: the ImageWriter's
        /// Page Setup (50 % Reduction a doubled resolution, Tall Adjusted 72
        /// across) and Print (Best: twice the dots each way, two passes a
        /// band; Draft: the text in the printer's font; Hand Feed waits for
        /// each sheet); the LQ's Head Scan; the StyleWriter's pages through
        /// the Mac.
        @Test func serialPrintersQualities() throws {
            let out = tempDir().appendingPathComponent("iwq-\(UUID().uuidString)").path
            #expect(machine_set_serial(1, "file:" + out))
            #expect(machine_set_printer("imagewriter:printer"))
            defer { machine_set_serial(1, "none"); machine_set_printer("panel") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            var sw: Int32 = 0, sh: Int32 = 0
            machine_screen_size(&sw, &sh)
            func click(_ x: Int, _ y: Int, height: Int) {
                let l = (Int(sw) - 470) / 2, t = max(40, (Int(sh) - height) / 3)
                machine_post_mouse(Int32(l + x), Int32(t + y), 1)
                machine_post_mouse(Int32(l + x), Int32(t + y), 0)
            }
            func ret() { machine_post_key(13, 0x24, 0, 1, 0); machine_post_key(13, 0x24, 0, 0, 0) }
            func printed() -> [UInt8] {
                let b = (try? Data(contentsOf: URL(fileURLWithPath: out))).map { [UInt8]($0) } ?? []
                try? FileManager.default.removeItem(atPath: out)
                return b
            }
            func columns(_ b: [UInt8]) -> Int {
                var most = 0
                for i in b.indices.dropLast(6) where b[i] == 27 && b[i + 1] == 0x47 {
                    most = max(most, Int(String(decoding: b[(i + 2)..<(i + 6)], as: UTF8.self)) ?? 0)
                }
                return most
            }
            let h = tb_NewHandle(120, false, true)
            tb_PrintDefault(h)
            // the driver's record: 72 down, 80 across
            #expect(rd16(rd32(h) + 4) == 72 && rd16(rd32(h) + 6) == 80)
            // Page Setup: 50 % Reduction
            click(230, 97, height: 134); ret()
            #expect(tb_PrStlDialog(h) == 1)
            #expect(rd16(rd32(h) + 4) == 144 && rd16(rd32(h) + 6) == 160)
            click(230, 97, height: 134); ret() // and back
            #expect(tb_PrStlDialog(h) == 1)
            // Print: Best
            click(110, 32, height: 120); ret()
            #expect(tb_PrJobDialog(h) == 1)
            page(record: h)
            let best = printed()
            #expect(Array(best.prefix(8)) == [27, 0x50, 27, 0x54, 0x31, 0x36, 27, 0x3E]) // ESC P: 160 across
            #expect(String(decoding: best, as: UTF8.self).contains("\u{1B}T01\n"))
            #expect(columns(best) >= 370 && columns(best) <= 400) // the 190 dots of the rectangle, twice
            // Tall Adjusted, Faster: 72 across
            click(230, 82, height: 134); ret()
            #expect(tb_PrStlDialog(h) == 1)
            #expect(rd16(rd32(h) + 6) == 72)
            click(180, 32, height: 120); ret()
            #expect(tb_PrJobDialog(h) == 1)
            page(record: h)
            #expect(Array(printed().prefix(2)) == [27, 0x6E])
            // Draft: the text in the printer's own font, no graphics
            click(250, 32, height: 120); ret()
            #expect(tb_PrJobDialog(h) == 1)
            page({ _ in
                tb_MoveTo(20, 50)
                let s = tb_NewPtr(16, false, true)
                guestPString("Hello", at: s)
                tb_DrawString(s)
            }, record: h)
            let draft = String(decoding: printed(), as: UTF8.self)
            #expect(draft.contains("Hello") && draft.contains("\u{1B}F") && !draft.contains("\u{1B}G"))
            // Hand Feed: a sheet asked for before the page
            click(110, 32, height: 120); ret()
            #expect(tb_PrJobDialog(h) == 1)
            click(210, 96, height: 120); ret()
            #expect(tb_PrJobDialog(h) == 1)
            ret() // the sheet is in
            page(record: h)
            let fed = printed()
            #expect(columns(fed) > 0, "\(fed.count) bytes")
            // the LQ: Head Scan Bidirectional is ESC <
            #expect(machine_set_printer("lq-imagewriter:printer"))
            tb_PrintDefault(h)
            click(110, 96, height: 120); ret()
            #expect(tb_PrJobDialog(h) == 1)
            page(record: h)
            #expect(Array(printed().prefix(8)) == [27, 0x4E, 27, 0x54, 0x31, 0x36, 27, 0x3C])
            // the StyleWriter: its record, its pages through the Mac (its
            // port connecting to nothing)
            #expect(machine_set_serial(1, "none"))
            #expect(machine_set_printer("stylewriter:printer"))
            tb_PrintDefault(h)
            #expect(rd16(rd32(h) + 4) == 72 && rd16(rd32(h) + 6) == 72 && rd16(rd32(h) + 24) == 0x6503)
            capture()
            defer { machine_set_print_handlers(nil, nil, nil) }
            page(record: h)
            #expect(LaserWriterSetup.printed.count == 1 && LaserWriterSetup.printed.first?.destination == Int32(MACHINE_PRINT_TO_PANEL))
            #expect(printed().isEmpty)
        }

        /// Desktop printers: a file on the desktop for each LaserWriter set
        /// up, 'dpcn' the default (the Chooser's) and 'dpnn' the others,
        /// creator 'vgrd', with the PPD's icon for its state as its own
        /// custom icon; opened (through the Finder's Open), its queue in
        /// PrintMonitor's window, Hold postponing the job selected.
        @Test func desktopPrinters() throws {
            #expect(machine_set_appletalk("local"))
            defer { machine_set_printer("panel"); machine_set_appletalk("off") }
            launchTestApp()
            _ = initToolbox()
            guestStack()
            forgetLaserWriterPrefs()
            defer { forgetLaserWriterPrefs() }
            let folder = installPPDs()
            defer { try? FileManager.default.removeItem(atPath: folder + "/Test LW PPD") }
            // the PPD with its desktop printer icons: FREFs -7192.. and families -7189..
            func icn(_ v: UInt8) -> [UInt8] { [UInt8](repeating: v, count: 128) + [UInt8](repeating: 0xFF, count: 128) }
            func fref(_ t: String, _ local: Int) -> [UInt8] { Array(t.utf8) + be16(local) + [0] }
            var fork = buildFork([
                TestResource(type: "FREF", id: -7192, data: fref("dpnn", 0)),
                TestResource(type: "FREF", id: -7191, data: fref("dpcn", 1)),
                TestResource(type: "FREF", id: -7190, data: fref("dpna", 2)),
                TestResource(type: "ICN#", id: -7189, data: icn(0x11)),
                TestResource(type: "ICN#", id: -7188, data: icn(0x22)),
                TestResource(type: "ICN#", id: -7187, data: icn(0x33)),
            ])
            var text = Array(testPPD.utf8)
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            let written = text.withUnsafeMutableBufferPointer { d in
                fork.withUnsafeMutableBufferPointer { r -> Bool in
                    f.data = d.baseAddress; f.data_len = d.count
                    f.rsrc = r.baseAddress; f.rsrc_len = r.count
                    return appledouble_write(folder + "/Test LW PPD", &f, &err, err.count)
                }
            }
            #expect(written)
            for name in ["Test LW", "Other LW"] {
                var c = lw_config()
                withUnsafeMutableBytes(of: &c.ppd) { $0.copyBytes(from: Array("Test LW PPD".utf8) + [0]) }
                lw_put_config("\(name):LaserWriter@*", &c)
            }
            lw_reset()
            #expect(machine_set_printer("laserwriter:Test LW@*"))
            let vp = tb_NewPtr(8, false, true), empty = tb_NewPtr(2, false, true)
            #expect(tb_FindFolder(-1, Int32(bitPattern: fourCC("desk")), 1, vp, vp + 2) == 0)
            var host = [CChar](repeating: 0, count: 1024)
            #expect(fm_host_path(Int16(bitPattern: rd16(vp)), 2, empty, false, &host, host.count))
            let desk = String(cString: host) + "/Desktop Folder"
            for n in ["Test LW", "Other LW"] {
                try? FileManager.default.removeItem(atPath: desk + "/" + n)
                try? FileManager.default.removeItem(atPath: desk + "/._" + n)
            }
            defer {
                for n in ["Test LW", "Other LW"] {
                    try? FileManager.default.removeItem(atPath: desk + "/" + n)
                    try? FileManager.default.removeItem(atPath: desk + "/._" + n)
                }
            }
            dtp_update()
            func info(_ name: String) -> (type: String, creator: String, flags: UInt8, icon: [UInt8]) {
                var m = mac_file()
                var e = [CChar](repeating: 0, count: 256)
                guard appledouble_read(desk + "/" + name, &m, &e, e.count) else { return ("", "", 0, []) }
                defer { mac_file_free(&m) }
                let fi = withUnsafeBytes(of: m.finder_info) { Array($0) }
                var idx = rsrc_index()
                var icon: [UInt8] = []
                if rsrc_parse(m.rsrc, m.rsrc_len, &idx, &e, e.count) {
                    for i in 0..<Int(idx.count) where idx.entries[i].type == fourCC("ICN#") && idx.entries[i].id == -16455 {
                        var ent = idx.entries[i]
                        let p = rsrc_data(m.rsrc, &idx, &ent)!
                        icon = Array(UnsafeBufferPointer(start: p, count: Int(idx.entries[i].data_len)))
                    }
                    rsrc_index_free(&idx)
                }
                return (String(decoding: fi[0..<4], as: UTF8.self), String(decoding: fi[4..<8], as: UTF8.self), fi[8], icon)
            }
            let t = info("Test LW"), o = info("Other LW")
            #expect(t.type == "dpcn" && t.creator == "vgrd" && t.flags & 0x04 != 0)
            #expect(o.type == "dpnn" && o.creator == "vgrd")
            #expect(t.icon.first == 0x22 && o.icon.first == 0x11) // the PPD's for each state
            // the default changes: the outlines change with it
            #expect(machine_set_printer("laserwriter:Other LW@*"))
            dtp_update()
            #expect(info("Test LW").type == "dpnn" && info("Other LW").type == "dpcn")
            var spec = [CChar](repeating: 0, count: 400), name = [CChar](repeating: 0, count: 64)
            #expect(dtp_of_file(desk + "/Test LW", &spec, spec.count, &name, name.count))
            #expect(String(cString: spec) == "laserwriter:Test LW@*" && String(cString: name) == "Test LW")
            // a job for each printer, spooled
            lw_set_background(true)
            defer { lw_set_background(false); spool_set_stopped(false) }
            spool_drain()
            spool_set_stopped(true)
            page()
            #expect(machine_set_printer("laserwriter:Test LW@*"))
            page()
            // opened as the Finder opens it: its own queue only
            _ = da_install_into(testSystemFolder)
            machine_set_script_dialog_handler(nil, nil)
            let bytes = [UInt8]("tell application \"Finder\" to open file \"Test LW\" of desktop".macRomanData!)
            var id: UInt32 = 0
            #expect(bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) } == 0)
            var r: UInt32 = 0
            #expect(as_run_script(id, &r) == 0, "\(String(cString: as_error_message()))")
            as_dispose(id)
            let w = tb_FrontWindow()
            let title = tb_NewPtr(256, false, true)
            tb_GetWTitle(w, title)
            #expect(pstring(at: title) == "Test LW")
            #expect(printmonitor_rows() == 1)
            // Hold: the job selected waits
            tb_SetPort(w)
            func click(_ h: Int16, _ v: Int16) {
                let pt = tb_NewPtr(4, false, true)
                wr16(pt, UInt16(bitPattern: v)); wr16(pt + 2, UInt16(bitPattern: h))
                tb_LocalToGlobal(pt)
                let gv = Int32(Int16(bitPattern: rd16(pt))), gh = Int32(Int16(bitPattern: rd16(pt + 2)))
                machine_post_mouse(gh, gv, 1)
                machine_post_mouse(gh, gv, 0)
                let ev = tb_NewPtr(16, false, true)
                wr16(ev, 1)
                wr32(ev + 10, rd32(pt))
                _ = tb_SystemEvent(ev) // (the window is a desk accessory's)
                tb_SystemClick(ev, w)
                tb_FlushEvents(-1, 0)
            }
            click(30, 76)   // the job's row
            click(300, 214) // Hold
            var q = [spool_entry](repeating: spool_entry(), count: 8)
            let n = Int(spool_list(&q, 8))
            let held = (0..<n).filter { q[$0].print_at == 0xFFFF_FFFF }.map { withUnsafeBytes(of: q[$0].printer) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) } }
            #expect(held == ["laserwriter:Test LW@*"])
            for i in 0..<n { _ = withUnsafeBytes(of: q[i].path) { spool_cancel($0.bindMemory(to: CChar.self).baseAddress!) } }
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
            #expect(Array(bytes.prefix(8)) == [27, 0x4E, 27, 0x54, 0x31, 0x36, 27, 0x3E]) // ESC N (80 across), ESC T16, ESC >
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
