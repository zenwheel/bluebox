// `bluebox install`: wrap a library application in a macOS .app bundle so it
// has its own Dock icon, can be launched from the Finder, and accepts
// documents dropped on it.
//
// The bundle's executable is a small sh script that execs `bluebox run`
// with the application, so the process Launch Services started is ours.
// With --standalone the bundle carries Blue Box and the program instead
// (bluebox export's bundle, Export.swift), so it stands alone.

#if canImport(AppKit)
import AppKit
import Foundation
import BlueBoxHost
import ForkStore

let bundleAppKey = "ClassicApplicationPath"
/// A bundle with its own Blue Box (install --background): the program, a
/// path in its Resources, and the options it runs with.
let bundledProgramKey = "BlueBoxProgram"
let bundledOptionsKey = "BlueBoxRunOptions"
let bundledProgramFolder = "Program"

/// The program a bundle made with its own Blue Box runs, and its options.
func bundledRun() -> (String, [String])? {
    guard let rel = Bundle.main.object(forInfoDictionaryKey: bundledProgramKey) as? String,
          let resources = Bundle.main.resourcePath else { return nil }
    let options = Bundle.main.object(forInfoDictionaryKey: bundledOptionsKey) as? [String] ?? []
    return ((resources as NSString).appendingPathComponent(rel), options)
}

// MARK: - Bundle

/// Uniform type identifiers for classic file types macOS also knows.
private func contentTypes(for type: UInt32) -> [String]? {
    switch fourCCString(type) {
    case "TEXT", "ttro": return ["public.plain-text"]
    case "PICT": return ["com.apple.pict"]
    case "GIFf": return ["com.compuserve.gif"]
    case "JPEG": return ["public.jpeg"]
    case "PNGf": return ["public.png"]
    case "TIFF": return ["public.tiff"]
    case "AIFF", "AIFC": return ["public.aiff-audio"]
    case "MooV": return ["com.apple.quicktime-movie"]
    case "PDF ": return ["com.adobe.pdf"]
    case "rtf ", "RTF ": return ["public.rtf"]
    default: return nil
    }
}

private func versionString(_ path: String) -> String? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    // 'vers' 1: major, minor, stage, release, region, then Pascal short version.
    guard let fork = ResourceFork(fork: mf.rsrc, length: mf.rsrc_len), let v = fork["vers", 1], v.count > 7 else {
        return nil
    }
    let n = Int(v[6])
    guard v.count >= 7 + n else { return nil }
    var out = [CChar](repeating: 0, count: n * 3 + 1)
    _ = v[7..<7 + n].withContiguousStorageIfAvailable { macroman_to_utf8($0.baseAddress, n, &out, out.count) }
    let s = str(out).trimmingCharacters(in: .whitespaces)
    return s.isEmpty ? nil : s
}

/// Why the application may ask for the microphone (the Sound Input Manager).
private let microphoneUsage = "Classic programs record sound through the microphone."
private let cameraUsage = "Classic programs digitize video from the camera, when you turn the camera setting on."

/// The bundle's scripting dictionary (sdef), so Script Editor shows the
/// program's terms and AppleScript can say `tell application "Scriptable
/// Text Editor" to get word 1 of document 1`: made from the program's own
/// 'aete' (Terminology), its empty standard suites filled in; from the
/// running program's answer to Get AETE when its 'scsz' says its terms
/// come from there; and, for a program with none, the Required Suite and
/// Do Script.  Every event the bundle gets goes to the classic program
/// (HostAppleEvents).
let scriptingDefinitionName = "BlueBox.sdef"

/// The program's terminology: what the running program says (Get AETE)
/// when asked to be launched for it, or its 'aete' resources.
func programTerminology(app: String, launch: Bool? = nil) -> Terminology? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(app, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    guard let fork = ResourceFork(fork: mf.rsrc, length: mf.rsrc_len) else { return nil }
    if launch ?? Terminology.launchToGetTerminology(fork: fork), let dynamic = runningTerminology(app: app) {
        return dynamic
    }
    return Terminology.of(fork: fork)
}

