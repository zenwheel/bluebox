// Linux host: suspending a windowed run, resuming it, hibernating it,
// bringing it to the front and its debugger, as macOS's Suspender
// (Suspend.swift) and DebuggerConsole (Debugger.swift) do them.
//
// The shell asks through the run's socket (RunControl): a windowed run
// entered in the registry listens on one for its life.  The host's own
// controls ask too (gtkhost_set_ask): the Resume and Hibernate buttons over
// a suspended program's windows, Super-Alt-Ctrl-H (Hibernate) and
// Super-Alt-Ctrl-D (MacsBug).  The answer to Hibernate waits until the
// snapshot is written (the process then ends) or says why it could not be.

#if os(Linux)
import Foundation
import BlueBoxHost
import HostGTK
import Toolbox

/// Work handed to GTK's main loop from any thread (gtkhost_after), as the
/// shell's MainLoopQueue is.
final class HostLoopQueue: @unchecked Sendable {
    static let shared = HostLoopQueue()
    private let lock = NSLock()
    private var work: [Int32: @MainActor () -> Void] = [:]
    private var next: Int32 = 1

    func after(_ ms: Int = 0, _ f: @escaping @MainActor () -> Void) {
        lock.lock()
        let token = next
        next = next == Int32.max ? 1 : next + 1
        work[token] = f
        lock.unlock()
        gtkhost_after(Int32(ms), token)
    }

    func take(_ token: Int32) -> (@MainActor () -> Void)? {
        lock.lock()
        defer { lock.unlock() }
        return work.removeValue(forKey: token)
    }
}

@MainActor final class GTKRunControl {
    static let shared = GTKRunControl()

    private(set) var suspended = false
    private(set) var hibernating = false
    /// Hibernate was asked while the program ran: it goes on if that fails.
    private var resumeIfRefused = false
    private var server: RunControlServer?
    /// Whoever asked for Hibernate (the shell), told once it is done or not.
    private var hibernateAnswer: (@Sendable (RunControlAnswer) -> Void)?

    /// Listen for the shell (a run in the registry only: the shell knows of
    /// no other) and the host's controls.  Before gtkhost_run.
    func start() {
        gtkhost_set_timer { token in
            MainActor.assumeIsolated { HostLoopQueue.shared.take(token)?() }
        }
        gtkhost_set_ask { what in
            MainActor.assumeIsolated {
                let me = GTKRunControl.shared
                switch what {
                case Int32(GTKHOST_ASK_RESUME): me.resume()
                case Int32(GTKHOST_ASK_HIBERNATE): me.hibernate(answer: nil)
                case Int32(GTKHOST_ASK_DEBUGGER): gtkhost_debugger_break()
                default: break
                }
            }
        }
        guard Registration.current != nil else { return }
        let path = RunControl.socketPath(pid: getpid())
        do {
            server = try RunControlServer(path: path) { command, answer in
                HostLoopQueue.shared.after { GTKRunControl.shared.handle(command, answer: answer) }
            }
            atexit { unlink(RunControl.socketPath(pid: getpid())) }
        } catch {
            eprint("bluebox: the shell cannot reach this run: \(error)\n")
        }
    }

    func handle(_ command: RunCommand, answer: @escaping @Sendable (RunControlAnswer) -> Void) {
        switch command {
        case .suspend:
            if machine_halted() { return answer(.refused("it has quit")) }
            suspend()
            answer(.ok)
        case .resume:
            if hibernating { return answer(.refused("it is being hibernated")) }
            resume()
            answer(.ok)
        case .hibernate:
            hibernate(answer: answer)
        case .savepoint:
            savePoint(Int32(MACHINE_SAVEPOINT_SAVE), answer: answer)
        case .restore:
            savePoint(Int32(MACHINE_SAVEPOINT_RESTORE), answer: answer)
        case .quit:
            resume()
            machine_request_quit()
            answer(.ok)
        case .front(let token):
            if let token { token.withCString { gtkhost_present($0) } } else { gtkhost_present(nil) }
            answer(.ok)
        case .debugger:
            guard gtkhost_debugger_enabled() else {
                return answer(.refused("its debugger is off (its Debugger setting: Menu or Stop turns it on)"))
            }
            if suspended { resume() }
            gtkhost_debugger_break()
            answer(.ok)
        }
    }

