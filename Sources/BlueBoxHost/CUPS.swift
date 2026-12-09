// The Linux host's printers, through libcups: the queues CUPS has (set up,
// or found on the network by its own Bonjour browsing) for the Chooser's
// Printer device, and a job's PDF printed on one without a panel. (On
// macOS the Chooser lists NSPrinter's and lpstat's, and prints through
// AppKit or lp.)

#if os(Linux)
import CCups
import Foundation

public enum HostCUPS {
    /// The destinations' names, the default first; "QUEUE/INSTANCE" for
    /// an instance of one.
    public static func printerNames() -> [String] {
        var dests: UnsafeMutablePointer<cups_dest_t>?
        let n = Int(cupsGetDests2(nil, &dests))
        defer { cupsFreeDests(Int32(n), dests) }
        guard let dests, n > 0 else { return [] }
        var names: [(String, Bool)] = []
        for i in 0..<n {
            let d = dests[i]
            var name = String(cString: d.name)
            if let inst = d.instance { name += "/" + String(cString: inst) }
            names.append((name, d.is_default != 0))
        }
        return names.filter { $0.1 }.map(\.0) + names.filter { !$0.1 }.map(\.0)
    }

    /// The CUPS server's answer to the last call that failed.
    public static var lastError: String { String(cString: cupsLastErrorString()) }

    /// A PDF printed on the destination named (as printerNames gives it),
    /// with the copies asked for: the job's ID, or 0 when CUPS refused it
    /// (lastError says why).
    @discardableResult
    public static func print(pdf: Data, printer: String, title: String, copies: Int) -> Int32 {
        let parts = printer.split(separator: "/", maxSplits: 1).map(String.init)
        guard let queue = parts.first, !queue.isEmpty else { return 0 }
        var options: UnsafeMutablePointer<cups_option_t>?
        var count: Int32 = 0
        // the destination's own options (an instance's lpoptions), then the job's
        var dests: UnsafeMutablePointer<cups_dest_t>?
        let nd = cupsGetDests2(nil, &dests)
        if let d = cupsGetDest(queue, parts.count > 1 ? parts[1] : nil, nd, dests) {
            for i in 0..<Int(d.pointee.num_options) {
                let o = d.pointee.options[i]
                count = cupsAddOption(o.name, o.value, count, &options)
            }
        }
        cupsFreeDests(nd, dests)
        count = cupsAddOption("document-format", "application/pdf", count, &options)
        if copies > 1 { count = cupsAddOption("copies", String(copies), count, &options) }
        defer { cupsFreeOptions(count, options) }
        let tmp = FileManager.default.temporaryDirectory
            .appendingPathComponent("bluebox-print-\(getpid())-\(UInt32.random(in: 0...UInt32.max)).pdf")
        guard (try? pdf.write(to: tmp)) != nil else { return 0 }
        defer { try? FileManager.default.removeItem(at: tmp) }
        return cupsPrintFile2(nil, queue, tmp.path, title.isEmpty ? "Untitled" : title, count, options)
    }
}
#endif
