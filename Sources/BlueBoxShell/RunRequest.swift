// What the shell asks of a run besides Suspend and Resume (SuspendNotice):
// hibernate, quit, and save its screen to a file, for Blue Box.app's
// scripting (Scripting.swift).  Distributed notifications, as Suspend's:
// the shell asks a run by its process ID, and the run answers with its own.

#if canImport(AppKit)
import AppKit
import Toolbox

enum RunRequest {
    /// Shell to run: object the run's process ID, userInfo ["do": what,
    /// "path": a screenshot's file, "token": the answer's].
    static let request = Notification.Name("local.bluebox.run.request")
    /// Run to shell: object its process ID, userInfo ["token": the
    /// request's, "ok": Bool, "message": why not].
    static let answer = Notification.Name("local.bluebox.run.answer")

    enum What: String { case hibernate, quit, screenshot }

    static func ask(pid: Int32, _ what: What, path: String? = nil, token: String = UUID().uuidString) {
        var info: [String: Any] = ["do": what.rawValue, "token": token]
        if let path { info["path"] = path }
        DistributedNotificationCenter.default().postNotificationName(request, object: String(pid), userInfo: info,
                                                                     deliverImmediately: true)
    }

    static func tell(token: String, ok: Bool, message: String = "") {
        DistributedNotificationCenter.default().postNotificationName(
            answer, object: String(getpid()), userInfo: ["token": token, "ok": ok, "message": message],
            deliverImmediately: true)
    }

    /// Hibernate refused (Suspender.refused): said to whoever asked, by a
    /// token of "hibernate".
    static func tellRefused(_ why: String) { tell(token: "hibernate", ok: false, message: why) }

    /// The run's side (Suspender.listen): Hibernate as its menu's, Quit as
    /// its menu's (a suspended program resumed first), and its screen
    /// written as a PNG.
    @MainActor static func listen() {
        DistributedNotificationCenter.default().addObserver(forName: request, object: String(getpid()),
                                                            queue: .main) { note in
            guard let what = (note.userInfo?["do"] as? String).flatMap(What.init(rawValue:)) else { return }
            let token = note.userInfo?["token"] as? String ?? ""
            let path = note.userInfo?["path"] as? String
            MainActor.assumeIsolated {
                switch what {
                case .hibernate: Suspender.shared.hibernate()
                case .quit: Suspender.shared.quit()
                case .screenshot:
                    guard let path else { return tell(token: token, ok: false, message: "no file was given") }
                    let ok = machine_screenshot(path)
                    tell(token: token, ok: ok, message: ok ? "" : "the screen could not be written to \(path)")
                }
            }
        }
    }
}
#endif
