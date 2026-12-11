// The screen saver on Linux desktops (IdleSaver.swift): the daemon's
// decisions driven by made-up idle sources, one that tells (as GNOME's
// Mutter and Wayland's ext-idle-notify-v1 do) and one that is read (X11's
// MIT-SCREEN-SAVER, org.freedesktop.ScreenSaver), with the desktop's lock
// and inhibitors; the settings file; the autostart entry and xscreensaver's
// line.  Plain Swift, so they run on macOS too.

import Foundation
import Testing
@testable import BlueBoxShell

/// A session's idle time as a read source sees it: input at the times
/// given, read whenever the decider asks.
private struct FakeReadSession {
    var inputs: [Int]    // when input came (ms)
    func idle(at t: Int) -> Int { t - (inputs.last { $0 <= t } ?? 0) }
}

/// The decider run against a read source until `until`, as the daemon's
/// loop runs it: each .checkAfter's read fed back; what it did, by time.
private func runRead(_ d: inout IdleSaverDecider, _ session: FakeReadSession, until: Int,
                     events: [Int: IdleSaverDecider.Event] = [:]) -> [(Int, IdleSaverDecider.Action)] {
    var log: [(Int, IdleSaverDecider.Action)] = []
    var nextCheck: Int?
    func take(_ actions: [IdleSaverDecider.Action], at t: Int) {
        for a in actions {
            if case .checkAfter(let ms) = a { nextCheck = t + ms } else { log.append((t, a)) }
        }
    }
    take(d.start(), at: 0)
    var t = 0
    while t <= until {
        if let e = events[t] { take(d.handle(e, now: t), at: t) }
        if let c = nextCheck, c <= t {
            nextCheck = nil
            take(d.handle(.idleTime(session.idle(at: t)), now: t), at: t)
        }
        t += 100
    }
    return log
}

@Suite struct IdleSaverDecisions {
    // A source that tells: armed with the delay, the saver at idled, once.
    @Test func aTellingSourceStartsTheSaverOncePerIdle() {
        var d = IdleSaverDecider(delay: 60_000, tells: true)
        #expect(d.start() == [.arm(60_000)])
        #expect(d.handle(.idled, now: 60_000) == [.startSaver])
        #expect(d.state == .saving)
        // A second idled while it runs (another watch) changes nothing.
        #expect(d.handle(.idled, now: 61_000) == [])
        // Input: the saver closes itself; it ended, and the grace after it is nothing.
        #expect(d.handle(.resumed, now: 70_000) == [.graceAfter(IdleSaverDecider.grace)])
        #expect(d.handle(.saverEnded, now: 70_100) == [])
        #expect(d.handle(.graceOver, now: 71_500) == [])
        #expect(d.state == .waiting)
        // Idle again: again.
        #expect(d.handle(.idled, now: 130_100) == [.startSaver])
    }

    // Input the saver's window didn't have (on Wayland a window nobody
    // activated may not get the keyboard): stopped after the grace.
    @Test func aSaverThatMissedTheInputIsStopped() {
        var d = IdleSaverDecider(delay: 5_000, tells: true)
        _ = d.start()
        #expect(d.handle(.idled, now: 5_000) == [.startSaver])
        #expect(d.handle(.resumed, now: 9_000) == [.graceAfter(IdleSaverDecider.grace)])
        #expect(d.handle(.graceOver, now: 10_500) == [.stopSaver])
        #expect(d.handle(.saverEnded, now: 10_600) == [])
        // A read source: the idle time going back is the input.
        var r = IdleSaverDecider(delay: 5_000, tells: false)
        _ = r.start()
        #expect(r.handle(.idleTime(5_000), now: 5_000) == [.startSaver, .checkAfter(IdleSaverDecider.idlePoll)])
        #expect(r.handle(.idleTime(6_000), now: 6_000) == [.checkAfter(IdleSaverDecider.idlePoll)])
        #expect(r.handle(.idleTime(200), now: 7_000) == [.graceAfter(IdleSaverDecider.grace), .checkAfter(4_800)])
        #expect(r.handle(.graceOver, now: 8_500) == [.stopSaver])
    }

