// The System Folder's Startup Items, as the Finder opened them at startup:
// each item in the folder in turn (by name), an alias as what it stands
// for.  An application, a control panel, a background application or a
// desk accessory opens as a run of its own; a document opens with the
// application that made it; a sound, a folder or something nothing here
// opens is passed over, and said so.  The shell opens them as it starts
// when its preference says (Preferences.json's startupItems, `bluebox
// startup on`) and no classic program is running yet; `bluebox startup run`
// opens them at once.

import BlueBoxHost
import ClassicFiles
import Foundation

struct StartupItem: Equatable {
    /// The item in Startup Items.
    let path: String
    /// What opens: the program, and the documents it is given.
    var program: String?
    var documents: [String] = []
    /// Why it isn't opened.
    var skipped: String?

    var name: String { (path as NSString).lastPathComponent }
}

/// An alias file's original: the host path Blue Box's aliases keep, else
/// the Mac path its record gives, on the classic disk.
func aliasOriginal(_ path: String, disk: String) -> String? {
    guard let meta = ClassicMeta.read(path), meta.isAlias,
          let rec = ClassicAlias.record(inFork: meta.resourceFork) else { return nil }
    if let host = ClassicAlias.hostPath(of: rec), FileManager.default.fileExists(atPath: host) { return host }
    guard let mac = ClassicAlias.macPath(of: rec) else { return nil }
    // "Macintosh HD:Folder:Item": the disk's folder; '/' in a Mac name is ':' on the host.
    let parts = mac.split(separator: ":", omittingEmptySubsequences: false).map(String.init)
    guard parts.count > 1, !parts[0].isEmpty else { return nil }
    let host = disk + "/" + parts.dropFirst().filter { !$0.isEmpty }.map { $0.replacingOccurrences(of: "/", with: ":") }
        .joined(separator: "/")
    return FileManager.default.fileExists(atPath: host) ? host : nil
}

/// What the Startup Items folder opens, in order.  `applications(creator)`
/// finds the applications for a document (nearest the top of the library
/// and the disk first).
func startupItems(systemFolder: String, disk: String,
                  applications: (UInt32) -> [String]) -> [StartupItem] {
    let folder = systemFolder + "/Startup Items"
    let names = ((try? FileManager.default.contentsOfDirectory(atPath: folder)) ?? [])
        .filter { !$0.hasPrefix(".") && $0 != "Icon\r" }
        .sorted { $0.localizedStandardCompare($1) == .orderedAscending }
    return names.map { name in
        let path = folder + "/" + name
        var item = StartupItem(path: path)
        var target = path
        if let meta = ClassicMeta.read(path), meta.isAlias {
            guard let original = aliasOriginal(path, disk: disk) else {
                item.skipped = "its original can't be found"
                return item
            }
            target = original
        }
        var isDir: ObjCBool = false
        if FileManager.default.fileExists(atPath: target, isDirectory: &isDir), isDir.boolValue {
            item.skipped = "a folder"
            return item
        }
        guard let meta = ClassicMeta.read(target), meta.type != 0 else {
            item.skipped = "not a classic file"
            return item
        }
        if runsAloneTypes.contains(meta.type) {
            item.program = target
        } else if meta.type == fourCCValue("sfil") {
            item.skipped = "a sound (not played)"
        } else if let app = applications(meta.creator).first {
            item.program = app
            item.documents = [target]
        } else {
            item.skipped = "no application opens it (creator ‘\(fourCCString(meta.creator))’)"
        }
        return item
    }
}

/// The Startup Items of Blue Box's own System Folder.
func ownStartupItems() -> [StartupItem] {
    let disk = defaultDisk()
    let index = ClassicApplicationIndex(roots: [sharedLibrary(), disk])
    return startupItems(systemFolder: disk + "/System Folder", disk: disk,
                        applications: { index.applications(creator: $0) })
}

/// Whether the shell opens the Startup Items now: asked to in the
/// preferences, and no classic program running yet (the classic Mac
/// "starting up", not a shell opened again beside running programs).
func shellOpensStartupItems(preferences: BlueBoxPreferences, running: [String]) -> Bool {
    (preferences.startupItems ?? false) && running.isEmpty
}

/// Each item that opens, as `bluebox run` arguments.
func startupRunArguments(_ items: [StartupItem]) -> [[String]] {
    items.compactMap { item in item.program.map { [$0] + item.documents } }
}

/// Start each in a process of its own (`bluebox run`), as the shell does.
func openStartupItems(_ items: [StartupItem], say: (String) -> Void) {
    let me = Bundle.main.executablePath ?? CommandLine.arguments[0]
    for args in startupRunArguments(items) {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: me)
        p.arguments = ["run"] + args
        var env = ProcessInfo.processInfo.environment
        env[RunningProgram.launchedByVariable] = "shell"
        p.environment = env
        do {
            try p.run()
            say("Opened \((args[0] as NSString).lastPathComponent) from Startup Items")
        } catch {
            say("Could not open \((args[0] as NSString).lastPathComponent) from Startup Items: \(error.localizedDescription)")
        }
    }
}

/// bluebox startup [run|on|off]
func startupCommand(_ args: [String]) {
    let data = dataFolder()
    var prefs = BlueBoxPreferences.read(dataFolder: data)
    switch args.first {
    case nil:
        let items = ownStartupItems()
        print("Startup Items open when the shell starts: \(prefs.startupItems ?? false ? "on" : "off")")
        if items.isEmpty { print("(the Startup Items folder is empty)") }
        for item in items {
            if let p = item.program {
                let docs = item.documents.map { " with " + ($0 as NSString).lastPathComponent }.joined()
                print("  \(item.name): opens \((p as NSString).lastPathComponent)\(item.documents.isEmpty ? "" : docs)")
            } else {
                print("  \(item.name): passed over, \(item.skipped ?? "")")
            }
        }
    case "run" where args.count == 1:
        openStartupItems(ownStartupItems()) { print($0) }
    case "on" where args.count == 1, "off" where args.count == 1:
        prefs.startupItems = args[0] == "on" ? true : nil
        do { try prefs.write(dataFolder: data) } catch { fail("\(error)") }
    default:
        usage()
    }
}
