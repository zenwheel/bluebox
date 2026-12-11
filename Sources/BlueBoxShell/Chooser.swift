// The Chooser's host side: the host's printers for its Printer device,
// what it changes kept in the settings, and `bluebox chooser`, which runs
// it on its own.

import Foundation
import BlueBoxHost
import CCore
import ForkStore
import Toolbox
#if canImport(AppKit)
import AppKit
#endif

/// The account's full name: the Chooser's user name until one is set.
func hostFullUserName() -> String {
    let full = NSFullUserName()
    return String((full.isEmpty ? NSUserName() : full).prefix(31))
}

/// The host's printers, by queue name: those set up on the host (AirPrint
/// printers that aren't are the Chooser's AirPrint device's, found by
/// Bonjour and printed to over IPP).  Read afresh each time.  It waits for lpstat without running the
/// caller's run loop (waitUntilExit does, and on the main thread inside a
/// SwiftUI update that broke the shell's light and dark mode); still, the
/// shell calls it only off the main thread (ShellModel.refreshHostPrinters).
func hostPrinterNames() -> [String] {
    #if os(Linux)
    return HostCUPS.printerNames() // libcups: the queues set up and those CUPS finds
    #else
    var names: [String] = []
    #if canImport(AppKit)
    names = NSPrinter.printerNames
    #endif
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/bin/lpstat")
    p.arguments = ["-a"]
    let out = Pipe()
    p.standardOutput = out
    p.standardError = FileHandle.nullDevice
    let exited = DispatchSemaphore(value: 0)
    p.terminationHandler = { _ in exited.signal() }
    if (try? p.run()) != nil {
        let data = out.fileHandleForReading.readToEndRetrying()
        exited.wait()
        // "QUEUE accepting requests since ..."
        for line in String(decoding: data, as: UTF8.self).split(separator: "\n") {
            guard let n = line.split(separator: " ").first.map(String.init), !names.contains(n) else { continue }
            names.append(n)
        }
    }
    return names
    #endif
}

/// A PDF printed on a host printer CUPS knows but AppKit doesn't (one on
/// the network not set up): lp, without a panel.
func printWithLP(_ pdf: Data, printer: String, title: String, copies: Int) -> Bool {
    #if os(Linux)
    let id = HostCUPS.print(pdf: pdf, printer: printer, title: title, copies: copies)
    if id == 0 { eprint("bluebox: could not print on \(printer): \(HostCUPS.lastError)\n") }
    return id != 0
    #else
    let tmp = URL(fileURLWithPath: HostTemp.path("print") + ".pdf")
    guard (try? pdf.write(to: tmp)) != nil else { return false }
    defer { try? FileManager.default.removeItem(at: tmp) }
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/bin/lp")
    p.arguments = ["-d", printer, "-t", title, "-n", String(max(1, copies)), tmp.path]
    p.standardOutput = FileHandle.nullDevice
    guard (try? p.run()) != nil else { return false }
    p.waitUntilExit()
    return p.terminationStatus == 0
    #endif
}

/// The program the run's settings are kept for.
nonisolated(unsafe) var chooserApp = ""
nonisolated(unsafe) var chooserKeeps = true

/// What `lpstat -v` says (the host's queues' device URIs).
func lpstatDevices() -> String {
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/bin/lpstat")
    p.arguments = ["-v"]
    let out = Pipe()
    p.standardOutput = out
    p.standardError = FileHandle.nullDevice
    let exited = DispatchSemaphore(value: 0)
    p.terminationHandler = { _ in exited.signal() }
    guard (try? p.run()) != nil else { return "" }
    let data = out.fileHandleForReading.readToEndRetrying()
    exited.wait()
    return String(decoding: data, as: UTF8.self)
}