/// The terminology a program gives when sent Get AETE ('ascr'/'gdte'),
/// run headless for a moment; nil if it has no handler for it.
private func runningTerminology(app: String) -> Terminology? {
    guard let me = Bundle.main.executableURL?.resolvingSymlinksInPath().path else { return nil }
    let out = HostTemp.path("aete") + ".bin"
    defer { try? FileManager.default.removeItem(atPath: out) }
    let p = Process()
    p.executableURL = URL(fileURLWithPath: me)
    // A start-up notice (BBEdit's demo's) is answered with its default
    // button, as a user would to get on.
    p.arguments = ["run", app, "--headless", "--get-terminology", out, "--max", "400000000",
                   "--keys", "wait:20000000,return,wait:40000000,return,wait:80000000,return"]
    p.standardOutput = FileHandle.nullDevice
    p.standardError = FileHandle.nullDevice
    p.environment = ProcessInfo.processInfo.environment.merging(["BLUEBOX_NO_BUNDLE": "1"]) { $1 }
    guard (try? p.run()) != nil else { return nil }
    p.waitUntilExit()
    guard let data = FileManager.default.contents(atPath: out) else { return nil }
    return Terminology.list(flattened: [UInt8](data))
}

/// `bluebox sdef <app> [--launch]`: the scripting definition its bundle
/// gets, on standard output.
func sdefCommand(_ args: [String]) {
    var source: String?
    var launch: Bool?
    var appName: String?
    var i = 0
    while i < args.count {
        switch args[i] {
        case "--launch": launch = true
        case "--app":
            i += 1
            guard i < args.count else { usage() }
            appName = args[i]
        default:
            if args[i].hasPrefix("-") || source != nil { usage() }
            source = args[i]
        }
        i += 1
    }
    guard let source else { usage() }
    let app = URL(fileURLWithPath: resolveApplication(source, named: appName)).standardizedFileURL.path
    let title = (app as NSString).lastPathComponent
    print(programTerminology(app: app, launch: launch).map { $0.sdef(title: title) }
        ?? Terminology.minimalSdef(title: title), terminator: "")
}

/// The keys and the file that make a bundle scriptable.
func addScripting(_ info: inout [String: Any], resources: String, app: String, launchForTerms: Bool? = nil) throws {
    info["NSAppleScriptEnabled"] = true
    info["OSAScriptingDefinition"] = scriptingDefinitionName
    let title = info["CFBundleName"] as? String ?? (app as NSString).lastPathComponent
    let sdef = programTerminology(app: app, launch: launchForTerms).map { $0.sdef(title: title) }
        ?? Terminology.minimalSdef(title: title)
    let url = URL(fileURLWithPath: resources + "/" + scriptingDefinitionName)
    let data = Data(sdef.utf8)
    if (try? Data(contentsOf: url)) != data { try data.write(to: url) }
}

