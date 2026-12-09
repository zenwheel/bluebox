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
    // Sound, as HostWindow.swift installs it on macOS. TODO(linuxsnd): the
    // PipeWire ClassicAudio and ClassicSoundInput (Sources/HostSound) come
    // with that branch; once it is applied this compiles in, and the
    // suspend/resume calls (Suspend.swift's setSuspended) apply as they are.
    #if canImport(HostSound)
    ClassicAudio.shared.install()
    ClassicSoundInput.shared.install()
    #endif
    // TODO(linuxspeech): speech-dispatcher comes with that branch; once it
    // is applied, call its installSpeechd() (Commands.swift) here, so
    // windowed runs speak by default as they do on macOS.
    options.snap_after = env["BLUEBOX_GTK_SNAP_AFTER"].flatMap(Double.init) ?? 5
    options.quit_after = env["BLUEBOX_GTK_QUIT_AFTER"].flatMap(Double.init) ?? 0
    let status = title.withCString { t in
        options.title = t
        return withOptionalCString(snap) { s in
            options.snap_path = s
            return gtkhost_run(&options)
        }
    }
    exit(status)
}

private func withOptionalCString<R>(_ s: String?, _ body: (UnsafePointer<CChar>?) -> R) -> R {
    guard let s else { return body(nil) }
    return s.withCString { body($0) }
}
#endif
