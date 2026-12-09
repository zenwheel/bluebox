#if os(Linux)
import BlueBoxHost
import Foundation
import Testing
import Toolbox

/// A Linux run's host printers: CUPS's queues, and a page printed on one
/// through libcups. Only against the queue BLUEBOX_TEST_CUPS_QUEUE names,
/// which writes BLUEBOX_TEST_CUPS_FILE (scripts/linux/cups-test.sh sets up
/// such a CUPS server in the container); never a real printer.
extension BlueBox {
    @Suite(.enabled(if: ProcessInfo.processInfo.environment["BLUEBOX_TEST_CUPS_QUEUE"] != nil)) struct CUPS {
        let queue = ProcessInfo.processInfo.environment["BLUEBOX_TEST_CUPS_QUEUE"] ?? ""
        let file = ProcessInfo.processInfo.environment["BLUEBOX_TEST_CUPS_FILE"] ?? ""
        nonisolated(unsafe) static var id: Int32 = 0

        @Test func listsTheQueues() {
            #expect(HostCUPS.printerNames().contains(queue))
        }

        /// The Printing Manager's page, as the Chooser's Printer device
        /// sends it: drawn into PDF, printed on the queue, which writes it.
        @Test func printsAPageOnAQueue() throws {
            try? FileManager.default.removeItem(atPath: file)
            launchTestApp()
            _ = initToolbox()
            Self.id = 0
            machine_set_print_handlers({ job, _ in
                guard let job else { return false }
                CUPS.id = HostCUPS.print(pdf: ClassicPrint.pdf(job), printer: ProcessInfo.processInfo.environment["BLUEBOX_TEST_CUPS_QUEUE"]!,
                                    title: "CUPS test", copies: 1)
                return CUPS.id != 0
            }, nil, nil)
            defer { machine_set_print_handlers(nil, nil, nil) }
            let h = tb_NewHandle(120, false, true)
            tb_PrOpen()
            tb_PrintDefault(h)
            let port = tb_PrOpenDoc(h, 0, 0)
            tb_SetPort(port)
            tb_PrOpenPage(port, 0)
            tb_TextFont(3)
            tb_TextSize(12)
            tb_MoveTo(72, 100)
            let s = tb_NewPtr(64, false, true)
            guestPString("Sent through CUPS", at: s)
            tb_DrawString(s)
            tb_PrClosePage(port)
            tb_PrCloseDoc(port)
            #expect(tb_PrError() == 0)
            #expect(Self.id > 0, "CUPS refused the job: \(HostCUPS.lastError)")
            // the queue's file backend writes the document when the job is done
            var found: PrintedPDF?
            for _ in 0..<100 {
                if let d = FileManager.default.contents(atPath: file), let pdf = PrintedPDF(data: d), pdf.pageCount > 0 {
                    found = pdf
                    break
                }
                Thread.sleep(forTimeInterval: 0.1)
            }
            let doc = try #require(found, "the queue wrote no PDF to \(file)")
            #expect(doc.pageCount == 1)
            #expect(doc.text(0)?.contains("Sent through CUPS") == true)
        }

        @Test func refusesAQueueThatIsNotThere() {
            #expect(HostCUPS.print(pdf: Data("%PDF-1.4\n%%EOF\n".utf8), printer: "Blue Box no such queue", title: "", copies: 1) == 0)
        }
    }
}
#endif
