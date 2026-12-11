// The Linux host (M12): the classic screen in a GTK 4 window, by
// Sources/HostGTK's C.  A run that isn't headless comes here when there is
// a display (DISPLAY or WAYLAND_DISPLAY); without one it runs headless.
//
// For trying it without a person: BLUEBOX_GTK_SNAP=FILE writes a PNG of
// the window BLUEBOX_GTK_SNAP_AFTER seconds in (default 5), and
// BLUEBOX_GTK_QUIT_AFTER=N asks the program to quit N seconds in.

#if os(Linux)
import Foundation
import BlueBoxHost
import HostGTK
import Toolbox

/// Whether this run gets a window: not headless, and a display to show it on.
func gtkWindowAvailable() -> Bool { gtkhost_available() }

/// The host's monitors (x, y, width, height in the desktop's pixels), in
/// GDK's order; none without a display.
func gtkMonitors() -> [(x: Int, y: Int, w: Int, h: Int)] {
    guard gtkhost_available() else { return [] }
    var r = [Int32](repeating: 0, count: 16 * 4)
    let n = min(Int(gtkhost_monitors(&r, 16)), 16)
    return (0..<n).map { (Int(r[$0 * 4]), Int(r[$0 * 4 + 1]), Int(r[$0 * 4 + 2]), Int(r[$0 * 4 + 3])) }
}

/// bluebox screensaver --fullscreen's monitors: the Mac screen's parts
/// (left, top, right, bottom), each shown on the host's monitor in turn
/// (none: the whole screen on the first).
nonisolated(unsafe) var fullscreenMonitors: [(Int, Int, Int, Int)] = []

/// A display is named (DISPLAY or WAYLAND_DISPLAY), without opening it.
func gtkDisplayNamed(_ env: [String: String] = ProcessInfo.processInfo.environment) -> Bool {
    !(env["DISPLAY"] ?? "").isEmpty || !(env["WAYLAND_DISPLAY"] ?? "").isEmpty
}

/// The program in a window until it quits; the process then exits.
/// Rootless (each of the program's windows a window of the host's) or the
/// screen in a window.
func runGTKHost(title: String, scale: Double, rootless: Bool, script: [String]) -> Never {
    queueScript(script, start: machine_instruction_count())
    let env = ProcessInfo.processInfo.environment
    let snap = env["BLUEBOX_GTK_SNAP"]
    var options = gtkhost_options()
    options.scale = Int32(max(1, min(4, scale.rounded())))
    options.rootless = rootless
    options.fullscreen = hostFullScreen
    // The shell's requests and the host's own (suspend, hibernate, front).
    MainActor.assumeIsolated { GTKRunControl.shared.start() }
    // Sound, music, speech and printing, as HostWindow.swift installs them
    // on macOS: PipeWire's ClassicAudio and ClassicSoundInput (silent with
    // no PipeWire server; headless --sound offline or host installed it
    // already), FluidSynth's ClassicMusic mixed into it and the ALSA
    // sequencer's ClassicMIDI (none without them), speech-dispatcher
    // unless --speech chose already (its record:FILE included), and the
    // Chooser's printers with GTK's print dialog as the print panel.
    if soundRecord == nil && !soundOffline && !soundHost {
        ClassicAudio.shared.install()
        ClassicMusic.shared.install()
    }
    ClassicSoundInput.shared.install()
    ClassicMIDI.shared.install()
    if !speechGiven { installSpeechd() }
    installPrintHandlers()
    linuxPrintPanel = { job, pdf in
        let title = withUnsafeBytes(of: job.pointee.title) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let file = FileManager.default.temporaryDirectory
            .appendingPathComponent("bluebox-print-\(getpid())-\(UInt32.random(in: 0...UInt32.max)).pdf")
        guard (try? pdf.write(to: file)) != nil else { return false }
        defer { try? FileManager.default.removeItem(at: file) }
        return gtkhost_print_pdf(file.path, title.isEmpty ? URL(fileURLWithPath: CommandLine.arguments[0]).lastPathComponent : title,
                                 job.pointee.save_pdf)
    }
    options.snap_after = env["BLUEBOX_GTK_SNAP_AFTER"].flatMap(Double.init) ?? 5
    options.quit_after = env["BLUEBOX_GTK_QUIT_AFTER"].flatMap(Double.init) ?? 0
    // The screen saver over the whole display (ScreenSaver.swift).
    options.fullscreen = hostFullScreen
    let rects = fullscreenMonitors.flatMap { [Int32($0.0), Int32($0.1), Int32($0.2), Int32($0.3)] }
    options.nmonitors = Int32(fullscreenMonitors.count)
    let status = title.withCString { t in
        options.title = t
        return withOptionalCString(snap) { s in
            options.snap_path = s
            return rects.withUnsafeBufferPointer { r in
                options.monitors = r.baseAddress
                return gtkhost_run(&options)
            }
        }
    }
    screensaverReport() // a screen saver's run: what the module did, as headless
    exit(status)
}

private func withOptionalCString<R>(_ s: String?, _ body: (UnsafePointer<CChar>?) -> R) -> R {
    guard let s else { return body(nil) }
    return s.withCString { body($0) }
}
#endif