    // MARK: Save points

    /// Make a save point, or go back to the latest, as Super-Alt-Ctrl-S and
    /// -R do in the window (gtkhost.c's savepoint_key): the shell forwards
    /// the keys for the program whose page is shown, since on macOS the run
    /// owns them.  gtkhost_savepoint pauses, waits for a safe point and runs
    /// HostGTK.swift's gtkSavePoint, which makes or restores the save point
    /// and shows "Saved"/"Restored" (or why not) over the window, the
    /// feedback as when the key is pressed there.  The answer only says the
    /// request was taken; refused where it plainly cannot be.
    private func savePoint(_ action: Int32, answer: @escaping @Sendable (RunControlAnswer) -> Void) {
        if machine_halted() { return answer(.refused("it has quit")) }
        if hibernateContext == nil { return answer(.refused("this run cannot make save points")) }
        if suspended { return answer(.refused("resume it first")) }
        gtkhost_savepoint(action)
        answer(.ok)
    }

    // MARK: Suspending

    /// Whether Hibernate can be chosen now, and why not.
    var hibernation: HibernateAvailability {
        if hibernateContext == nil { return .unavailable("This run cannot be hibernated.") }
        return .current(suspended: suspended, hibernating: hibernating)
    }

    private func showSuspended() {
        var state = hibernation
        // Still stopping at its safe point (the first few milliseconds of a
        // suspension): Hibernate is offered already, since choosing it
        // waits for that stop anyway.  Greyed for those milliseconds, GTK's
        // button under the pointer took no click once it was offered again
        // (under mutter, a click on it right after Suspend did nothing).
        if suspended && !hibernating && hibernateContext != nil && !machine_pause_parked()
            && machine_drain_state() == Int32(MACHINE_DRAIN_GOING) {
            state = .available
        }
        if let why = state.reason {
            why.withCString { gtkhost_show_suspended(suspended, state.enabled, $0) }
        } else {
            gtkhost_show_suspended(suspended, state.enabled, nil)
        }
    }

    /// The machine held still (its clock, sound, music and speech too) and
    /// the windows greyed; the registry says so, which the shell watches.
    func suspend() {
        guard !suspended, !machine_halted() else { return }
        machine_pause()
        suspended = true
        ClassicAudio.shared.setSuspended(true)
        ClassicMusic.shared.setSuspended(true)
        machine_speech_set_suspended(true)
        showSuspended()
        Registration.current?.setState(.suspended)
        watchForPark()
    }

    func resume() {
        guard suspended, !hibernating else { return }
        suspended = false
        showSuspended()
        machine_speech_set_suspended(false)
        ClassicMusic.shared.setSuspended(false)
        ClassicAudio.shared.setSuspended(false)
        machine_unpause()
        Registration.current?.setState(.running)
    }

    /// Once the machine has stopped, Hibernate's state is shown again (it
    /// may have stopped where it cannot be saved).
    private func watchForPark() {
        HostLoopQueue.shared.after(50) {
            let me = GTKRunControl.shared
            guard me.suspended, !me.hibernating else { return }
            if machine_pause_parked() { me.showSuspended() } else { me.watchForPark() }
        }
    }

    // MARK: Hibernating

