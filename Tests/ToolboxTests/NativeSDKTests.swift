import BlueBoxHost
import CCore
import Foundation
import SDKTestSupport
import Testing
import Toolbox

/// The native SDK (docs/SDK.md): host-order shims over the Toolbox,
/// callbacks into native code, host memory, the program's resources, and a
/// whole native program run headless by BBRun.  The checks are native code
/// (Tests/SDKTestSupport/sdk_tests.c), as the SDK's classic names would
/// meet Carbon's here.
extension BlueBox {
    @Suite struct NativeSDK {
        func passes(_ result: UnsafePointer<CChar>?) -> Bool {
            // BBRun gives its program a 640x480 screen, which stays the
            // size machines boot with: the size the other tests boot with
            // again (a window test after it was cut off at 480).
            machine_set_screen(1024, 768)
            if let result { Issue.record(Comment(rawValue: String(cString: result))) }
            return result == nil
        }

        /// A machine with a program launched, on a stack of its own.
        func launch(_ extra: [TestResource] = []) {
            launchTestApp(extra)
            g_cpu!.pointee.a.7 = tb_NewPtr(65536, false, true) + 65536 - 16
        }

        /// Records go in and come back in host order; references are the
        /// guest's objects; strings are copied both ways; drawing lands on
        /// the screen; refCons are pointer-wide.
        @Test func recordsReferencesAndStrings() {
            launch()
            #expect(passes(sdk_test_records()))
        }

        /// TextEdit with host buffers: text in, selection and text out.
        @Test func textEdit() {
            launch()
            #expect(passes(sdk_test_textedit()))
        }

        /// ModalDialog calls a native filter through a 68k stub: the
        /// dialog, the event and the item come across, the item and the
        /// result go back.
        @Test func modalDialogFilter() {
            launch()
            #expect(passes(sdk_test_modal_filter()))
        }

        /// TrackControl calls a native action procedure while an arrow of
        /// a scroll bar is held down.
        @Test func trackControlAction() {
            launch()
            #expect(passes(sdk_test_control_action()))
        }

        /// The program's own resources: copies as native handles, and
        /// GetNewWindow finding its WIND.
        @Test func programResources() {
            let wind = cat(be16(50), be16(60), be16(150), be16(260), be16(0), be16(0x0100), be16(0x0100),
                           be32(0), [5] + Array("Hello".utf8))
            launch([TestResource(type: "DATA", id: 128, data: [1, 2, 3, 4, 5]),
                    TestResource(type: "WIND", id: 128, data: wind)])
            #expect(passes(sdk_test_resources()))
        }

        /// SpeakString from native code reaches the Speech Manager.
        @Test func speakString() {
            launch()
            let log = tempDir().appendingPathComponent("speech.txt").path
            #expect(machine_set_speech_record(log))
            defer { machine_set_speech_handler(nil, nil) }
            #expect(passes(sdk_test_speech(log)))
        }

        /// The File Manager from native code: Standard File's answer as an
        /// FSSpec, FSpCreate, FSWrite and FSRead in 64 KB pieces, the
        /// parameter block calls (a CInfoPBRec's union as on a Mac, an
        /// asynchronous call's completion), the calls by directory,
        /// FindFolder, and StandardGetFile with a native file filter.
        @Test func fileManagerAndStandardFile() {
            launch()
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            #expect(passes(sdk_test_files(dir.path)))
        }

        /// The Apple Event Manager's descriptors from native code: data in
        /// and out (an out buffer's untouched bytes kept), lists, coercion,
        /// an Apple event's parameters and attributes.
        @Test func appleEventDescriptors() {
            launch()
            #expect(passes(sdk_test_apple_events()))
        }

        /// Navigation Services: NavPutFile's reply an FSSpec the program
        /// writes, NavGetFile with a NavTypeList in a native handle, a
        /// folder from a default location, and NavAskSaveChanges.
        @Test func navigationServices() {
            launch()
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            #expect(passes(sdk_test_navigation(dir.path)))
        }

        /// Open Transport from native code against a web server on
        /// 127.0.0.1: names, a TCP endpoint's bind, connect, send and
        /// receive to the orderly release with a native notifier, a UDP
        /// datagram to itself, and asynchronous calls completing through
        /// the notifier with the program's own records.
        @Test func openTransport() {
            launch()
            #expect(passes(sdk_test_open_transport()))
        }

        /// Open Transport's no-copy receive from native code: a TCP
        /// reply and a UDP datagram as chains of OTBuffer host records,
        /// read with OTReadBuffer, sized and released.
        @Test func openTransportNoCopy() {
            launch()
            #expect(passes(sdk_test_ot_nocopy()))
        }

        /// Open Transport's options from native code: negotiated and read
        /// back in host order (longs converted, a byte as it is), walked
        /// and found in the program's buffer, made from text and back.
        @Test func openTransportOptions() {
            launch()
            #expect(passes(sdk_test_ot_options()))
        }