func infoPlist(app: String, name: String, executable: String, bundle: FinderBundle, creator: UInt32,
                       hasIcon: Bool) -> [String: Any] {
    let slug = name.lowercased().map { $0.isLetter || $0.isNumber ? String($0) : "-" }.joined()
    var info: [String: Any] = [
        "CFBundleDevelopmentRegion": "en",
        "CFBundleExecutable": executable,
        "CFBundleIdentifier": "local.bluebox.\(slug)",
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": name,
        "CFBundleDisplayName": name,
        "CFBundlePackageType": "APPL",
        "CFBundleVersion": "1",
        "LSMinimumSystemVersion": "13.0",
        "NSHighResolutionCapable": true,
        "NSMicrophoneUsageDescription": microphoneUsage,
        "NSCameraUsageDescription": cameraUsage,
        "NSPrincipalClass": "NSApplication",
        bundleAppKey: app,
    ]
    let sig = fourCCString(creator)
    if !sig.contains("?") { info["CFBundleSignature"] = sig }
    if let v = versionString(app) { info["CFBundleShortVersionString"] = v }
    if hasIcon { info["CFBundleIconFile"] = "AppIcon" }

    var docTypes: [[String: Any]] = []
    for type in bundle.documentTypes {
        let code = fourCCString(type)
        var entry: [String: Any] = [
            "CFBundleTypeName": "\(name) document (\(code))",
            "CFBundleTypeOSTypes": [code],
            "CFBundleTypeRole": code == "ttro" ? "Viewer" : "Editor",
            "LSHandlerRank": "Alternate",
        ]
        if let utis = contentTypes(for: type) { entry["LSItemContentTypes"] = utis }
        docTypes.append(entry)
    }
    // Classic documents rarely carry a type macOS knows; accept any file
    // dropped on the icon without claiming to be its usual application.
    docTypes.append([
        "CFBundleTypeName": "Classic document",
        "CFBundleTypeRole": "Viewer",
        "LSHandlerRank": "None",
        "LSItemContentTypes": ["public.data", "public.content"],
    ])
    info["CFBundleDocumentTypes"] = docTypes
    return info
}

private func shellQuote(_ s: String) -> String { "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'" }

private func launcherScript(classic: String, app: String) -> String {
    """
    #!/bin/sh
    # Made by bluebox install.
    exec \(shellQuote(classic)) run \(shellQuote(app)) "$@"

    """
}

func defaultInstallFolder() -> String {
    (NSHomeDirectory() as NSString).appendingPathComponent("Applications/Blue Box")
}

