import CCore
import ClassicFiles
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

/// Every test that touches the guest arena or the machine runs inside this
/// suite, one at a time: there is a single address space per process.
@Suite(.serialized, .hangWatch) enum BlueBox {}

/// A test that runs on far past any test's time ends the whole run, loudly,
/// with its name: a time limit (.timeLimit) cannot stop a test stuck in
/// synchronous code, and a run on Linux once waited 21 hours in silence.
/// BLUEBOX_TEST_HANG_MINUTES sets the limit (default 20; 0 for none).
struct HangWatchTrait: SuiteTrait, TestTrait, TestScoping {
    var isRecursive: Bool { true }

    func scopeProvider(for test: Test, testCase: Test.Case?) -> Self? { testCase == nil ? nil : self }

    func provideScope(for test: Test, testCase: Test.Case?, performing function: @Sendable () async throws -> Void)
        async throws {
        let id = HangWatch.shared.begin("\(test.id)")
        defer { HangWatch.shared.end(id) }
        try await function()
    }
}

extension Trait where Self == HangWatchTrait {
    static var hangWatch: Self { HangWatchTrait() }
}

final class HangWatch: @unchecked Sendable {
    static let shared = HangWatch()

    private let lock = NSLock()
    private var running: [Int: (name: String, since: Date)] = [:]
    private var next = 0
    private let limit: TimeInterval
    private var watching = false

    private init() {
        let minutes = ProcessInfo.processInfo.environment["BLUEBOX_TEST_HANG_MINUTES"].flatMap(Double.init) ?? 20
        limit = minutes * 60
    }

    func begin(_ name: String) -> Int {
        lock.lock()
        defer { lock.unlock() }
        next += 1
        running[next] = (name, Date())
        if !watching && limit > 0 {
            watching = true
            let t = Thread { [self] in watch() }
            t.name = "HangWatch"
            t.start()
        }
        return next
    }

    func end(_ id: Int) {
        lock.lock()
        running[id] = nil
        lock.unlock()
    }

    private func watch() {
        while true {
            Thread.sleep(forTimeInterval: 10)
            lock.lock()
            let late = running.values.filter { -$0.since.timeIntervalSinceNow > limit }
            lock.unlock()
            guard !late.isEmpty else { continue }
            for t in late {
                FileHandle.standardError.write(Data(
                    "HangWatch: \(t.name) has run for over \(String(format: "%g", limit / 60)) minutes; ending the test run\n".utf8))
            }
            _exit(70)
        }
    }
}

/// The suites outside BlueBox run beside it, and the C they call keeps its
/// memory in tracked blocks (bb_malloc), of which the process has one list.
/// A snapshot takes in every block on it, and putting one back frees every
/// block it did not save: a movie decoding beside HibernateSound had its
/// frames freed under it (QTSorensonQDesignCorpus, a bad free).  So each
/// suite outside BlueBox is marked `.trackedBlocks` (its tests share the
/// list), and each that takes or puts back snapshots `.snapshots` (its
/// tests have the list alone); TrackedBlocksGateTests checks the marks.
struct TrackedBlocksTrait: SuiteTrait, TestTrait, TestScoping {
    let alone: Bool

    var isRecursive: Bool { true }

    /// Each test (each case of one with arguments), not the suite around them.
    func scopeProvider(for test: Test, testCase: Test.Case?) -> Self? { testCase == nil ? nil : self }

    func provideScope(for test: Test, testCase: Test.Case?, performing function: @Sendable () async throws -> Void)
        async throws {
        await TrackedBlocksGate.shared.enter(alone: alone)
        let watched = HangWatch.shared.begin("\(test.id)") // these suites are watched too
        defer { HangWatch.shared.end(watched) }
        do {
            try await function()
        } catch {
            await TrackedBlocksGate.shared.leave(alone: alone)
            throw error
        }
        await TrackedBlocksGate.shared.leave(alone: alone)
    }
}

extension Trait where Self == TrackedBlocksTrait {
    static var trackedBlocks: Self { TrackedBlocksTrait(alone: false) }
    static var snapshots: Self { TrackedBlocksTrait(alone: true) }
}

/// Hibernating reads the binary's own state sections and symbols: Mach-O's
/// or ELF's (hibernate.c); on a host with neither the suites that
/// hibernate are skipped.
extension Trait where Self == ConditionTrait {
    static var hibernates: Self { .enabled(if: hb_available(), "this host has no reader for its binary yet") }