        /// The Sound Manager from native code: a host sound header's
        /// samples heard as they were, a callBackCmd's pointer back in the
        /// callback, getters' answers, a 'snd ' resource played and pointed
        /// into, a double buffer refilled by a native doubleBack.
        @Test func soundManager() {
            launch()
            #expect(passes(sdk_test_sound()))
        }

        /// PBHGetVolParms from native code: the volume's attributes in the
        /// program's own record (a pointer-wide handle), a short buffer cut
        /// off, and a volume that is not there.
        @Test func volumeParameters() {
            launch()
            #expect(passes(sdk_test_vol_parms()))
        }

        /// SndAddModifier with native modifiers: initCmd with the init
        /// value, commands changed and passed down the chain, one dropped,
        /// requestNextCmd for another, a modifier's own userInfo, freeCmd
        /// with the channel.
        @Test func soundModifiers() {
            launch()
            #expect(passes(sdk_test_sound_modifier()))
        }

        /// Carbon's CreateCustomWindow and CreateCustomControl with
        /// native definition procedures (no resource), the control's
        /// settings from a Collection, and the Collection Manager's calls.
        @Test func customWindowsAndControls() {
            launch()
            #expect(passes(sdk_test_custom_definitions()))
        }

        /// CustomGetFile and CustomPutFile with native hooks: the dialog
        /// hook's first, null, item and last calls, a file filter that sees
        /// each file's name, a modal filter, the program's own
        /// yourDataPtr back in all of them, Cancel, and a refused UPP.
        @Test func customStandardFile() {
            launch()
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            #expect(passes(sdk_test_custom_file(dir.path)))
        }

        /// The Scrap Manager from native code: PutScrap and GetScrap into a
        /// native handle, InfoScrap, and Carbon's flavours on the same
        /// scrap with a promise kept by a native procedure.
        @Test func scrapManager() {
            launch()
            #expect(passes(sdk_test_scrap()))
        }

        /// The classic print dialogs' hooks: PrDlgMain calls a native init
        /// procedure with the program's THPrint, which extends PrJobInit's
        /// dialog with an item and puts in its own item procedure (calling
        /// the Printing Manager's) and filter.
        @Test func printDialogHooks() {
            launch()
            #expect(passes(sdk_test_print_hooks()))
        }

        /// Definition procedures as native callbacks: a window, a control,
        /// a menu and a list drawn and hit-tested by the program's own
        /// WDEF, CDEF, MDEF and LDEF, records a message points at given as
        /// host copies; a dialog's user item drawn by a native procedure.
        @Test func definitionProcedures() {
            launch()
            #expect(passes(sdk_test_definitions()))
        }

        /// The Printing Manager from native code: a THPrint of the program's
        /// own made valid and kept in step, the dialogs, PrGeneral's
        /// resolutions and orientation, PrJobMerge, a document of two pages
        /// reaching the host's printing, and the Carbon session calls.
        @Test func printingManager() {
            launch()
            #expect(passes(sdk_test_printing()))
        }

        /// Navigation's event procedure hears the panel's start, its answer
        /// (accepted or cancelled, with the user's action) and its end; the
        /// object filter decides what the host's panel offers; callBackUD
        /// comes back pointer-wide.
        @Test func navigationProcedures() {
            launch()
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            #expect(passes(sdk_test_navigation_procs(dir.path)))
        }

        /// MacsBug's break stops a native program at its next Toolbox call.
        @Test func debuggerBreakStopsNativeCode() {
            launch()
            #expect(passes(sdk_test_debugger_break()))
        }

        /// A whole application by BBRun: its Apple event handlers given Open
        /// Documents (--open) and Print Documents (--print), the page printed
        /// to a PDF file (--print-to, the host's renderer), AESend to itself
        /// with the reply waited for and a Quit queued; LaunchApplication's
        /// document reaching the launcher, and the command it would run.
        @Test func applicationEventsAndPrinting() {
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            #expect(passes(sdk_test_application(dir.path) { job, path in
                guard let job, let path else { return 0 }
                let data = ClassicPrint.pdf(job.assumingMemoryBound(to: machine_print_job.self))
                return (try? data.write(to: URL(fileURLWithPath: String(cString: path)))) != nil ? 1 : 0
            }))
        }

        /// The program's pointers and handles are host memory: more than
        /// 4 GB in one block, and handles that keep their meaning.
        @Test func hostMemoryBeyondFourGigabytes() {
            #expect(passes(sdk_test_memory()))
        }

        /// A whole native program: BBRun boots its machine, the script
        /// types into it, and a screenshot is taken on the way.
        @Test func bbRunRunsAProgramWithAScript() {
            let shot = tempDir().appendingPathComponent("native.png").path
            #expect(passes(sdk_test_bbrun(shot)))
            #expect(FileManager.default.fileExists(atPath: shot))
        }

        /// A windowed run as the shell's host makes it, with a host of the
        /// test's own: BBRun hands it the stub and the options, main runs on
        /// a thread of its own that owns the machine, reads the input the
        /// host posts while it waits, and its return stops the machine as a
        /// quit.
        @Test func bbRunWithoutHeadlessUsesTheWindowedHost() {
            #expect(passes(sdk_test_bbrun_windowed()))
        }
    }
}