    // The saver ending by itself (the module stopped) doesn't bring it back
    // until there has been input and the session is idle again.
    @Test func aSaverThatEndsByItselfWaitsForInput() {
        var d = IdleSaverDecider(delay: 5_000, tells: true)
        _ = d.start()
        #expect(d.handle(.idled, now: 5_000) == [.startSaver])
        #expect(d.handle(.saverEnded, now: 6_000) == [])
        #expect(d.state == .spent)
        #expect(d.handle(.check, now: 40_000) == [])
        #expect(d.handle(.idled, now: 50_000) == [])
        #expect(d.handle(.resumed, now: 60_000) == [])
        #expect(d.handle(.idled, now: 65_000) == [.startSaver])
    }

    // The desktop's lock: the saver goes when it comes up, and doesn't
    // start while it is up; after it (input to unlock), as before.
    @Test func theLockStopsTheSaverAndKeepsItAway() {
        var d = IdleSaverDecider(delay: 5_000, tells: true)
        _ = d.start()
        #expect(d.handle(.idled, now: 5_000) == [.startSaver])
        #expect(d.handle(.locked(true), now: 10_000) == [.stopSaver])
        #expect(d.handle(.locked(true), now: 10_000) == []) // again, from the other path
        #expect(d.handle(.saverEnded, now: 10_050) == [])
        // Idle at the lock screen: nothing (held, asked again later).
        #expect(d.handle(.resumed, now: 12_000) == [])
        #expect(d.handle(.idled, now: 17_000) == [.checkAfter(IdleSaverDecider.holdRecheck)])
        #expect(d.state == .held)
        #expect(d.handle(.check, now: 47_000) == [.checkAfter(IdleSaverDecider.holdRecheck)])
        // Unlocked (with input), then idle again.
        #expect(d.handle(.locked(false), now: 50_000) == [])
        #expect(d.handle(.resumed, now: 50_000) == [])
        #expect(d.handle(.idled, now: 55_000) == [.startSaver])
    }

    // Locked from the start (the daemon started under the lock).
    @Test func lockedFromTheStart() {
        var d = IdleSaverDecider(delay: 5_000, tells: true, locked: true)
        _ = d.start()
        #expect(d.handle(.idled, now: 5_000) == [.checkAfter(IdleSaverDecider.holdRecheck)])
        #expect(d.handle(.locked(false), now: 6_000) == [])
        // Still idle and no longer locked: the held saver starts at its next look.
        #expect(d.handle(.check, now: 35_000) == [.startSaver])
    }

    // A program inhibiting idleness (a video): held, asked again every half
    // minute while the session stays idle; started once it lets go.
    @Test func anInhibitorHoldsTheSaver() {
        final class Flag: @unchecked Sendable { var on = true }
        let video = Flag()
        var d = IdleSaverDecider(delay: 5_000, tells: true)
        d.inhibited = { video.on }
        _ = d.start()
        #expect(d.handle(.idled, now: 5_000) == [.checkAfter(IdleSaverDecider.holdRecheck)])
        #expect(d.handle(.check, now: 35_000) == [.checkAfter(IdleSaverDecider.holdRecheck)])
        video.on = false
        #expect(d.handle(.check, now: 65_000) == [.startSaver])
        // Input while held: back to waiting, a stale check does nothing.
        var e = IdleSaverDecider(delay: 5_000, tells: true)
        e.inhibited = { true }
        _ = e.start()
        _ = e.handle(.idled, now: 5_000)
        _ = e.handle(.resumed, now: 6_000)
        #expect(e.handle(.check, now: 35_000) == [])
    }

