// A background run (bluebox run --background, the Talking Moose's): the
// host's own items in its status item menu, and the user's presses in other
// applications as activity.

#if canImport(AppKit)
import AppKit
import Testing
@testable import BlueBoxShell

@Suite(.serialized) struct BackgroundMenu {
    @Test @MainActor func statusItemHasNoSavePoints() {
        let kept = hibernateContext
        defer { hibernateContext = kept }
        hibernateContext = HibernateContext(app: "/Moose Folder/Moose1.21", args: [], title: "Talking Moose",
                                            screen: [512, 342], depth: 1, display: "")
        let titles = { (items: [NSMenuItem]) in items.map(\.title) }
        let app = titles(Suspender.shared.menuItems(title: "Talking Moose"))
        #expect(app.contains("Make Save Point"))
        #expect(app.contains("Restore Save Point"))
        let status = titles(Suspender.shared.menuItems(title: "Talking Moose", quitKeys: false, savePoints: false))
        #expect(!status.contains("Make Save Point"))
        #expect(!status.contains("Restore Save Point"))
        #expect(status.contains("Hibernate Talking Moose"))
        #expect(status.contains("Quit Talking Moose"))
    }
}

/// Each press elsewhere is activity once, when it is first seen; the clicks
/// that work the program's own status item menu aren't; nobody at the host
/// is activity once a second.
@Suite struct ActivityElsewhere {
    @Test func aPressCountsOnce() {
        var a = ElsewhereActivity()
        let t = Date(timeIntervalSinceReferenceDate: 1000)
        func note(_ now: Date, _ sincePress: TimeInterval, away: Bool = false) -> Bool {
            a.note(now: now, sincePress: sincePress, away: away)
        }
        #expect(!note(t, .infinity))      // nothing pressed yet
        #expect(note(t, 0.2))             // a click, seen
        // Looked at again and again while the program speaks: the same click.
        for k in 1...90 {
            let now = t.addingTimeInterval(Double(k) / 60)
            #expect(!note(now, 0.2 + Double(k) / 60 + 0.004))
        }
        #expect(note(t.addingTimeInterval(2), 0.1)) // a key pressed later
    }

    @Test func theProgramsOwnMenuIsNotElsewhere() {
        var a = ElsewhereActivity()
        let t = Date(timeIntervalSinceReferenceDate: 1000)
        func note(_ now: Date, _ sincePress: TimeInterval, away: Bool = false) -> Bool {
            a.note(now: now, sincePress: sincePress, away: away)
        }
        a.seen(upTo: t) // the status item's menu opened, Tell a Joke chosen, closed
        #expect(!note(t.addingTimeInterval(0.02), 0.05))
        #expect(!note(t.addingTimeInterval(1), 1.03))
        #expect(note(t.addingTimeInterval(3), 0.5))
    }

    @Test func nobodyThereOnceASecond() {
        var a = ElsewhereActivity()
        let t = Date(timeIntervalSinceReferenceDate: 1000)
        func note(_ now: Date, _ sincePress: TimeInterval, away: Bool = false) -> Bool {
            a.note(now: now, sincePress: sincePress, away: away)
        }
        #expect(note(t, 100, away: true))
        #expect(!note(t.addingTimeInterval(0.5), 100, away: true))
        #expect(note(t.addingTimeInterval(1), 100, away: true))
        // Back, nothing pressed since before: no activity.
        #expect(!note(t.addingTimeInterval(1.5), 101.5))
    }
}
#endif
