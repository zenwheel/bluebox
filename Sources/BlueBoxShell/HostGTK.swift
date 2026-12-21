// The Linux host (M12): the classic screen in a GTK 4 window, by
// Sources/HostGTK's C.  A run that isn't headless comes here when there is
// a display (DISPLAY or WAYLAND_DISPLAY); without one it runs headless.
//
// For trying it without a person: BLUEBOX_GTK_SNAP=FILE writes a PNG of
// the window BLUEBOX_GTK_SNAP_AFTER seconds in (default 5), and
// BLUEBOX_GTK_QUIT_AFTER=N asks the program to quit N seconds in;
// rootless, BLUEBOX_GTK_ZOOM=S1,S2,... clicks the front window's maximize
// (its zoom box) at those seconds (gtkhost.c's zoom_script).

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

/// The Mac screen the host display's first monitor calls for in rootless
/// mode, at the Blue Box scale: the monitor's work area (GDK logical
/// pixels, from gtkhost_display_size) divided by the scale, plus the classic
/// menu bar's rows on top (never shown, as macOS's are), made a Mac's shape
/// (machine_fit_screen) and never smaller than the smallest Mac screen.  So
/// a window is placed with the first monitor's geometry rather than a fixed
/// size, as macOS's rootless screen covers its main screen's visible area.
/// 1024x768 when there is no display (headless, CI): nothing changes there.
func gtkRootlessMacScreenSize(scale: Double) -> (Int32, Int32) {
    var dw: Int32 = 0, dh: Int32 = 0
    guard gtkhost_display_size(&dw, &dh), dw > 0, dh > 0 else { return (1024, 768) }
    let s = scale < 1 ? 1 : scale
    var w = Int32((Double(dw) / s).rounded(.down))
    var h = Int32((Double(dh) / s).rounded(.down)) + machine_menu_bar_height()
    machine_fit_screen(&w, &h)
    return (max(w, 512), max(h, 342))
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
/// together: on Wayland, rootless, whether windows that belong together
/// go on the whole screen (gtkhost_options.together: 1 from the start,
/// -1 never, 0 once two show).
/// Rootless, told why when the program goes to the whole screen because it
/// wants it (the run makes that its display setting, as on macOS).
nonisolated(unsafe) var gtkWholeScreenChosen: ((String) -> Void)?

/// whole: rootless, on the whole screen from the start (display whole).
/// staysRootless: never the whole screen because the program wants it (its
/// display setting rootless, as macOS keeps it).
func runGTKHost(title: String, scale: Double, rootless: Bool, whole: Bool = false, staysRootless: Bool = false,
                together: Int32 = 0, script: [String]) -> Never {
    // Someone is watching: the machine's clock is the wall's, its waits the
    // host's, as runHostWindow has it on macOS.  Left on the instructions'
    // clock, a game timed by Ticks ran hundreds of times too fast.
    machine_attach_host(true)
    // The highlight colour's host setting (or none): the desktop's accent.
    if highlightFollowsHost { followDesktopAccent() }
    queueScript(script, start: machine_instruction_count())
    let env = ProcessInfo.processInfo.environment
    let snap = env["BLUEBOX_GTK_SNAP"]
    var options = gtkhost_options()
    options.scale = [1, 1.5, 2, 3].contains(scale) ? scale : max(1, min(4, scale.rounded()))
    options.rootless = rootless
    options.together = together
    options.stays_rootless = staysRootless
    options.whole = whole
    if gtkWholeScreenChosen != nil {
        options.whole_chosen = { why in
            guard let why else { return }
            let text = String(cString: why)
            gtkWholeScreenChosen?(text)
            gtkWholeScreenChosen = nil // once a run
        }
    }
    // However it went to the whole screen (wanted, windows that belong
    // together, from the start), a snapshot from now on says so.
    options.whole_shown = {
        if hibernateContext?.display == "rootless" { hibernateContext?.display = "whole" }
    }
    options.fullscreen = hostFullScreen
    // The shell's requests and the host's own (suspend, hibernate, front).
    MainActor.assumeIsolated { GTKRunControl.shared.start() }
    // Sound, music, speech and printing, as HostWindow.swift installs them
    // on macOS: PipeWire's ClassicAudio and ClassicSoundInput (silent with
    // no PipeWire server; headless --sound offline or host installed it
    // already), FluidSynth's ClassicMusic mixed into it and the ALSA
    // sequencer's ClassicMIDI (none without them), speech-dispatcher
    // unless --speech chose already (its record:FILE included), and the
    // Chooser's printers with GTK's print dialog as the print panel and its
    // page setup dialog as Page Setup's, the locale's paper the default.
    if soundRecord == nil && !soundOffline && !soundHost {
        ClassicAudio.shared.install()
        ClassicMusic.shared.install()
    }
    ClassicSoundInput.shared.install()
    ClassicMIDI.shared.install()
    if !speechGiven { installSpeechd() }
    var page = machine_page_setup()
    gtkhost_page_defaults(&page)         // the locale's paper, as macOS takes the default printer's
    machine_set_page_defaults(&page)
    linuxPageSetup = { gtkhost_page_setup(&$0) }
    linuxPrintPanel = { job in
        let named = withUnsafeBytes(of: job.pointee.title) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let title = named.isEmpty ? URL(fileURLWithPath: CommandLine.arguments[0]).lastPathComponent : named
        if job.pointee.save_pdf { // the job dialog's Save as PDF
            let file = FileManager.default.temporaryDirectory
                .appendingPathComponent("bluebox-print-\(getpid())-\(UInt32.random(in: 0...UInt32.max)).pdf")
            guard (try? ClassicPrint.pdf(job).write(to: file)) != nil else { return false }
            defer { try? FileManager.default.removeItem(at: file) }
            return gtkhost_print_pdf(file.path, title)
        }
        let (pages, size) = ClassicPrint.recordings(job)
        defer { ClassicPrint.freeRecordings(pages) }
        let raw: [UnsafeMutableRawPointer?] = pages.map { UnsafeMutableRawPointer($0) }
        return raw.withUnsafeBufferPointer { b in
            gtkhost_print_pages(b.baseAddress, Int32(pages.count), Double(size.width), Double(size.height), title,
                                job.pointee.copies)
        }
    }
    installPrintHandlers()
    // Save points: the keys (Super-Alt-Ctrl-S and -R) and --keys savepoint
    // and restore steps, done by gtkSavePoint once the machine has stopped.
    if hibernateContext != nil {
        gtkhost_set_savepoint_handler(gtkSavePoint)
        machine_set_savepoint_handler({ action, _ in gtkhost_savepoint(action) }, nil)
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
    // As macOS's host does when the machine stops: a program that asked
    // for another depth starts again at it (returns only if it didn't;
    // TRISTAN's "requires 256 colors" alert ended the run unseen), and any
    // other stop but a quit is said, the run ending with status 1.
    if status == 0 && machine_halted() {
        relaunchAtWantedDepth()
        if reportUnexpectedStop() { exit(1) }
    }
    exit(status)
}

/// The desktop's accent colour (GNOME's, through the settings portal) as
/// the highlight colour and the accent, followed as it changes, as macOS's
/// host follows its own (useHostSelectionColor).  With none, the Mac's own
/// lavender stays.
func followDesktopAccent() {
    var rgb = [Double](repeating: 0, count: 3)
    if accent_read(&rgb) { useDesktopAccent(rgb[0], rgb[1], rgb[2]) }
    accent_follow { r, g, b in useDesktopAccent(r, g, b) }
}

private func useDesktopAccent(_ r: Double, _ g: Double, _ b: Double) {
    let c = hostAccentColors(r, g, b)
    machine_set_hilite_color(c.hilite.0, c.hilite.1, c.hilite.2)
    machine_set_accent_color(c.accent.0, c.accent.1, c.accent.2)
}

/// A save point made or gone back to, on GTK's thread with the machine
/// stopped (as SavePointer does on macOS): taken here and written on
/// another thread while the program goes on; gone back to here, where the
/// host reads nothing of the machine meanwhile.
private func gtkSavePoint(_ action: Int32, _ parked: Bool) {
    guard let ctx = hibernateContext else { machine_unpause(); return }
    if action == Int32(MACHINE_SAVEPOINT_SAVE) {
        guard parked && machine_hibernatable() else {
            var why = String(cString: machine_drain_reason())
            if why.isEmpty { why = parked ? "it stopped where it cannot be saved" : "it did not stop: it is waiting for the host" }
            machine_unpause()
            return finished("No save point: \(why)", failed: true)
        }
        let taken = takeSavePoint(app: ctx.app, runArgs: ctx.args)
        machine_unpause() // taken: the program goes on while it is written
        switch taken {
        case .failure(let p): finished("No save point: \(p.message)", failed: true)
        case .success(let held):
            DispatchQueue.global(qos: .utility).async {
                switch writeSavePoint(held) {
                case .success(let bytes):
                    heldSavePoint = held
                    print("save point: \(held.path) (\(bytes) bytes; stopped at \(held.record.drainedAt))")
                    enterSavePoint(app: ctx.app, title: ctx.title, snapshot: held.path)
                    finished("Saved")
                case .failure(let p):
                    finished("No save point: \(p.message)", failed: true)
                }
            }
        }
        return
    }
    guard let choice = latestSavePoint() else {
        machine_unpause()
        return finished("No save point to go back to", failed: true)
    }
    guard parked && machine_drain_at_safe_point() else {
        let why = String(cString: machine_drain_reason())
        machine_unpause()
        return finished("Could not go back: " + (why.isEmpty ? "it did not stop where it can be" : why), failed: true)
    }
    // The host's own players first: what they hold is the timeline left
    // behind (the save point's queued sound is given again).
    ClassicAudio.shared.stopAll()
    let result = restoreSavePoint(choice)
    machine_unpause()
    switch result {
    case .success(let held):
        print("restored: \(held.path) at instruction \(machine_instruction_count())")
        finished("Restored")
    case .failure(let p):
        finished("Could not go back: \(p.message)", failed: true)
    }
}

/// "Saved", "Restored" or why not, for a moment over the program's windows.
private func finished(_ message: String, failed: Bool = false) {
    if failed { FileHandle.standardError.write("bluebox: \(message)\n".data(using: .utf8)!) }
    gtkhost_toast(message)
}

private func withOptionalCString<R>(_ s: String?, _ body: (UnsafePointer<CChar>?) -> R) -> R {
    guard let s else { return body(nil) }
    return s.withCString { body($0) }
}
#endif