    // A read source: read when the delay could next be reached, the saver
    // when it is, then every second while idle; input (the idle time going
    // back) and the next idle period bring it once more.
    @Test func aReadSourceIsReadWhenItCouldBeIdle() {
        var d = IdleSaverDecider(delay: 10_000, tells: false)
        let session = FakeReadSession(inputs: [0, 3_000, 30_000])
        let log = runRead(&d, session, until: 50_000, events: [25_000: .saverEnded])
        let starts = log.filter { $0.1 == .startSaver }.map(\.0)
        // Idle from 3 s: 13 s; input at 30 s, idle again at 40 s.
        #expect(starts.count == 2)
        #expect(starts.first.map { (13_000...14_000).contains($0) } == true)
        #expect(starts.last.map { (40_000...41_100).contains($0) } == true)
    }

    // A read source with the saver ending by itself: not again until input.
    @Test func aReadSourceWaitsForInputAfterTheSaverEnds() {
        var d = IdleSaverDecider(delay: 10_000, tells: false)
        let log = runRead(&d, FakeReadSession(inputs: [0]), until: 60_000, events: [15_000: .saverEnded])
        #expect(log.filter { $0.1 == .startSaver }.count == 1)
        #expect(d.state == .spent)
    }

    // A read source under the lock: held, and started once unlocked if the
    // session is still idle (no input) after the half minute.
    @Test func aReadSourceHeldByTheLock() {
        var d = IdleSaverDecider(delay: 10_000, tells: false, locked: true)
        let log = runRead(&d, FakeReadSession(inputs: [0]), until: 60_000, events: [20_000: .locked(false)])
        let starts = log.filter { $0.1 == .startSaver }.map(\.0)
        #expect(starts.count == 1)
        #expect(starts.first.map { $0 >= 40_000 } == true)
    }

    // The delay changed in the shell: armed again, or read now.
    @Test func aNewDelay() {
        var d = IdleSaverDecider(delay: 60_000, tells: true)
        #expect(d.setDelay(60_000) == [])
        #expect(d.setDelay(120_000) == [.arm(120_000)])
        var r = IdleSaverDecider(delay: 60_000, tells: false)
        #expect(r.setDelay(30_000) == [.checkAfter(0)])
    }

    // org.freedesktop.ScreenSaver's seconds (its draft) or milliseconds (KDE).
    @Test func idleUnitsFromHowFastTheyGrow() {
        var s = IdleUnits()
        _ = s.milliseconds(5, now: 0)
        _ = s.milliseconds(6, now: 1_000)
        #expect(s.milliseconds(8, now: 3_000) == 8_000)
        #expect(s.factor == 1_000)
        var m = IdleUnits()
        _ = m.milliseconds(5_000, now: 0)
        #expect(m.milliseconds(8_000, now: 3_000) == 8_000)
        #expect(m.factor == 1)
        // Input before it is known starts it over.
        var r = IdleUnits()
        _ = r.milliseconds(50, now: 0)
        _ = r.milliseconds(1, now: 2_500)
        #expect(r.factor == nil)
        _ = r.milliseconds(4, now: 5_500)
        #expect(r.factor == 1_000)
    }
}

@Suite struct IdleSaverSettings {
    @Test func theSettingsFileRoundTrips() throws {
        let folder = NSTemporaryDirectory() + "bluebox-saver-\(UUID().uuidString)"
        defer { try? FileManager.default.removeItem(atPath: folder) }
        #expect(ScreenSaverPreferences.read(dataFolder: folder) == nil)
        let p = ScreenSaverPreferences(delay: 3, modules: ["/a/Flying Toasters"], every: 2, random: true, sound: true)
        try p.write(dataFolder: folder)
        #expect(ScreenSaverPreferences.read(dataFolder: folder) == p)
        #expect(FileManager.default.fileExists(atPath: folder + "/Screen Saver.json"))
        // Defaults.
        let d = ScreenSaverPreferences()
        #expect(d.delayMinutes == 10 && d.everyMinutes == 5)
    }

