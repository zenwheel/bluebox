// Blue Box.app's scripting dictionary (scripts/BlueBox.sdef) and its
// Cocoa Scripting objects and commands (Sources/BlueBoxShell/Scripting.swift),
// driven in this process: Apple events built here and dispatched through
// NSAppleEventManager to the handlers the dictionary installs, acting on a
// stand-in for the shell that records what it was asked.  No Blue Box.app
// is launched and no event leaves the process (so no Automation prompt).
//
// The dictionary is checked against the sdef DTD and by sdp, and loaded as
// sdp's Cocoa Scripting suites (the public loader; the application's own
// bundle loads the sdef itself).

#if canImport(AppKit) // the shell's windows and scripting are AppKit's
import AppKit
@testable import BlueBoxHost
import ForkStore
import Foundation
import Testing
@testable import BlueBoxShell
import Toolbox

private let packageRoot = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
    .deletingLastPathComponent().path
private let sdefPath = packageRoot + "/scripts/BlueBox.sdef"

private func code(_ s: String) -> FourCharCode { s.utf8.reduce(0) { $0 << 8 | FourCharCode($1) } }

private func tool(_ path: String, _ args: [String]) -> (status: Int32, out: String, err: String) {
    let p = Process()
    p.executableURL = URL(fileURLWithPath: path)
    p.arguments = args
    let out = Pipe(), err = Pipe()
    p.standardOutput = out
    p.standardError = err
    guard (try? p.run()) != nil else { return (-1, "", "cannot run \(path)") }
    let o = String(decoding: out.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
    let e = String(decoding: err.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
    p.waitUntilExit()
    return (p.terminationStatus, o, e)
}

// MARK: - The stand-in

@MainActor final class FakeShell: ScriptingBackend {
    let libraryPath: String
    let diskPath: String
    var programs: [ShellApp] = []
    var entries: [RunningProgram] = []
    var signatures: [Int32: UInt32] = [:]
    var frontmostPID: Int32 = 0
    var snapshotList: [SnapshotInfo] = []
    var stored: [String: AppSettings] = [:]

    var opened: [String] = []
    var openedDocuments: [([String], String)] = []
    var openedFiles: [([String], String?)] = []
    var imported: [([String], Bool)] = []
    var suspends: [(Int32, Bool)] = []
    var requests: [(RunRequest.What, Int32, String?)] = []
    var woken: [String] = []
    var resumed: [String] = []
    var deleted: [String] = []
    var quitAllTimeout: Int?
    var commandLines: [[String]] = []
    var sent: [([UInt8], machine_ae_process, Bool)] = []
    var shellQuit = false
    var reply: NSAppleEventDescriptor = NSAppleEventDescriptor.record()

    init(library: String, disk: String) {
        libraryPath = library
        diskPath = disk
    }

    func runs() -> [RunningProgram] { entries }
    func signature(of pid: Int32) -> UInt32? { signatures[pid] }
    func snapshots() -> [SnapshotInfo] { snapshotList }
    func settings(for key: String) -> AppSettings? { stored[key] }
    func setSettings(_ s: AppSettings?, for key: String) { stored[key] = s }
    func open(program: String) { opened.append(program) }
    func open(documents: [String], with program: String) { openedDocuments.append((documents, program)) }
    func open(files: [String], using program: String?) -> [String] {
        openedFiles.append((files, program))
        return files.filter { !FileManager.default.fileExists(atPath: $0) }
    }
    func importFiles(_ paths: [String], replacing: Bool, done: @escaping @MainActor (Result<[String], ScriptFailure>) -> Void) {
        imported.append((paths, replacing))
        done(.success(paths.map { "Imported/" + ($0 as NSString).lastPathComponent }))
    }
    func suspend(pid: Int32, _ on: Bool) { suspends.append((pid, on)) }
    func request(_ what: RunRequest.What, pid: Int32, path: String?, timeout: TimeInterval,
                 done: @escaping @MainActor (Result<String?, ScriptFailure>) -> Void) {
        requests.append((what, pid, path))
        switch what {
        case .hibernate: done(.success("/snapshots/\(pid).bbsnap"))
        case .quit: done(.success(nil))
        case .screenshot: done(path == "/refused.png" ? .failure(.failed("the screen could not be written")) : .success(path))
        }
    }
    func wake(program: String) { woken.append(program) }
    func resume(snapshot: String, title: String) { resumed.append(snapshot) }
    func deleteSnapshot(_ path: String) throws { deleted.append(path) }
    func quitAll(timeout: Int, done: @escaping @MainActor (Bool) -> Void) {
        quitAllTimeout = timeout
        done(true)
    }
    func runCommandLine(_ args: [String], done: @escaping @MainActor (Int32, String, String) -> Void) {
        commandLines.append(args)
        if args.contains("--name"), args.contains("Refused") { return done(1, "", "bluebox: cannot create it\n") }
        done(0, "/made/\((args[1] as NSString).lastPathComponent).app\n  documents: TEXT\n", "")
    }
    func send(_ flat: [UInt8], to target: machine_ae_process, wait: Bool, timeoutMs: Int32,
              done: @escaping @MainActor ([UInt8]?, Int16) -> Void) {
        sent.append((flat, target, wait))
        done(wait ? ClassicAppleEvents.encode(reply).1 : nil, 0)
    }
    func quitShell() { shellQuit = true }
}

// MARK: - Loading the dictionary

/// The dictionary loaded as Blue Box.app loads it: Cocoa Scripting reads
/// the main bundle's OSAScriptingDefinition, so a registry is made while
/// Bundle.main answers a bundle holding the sdef (this test process's own
/// has none).  Open and Quit's handlers installed as the shell does.
nonisolated(unsafe) private var scriptingBundle: Bundle?

extension Bundle {
    @objc fileprivate class var blueBoxScriptingMain: Bundle { scriptingBundle! }
}

@MainActor private enum Dictionary {
    static var loaded = false

    static func load() throws {
        guard !loaded else { return }
        _ = NSApplication.shared
        let bundle = NSTemporaryDirectory() + "bluebox-scripting-\(getpid()).app"
        try? FileManager.default.removeItem(atPath: bundle)
        try FileManager.default.createDirectory(atPath: bundle + "/Contents/Resources", withIntermediateDirectories: true)
        let info: [String: Any] = ["CFBundleIdentifier": "local.bluebox-shell.tests", "NSAppleScriptEnabled": true,
                                   "OSAScriptingDefinition": "BlueBox.sdef"]
        try PropertyListSerialization.data(fromPropertyList: info, format: .xml, options: 0)
            .write(to: URL(fileURLWithPath: bundle + "/Contents/Info.plist"))
        try FileManager.default.copyItem(atPath: sdefPath, toPath: bundle + "/Contents/Resources/BlueBox.sdef")
        scriptingBundle = Bundle(path: bundle)
        let main = try #require(class_getClassMethod(Bundle.self, #selector(getter: Bundle.main)))
        let stand = try #require(class_getClassMethod(Bundle.self, #selector(getter: Bundle.blueBoxScriptingMain)))
        method_exchangeImplementations(main, stand)
        let registry = NSScriptSuiteRegistry()
        NSScriptSuiteRegistry.setShared(registry)
        let suites = registry.suiteNames
        method_exchangeImplementations(main, stand)
        #expect(suites.contains("Blue Box Suite") && suites.contains("Standard Suite"), "\(suites)")
        try? FileManager.default.removeItem(atPath: bundle)
        ShellAppleEvents.shared.install()
        loaded = true
    }
}

/// An event to this process, dispatched to its handler; the reply.
@MainActor private func send(_ cls: String, _ id: String, _ direct: NSAppleEventDescriptor? = nil,
                             _ params: [String: NSAppleEventDescriptor] = [:]) -> NSAppleEventDescriptor {
    let event = NSAppleEventDescriptor.appleEvent(withEventClass: code(cls), eventID: code(id),
                                                  targetDescriptor: NSAppleEventDescriptor(processIdentifier: getpid()),
                                                  returnID: AEReturnID(kAutoGenerateReturnID),
                                                  transactionID: AETransactionID(kAnyTransactionID))
    if let direct { event.setParam(direct, forKeyword: keyDirectObject) }
    for (k, v) in params { event.setParam(v, forKeyword: code(k)) }
    let reply = NSAppleEventDescriptor.appleEvent(withEventClass: code("aevt"), eventID: code("ansr"), targetDescriptor: nil,
                                                  returnID: AEReturnID(kAutoGenerateReturnID),
                                                  transactionID: AETransactionID(kAnyTransactionID))
    let err = NSAppleEventManager.shared().dispatchRawAppleEvent(event.aeDesc!, withRawReply: UnsafeMutablePointer(mutating: reply.aeDesc!),
                                                                 handlerRefCon: UnsafeMutableRawPointer(bitPattern: 1)!)
    if err != 0 && reply.paramDescriptor(forKeyword: keyErrorNumber) == nil {
        reply.setParam(NSAppleEventDescriptor(int32: Int32(err)), forKeyword: keyErrorNumber)
    }
    return reply
}

private extension NSAppleEventDescriptor {
    var result: NSAppleEventDescriptor? { paramDescriptor(forKeyword: keyDirectObject) }
    var errorNumber: Int32 { paramDescriptor(forKeyword: keyErrorNumber)?.int32Value ?? 0 }
    var errorText: String { paramDescriptor(forKeyword: keyErrorString)?.stringValue ?? "" }
}

/// An object specifier: `want` `form` `seld` of `from` (null: the application).
private func spec(_ want: String, _ form: String, _ seld: NSAppleEventDescriptor,
                  of from: NSAppleEventDescriptor = .null()) -> NSAppleEventDescriptor {
    let r = NSAppleEventDescriptor.record()
    r.setDescriptor(NSAppleEventDescriptor(typeCode: code(want)), forKeyword: code("want"))
    r.setDescriptor(NSAppleEventDescriptor(enumCode: code(form)), forKeyword: code("form"))
    r.setDescriptor(seld, forKeyword: code("seld"))
    r.setDescriptor(from, forKeyword: code("from"))
    return r.coerce(toDescriptorType: code("obj "))!
}

private func index(_ want: String, _ i: Int32, of from: NSAppleEventDescriptor = .null()) -> NSAppleEventDescriptor {
    spec(want, "indx", NSAppleEventDescriptor(int32: i), of: from)
}

private func named(_ want: String, _ name: String, of from: NSAppleEventDescriptor = .null()) -> NSAppleEventDescriptor {
    spec(want, "name", NSAppleEventDescriptor(string: name), of: from)
}

private func property(_ p: String, of from: NSAppleEventDescriptor) -> NSAppleEventDescriptor {
    spec("prop", "prop", NSAppleEventDescriptor(typeCode: code(p)), of: from)
}

private func every(_ want: String, of from: NSAppleEventDescriptor = .null()) -> NSAppleEventDescriptor {
    spec(want, "indx", NSAppleEventDescriptor(descriptorType: code("abso"), bytes: [UInt8]("all ".utf8.reversed()), length: 4)!,
         of: from)
}

/// A record of user fields: {|name|:value, …}.
private func userRecord(_ pairs: [(String, NSAppleEventDescriptor)]) -> NSAppleEventDescriptor {
    let fields = NSAppleEventDescriptor.list()
    for (k, v) in pairs {
        fields.insert(NSAppleEventDescriptor(string: k), at: 0)
        fields.insert(v, at: 0)
    }
    let r = NSAppleEventDescriptor.record()
    r.setDescriptor(fields, forKeyword: code("usrf"))
    return r
}

private func userFields(_ d: NSAppleEventDescriptor?) -> [String: String] {
    guard let fields = d?.forKeyword(code("usrf")) else { return [:] }
    var out: [String: String] = [:]
    var i = 1
    while i < fields.numberOfItems {
        if let k = fields.atIndex(i)?.stringValue { out[k] = fields.atIndex(i + 1)?.stringValue }
        i += 2
    }
    return out
}

// MARK: - The tests

@Suite(.serialized) @MainActor final class ShellScriptingTests {
    let folder: String
    let shell: FakeShell
    let simpleText: String
    let lemmings: String
    let letter: String

    init() throws {
        try Dictionary.load()
        folder = NSTemporaryDirectory() + "bluebox-scripting-\(UUID().uuidString)"
        let library = folder + "/Library", disk = folder + "/Macintosh HD"
        try FileManager.default.createDirectory(atPath: library + "/SimpleText ƒ", withIntermediateDirectories: true)
        try FileManager.default.createDirectory(atPath: disk, withIntermediateDirectories: true)
        simpleText = library + "/SimpleText ƒ/SimpleText"
        lemmings = library + "/Lemmings"
        letter = library + "/SimpleText ƒ/Letter"
        // A document of SimpleText's beside it, and another program's.
        for (path, type, creator) in [(letter, "TEXT", "ttxt"), (library + "/SimpleText ƒ/Other", "TEXT", "R*ch")] {
            var f = mac_file()
            let data: [UInt8] = Array("Dear Sir".utf8)
            withUnsafeMutableBytes(of: &f.finder_info) { info in
                for (i, b) in (Array(type.utf8) + Array(creator.utf8)).enumerated() { info[i] = b }
            }
            f.has_finder_info = true
            var err = [CChar](repeating: 0, count: 256)
            data.withUnsafeBufferPointer { buf in
                f.data = UnsafeMutablePointer(mutating: buf.baseAddress)
                f.data_len = buf.count
                #expect(appledouble_write(path, &f, &err, err.count))
            }
        }
        shell = FakeShell(library: library, disk: disk)
        shell.programs = [
            ShellApp(path: simpleText, place: "Library", folder: "SimpleText ƒ", architecture: "68k+PPC", creator: code("ttxt")),
            ShellApp(path: lemmings, place: "Library", folder: "", architecture: "68k", creator: code("LEMM")),
        ]
        shell.entries = [
            RunningProgram(program: RunningProgram.canonical(simpleText), pid: 4242, executable: "/bin/bluebox",
                           state: .running, title: "SimpleText", launchedBy: .shell),
            RunningProgram(program: RunningProgram.canonical(lemmings), pid: 777, executable: "/bin/bluebox",
                           state: .hibernated, title: "Lemmings", launchedBy: .commandLine),
        ]
        shell.entries[1].snapshot = "/snapshots/Lemmings.bbsnap"
        shell.signatures = [4242: code("ttxt")]
        shell.frontmostPID = 4242
        ShellScripting.backend = shell
    }

    deinit { try? FileManager.default.removeItem(atPath: folder) }

    // MARK: The dictionary

    @Test func theDictionaryIsValid() {
        let dtd = tool("/usr/bin/xmllint", ["--noout", "--dtdvalid", "/System/Library/DTDs/sdef.dtd", sdefPath])
        #expect(dtd.status == 0, "\(dtd.err)")
        // sdp makes every form (Cocoa suites, terminology, an aete) without a word.
        let out = NSTemporaryDirectory() + "bluebox-sdp-\(getpid())"
        try? FileManager.default.createDirectory(atPath: out, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: out) }
        // (Its classes are items, which Foundation's Intrinsics.sdef defines.)
        let intrinsics = "/System/Library/Frameworks/Foundation.framework/Resources/Intrinsics.sdef"
        let sdp = tool("/usr/bin/sdp", ["-fsta", "-i", intrinsics, "-o", out, sdefPath])
        #expect(sdp.status == 0 && sdp.err.isEmpty, "\(sdp.err)")
    }

    /// A term means one thing: a class, property or enumerator's name has
    /// one code wherever it is used (as AppleScript needs), and a property
    /// named as a class has the class's code.
    @Test func eachTermHasOneCode() throws {
        let xml = try XMLDocument(contentsOf: URL(fileURLWithPath: sdefPath))
        var codes: [String: Set<String>] = [:]
        for n in try xml.nodes(forXPath: "//class | //property | //enumerator") {
            guard let e = n as? XMLElement, let name = e.attribute(forName: "name")?.stringValue,
                  let c = e.attribute(forName: "code")?.stringValue else { continue }
            codes[name, default: []].insert(c)
        }
        for (name, c) in codes { #expect(c.count == 1, "\(name) has codes \(c.sorted())") }
    }

    /// Every Cocoa class the dictionary names exists, and has every key it
    /// names for that class.
    @Test func theDictionaryNamesWhatExists() throws {
        let xml = try XMLDocument(contentsOf: URL(fileURLWithPath: sdefPath))
        for node in try xml.nodes(forXPath: "//class | //class-extension") {
            guard let c = node as? XMLElement,
                  let name = (try c.nodes(forXPath: "cocoa/@class").first)?.stringValue else { continue }
            let cls: AnyClass? = NSClassFromString(name)
            #expect(cls != nil, "no class \(name)")
            guard let cls else { continue }
            for key in try c.nodes(forXPath: "property/cocoa/@key | element/cocoa/@key").compactMap(\.stringValue) {
                #expect(cls.instancesRespond(to: NSSelectorFromString(key)), "\(name) has no \(key)")
            }
            for p in try c.nodes(forXPath: "property[not(cocoa)]/@name").compactMap(\.stringValue) where p != "name" || name != "NSApplication" {
                #expect(cls.instancesRespond(to: NSSelectorFromString(p)), "\(name) has no \(p)")
            }
        }
        for c in try xml.nodes(forXPath: "//command/cocoa/@class").compactMap(\.stringValue) {
            #expect(NSClassFromString(c) != nil, "no command class \(c)")
        }
    }

    // MARK: Elements and properties

    @Test func countsAndGetsTheLibrarysPrograms() {
        #expect(send("core", "cnte", .null(), ["kocl": NSAppleEventDescriptor(typeCode: code("BBpg"))]).result?.int32Value == 2)
        #expect(send("core", "getd", property("pnam", of: index("BBpg", 2))).result?.stringValue == "Lemmings")
        let st = named("BBpg", "SimpleText")
        #expect(send("core", "getd", property("fcrt", of: st)).result?.stringValue == "ttxt")
        #expect(send("core", "getd", property("BBpt", of: st)).result?.stringValue == simpleText)
        #expect(send("core", "getd", property("BBar", of: st)).result?.stringValue == "68k+PPC")
        #expect(send("core", "getd", property("idux", of: property("BBru", of: st))).result?.int32Value == 4242)
        #expect(send("core", "getd", property("BBsa", of: property("BBru", of: named("BBpg", "Lemmings")))).result?.enumCodeValue
                == code("BBsH"))
        #expect(send("core", "doex", st).result?.booleanValue == true)
        #expect(send("core", "doex", named("BBpg", "Nothing")).result?.booleanValue == false)
        #expect(send("core", "getd", property("pnam", of: named("BBpg", "Nothing"))).errorNumber == -1728)
        // Every program's name, and all of one's properties.
        let names = send("core", "getd", property("pnam", of: every("BBpg"))).result
        #expect(names?.numberOfItems == 2 && names?.atIndex(1)?.stringValue == "SimpleText")
        let props = send("core", "getd", property("pALL", of: st)).result
        #expect(props?.forKeyword(code("pnam"))?.stringValue == "SimpleText")
        #expect(props?.forKeyword(code("BBfd"))?.stringValue == "SimpleText ƒ")
    }

    @Test func aProgramsDocumentsAreItsCreatorsBesideIt() {
        let st = named("BBpg", "SimpleText")
        #expect(send("core", "cnte", st, ["kocl": NSAppleEventDescriptor(typeCode: code("docu"))]).result?.int32Value == 1)
        let doc = index("docu", 1, of: st)
        #expect(send("core", "getd", property("pnam", of: doc)).result?.stringValue == "Letter")
        #expect(send("core", "getd", property("asty", of: doc)).result?.stringValue == "TEXT")
        #expect(send("core", "getd", property("kind", of: doc)).result?.stringValue == "TEXT file")
    }

    @Test func listsTheRuns() {
        #expect(send("core", "cnte", .null(), ["kocl": NSAppleEventDescriptor(typeCode: code("BBru"))]).result?.int32Value == 2)
        let st = index("BBru", 1)
        #expect(send("core", "getd", property("pnam", of: st)).result?.stringValue == "SimpleText")
        #expect(send("core", "getd", property("idux", of: st)).result?.int32Value == 4242)
        #expect(send("core", "getd", property("fcrt", of: st)).result?.stringValue == "ttxt")
        #expect(send("core", "getd", property("pisf", of: st)).result?.booleanValue == true)
        #expect(send("core", "getd", property("BBsa", of: st)).result?.enumCodeValue == code("BBsR"))
        let lem = named("BBru", "Lemmings")
        #expect(send("core", "getd", property("BBsa", of: lem)).result?.enumCodeValue == code("BBsH"))
        #expect(send("core", "getd", property("idux", of: lem)).result?.int32Value == 0)
        #expect(send("core", "getd", property("BBsn", of: lem)).result?.stringValue == "/snapshots/Lemmings.bbsnap")
        #expect(send("core", "getd", property("BBlb", of: lem)).result?.stringValue == "commandLine")
        // By its process ID; its program, as the library has it.
        let byID = spec("BBru", "ID  ", NSAppleEventDescriptor(int32: 4242))
        #expect(send("core", "getd", property("pnam", of: property("BBpg", of: byID))).result?.stringValue == "SimpleText")
    }

    /// every run whose state is suspended: Cocoa Scripting's whose clauses
    /// on the state's enumerators.
    @Test func filtersRunsByState() {
        shell.entries[0].state = .suspended
        let cmp = NSAppleEventDescriptor.record()
        cmp.setDescriptor(NSAppleEventDescriptor(enumCode: code("=   ")), forKeyword: code("relo"))
        cmp.setDescriptor(property("BBsa", of: NSAppleEventDescriptor(descriptorType: code("exmn"), data: nil)!),
                          forKeyword: code("obj1"))
        cmp.setDescriptor(NSAppleEventDescriptor(enumCode: code("BBsS")), forKeyword: code("obj2"))
        let whose = spec("BBru", "test", cmp.coerce(toDescriptorType: code("cmpd"))!)
        let names = send("core", "getd", property("pnam", of: whose))
        #expect(names.result?.numberOfItems == 1 && names.result?.atIndex(1)?.stringValue == "SimpleText", "\(names)")
    }

    @Test func theApplicationsOwnProperties() {
        #expect(send("core", "getd", property("BBlp", of: .null())).result?.stringValue == shell.libraryPath)
        #expect(send("core", "getd", property("BBdk", of: .null())).result?.stringValue == shell.diskPath)
    }

    // MARK: Settings

    @Test func getsAndSetsAProgramsSettingsAsBlueboxSetNamesThem() {
        shell.stored["SimpleText"] = AppSettings(depth: 8, cpu: powerPCSetting)
        let settings = property("BBst", of: named("BBpg", "SimpleText"))
        #expect(userFields(send("core", "getd", settings).result) == ["depth": "8", "cpu": "ppc"])
        // Set: only those given change; a number is taken as bluebox set takes its text.
        let set = send("core", "setd", settings, ["data": userRecord([("scale", NSAppleEventDescriptor(int32: 2)),
                                                                     ("cpu", NSAppleEventDescriptor(string: "default")),
                                                                     ("jit", NSAppleEventDescriptor(boolean: false))])])
        #expect(set.errorNumber == 0, "\(set.errorText)")
        #expect(shell.stored["SimpleText"]?.depth == 8 && shell.stored["SimpleText"]?.scale == 2
                && shell.stored["SimpleText"]?.cpu == nil && shell.stored["SimpleText"]?.jit == false)
        // A value bluebox set refuses is the script's error, and nothing changes.
        let bad = send("core", "setd", settings, ["data": userRecord([("depth", NSAppleEventDescriptor(string: "7")),
                                                                     ("scale", NSAppleEventDescriptor(string: "3"))])])
        #expect(bad.errorNumber != 0 && bad.errorText.contains("depth expects"), "\(bad.errorText)")
        #expect(shell.stored["SimpleText"]?.scale == 2)
        let unknown = send("core", "setd", settings, ["data": userRecord([("colour", NSAppleEventDescriptor(string: "blue"))])])
        #expect(unknown.errorText.contains("unknown setting colour"))
    }

    @Test func theDefaultSettings() {
        let defaults = property("BBds", of: .null())
        #expect(send("core", "setd", defaults, ["data": userRecord([("appletalk", NSAppleEventDescriptor(string: "off"))])]).errorNumber == 0)
        #expect(shell.stored[defaultSettingsKey]?.appletalk == "off")
        #expect(userFields(send("core", "getd", defaults).result) == ["appletalk": "off"])
    }

    /// The settings the "unknown setting" message lists are all ones applySetting takes.
    @Test func theListedSettingsAreAllKnown() {
        for name in settingNames {
            var s = AppSettings()
            do { try applySetting(name, "default", to: &s) } catch {
                #expect(!error.message.hasPrefix("unknown setting"), "\(name)")
            }
        }
        #expect(settingNames.contains("powerpc") && settingNames.contains("debugger"))
        var s = AppSettings()
        do { try applySetting("printer", "bogus", to: &s) } catch { #expect(error.message.contains("stylewriter:PORT")) }
        do { try applySetting("print-driver", "apple", to: &s) } catch { #expect(error.message.contains("own, blue-box")) }
        #expect(s.printDriver == nil)
    }

    /// Every setting read back as it was set (settingPairs is applySetting's inverse).
    @Test func settingsReadBackAsTheyWereSet() throws {
        let values: [(String, String)] = [
            ("depth", "16"), ("cpu", "68020"), ("powerpc", "g3"), ("fpu", "none"), ("timing", "accurate"),
            ("addressing", "32"), ("scale", "1.5"), ("appearance", "bw"), ("highlight", "#336699"), ("appletalk", "lan:en0"),
            ("appletalk-zone", "Zone"), ("modem-port", "tcp:host:23"), ("printer-port", "none"), ("print-folder", "panel"),
            ("printer", "pdf"), ("print-driver", "own"), ("user-name", "Pat"), ("appleshare", "none"), ("display", "screen"), ("screen", "1024x768"),
            ("jit", "off"), ("debugger", "stop"), ("keep-snapshots", "3"), ("keep-save-points", "2"), ("rave-engine", "ati"),
            ("system", "8.6"), ("carbonlib", "1.4"), ("quicktime", "2.5"), ("camera", "on"), ("shared-heap", "on"),
            ("extensions", "A, B"), ("grace-area", "0"), ("email", "pat@example.com"), ("http-proxy", "proxy:8080"),
            ("passive-ftp", "off"),
        ]
        var s = AppSettings()
        for (n, v) in values { try applySetting(n, v, to: &s) }
        let back = settingPairs(s)
        #expect(back.map(\.name) == values.map(\.0))
        #expect(back.map(\.value) == values.map(\.1))
    }

    // MARK: Commands

    @Test func opensProgramsAndDocuments() {
        #expect(send("aevt", "odoc", named("BBpg", "Lemmings")).errorNumber == 0)
        #expect(shell.opened == [lemmings])
        // A document, in its program or the one named.
        let doc = index("docu", 1, of: named("BBpg", "SimpleText"))
        #expect(send("aevt", "odoc", doc, ["usin": named("BBpg", "Lemmings")]).errorNumber == 0)
        #expect(shell.openedDocuments.first?.0 == [letter] && shell.openedDocuments.first?.1 == lemmings)
        #expect(send("aevt", "odoc", doc).errorNumber == 0)
        #expect(shell.openedFiles.last?.0 == [letter])
        // Files: the shell's Open in Blue Box; a run comes forward.
        let files = NSAppleEventDescriptor.list()
        files.insert(NSAppleEventDescriptor(fileURL: URL(fileURLWithPath: letter)), at: 0)
        #expect(send("aevt", "odoc", files).errorNumber == 0)
        #expect(shell.openedFiles.last?.0 == [letter] && shell.openedFiles.last?.1 == nil)
        #expect(send("aevt", "odoc", index("BBru", 1)).errorNumber == 0)
        #expect(shell.opened.last == RunningProgram.canonical(simpleText))
        // What Blue Box has no program for is the script's error.
        let missing = send("aevt", "odoc", NSAppleEventDescriptor(fileURL: URL(fileURLWithPath: folder + "/nothing")))
        #expect(missing.errorNumber == -10000 && missing.errorText.contains("nothing"))
    }

    @Test func quitsARunOrTheShell() {
        #expect(send("aevt", "quit", index("BBru", 1)).errorNumber == 0)
        #expect(shell.requests.count == 1 && shell.requests[0].0 == .quit && shell.requests[0].1 == 4242)
        #expect(!shell.shellQuit)
        #expect(send("aevt", "quit", named("BBpg", "Lemmings")).errorNumber == -1728) // hibernated: nothing to quit
        _ = send("aevt", "quit")
        #expect(shell.shellQuit)
        let all = send("BBox", "qall", nil, ["givu": NSAppleEventDescriptor(int32: 5)])
        #expect(all.result?.booleanValue == true && shell.quitAllTimeout == 5000)
    }

    @Test func suspendsResumesAndHibernates() {
        #expect(send("BBox", "susp", named("BBpg", "SimpleText")).errorNumber == 0)
        #expect(shell.suspends.count == 1 && shell.suspends[0] == (4242, true))
        #expect(send("BBox", "susp", named("BBpg", "Lemmings")).errorNumber == -1728)
        shell.entries[0].state = .suspended
        #expect(send("BBox", "resu", index("BBru", 1)).errorNumber == 0)
        #expect(shell.suspends.last.map { $0 == (4242, false) } == true)
        // A hibernated program wakes from its newest snapshot.
        #expect(send("BBox", "resu", named("BBpg", "Lemmings")).errorNumber == 0)
        #expect(shell.woken == [RunningProgram.canonical(lemmings)])
        shell.entries[0].state = .running
        let h = send("BBox", "hibr", index("BBru", 1))
        #expect(h.result?.stringValue == "/snapshots/4242.bbsnap")
        #expect(shell.requests.last.map { $0.0 == .hibernate && $0.1 == 4242 } == true)
    }

    @Test func snapshotsResumeAndGoToTheTrash() {
        shell.snapshotList = [SnapshotInfo(path: "/snapshots/a.bbsnap", bytes: 1234, modified: Date(timeIntervalSince1970: 0),
                                           record: nil, resumable: true, incompatible: nil, problem: nil, entered: true)]
        #expect(send("core", "cnte", .null(), ["kocl": NSAppleEventDescriptor(typeCode: code("BBsp"))]).result?.int32Value == 1)
        #expect(send("core", "getd", property("ptsz", of: index("BBsp", 1))).result?.int32Value == 1234)
        #expect(send("core", "getd", property("BBof", of: index("BBsp", 1))).result?.booleanValue == true)
        #expect(send("BBox", "resu", index("BBsp", 1)).errorNumber == 0)
        #expect(shell.resumed == ["/snapshots/a.bbsnap"])
        #expect(send("core", "delo", index("BBsp", 1)).errorNumber == 0)
        #expect(shell.deleted == ["/snapshots/a.bbsnap"])
    }

    @Test func importsInstallsAndExportsAsTheCommandLine() {
        let files = NSAppleEventDescriptor.list()
        files.insert(NSAppleEventDescriptor(fileURL: URL(fileURLWithPath: "/tmp/Game.sit")), at: 0)
        let imp = send("BBox", "impt", files, ["BBrp": NSAppleEventDescriptor(boolean: true)])
        #expect(imp.result?.atIndex(1)?.stringValue == "Imported/Game.sit")
        #expect(shell.imported.first?.0 == ["/tmp/Game.sit"] && shell.imported.first?.1 == true)

        let inst = send("BBox", "inst", named("BBpg", "SimpleText"),
                        ["BBsa": NSAppleEventDescriptor(boolean: true), "BBto": NSAppleEventDescriptor(string: "/tmp/Apps")])
        #expect(inst.result?.stringValue == "/made/SimpleText.app")
        #expect(shell.commandLines.last == ["install", simpleText, "--to", "/tmp/Apps", "--standalone"])

        let exp = send("BBox", "expt", named("BBpg", "Lemmings"), ["BBid": NSAppleEventDescriptor(string: "com.example.lem"),
                                                                     "BBnm": NSAppleEventDescriptor(string: "Lem")])
        #expect(exp.errorNumber == 0)
        #expect(shell.commandLines.last == ["export", lemmings, "--to", NSHomeDirectory() + "/Desktop", "--name", "Lem",
                                            "--bundle-id", "com.example.lem"])
        let refused = send("BBox", "inst", named("BBpg", "Lemmings"), ["BBnm": NSAppleEventDescriptor(string: "Refused")])
        #expect(refused.errorNumber == -10000 && refused.errorText == "cannot create it")
    }

    @Test func savesARunsScreen() {
        let shot = send("BBox", "shot", index("BBru", 1), ["kfil": NSAppleEventDescriptor(fileURL: URL(fileURLWithPath: "/tmp/s.png"))])
        #expect(shot.result?.stringValue == "/tmp/s.png")
        #expect(shell.requests.last.map { $0.0 == .screenshot && $0.2 == "/tmp/s.png" } == true)
        let refused = send("BBox", "shot", index("BBru", 1), ["kfil": NSAppleEventDescriptor(string: "/refused.png")])
        #expect(refused.errorNumber == -10000 && refused.errorText.contains("could not be written"))
        #expect(send("BBox", "shot", named("BBru", "Lemmings"), ["kfil": NSAppleEventDescriptor(string: "/tmp/l.png")])
            .errorNumber != 0)
    }

    /// send event: the event goes to the run as the guest takes it, with
    /// the data and parameters as the script gave them, and the program's
    /// result (or error) comes back.
    @Test func forwardsARawEventToAClassicProgram() throws {
        shell.reply = NSAppleEventDescriptor.record()
        shell.reply.setDescriptor(NSAppleEventDescriptor(string: "Dear"), forKeyword: keyDirectObject)
        let word = index("cwor", 1, of: index("docu", 1))
        let r = send("BBox", "snde", NSAppleEventDescriptor(string: "coregetd"),
                     ["BBto": index("BBru", 1), "BBdd": word,
                      "BBpm": userRecord([("rtyp", NSAppleEventDescriptor(typeCode: code("TEXT")))])])
        #expect(r.errorNumber == 0, "\(r.errorText)")
        #expect(r.result?.stringValue == "Dear")
        let (flat, target, wait) = try #require(shell.sent.last)
        #expect(target.pid == 4242 && target.signature == code("ttxt") && wait)
        let bytes = Data(flat)
        for s in ["BRec", "core", "getd", "cwor", "rtyp", "TEXT"] { #expect(bytes.range(of: Data(s.utf8)) != nil, "no \(s)") }

        // By creator, without waiting.
        _ = send("BBox", "snde", NSAppleEventDescriptor(string: "aevtoapp"),
                 ["BBto": NSAppleEventDescriptor(string: "ttxt"), "BBwr": NSAppleEventDescriptor(boolean: false)])
        #expect(shell.sent.count == 2 && shell.sent[1].2 == false)

        // The program's error is the script's.
        shell.reply = NSAppleEventDescriptor.record()
        shell.reply.setDescriptor(NSAppleEventDescriptor(int32: -1708), forKeyword: keyErrorNumber)
        shell.reply.setDescriptor(NSAppleEventDescriptor(string: "It doesn't understand"), forKeyword: keyErrorString)
        let e = send("BBox", "snde", NSAppleEventDescriptor(string: "BBBBxxxx"), ["BBto": index("BBru", 1)])
        #expect(e.errorNumber == -1708 && e.errorText == "It doesn't understand")
        // Hibernated runs take no events; a bad code is refused.
        #expect(send("BBox", "snde", NSAppleEventDescriptor(string: "aevtoapp"), ["BBto": index("BBru", 2)]).errorNumber == -1728)
        #expect(send("BBox", "snde", NSAppleEventDescriptor(string: "odoc"), ["BBto": index("BBru", 1)]).errorNumber == -1703)
    }
}

#endif