    /// Suspended first if running, then saved at the safe point and the
    /// process ended; or why not, to whoever asked and in an alert.
    func hibernate(answer: (@Sendable (RunControlAnswer) -> Void)?) {
        guard !hibernating, !machine_halted() else {
            answer?(.refused(hibernating ? "it is being hibernated already" : "it has quit"))
            return
        }
        if hibernateContext == nil {
            answer?(.refused("this run cannot be hibernated"))
            return refused("this run cannot be hibernated")
        }
        if suspended && machine_pause_parked() && !machine_hibernatable() {
            let why = String(cString: machine_drain_reason())
            let text = why.isEmpty ? "it stopped where it cannot be saved; resume it and try again" : why
            answer?(.refused(text))
            return refused(text)
        }
        hibernateAnswer = answer
        resumeIfRefused = !suspended
        if !suspended { suspend() }
        hibernating = true
        showSuspended()
        let started = Date()
        func poll() {
            HostLoopQueue.shared.after(50) {
                let me = GTKRunControl.shared
                // The drain gives up after two seconds and the machine stops
                // where it is; one in a wait of the host's never stops.
                guard machine_pause_parked() || Date().timeIntervalSince(started) > 6 else { return poll() }
                if machine_hibernatable() {
                    me.save()
                } else {
                    let why = String(cString: machine_drain_reason())
                    me.failed(why.isEmpty ? (machine_pause_parked() ? "it stopped where it cannot be saved"
                                                                     : "it did not stop: it is waiting for the host") : why)
                }
            }
        }
        poll()
    }

    /// The snapshot written off the main thread (the machine stands still
    /// meanwhile), then the registry told and the process ended.
    private func save() {
        guard let ctx = hibernateContext else { return failed("this run cannot be hibernated") }
        DispatchQueue.global(qos: .userInitiated).async {
            let result = writeSnapshot(app: ctx.app, runArgs: ctx.args, to: nil)
            HostLoopQueue.shared.after {
                let me = GTKRunControl.shared
                switch result {
                case .success(let saved):
                    print("hibernated: \(saved.path) (\(saved.bytes) bytes in \(saved.ms) ms; stopped at "
                          + "\(saved.record.drainedAt) after \(saved.record.instructions) instructions)")
                    enterHibernated(app: ctx.app, title: ctx.title, snapshot: saved.path)
                    me.server?.stop()
                    me.hibernateAnswer?(.ok)
                    exit(0)
                case .failure(let why):
                    me.failed(why.message)
                }
            }
        }
    }

    private func failed(_ why: String) {
        hibernating = false
        let resumes = resumeIfRefused
        resumeIfRefused = false
        hibernateAnswer?(.refused(why))
        hibernateAnswer = nil
        refused(why, goesOn: resumes)
        if resumes { resume() } else { showSuspended() }
    }

    /// Why it could not be hibernated, in an alert over its windows.
    private func refused(_ why: String, goesOn: Bool = false) {
        let title = hibernateContext?.title ?? "The program"
        var text = why.prefix(1).uppercased() + why.dropFirst()
        if !text.hasSuffix(".") && !text.hasSuffix("\u{2026}") { text += "." }
        text += goesOn ? " It goes on running." : suspended ? " It stays suspended." : ""
        eprint("bluebox: \(title) could not be hibernated: \(why)\n")
        gtkhost_message("\(title) could not be hibernated.", text)
    }
}

/// The run's MacsBug console, as macOS's DebuggerConsole.configure decides:
/// there when the program's debugger setting says menu or stop, when
/// --debugger stop was given, or (unless the setting is off) when a C
/// compiler is on the PATH, Linux's sign of a developer's machine as the
/// developer tools are macOS's.  Its key is Super-Alt-Ctrl-D, and the
/// shell's Break into MacsBug.
func configureGTKDebugger(title: String, setting: String?, modeGiven: Bool) {
    let stops = machine_debugger_mode() == Int32(DEBUGGER_STOP)
    if setting == "stop" && !modeGiven { machine_set_debugger(Int32(DEBUGGER_STOP)) }
    guard setting == "menu" || setting == "stop" || stops || (setting != "off" && developerToolsOnPath()) else { return }
    gtkhost_debugger_enable(title)
}

/// A C compiler on the PATH.
func developerToolsOnPath(_ env: [String: String] = ProcessInfo.processInfo.environment) -> Bool {
    let dirs = (env["PATH"] ?? "/usr/bin:/bin").split(separator: ":")
    return dirs.contains { dir in ["cc", "gcc", "clang"].contains { FileManager.default.isExecutableFile(atPath: "\(dir)/\($0)") } }
}
#endif