func installCommand(_ args: [String]) {
    if args.contains("--standalone") { standaloneInstall(args.filter { $0 != "--standalone" }) }
    if args.contains("--native") { nativeInstall(args.filter { $0 != "--native" }) }
    var source: String?
    var appName: String?
    var folder = defaultInstallFolder()
    var force = false
    var background = false
    var launchForTerms: Bool?
    var bundleName: String?
    var pretranslate = false
    var i = 0
    while i < args.count {
        switch args[i] {
        case "--background": background = true
        case "--name":
            i += 1
            guard i < args.count, !args[i].isEmpty else { usage() }
            bundleName = args[i]
        case "--to":
            i += 1
            guard i < args.count else { usage() }
            folder = (args[i] as NSString).expandingTildeInPath
        case "--app":
            i += 1
            guard i < args.count else { usage() }
            appName = args[i]
        case "--force": force = true
        case "--pretranslate": pretranslate = true
        case "--launch-for-terms": launchForTerms = true
        default:
            if args[i].hasPrefix("-") || source != nil { usage() }
            source = args[i]
        }
        i += 1
    }
    guard let source else { usage() }
    let app = URL(fileURLWithPath: resolveApplication(source, named: appName)).standardizedFileURL.path
    let file = (app as NSString).lastPathComponent
    let name = bundleName ?? file
    let bundlePath = (folder as NSString).appendingPathComponent(name + ".app")
    let fm = FileManager.default

    if fm.fileExists(atPath: bundlePath) {
        let existing = NSDictionary(contentsOfFile: bundlePath + "/Contents/Info.plist")
        guard force || existing?[bundleAppKey] != nil else {
            fail("\(bundlePath) exists and was not made by bluebox install (use --force to replace it)")
        }
        do { try fm.removeItem(atPath: bundlePath) } catch { fail("cannot replace \(bundlePath): \(error)") }
    }

    let finder = finderBundle(applicationAt: app)
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    var creator: UInt32 = 0
    if appledouble_read(app, &mf, &err, err.count) {
        creator = mac_file_creator(&mf)
        mac_file_free(&mf)
    }

    guard let selfPath = Bundle.main.executableURL?.resolvingSymlinksInPath().path else {
        fail("cannot find the classic executable")
    }
    let executable = name.replacingOccurrences(of: "/", with: ":")
    let icns = icnsData(finder.appIcons)
    do {
        try fm.createDirectory(atPath: bundlePath + "/Contents/MacOS", withIntermediateDirectories: true)
        try fm.createDirectory(atPath: bundlePath + "/Contents/Resources", withIntermediateDirectories: true)
        let launcher = bundlePath + "/Contents/MacOS/" + executable
        if background {
            // Its own Blue Box and the program's folder (the files the
            // program finds beside it: the Moose's "Moose Phrases"), so the
            // bundle stands alone and macOS can open it at login.
            try fm.copyItem(atPath: selfPath, toPath: launcher)
            let folder = (app as NSString).deletingLastPathComponent
            let copy = bundlePath + "/Contents/Resources/" + bundledProgramFolder + "/" + (folder as NSString).lastPathComponent
            try fm.createDirectory(atPath: (copy as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
            try fm.copyItem(atPath: folder, toPath: copy)
        } else {
            try Data(launcherScript(classic: selfPath, app: app).utf8).write(to: URL(fileURLWithPath: launcher))
        }
        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: launcher)
        if let icns { try icns.write(to: URL(fileURLWithPath: bundlePath + "/Contents/Resources/AppIcon.icns")) }
        var info = infoPlist(app: app, name: name, executable: executable, bundle: finder, creator: creator,
                             hasIcon: icns != nil)
        if background {
            let folder = ((app as NSString).deletingLastPathComponent as NSString).lastPathComponent
            info[bundledProgramKey] = bundledProgramFolder + "/" + folder + "/" + file
            info["CFBundleSignature"] = nil // a desk accessory file's creator is the Font/DA Mover's
            info[bundledOptionsKey] = ["--background"]
            info["LSUIElement"] = true
            info["CFBundleDocumentTypes"] = nil // it takes no documents
            info["CFBundleIdentifier"] = (info["CFBundleIdentifier"] as? String ?? "local.bluebox.app") + ".background"
        }
        try addScripting(&info, resources: bundlePath + "/Contents/Resources", app: app, launchForTerms: launchForTerms)
        let data = try PropertyListSerialization.data(fromPropertyList: info, format: .xml, options: 0)
        try data.write(to: URL(fileURLWithPath: bundlePath + "/Contents/Info.plist"))
        try Data("APPL\(info["CFBundleSignature"] as? String ?? "????")".utf8)
            .write(to: URL(fileURLWithPath: bundlePath + "/Contents/PkgInfo"))
    } catch {
        fail("cannot create \(bundlePath): \(error)")
    }

    // Tell Launch Services about the new bundle and its document types
    // (one for the background has none; it is found when first opened).
    let lsregister = "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
    if !background, let p = try? Process.run(URL(fileURLWithPath: lsregister), arguments: ["-f", bundlePath]) {
        p.waitUntilExit()
    }
    if background {
        // Signed (ad hoc) as a whole, so macOS can open it at login.
        if let p = try? Process.run(URL(fileURLWithPath: "/usr/bin/codesign"), arguments: ["--force", "--sign", "-", bundlePath]) {
            p.waitUntilExit()
            if p.terminationStatus != 0 { print("  note: codesign failed; Open at Login may not work") }
        }
    }
    print(bundlePath)
    if background { print("  runs in the background: its menu is in the menu bar's status item") }
    if finder.appIcons.isEmpty { print("  note: no Finder icon found; the bundle uses the generic icon") }
    let types = finder.documentTypes.map(fourCCString).joined(separator: ", ")
    if !types.isEmpty { print("  documents: \(types)") }
    if pretranslate { pretranslateInstalled(app: app, blueBox: selfPath) }
}

/// `bluebox install --native PROGRAM`: a bundle for a native SDK program
/// (docs/SDK.md), so it has its own Dock icon, takes documents dropped on
/// it (Open Documents) and is scriptable from macOS like a classic
/// program's bundle: every Apple Event the bundle gets goes to the
/// program's handlers (HostAppleEvents), and its scripting dictionary is
/// made from the 'aete' in its resources (--resources), or is the Required
/// Suite's.  The executable is a script that execs the program, with its
/// --resources and --signature.  --no-register leaves Launch Services
/// alone (the bundle is found when it is first opened).
private func nativeInstall(_ args: [String]) -> Never {
    var program: String?
    var resources: String?
    var signature: String?
    var bundleName: String?
    var folder = defaultInstallFolder()
    var force = false
    var register = true
    var i = 0
    func value() -> String {
        i += 1
        guard i < args.count, !args[i].isEmpty else { usage() }
        return args[i]
    }
    while i < args.count {
        switch args[i] {
        case "--resources": resources = URL(fileURLWithPath: value()).standardizedFileURL.path
        case "--signature":
            signature = value()
            guard signature?.utf8.count == 4 else { fail("--signature takes four characters (a creator code)") }
        case "--name": bundleName = value()
        case "--to": folder = (value() as NSString).expandingTildeInPath
        case "--force": force = true
        case "--no-register": register = false
        default:
            if args[i].hasPrefix("-") || program != nil { usage() }
            program = URL(fileURLWithPath: args[i]).standardizedFileURL.resolvingSymlinksInPath().path
        }
        i += 1
    }
    guard let program else { usage() }
    guard isNativeProgram(program) else { fail("\(program) is not a native program (an executable built with BlueBoxSDK)") }
    let name = bundleName ?? (program as NSString).lastPathComponent
    let bundlePath = (folder as NSString).appendingPathComponent(name + ".app")
    let fm = FileManager.default
    if fm.fileExists(atPath: bundlePath) {
        let existing = NSDictionary(contentsOfFile: bundlePath + "/Contents/Info.plist")
        guard force || existing?[bundleAppKey] != nil else {
            fail("\(bundlePath) exists and was not made by bluebox install (use --force to replace it)")
        }
        do { try fm.removeItem(atPath: bundlePath) } catch { fail("cannot replace \(bundlePath): \(error)") }
    }
    let executable = name.replacingOccurrences(of: "/", with: ":")
    var script = "#!/bin/sh\n# Made by bluebox install --native.\nexec \(shellQuote(program))"
    if let resources { script += " --resources \(shellQuote(resources))" }
    if let signature { script += " --signature \(shellQuote(signature))" }
    script += " \"$@\"\n"
    let slug = name.lowercased().map { $0.isLetter || $0.isNumber ? String($0) : "-" }.joined()
    var info: [String: Any] = [
        "CFBundleDevelopmentRegion": "en",
        "CFBundleExecutable": executable,
        "CFBundleIdentifier": "local.bluebox.\(slug)",
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": name,
        "CFBundleDisplayName": name,
        "CFBundlePackageType": "APPL",
        "CFBundleVersion": "1",
        "LSMinimumSystemVersion": "13.0",
        "NSHighResolutionCapable": true,
        "NSPrincipalClass": "NSApplication",
        bundleAppKey: program,
        "CFBundleDocumentTypes": [[
            "CFBundleTypeName": "Document",
            "CFBundleTypeRole": "Editor",
            "LSHandlerRank": "Alternate",
            "LSItemContentTypes": ["public.data", "public.content"],
        ]],
    ]
    if let signature { info["CFBundleSignature"] = signature }
    info["NSAppleScriptEnabled"] = true
    info["OSAScriptingDefinition"] = scriptingDefinitionName
    let sdef = resources.flatMap(resourceTerminology).map { $0.sdef(title: name) } ?? Terminology.minimalSdef(title: name)
    do {
        try fm.createDirectory(atPath: bundlePath + "/Contents/MacOS", withIntermediateDirectories: true)
        try fm.createDirectory(atPath: bundlePath + "/Contents/Resources", withIntermediateDirectories: true)
        let launcher = bundlePath + "/Contents/MacOS/" + executable
        try Data(script.utf8).write(to: URL(fileURLWithPath: launcher))
        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: launcher)
        try Data(sdef.utf8).write(to: URL(fileURLWithPath: bundlePath + "/Contents/Resources/" + scriptingDefinitionName))
        let data = try PropertyListSerialization.data(fromPropertyList: info, format: .xml, options: 0)
        try data.write(to: URL(fileURLWithPath: bundlePath + "/Contents/Info.plist"))
        try Data("APPL\(signature ?? "????")".utf8).write(to: URL(fileURLWithPath: bundlePath + "/Contents/PkgInfo"))
    } catch {
        fail("cannot create \(bundlePath): \(error)")
    }
    if register {
        let lsregister = "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
        if let p = try? Process.run(URL(fileURLWithPath: lsregister), arguments: ["-f", bundlePath]) { p.waitUntilExit() }
    }
    print(bundlePath)
    exit(0)
}