/// network: whether the run may look on the network for AirPrint printers
/// (windowed runs; BLUEBOX_AIRPRINT_FAKE's list stands in anywhere).
func installChooserHost(app: String, keep: Bool, network: Bool = false) {
    chooserApp = app
    chooserKeeps = keep
    let discovery = AirPrint.systemDiscovery(network: network)
    if discovery?.isFake == false {
        // read when the Chooser first lists them, then kept for a while
        nonisolated(unsafe) var cached: (Date, Set<String>)?
        AirPrint.configured = {
            if let c = cached, Date().timeIntervalSince(c.0) < 30 { return c.1 }
            let set = configuredBonjourPrinters(lpstatV: lpstatDevices())
            cached = (Date(), set)
            return set
        }
    }
    AirPrint.install(discovery)
    machine_set_chooser_host({ names, max, _ in
        guard let names else { return 0 }
        let list = hostPrinterNames().prefix(Int(max))
        for (i, name) in list.enumerated() {
            let bytes = Array(name.utf8.prefix(255)) + [0]
            withUnsafeMutableBytes(of: &names[i]) { buf in
                buf.copyBytes(from: bytes)
            }
        }
        return Int32(list.count)
    }, { key, value, _ in
        guard let key, let value, chooserKeeps else { return }
        keepChooserSetting(app: chooserApp, key: String(cString: key), value: String(cString: value))
    }, nil)
}

/// Headless printing with no --print-to: the Chooser's Save as PDF writes
/// its file; a printer or the panel would need someone there, so nothing
/// goes to a real printer.
func installHeadlessPrinting() {
    machine_set_print_handlers({ job, _ in
        guard let job else { return false }
        let folder = withUnsafeBytes(of: job.pointee.folder) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let title = withUnsafeBytes(of: job.pointee.title) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        if Int(job.pointee.destination) == Int(MACHINE_PRINT_TO_AIRPRINT), !job.pointee.save_pdf {
            return AirPrint.print(job, headless: true) // only to a stand-in printer on this machine
        }
        guard Int(job.pointee.destination) == Int(MACHINE_PRINT_TO_PDF), !job.pointee.save_pdf else {
            eprint("bluebox: \(job.pointee.npages) page(s) not printed: a headless run prints only to PDF files "
                   + "(the Chooser's Save as PDF, or --print-to)\n")
            return false
        }
        let url = pdfDestination(folder, title: title.isEmpty ? ProcessInfo.processInfo.processName : title)
        do {
            try ClassicPrint.pdf(job).write(to: url)
            print("printed \(job.pointee.npages) page(s) to \(url.path)")
            return true
        } catch {
            eprint("could not write \(url.path): \(error)\n")
            return false
        }
    }, nil, nil)
}

/// Where headless runs write printed pages (--print-to).
nonisolated(unsafe) var printToPath: String?

/// A PDF's destination: the path given, or a new file named after the
/// document and the time when the path is a folder.
func pdfDestination(_ path: String, title: String) -> URL {
    var isDir: ObjCBool = false
    guard FileManager.default.fileExists(atPath: path, isDirectory: &isDir), isDir.boolValue else {
        return URL(fileURLWithPath: path)
    }
    let stamp = DateFormatter()
    stamp.dateFormat = "yyyy-MM-dd 'at' HH.mm.ss"
    let base = "\(title.replacingOccurrences(of: "/", with: "-")) \(stamp.string(from: Date()))"
    var url = URL(fileURLWithPath: path).appendingPathComponent(base + ".pdf")
    var n = 2
    while FileManager.default.fileExists(atPath: url.path) {
        url = URL(fileURLWithPath: path).appendingPathComponent("\(base) \(n).pdf")
        n += 1
    }
    return url
}

/// Headless printing: the job is written as a PDF file, no panels.
func installPrintToFile(_ path: String) {
    printToPath = path
    machine_set_print_handlers({ job, _ in
        guard let job, let path = printToPath else { return false }
        let url = pdfDestination(path, title: ProcessInfo.processInfo.processName)
        do {
            try ClassicPrint.pdf(job).write(to: url)
            print("printed \(job.pointee.npages) page(s) to \(url.path)")
            return true
        } catch {
            eprint("could not write \(path): \(error)\n")
            return false
        }
    }, nil, nil)
}

