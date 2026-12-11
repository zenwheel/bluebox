// The System Folder's Extensions as the shell lists them (M2b): what each
// is, and whether it loads as a run starts.
//
// Most of what installers put in Extensions is found where a program asks
// for it, with nothing loaded at startup: shared libraries (the Code
// Fragment Manager searches the folder), Open Transport modules,
// components, QuickDraw 3D plug-ins, Chooser and printer drivers, scripting
// additions.  Startup code ('INIT' resources) is different: it patched the
// system as the Mac started, and Blue Box's system is its own, so an INIT
// runs only when asked: by the defaults' extensions setting (every run) or
// a program's own (`bluebox set APP extensions NAME`), which the shell's
// switches write.  `bluebox extensions check` tries one first: its INITs
// run before a program that only quits, headless, and what they patched
// and whether the run got through are said.

import BlueBoxHost
import CCore
import ClassicFiles
import ForkStore
import Foundation

enum ExtensionKind: String {
    case startup = "startup code (INIT)"
    case library = "shared library, loaded by the programs that use it"
    case component = "component, found by the programs that ask"
    case driver = "printer or Chooser driver, in the Chooser"
    case scripting = "scripting addition, for AppleScript"
    case background = "background application"
    case other = "found by the programs that look for it"
}

struct ExtensionItem: Equatable {
    let path: String
    let type: String
    let creator: String
    let kind: ExtensionKind
    var name: String { (path as NSString).lastPathComponent }
    /// Whether it has startup code to load.
    var loadable: Bool { kind == .startup }
}

/// What an extension file is, by its type and resources.
func extensionKind(type: String, resourceTypes: Set<String>) -> ExtensionKind {
    if resourceTypes.contains("INIT") { return .startup }
    switch type {
    case "shlb", "libr", "stub", "shlf": return .library
    case "thng": return .component
    case "PRER", "PRES", "RDEV", "PRVR": return .driver
    case "osax": return .scripting
    case "appe": return .background
    default: break
    }
    if resourceTypes.contains("thng") { return .component }
    if resourceTypes.contains("cfrg") { return .library }
    return .other
}

/// The folders whose files' startup code the Start Manager ran, in its
/// order; a run's extensions setting finds names in them in this order.
let startupFolders = ["Extensions", "Control Panels"]

/// The Extensions folder's files, or another startup folder's (one level,
/// as the Start Manager read them).
func extensionItems(systemFolder: String, in name: String = "Extensions") -> [ExtensionItem] {
    let folder = systemFolder + "/" + name
    let names = ((try? FileManager.default.contentsOfDirectory(atPath: folder)) ?? [])
        .filter { !$0.hasPrefix(".") && $0 != "Icon\r" }
        .sorted { $0.localizedStandardCompare($1) == .orderedAscending }
    return names.compactMap { name in
        let path = folder + "/" + name
        var isDir: ObjCBool = false
        guard FileManager.default.fileExists(atPath: path, isDirectory: &isDir), !isDir.boolValue,
              let meta = ClassicMeta.read(path), meta.isClassic else { return nil }
        let fork = meta.resourceFork.withUnsafeBufferPointer { ResourceFork(fork: $0.baseAddress, length: $0.count) }
        var types = Set<String>()
        for t in ["INIT", "thng", "cfrg"] where !(fork?.ids(t).isEmpty ?? true) { types.insert(t) }
        let type = fourCCString(meta.type)
        return ExtensionItem(path: path, type: type, creator: fourCCString(meta.creator),
                             kind: extensionKind(type: type, resourceTypes: types))
    }
}

/// Whether settings load an extension (by its name in Extensions, or its path).
func extensionLoads(_ item: ExtensionItem, in settings: AppSettings?) -> Bool {
    listItems(settings?.extensions ?? []).contains { $0 == item.name || $0 == item.path }
}

/// Settings with an extension loaded at each launch, or not.
func settingExtension(_ item: ExtensionItem, loads: Bool, in settings: AppSettings) -> AppSettings {
    var s = settings
    var names = listItems(s.extensions ?? []).filter { $0 != item.name && $0 != item.path }
    if loads { names.append(item.name) }
    s.extensions = names.isEmpty ? nil : names
    return s
}