/// The terms in a resource file's 'aete' (AppleDouble, or a bare fork in
/// the data, as a native program's --resources takes either).
private func resourceTerminology(_ path: String) -> Terminology? {
    var mf = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &mf, &err, err.count) else { return nil }
    defer { mac_file_free(&mf) }
    let fork = mf.rsrc_len > 0 ? ResourceFork(fork: mf.rsrc, length: mf.rsrc_len)
                               : ResourceFork(fork: mf.data, length: mf.data_len)
    return fork.flatMap(Terminology.of)
}

/// `bluebox install --standalone`: a bundle that stands alone, made as
/// `bluebox export` makes one (Blue Box, the program and its folder, its
/// settings, all inside; what it writes in its own folder in Application
/// Support), in the install folder unless --to says otherwise, replacing
/// a bundle install made there before.  Not registered with Launch
/// Services: the Finder finds it there, and it can be moved anywhere.
private func standaloneInstall(_ args: [String]) -> Never {
    var pass: [String] = []
    var launchForTerms: Bool?
    var pretranslate = false
    for a in args {
        switch a {
        case "--launch-for-terms": launchForTerms = true
        case "--pretranslate": pretranslate = true
        default: pass.append(a)
        }
    }
    let bundle = exportCommand(pass, folder: defaultInstallFolder(), launchForTerms: launchForTerms,
                               replacingInstalled: true)
    if pretranslate, let info = NSDictionary(contentsOfFile: bundle + "/Contents/Info.plist"),
       let exe = info["CFBundleExecutable"] as? String {
        // Its own Blue Box translates, into its own cache.
        pretranslateInstalled(app: nil, blueBox: bundle + "/Contents/MacOS/" + exe)
    }
    exit(0)
}