    /// RAVE, QuickDraw 3D and OpenGL draw through the host's renderer
    /// (r3d.h: Metal; none on Linux yet).
    static var renders3D: Self { .enabled(if: r3d_available(), "this host has no 3D renderer yet") }

    /// The host's text services (hostuc.c, hosttext.c: locales, collation,
    /// text breaks, morphemes): Core Foundation's on macOS, ICU's on Linux;
    /// skipped on a host with neither.
    static var hostTextServices: Self {
        #if canImport(Darwin) || os(Linux)
        .enabled(if: true)
        #else
        .disabled("this host has no text services")
        #endif
    }
}

/// Shared by any number, or held alone; taken in the order asked for (a
/// snapshot's test waits for those sharing to end, and later ones wait
/// for it).  Waiting suspends the task, so no thread is held.
actor TrackedBlocksGate {
    static let shared = TrackedBlocksGate()

    private(set) var sharing = 0
    private(set) var held = false
    private var waiting: [(alone: Bool, go: CheckedContinuation<Void, Never>)] = []
    var queued: Int { waiting.count }

    private func fits(_ alone: Bool) -> Bool { !held && (!alone || sharing == 0) }

    private func take(_ alone: Bool) {
        if alone { held = true } else { sharing += 1 }
    }

    func enter(alone: Bool) async {
        if waiting.isEmpty && fits(alone) {
            take(alone)
            return
        }
        await withCheckedContinuation { waiting.append((alone, $0)) }
    }

    func leave(alone: Bool) {
        if alone { held = false } else { sharing -= 1 }
        while let next = waiting.first, fits(next.alone) {
            waiting.removeFirst()
            take(next.alone)
            next.go.resume()
        }
    }
}

func fourCC(_ s: String) -> UInt32 {
    Array(s.utf8).reduce(0) { ($0 << 8) | UInt32($1) }
}

/// Concatenate byte arrays (cheaper to type-check than long `+` chains).
func cat(_ parts: [UInt8]...) -> [UInt8] { parts.flatMap { $0 } }