    @Test func theModulesTakingTurnsAndTheSaversArguments() {
        let all = ["/l/Flying Toasters", "/l/Fish", "/l/Warp"]
        var p = ScreenSaverPreferences()
        #expect(p.turnModules(available: all, exists: { _ in true }) == all)
        p.modules = ["/l/Fish", "/gone/Rain"]
        #expect(p.turnModules(available: all, exists: { $0.hasPrefix("/l/") }) == ["/l/Fish"])
        p.modules = ["/gone/Rain"]
        #expect(p.turnModules(available: all, exists: { $0.hasPrefix("/l/") }) == all)
        #expect(p.saverArguments([]) == nil)
        #expect(p.saverArguments(["/l/Fish"]) == ["screensaver", "/l/Fish", "--fullscreen", "--all-displays"])
        p.sound = true
        p.every = 2
        p.random = true
        #expect(p.saverArguments(all) == ["screensaver"] + all + ["--fullscreen", "--all-displays", "--sound",
                                                                   "--every", "120", "--random"])
    }

    @Test func theAutostartEntry() {
        let text = saverAutostartEntry(blueBox: "/opt/Blue Box/bluebox")
        #expect(text.hasPrefix("[Desktop Entry]\nType=Application\n"))
        #expect(text.contains("\nExec=\"/opt/Blue Box/bluebox\" screensaver --daemon\n"))
        #expect(text.contains("\nX-BlueBox-ScreenSaver=1\n"))
        #expect(saverAutostartPath(configHome: "/h/.config") == "/h/.config/autostart/local.bluebox.ScreenSaver.desktop")
        #expect(xdgConfigHome(["HOME": "/h"]) == "/h/.config")
        #expect(xdgConfigHome(["HOME": "/h", "XDG_CONFIG_HOME": "/x"]) == "/x")
        #expect(xdgConfigHome(["HOME": "/h", "XDG_CONFIG_HOME": "relative"]) == "/h/.config")
    }

    // ~/.xscreensaver's programs list, as xscreensaver 6 writes it.
    @Test func theHackInXScreensaversList() throws {
        let file = """
        mode:\t\trandom
        programs:\t\t\t\t\t\t\t\t      \\
        \t\t\t\t  maze --root\t\t\t\t    \\n\\
        - GL: \t\t\t\t  superquadrics --root\t\t\t    \\n\\
        \t\t\t\t  attraction --root\t\t\t    \\n

        pointerHysteresis: 10
        """
        let added = try #require(xscreensaverAddingHack(file, command: "bluebox-afterdark"))
        let lines = added.components(separatedBy: "\n")
        let i = try #require(lines.firstIndex { $0.hasPrefix("programs:") })
        #expect(lines[i + 1] == "  \"Blue Box After Dark\"  bluebox-afterdark --root \\n\\")
        #expect(lines[i + 2].contains("maze --root"))
        #expect(added.hasSuffix("pointerHysteresis: 10"))
        // Once only; and no list, no change.
        #expect(xscreensaverAddingHack(added, command: "bluebox-afterdark") == nil)
        #expect(xscreensaverAddingHack("mode: off\n", command: "x") == nil)
        // An empty list: the hack its only, last, line.
        let empty = try #require(xscreensaverAddingHack("programs:\nmode: one\n", command: "/b/bluebox screensaver --xscreensaver"))
        #expect(empty == "programs:\t\\\n  \"Blue Box After Dark\"  /b/bluebox screensaver --xscreensaver --root \\n\nmode: one\n")
        #expect(xscreensaverConfigXML.contains("<screensaver name=\"bluebox-afterdark\""))
        // The packages install the same text (packaging/linux/install.sh).
        let repo = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
            .deletingLastPathComponent()
        let installed = try String(contentsOf: repo.appendingPathComponent("packaging/linux/bluebox-afterdark.xml"), encoding: .utf8)
        #expect(installed == xscreensaverConfigXML)
        #expect(xscreensaverConfigXML.contains("<command arg=\"--root\"/>"))
    }
}