/// The program's code translated ahead of its first run, into the JIT's
/// cache (`bluebox pretranslate`, in a process of its own: it launches the
/// program as a run would, without running it).
private func pretranslateInstalled(app: String?, blueBox: String) {
    let p = Process()
    p.executableURL = URL(fileURLWithPath: blueBox)
    // (A bundle standing alone: its executable runs the program it carries.)
    p.arguments = app.map { ["pretranslate", $0] } ?? ["--pretranslate"]
    let out = Pipe()
    p.standardOutput = out
    p.standardError = FileHandle.nullDevice
    guard (try? p.run()) != nil else { return }
    let data = out.fileHandleForReading.readDataToEndOfFile()
    p.waitUntilExit()
    let line = String(decoding: data, as: UTF8.self).split(separator: "\n").last.map(String.init) ?? ""
    if p.terminationStatus == 0, line.hasPrefix("pretranslated: ") {
        print("  translated ahead of time: \(line.dropFirst("pretranslated: ".count))")
    } else if line.hasPrefix("pretranslated: ") {
        print("  not translated ahead of time: \(line.dropFirst("pretranslated: ".count))")
    }
}

// MARK: - Dock name

/// The Dock names a tile after the bundle a process was started from, and
/// after the executable's file name without one, so an interactive run
/// outside a bundle starts itself again from a small bundle of the
/// application's name: a link to this program, an Info.plist and the
/// Finder icon, kept with the library.  Returns only if that fails.
/// Blue Box.app's bundle identifier (scripts/make-app.sh).  Not under
/// "local.bluebox.", which marks an installed application's bundle.
let shellBundleIdentifier = "local.bluebox-shell"

