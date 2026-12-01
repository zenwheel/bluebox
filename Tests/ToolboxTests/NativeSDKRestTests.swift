import CCore
import Foundation
import SDKTestSupport
import Testing
import Toolbox

/// The native SDK's leftovers from M11 (docs/SDK.md, "The seventh slice"):
/// OTAlloc, the Sound Manager's formats, converter and recording, the
/// print job's idle procedure and the Invoke calls.  The checks are
/// native code (Tests/SDKTestSupport/sdk_tests_rest.c).
extension BlueBox {
    @Suite struct NativeSDKRest {
        func passes(_ result: UnsafePointer<CChar>?) -> Bool {
            if let result { Issue.record(Comment(rawValue: String(cString: result))) }
            return result == nil
        }

        /// A machine with a program launched, on a stack of its own.
        func launch() {
            launchTestApp([])
            g_cpu!.pointee.a.7 = tb_NewPtr(65536, false, true) + 65536 - 16
        }

        /// OTAlloc's host records, their buffers sized from the endpoint,
        /// used in OTBind and OTOptionManagement; OTRcvUDErr; time stamps.
        @Test func openTransportAlloc() {
            launch()
            #expect(passes(sdk_test_ot_alloc()))
        }

        /// The job's idle procedure is called after each page; a host
        /// pointer left in pIdleProc is not; InvokePDlgInitUPP.
        @Test func printIdleProcedure() {
            launch()
            #expect(passes(sdk_test_print_idle()))
        }

        @Test func scrapPromiseKeeperInvoked() {
            launch()
            #expect(passes(sdk_test_scrap_invoke()))
        }

        /// Compression information, MACE both ways, a 'snd ' parsed, the
        /// Sound Converter on host buffers and with a native fill
        /// procedure, sound preferences kept and read back.
        @Test func soundFormatsAndConverter() {
            launch()
            #expect(passes(sdk_test_sound_formats()))
        }

        /// Recording headless: the device's settings, a recording into the
        /// program's buffer with a native interrupt routine, an
        /// asynchronous one, one into an AIFF file, SndRecord's dialog.
        @Test func soundRecording() {
            launch()
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            #expect(passes(sdk_test_recording(dir.path)))
        }
    }
}
