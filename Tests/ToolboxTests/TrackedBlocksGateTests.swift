import Foundation
import Testing

/// The gate between the suites beside BlueBox and those taking snapshots
/// (Support.swift says why), and the marks on the suites.
@Suite(.trackedBlocks) struct TrackedBlocksGateTests {
    static let folder = URL(fileURLWithPath: #filePath).deletingLastPathComponent()

    static func sources() throws -> [(String, String)] {
        try FileManager.default.contentsOfDirectory(atPath: folder.path).filter { $0.hasSuffix(".swift") }.sorted()
            .map { ($0, try String(contentsOf: folder.appendingPathComponent($0), encoding: .utf8)) }
    }

    /// Every suite outside BlueBox shares the tracked blocks' list.
    @Test func suitesBesideBlueBoxAreMarked() throws {
        for (name, text) in try Self.sources() {
            for line in text.split(separator: "\n") where line.hasPrefix("@Suite") && !line.contains("enum BlueBox") {
                #expect(line.contains(".trackedBlocks"), "\(name): \(line)")
            }
        }
    }

    /// A file that takes or puts back snapshots has its suite hold the list alone.
    @Test func snapshotSuitesAreMarked() throws {
        let calls = ["hb_save_", "hb_restore_", "hb_scan(", "machine_savepoint_take(", "machine_savepoint_restore(",
                     "machine_hibernate_save(", "machine_hibernate_restore("]
        var found = 0
        for (name, text) in try Self.sources() where name != "TrackedBlocksGateTests.swift" {
            guard calls.contains(where: { text.contains($0) }) else { continue }
            found += 1
            #expect(text.contains(".snapshots) struct"), "\(name) takes snapshots in a suite not marked .snapshots")
        }
        #expect(found >= 7)
    }

    /// Here, beside BlueBox: shared, and no snapshot's test is running.
    @Test func sharesTheList() async {
        #expect(await TrackedBlocksGate.shared.sharing >= 1)
        #expect(await !TrackedBlocksGate.shared.held)
    }

    @Test func aloneWaitsForThoseSharing() async {
        let gate = TrackedBlocksGate()
        await gate.enter(alone: false)
        await gate.enter(alone: false)
        let alone = Task {
            await gate.enter(alone: true)
            return await gate.sharing
        }
        while await gate.queued < 1 { await Task.yield() }
        // asked for after the one alone: waits for it, though the list is shared now
        let later = Task {
            await gate.enter(alone: false)
            return await gate.held
        }
        while await gate.queued < 2 { await Task.yield() }
        #expect(await !gate.held)
        await gate.leave(alone: false)
        #expect(await !gate.held)
        await gate.leave(alone: false)
        #expect(await alone.value == 0)
        #expect(await gate.held)
        #expect(await gate.queued == 1)
        await gate.leave(alone: true)
        #expect(await later.value == false)
        await gate.leave(alone: false)
        #expect(await gate.sharing == 0)
        #expect(await !gate.held)
    }
}

extension BlueBox {
    /// A snapshot's suite: the list alone, for each test.
    @Suite(.serialized, .snapshots) struct TrackedBlocksAlone {
        @Test func holdsTheListAlone() async {
            #expect(await TrackedBlocksGate.shared.held)
            #expect(await TrackedBlocksGate.shared.sharing == 0)
        }
    }
}