func be16(_ v: Int) -> [UInt8] { [UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }

struct TestResource {
    var type: String
    var id: Int16
    var name: String? = nil
    var attrs: UInt8 = 0
    var data: [UInt8]
}

/// Build a resource fork in the on-disk format.
func buildFork(_ resources: [TestResource]) -> [UInt8] {
    var data = [UInt8]()
    var offsets = [Int]()
    for r in resources {
        offsets.append(data.count)
        data += be32(UInt32(r.data.count)) + r.data
    }
    // Group by type, keeping first-seen order.
    var types = [String]()
    for r in resources where !types.contains(r.type) { types.append(r.type) }
    var names = [UInt8]()
    var typeList = be16(types.count - 1)
    var refList = [UInt8]()
    let typeListSize = 2 + types.count * 8
    for t in types {
        let members = resources.indices.filter { resources[$0].type == t }
        typeList += cat(Array(t.utf8), be16(members.count - 1), be16(typeListSize + refList.count))
        for i in members {
            let r = resources[i]
            var nameOff = 0xFFFF
            if let n = r.name {
                nameOff = names.count
                names += [UInt8(n.utf8.count)] + Array(n.utf8)
            }
            refList += cat(be16(Int(UInt16(bitPattern: r.id))), be16(nameOff))
            refList += cat([r.attrs], Array(be32(UInt32(offsets[i]))[1...]), be32(0))
        }
    }
    let typeListOffset = 28
    let nameListOffset = typeListOffset + typeList.count + refList.count
    let dataStart = 256
    let mapStart = dataStart + data.count
    let mapLen = nameListOffset + names.count
    let header = cat(be32(UInt32(dataStart)), be32(UInt32(mapStart)), be32(UInt32(data.count)), be32(UInt32(mapLen)))
    let map = cat(header, be32(0), be16(0), be16(0), be16(typeListOffset), be16(nameListOffset),
                  typeList, refList, names)
    return cat(header, [UInt8](repeating: 0, count: dataStart - 16), data, map)
}

/// A 'dcmp' 0 compressed resource around the given compressed body.
func dcmp0Resource(decompressedSize: Int, body: [UInt8]) -> [UInt8] {
    cat([0xA8, 0x9F, 0x65, 0x72], be16(0x12), be16(0x0801), be32(UInt32(decompressedSize)),
        [0x00, 0x00], be16(0), be16(0), body)
}

/// A fresh, empty machine.
/// Tests keep their System Folder out of the user's.
let testSystemFolder = tempDir().appendingPathComponent("System Folder").path
/// and their disk (and the catalog beside it) out of the user's; a test
/// may give another.
let testDisk = tempDir().appendingPathComponent("Macintosh HD").path
nonisolated(unsafe) var testDiskPath = testDisk

/// LToUDP on a port of this test process's own, so that other copies of
/// Blue Box and AppleTalk routers on this host (the standard port, 1954)
/// don't take part in the tests' networks.
let testLToUDPPort = UInt16(20000 + Int(getpid()) % 20000)

/// The machine run on the wall clock from a thread of its own at the
/// user-interactive QoS, as the app runs it (HostWindow, HostRootless): at
/// the default QoS of the test's own thread, a busy host (other test runs
/// beside this one) leaves it waiting for a core for tens of milliseconds
/// at a time, and what a test times on the wall clock is the host's
/// scheduling.  The test's thread waits meanwhile; `body` must not record
/// issues (they belong to the test's task).
func onMachineThread<T>(_ body: () -> T) -> T {
    withoutActuallyEscaping(body) { body in
        let box = MachineThreadBox(body)
        let t = Thread { box.run() }
        t.qualityOfService = .userInteractive
        t.start()
        box.done.wait()
        return box.result!
    }
}

private final class MachineThreadBox<T>: @unchecked Sendable {
    var body: (() -> T)?
    var result: T?
    let done = DispatchSemaphore(value: 0)
    init(_ body: @escaping () -> T) { self.body = body }
    func run() {
        result = body!()
        body = nil // let go of it before the caller's withoutActuallyEscaping ends
        done.signal()
    }
}

/// A value a test shares with a stub's thread, read and written under a
/// lock.  (`x += 1` is a read and a write: fine for a count one thread
/// keeps and the other reads.)
@propertyWrapper final class Locked<T>: @unchecked Sendable {
    private let lock = NSLock()
    private var value: T
    init(wrappedValue: T) { value = wrappedValue }
    var wrappedValue: T {
        get { lock.withLock { value } }
        set { lock.withLock { value = newValue } }
    }
}

/// Waits until `done`, doing `step` (a poll of the stack, say) between
/// looks, for up to `seconds` of the host's time: far more than anything
/// takes, as a loaded or emulated host can keep a stub's thread or the
/// loopback from running for a long while.  Whether it was done.
@discardableResult
func waitUntil(_ seconds: Double = 10, every us: UInt32 = 2000, step: () -> Void = {}, _ done: () -> Bool) -> Bool {
    let until = Date().addingTimeInterval(seconds)
    while !done() {
        if Date() >= until { return false }
        usleep(us)
        step()
    }
    return true
}

/// recv until `n` bytes are in, through interruptions: nil when the
/// connection ends first (errno 0) or fails (errno says why).
func recvAll(_ fd: Int32, _ n: Int) -> [UInt8]? {
    var out = [UInt8](repeating: 0, count: n)
    var got = 0
    while got < n {
        let k = out.withUnsafeMutableBytes { recv(fd, $0.baseAddress! + got, n - got, 0) }
        if k < 0 && errno == EINTR { continue }
        if k == 0 { errno = 0 }
        if k <= 0 { return nil }
        got += k
    }
    return out
}

/// A blocking call made again when a signal interrupts it (EINTR).  Under
/// Rosetta (Linux amd64 emulated on a Mac) a child process's exit
/// interrupts blocking calls in every thread of the parent, though SIGCHLD
/// is ignored, and the tests beside these start processes.
func retryingEINTR<T: BinaryInteger>(_ call: () -> T) -> T {
    while true {
        let r = call()
        if r >= 0 || errno != EINTR { return r }
    }
}

/// Whether the other end of a TCP socket of the test's, shut down for
/// writing, has everything sent on it, its FIN too: the peer's stack
/// acknowledged the FIN (FIN_WAIT_2), so its reads see the end at once.
func peerHasOurFIN(_ fd: Int32) -> Bool {
    #if canImport(Darwin)
    var info = tcp_connection_info()
    var len = socklen_t(MemoryLayout<tcp_connection_info>.size)
    return getsockopt(fd, IPPROTO_TCP, TCP_CONNECTION_INFO, &info, &len) == 0 && info.tcpi_state == 9 // TCPS_FIN_WAIT_2
    #else
    var info = tcp_info()
    var len = socklen_t(MemoryLayout<tcp_info>.size)
    return getsockopt(fd, IPPROTO_TCP, Int32(TCP_INFO), &info, &len) == 0 && info.tcpi_state == 5 // TCP_FIN_WAIT2
    #endif
}

/// send of all of `bytes`, through interruptions and short sends.
@discardableResult
func sendAll(_ fd: Int32, _ bytes: [UInt8]) -> Bool {
    var done = 0
    while done < bytes.count {
        let k = bytes.withUnsafeBytes { Darwin.send(fd, $0.baseAddress! + done, bytes.count - done, 0) }
        if k < 0 && errno == EINTR { continue }
        if k <= 0 { return false }
        done += k
    }
    return true
}

func bootMachine() {
    #expect(machine_set_ltoudp(":\(testLToUDPPort)"))
    machine_reset_clock() // an earlier test's SetDateTime does not carry over
    machine_set_disk(testDiskPath)
    machine_set_system_folder(testSystemFolder)
    #expect(machine_boot(false))
}

/// Pascal string in guest memory.
func guestPString(_ s: String, at addr: UInt32) {
    let bytes = Array(s.utf8)
    wr8(addr, UInt8(bytes.count))
    for (i, b) in bytes.enumerated() { wr8(addr + 1 + UInt32(i), b) }
}

func memErr() -> Int16 { Int16(bitPattern: rd16(UInt32(LM_MemErr))) }
func resErr() -> Int16 { Int16(bitPattern: rd16(UInt32(LM_ResErr))) }

/// Where this test process keeps its temporary files and folders:
/// $TMPDIR/bbt-PID for files, and $TMPDIR/bbt-PID-XXXXXXXX for each
/// `tempDir()` (as shallow as the Toolbox's host folder chain needs: a
/// deeper one changes what a volume shows).  All are removed when the
/// process ends (at exit, or on a signal), and those of test processes
/// that died without doing so are removed by the next one, so a test run
/// leaves nothing behind.  TMPDIR points at the first for the process, so
/// the Toolbox's own temporary files (movie copies, share caches, sockets)
/// land there too.
enum TestTemp {
    static let root: URL = {
        let fm = FileManager.default
        // TMPDIR's folder when it names one, else the per-user folder; the
        // tests don't depend on which (or on its path's form: /var or
        // /private/var, /tmp or /private/tmp, a folder under /Users).
        let env = ProcessInfo.processInfo.environment["TMPDIR"] ?? ""
        var isDir: ObjCBool = false
        let tmp = !env.isEmpty && fm.fileExists(atPath: env, isDirectory: &isDir) && isDir.boolValue
            ? URL(fileURLWithPath: env, isDirectory: true) : fm.temporaryDirectory
        // Folders of test processes that are gone.
        for name in (try? fm.contentsOfDirectory(atPath: tmp.path)) ?? [] where name.hasPrefix("bbt-") {
            if let pid = pid_t(name.dropFirst(4).prefix { $0 != "-" }), kill(pid, 0) != 0, errno == ESRCH {
                try? fm.removeItem(at: tmp.appendingPathComponent(name))
            }
        }
        let url = tmp.appendingPathComponent("bbt-\(getpid())")
        try? fm.createDirectory(at: url, withIntermediateDirectories: true)
        testTempBase = strdup(tmp.path)
        atexit { removeAllTestTemp() }
        for sig in [SIGINT, SIGTERM, SIGHUP] {
            signal(sig) { s in
                removeAllTestTemp()
                signal(s, SIG_DFL)
                raise(s)
            }
        }
        setenv("TMPDIR", url.path, 1)
        return url
    }()
}

nonisolated(unsafe) private var testTempBase: UnsafeMutablePointer<CChar>?

/// Every folder this process made: the root and each tempDir().
private func removeAllTestTemp() {
    guard let base = testTempBase else { return }
    let prefix = "bbt-\(getpid())"
    if let d = opendir(base) {
        while let e = readdir(d) {
            let name = withUnsafePointer(to: &e.pointee.d_name) { $0.withMemoryRebound(to: CChar.self, capacity: 1024) { String(cString: $0) } }
            if name == prefix || name.hasPrefix(prefix + "-") {
                #if canImport(Darwin)
                nftw(String(cString: base) + "/" + name, { p, _, _, _ in remove(p) }, 32, FTW_DEPTH | FTW_PHYS)
                #else
                // Glibc's module leaves nftw out (an XSI call).
                try? FileManager.default.removeItem(atPath: String(cString: base) + "/" + name)
                #endif
            }
        }
        closedir(d)
    }
}

/// The folder for this process's temporary files (see TestTemp).
var testTempRoot: URL { TestTemp.root }

/// A fresh, empty folder, removed when the test process ends.
func tempDir() -> URL {
    _ = TestTemp.root
    let dir = URL(fileURLWithPath: String(cString: testTempBase!))
        .appendingPathComponent("bbt-\(getpid())-\(UUID().uuidString.prefix(8))")
    try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    return dir
}

/// Launch a minimal application (it never needs to run) with extra resources,
/// so the A5 world, File Manager and SIZE flags are set up as for a real app.
/// Returns the folder it lives in.
@discardableResult
func launchTestApp(_ extra: [TestResource] = [], sizeFlags: UInt16 = 0, documents: [String] = [],
                   name: String = "Test App", relative: Bool = false, prepare: (() -> Void)? = nil) -> URL {
    bootMachine()
    prepare?() // after the boot, before the launch
    let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0))
    let code0 = cat(be32(40), be32(256), be32(8), be32(32), jt)
    let code1 = cat(be16(0), be16(1), be16(0xA9F4))
    let size = cat(be16(Int(sizeFlags)), be32(0x80000), be32(0x80000))
    var fork = buildFork([
        TestResource(type: "CODE", id: 0, data: code0),
        TestResource(type: "CODE", id: 1, data: code1),
        TestResource(type: "SIZE", id: -1, data: size),
    ] + extra)
    let dir = tempDir()
    let path = dir.appendingPathComponent(name).path
    var f = mac_file()
    var empty: [UInt8] = []
    empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
    fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
    var err = [CChar](repeating: 0, count: 256)
    #expect(appledouble_write(path, &f, &err, err.count))
    withCStrings(documents) { machine_set_launch_documents($0, Int32(documents.count)) }
    if relative {
        // Launched by its name from its own folder, as from a shell there.
        let cwd = FileManager.default.currentDirectoryPath
        _ = FileManager.default.changeCurrentDirectoryPath(dir.path)
        defer { _ = FileManager.default.changeCurrentDirectoryPath(cwd) }
        #expect(machine_launch(name, &err, err.count))
    } else {
        #expect(machine_launch(path, &err, err.count))
    }
    return dir
}