func reexecInNamedBundle(app: String, given: String? = nil) {
    let env = ProcessInfo.processInfo.environment
    // Started by Launch Services from a `bluebox install` bundle: the Dock
    // already has that bundle's name (and it may hold documents to open).
    let launcher = env["__CFBundleIdentifier"] ?? ""
    for prefix in ["local.bluebox.", "local.classic."] where launcher.hasPrefix(prefix) && !launcher.hasPrefix(prefix + "run.") {
        return // (local.classic: a bundle installed before the rename)
    }
    // Outside a bundle, or inside Blue Box.app (whose name the Dock would
    // show for every application).
    guard Bundle.main.bundleIdentifier == nil || Bundle.main.bundleIdentifier == shellBundleIdentifier,
          env["BLUEBOX_NO_BUNDLE"] == nil,
          let me = Bundle.main.executableURL?.resolvingSymlinksInPath().path else { return }
    let name = (app as NSString).lastPathComponent
    let file = name.replacingOccurrences(of: "/", with: ":")
    let support = ((defaultLibrary() as NSString).deletingLastPathComponent as NSString)
    let bundle = support.appendingPathComponent("Bundles/\(file).app")
    let exe = bundle + "/Contents/MacOS/bluebox"
    let fm = FileManager.default
    let slug = name.lowercased().map { $0.isLetter || $0.isNumber ? String($0) : "-" }.joined()
    var info: [String: Any] = [
        "CFBundleExecutable": "bluebox",
        "CFBundleIdentifier": "local.bluebox.run.\(slug)",
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": name,
        "CFBundleDisplayName": name,
        "CFBundlePackageType": "APPL",
        "NSHighResolutionCapable": true,
        "NSMicrophoneUsageDescription": microphoneUsage,
        "NSCameraUsageDescription": cameraUsage,
        "NSPrincipalClass": "NSApplication",
        bundleAppKey: app,
    ]
    let icns = icnsData(finderBundle(applicationAt: app).appIcons)
    if icns != nil { info["CFBundleIconFile"] = "AppIcon" }
    do {
        try fm.createDirectory(atPath: bundle + "/Contents/MacOS", withIntermediateDirectories: true)
        try fm.createDirectory(atPath: bundle + "/Contents/Resources", withIntermediateDirectories: true)
        if (try? fm.destinationOfSymbolicLink(atPath: exe)) != me {
            try? fm.removeItem(atPath: exe)
            try fm.createSymbolicLink(atPath: exe, withDestinationPath: me)
        }
        try addScripting(&info, resources: bundle + "/Contents/Resources", app: app, launchForTerms: false)
        let plist = try PropertyListSerialization.data(fromPropertyList: info, format: .xml, options: 0)
        let plistURL = URL(fileURLWithPath: bundle + "/Contents/Info.plist")
        if (try? Data(contentsOf: plistURL)) != plist { try plist.write(to: plistURL) }
        if let icns { try icns.write(to: URL(fileURLWithPath: bundle + "/Contents/Resources/AppIcon.icns")) }
    } catch {
        return
    }
    // The application as resolved, so the bundle's run does not look for
    // it again (in a library of CDs, by name) or check its archive.
    var args = [exe] + CommandLine.arguments.dropFirst()
    if let given, let at = args.indices.dropFirst(2).first(where: { args[$0] == given }) { args[at] = app }
    var cargs = args.map { strdup($0) } + [nil]
    execv(exe, &cargs)
    cargs.forEach { free($0) }
}

#endif