#if os(Linux)
/// Printing from a Linux run with someone there: the Chooser's choices
/// without a panel (Save as PDF's folder, a CUPS queue, an AirPrint
/// printer); the print panel and the classic job dialog's Save as PDF go
/// to linuxPrintPanel when the windowed host gives one, else they fail
/// (nothing is printed where no one chose where).
nonisolated(unsafe) var linuxPrintPanel: ((UnsafePointer<machine_print_job>) -> Bool)?
/// Page Setup's host panel, when the windowed host gives one (GTK's page
/// setup dialog), as NSPageLayout is macOS's; without one Page Setup keeps
/// the record's page.
nonisolated(unsafe) var linuxPageSetup: ((inout machine_page_setup) -> Bool)?

func installPrintHandlers() {
    let pageSetup: machine_page_setup_fn? = linuxPageSetup == nil ? nil : { ps, _ in
        guard let ps, let panel = linuxPageSetup else { return false }
        return panel(&ps.pointee)
    }
    machine_set_print_handlers({ job, _ in
        guard let job else { return false }
        let j = job.pointee
        let destination = Int(j.destination)
        let printerName = withUnsafeBytes(of: j.printer) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let folder = withUnsafeBytes(of: j.folder) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let docTitle = withUnsafeBytes(of: j.title) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let title = docTitle.isEmpty ? ProcessInfo.processInfo.processName : docTitle
        if destination == Int(MACHINE_PRINT_TO_AIRPRINT), !j.save_pdf { return AirPrint.print(job) }
        if destination == Int(MACHINE_PRINT_TO_PDF), !j.save_pdf {
            return (try? ClassicPrint.pdf(job).write(to: pdfDestination(folder, title: title))) != nil
        }
        if destination == Int(MACHINE_PRINT_TO_HOST), !j.save_pdf {
            return printWithLP(ClassicPrint.pdf(job), printer: printerName, title: title, copies: Int(j.copies))
        }
        guard let panel = linuxPrintPanel else {
            eprint("bluebox: \(j.npages) page(s) not printed: there is no print panel here yet; choose a printer "
                   + "or Save as PDF in the Chooser\n")
            return false
        }
        return panel(job)
    }, pageSetup, nil)
}
#endif

/// `bluebox chooser [run options]`: the Chooser on its own, as the desk
/// accessory host runs a desk accessory file; its file holds an empty
/// DRVR named for it, which stands for the System's.
func chooserCommand(_ args: [String]) {
    let dir = (defaultLibrary() as NSString).appendingPathComponent("Desk Accessories")
    try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
    let path = (dir as NSString).appendingPathComponent("Chooser")
    if !FileManager.default.fileExists(atPath: path) {
        // A resource fork with DRVR 16, "\0Chooser", no data.
        var name: [CChar] = [0] + Array("Chooser".utf8).map { CChar(bitPattern: $0) } + [0]
        var fork: UnsafeMutablePointer<UInt8>?
        var len = 0
        let ok = name.withUnsafeMutableBufferPointer { nb -> Bool in
            var spec = rsrc_spec(type: 0x4452_5652 /* DRVR */, id: 16, name: nb.baseAddress, attrs: 0, data: nil, len: 0,
                                 name_len: 8)
            return rsrc_build(&spec, 1, &fork, &len)
        }
        guard ok, let fork else { fail("could not make \(path)") }
        defer { bb_free(fork) }
        var f = mac_file()
        var empty: [UInt8] = []
        var err = [CChar](repeating: 0, count: 256)
        let written = empty.withUnsafeMutableBufferPointer { e -> Bool in
            f.data = e.baseAddress
            f.data_len = 0
            f.rsrc = fork
            f.rsrc_len = len
            // dfil/movr: a desk accessory file, as Font/DA Mover made them.
            let info: [UInt8] = Array("dfilmovr".utf8) + [UInt8](repeating: 0, count: 24)
            withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: info) }
            f.has_finder_info = true
            return appledouble_write(path, &f, &err, err.count)
        }
        guard written else { fail("could not make \(path): \(cError(err))") }
    }
    runCommand([path] + args)
}