/// Pass Swift strings as a const char *const * array.
func withCStrings<R>(_ strings: [String], _ body: (UnsafePointer<UnsafePointer<CChar>?>?) -> R) -> R {
    let copies = strings.map { strdup($0) }
    defer { copies.forEach { free($0) } }
    return copies.map { UnsafePointer($0) }.withUnsafeBufferPointer { body($0.baseAddress) }
}

/// A Pascal string read from guest memory (MacRoman bytes as Latin-1 for ASCII tests).
func pstring(at addr: UInt32) -> String {
    let n = Int(rd8(addr))
    return String(decoding: (0..<n).map { rd8(addr + 1 + UInt32($0)) }, as: UTF8.self)
}

/// QuickDraw, fonts, windows, menus and TextEdit initialised, with a port.
func initToolbox() -> UInt32 {
    let globals = tb_NewPtr(512, false, true)
    tb_InitGraf(globals + 400)
    tb_InitFonts()
    tb_InitWindows()
    tb_InitMenus()
    tb_TEInit()
    let port = tb_NewPtr(Int32(GrafPort_SIZEOF), false, true)
    tb_OpenPort(port)
    return port
}

/// This process's folder of Apple event sockets (the one `aem_socket_folder`
/// names), if it has an entry for this process: found by its known path, not
/// by listing the temporary folder.
func ownSocketFolder() -> String? {
    let folder = String(cString: aem_socket_folder())
    let names = (try? FileManager.default.contentsOfDirectory(atPath: folder)) ?? []
    return names.contains { $0.hasPrefix("\(getpid()).") } ? folder : nil
}

/// The package's folder.
func repositoryRoot() -> String {
    URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent().path
}

/// The bluebox program `swift build` made (beside the tests first, else debug, else release).
func blueboxExecutable() -> String? {
    let root = repositoryRoot()
    // Beside the tests' own program first: a build kept elsewhere
    // (--scratch-path, as scripts/linux/linux.sh keeps it) has its products
    // together, and the checkout's own .build may be another platform's.
    let beside = URL(fileURLWithPath: CommandLine.arguments[0]).deletingLastPathComponent().path + "/bluebox"
    return [beside, root + "/.build/debug/bluebox", root + "/.build/release/bluebox"]
        .first { FileManager.default.isExecutableFile(atPath: $0) }
}

/// MacRoman by Blue Box's own table (ClassicFiles): Foundation's
/// .macOSRoman is another encoding off Darwin.
extension String {
    var macRomanData: Data? { Data(macRomanBytes(self, max: .max)) }
    init?<C: Collection>(macRoman bytes: C) where C.Element == UInt8 { self = macRomanText(bytes) }
}