/// A program that does nothing but quit (CODE 0's jump table to CODE 1's
/// _ExitToShell), for trying startup code on its own.
func writeQuitProgram(to path: String) throws {
    // CODE 0: above A5 32, globals 0, jump table 8 bytes at 32: one entry
    // (offset 0 in CODE 1: MOVE.W #1,-(SP); _LoadSeg).
    let code0: [UInt8] = [0, 0, 0, 0x28, 0, 0, 0, 0, 0, 0, 0, 8, 0, 0, 0, 0x20,
                          0, 0, 0x3F, 0x3C, 0, 1, 0xA9, 0xF0]
    // CODE 1: first entry 0, one entry; _ExitToShell.
    let code1: [UInt8] = [0, 0, 0, 1, 0xA9, 0xF4]
    var specs: [rsrc_spec] = []
    let parts: [(Int16, [UInt8], UInt32)] = [(0, code0, fourCCValue("CODE")), (1, code1, fourCCValue("CODE")),
                                             (-1, [0x58, 0x80, 0, 0x10, 0, 0, 0, 0x08, 0, 0], fourCCValue("SIZE"))]
    let buffers = parts.map { part -> UnsafeMutablePointer<UInt8> in
        let p = UnsafeMutablePointer<UInt8>.allocate(capacity: part.1.count)
        p.initialize(from: part.1, count: part.1.count)
        return p
    }
    defer { buffers.forEach { $0.deallocate() } }
    for (i, part) in parts.enumerated() {
        var spec = rsrc_spec()
        spec.type = part.2
        spec.id = part.0
        spec.data = UnsafePointer(buffers[i])
        spec.len = UInt32(part.1.count)
        specs.append(spec)
    }
    var out: UnsafeMutablePointer<UInt8>?
    var len = 0
    guard rsrc_build(specs, specs.count, &out, &len), let out else { throw LocationError("could not make the program") }
    defer { bb_free(out) }
    var meta = ClassicMeta()
    meta.type = fourCCValue("APPL")
    meta.creator = fourCCValue("BBqt")
    meta.resourceFork = Array(UnsafeBufferPointer(start: out, count: len))
    guard FileManager.default.createFile(atPath: path, contents: Data()) else { throw LocationError("could not write \(path)") }
    try meta.write(sidecarOf: path)
}

/// What trying an extension's startup code showed.
struct ExtensionCheck {
    var ran: Bool          /* its INITs ran and the program after them quit */
    var patched: [String]  /* the traps it patched */
    var stop: String       /* how the run ended */
}

/// The lines of a `--log traps` run: the traps an INIT patched (the trap
/// log's "SetTrapAddress(A9C9) = 00123456" lines, which every form of the
/// call writes) and how the run stopped.
func readExtensionCheck(_ output: String) -> ExtensionCheck {
    var patched: [String] = []
    var stop = ""
    for line in output.split(separator: "\n").map(String.init) {
        if line.hasPrefix("stopped: ") { stop = String(line.dropFirst(9)) }
        guard let r = line.range(of: "SetTrapAddress(") else { continue }
        let word = "$" + line[r.upperBound...].prefix { $0.isHexDigit }
        if word.count > 1 && !patched.contains(word) { patched.append(word) }
    }
    return ExtensionCheck(ran: stop.isEmpty || stop.hasPrefix("ExitToShell"), patched: patched, stop: stop)
}

/// bluebox extensions [check <name or file>...]
func extensionsCommand(_ args: [String]) {
    let system = defaultDisk() + "/System Folder"
    let defaults = defaultSettings()
    guard let first = args.first else {
        let items = extensionItems(systemFolder: system)
            + extensionItems(systemFolder: system, in: "Control Panels").filter(\.loadable)
        if items.isEmpty { print("(the Extensions folder is empty)") }
        for item in items {
            let loads = item.loadable ? (extensionLoads(item, in: defaults) ? ", loads at every launch" : ", not loaded") : ""
            let kind = item.path.contains("/Control Panels/") ? "control panel with startup code (INIT)" : item.kind.rawValue
            print("\(item.name)  \(item.type)/\(item.creator)  \(kind)\(loads)")
        }
        return
    }
    guard first == "check", args.count > 1 else { usage() }
    var failed = false
    for spec in args.dropFirst() {
        let inFolder = startupFolders.map { system + "/" + $0 + "/" + spec }.first { FileManager.default.fileExists(atPath: $0) }
        let path = spec.contains("/") ? spec : inFolder ?? spec
        let fork = ClassicMeta.read(path)?.resourceFork.withUnsafeBufferPointer {
            ResourceFork(fork: $0.baseAddress, length: $0.count)
        }
        guard !(fork?.ids("INIT").isEmpty ?? true) else {
            print("\((path as NSString).lastPathComponent): no startup code (INIT resources) to run")
            continue
        }
        let work = HostTemp.path("extcheck")
        try? FileManager.default.createDirectory(atPath: work, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: work) }
        let program = work + "/Quit"
        do { try writeQuitProgram(to: program) } catch { fail("\(error)") }
        let p = Process()
        p.executableURL = URL(fileURLWithPath: Bundle.main.executablePath ?? CommandLine.arguments[0])
        p.arguments = ["run", program, "--headless", "--init", path, "--max", "200000000", "--log", "traps"]
        let pipe = Pipe()
        p.standardOutput = pipe
        p.standardError = pipe
        do { try p.run() } catch { fail("\(error)") }
        let data = pipe.fileHandleForReading.readToEndRetrying()
        p.waitUntilExit()
        let out = String(decoding: data, as: UTF8.self)
        let check = readExtensionCheck(out)
        let initError = out.split(separator: "\n").first { $0.hasPrefix("bluebox: INIT ") }
        let ok = check.ran && initError == nil && p.terminationStatus == 0
        failed = failed || !ok
        print("\((path as NSString).lastPathComponent): \(ok ? "ran" : "did not run through")"
              + (check.patched.isEmpty ? "" : "; patched \(check.patched.joined(separator: ", "))")
              + (ok ? "" : "; \(initError.map(String.init) ?? check.stop)"))
    }
    if failed { exit(1) }
}
