// `bluebox install` on Linux (M12): a classic program as one of the
// desktop's applications, in the XDG data folder ($XDG_DATA_HOME, else
// ~/.local/share), as freedesktop.org's specifications have it:
//
//   applications/<id>.desktop             the launcher: `bluebox run` with the program
//   icons/hicolor/NxN/apps/<id>.png        its Finder icon, at the theme's usual sizes
//   icons/hicolor/NxN/mimetypes/<m>.png    its documents' Finder icons
//   mime/packages/<id>.xml                 its document types (shared-mime-info)
//
// then update-desktop-database, update-mime-database and gtk-update-icon-cache,
// where the host has them.  `bluebox install --remove` takes them away.
//
// <id> is local.bluebox.<the name, lowercased>, as macOS's bundle identifier
// is.  A classic document's type and creator are in its ._ sidecar, where no
// MIME sniffing looks, so each document type of the program is its own MIME
// type (application/x-bluebox-<creator>-<type>), a subclass of the host's
// type where there is one (TEXT is text/plain), and the launcher takes the
// host's types too: a text file's "Open With" offers SimpleText.
//
// The text it writes is made here on every platform (the tests check it on
// macOS too); the command is Linux's (macOS's install makes a bundle).

import Foundation
import BlueBoxHost
import ClassicFiles
import ForkStore

/// What `bluebox install` puts in the XDG data folder for one program.
struct DesktopInstall {
    /// The desktop file's ID and the icon's name (local.bluebox.simpletext).
    let id: String
    let name: String
    /// The program (`bluebox run`'s argument) and the bluebox that runs it.
    let program: String
    let blueBox: String
    let creator: UInt32
    /// Its BNDL's document types (the FREFs other than APPL), each with
    /// its icons when the bundle draws them.
    let documents: [(type: UInt32, icons: [IconImage])]
    let icons: [IconImage]

    /// The sizes of the hicolor theme's folders the icons go in: the
    /// Finder's 16 and 32 pixels as drawn, the rest blown up by whole pixels.
    static let iconSizes = [16, 32, 48, 64, 128, 256]

    /// The program's Finder bundle read from its resources.
    init(program: String, name: String, blueBox: String) {
        self.program = program
        self.name = name
        self.blueBox = blueBox
        id = desktopID(name: name)
        let finder = finderBundle(applicationAt: program)
        icons = finder.appIcons
        var mf = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        var creator: UInt32 = 0
        var fork: ResourceFork?
        if appledouble_read(program, &mf, &err, err.count) {
            creator = mac_file_creator(&mf)
            fork = ResourceFork(fork: mf.rsrc, length: mf.rsrc_len)
            mac_file_free(&mf)
        }
        self.creator = creator
        documents = finder.documentTypes.filter(isDocumentType).map { type in
            (type, fork.map { documentIcons(fork: $0, creator: creator, type: type) } ?? [])
        }
    }

    /// The MIME types the launcher takes: the program's own, then the
    /// host's for those that have one.
    var mimeTypes: [String] {
        let own = documents.map { classicMIMEType(creator: creator, type: $0.type) }
        var host: [String] = []
        for d in documents {
            if let h = hostMIMEType(for: d.type), !host.contains(h) { host.append(h) }
        }
        return own + host
    }

    /// applications/<id>.desktop.
    var desktopEntry: String {
        var lines = [
            "[Desktop Entry]",
            "Type=Application",
            "Version=1.5",
            "Name=" + desktopString(name),
            "Comment=" + desktopString("Classic Mac program, run by Blue Box"),
            "Icon=" + (icons.isEmpty ? "bluebox" : id),
            // The GTK host's windows say this ID (their Wayland app ID and
            // X11 WM_CLASS), so the dock shows them as this launcher's.
            "Exec=" + desktopExec(["env", "BLUEBOX_APP_ID=" + id, blueBox, "run", program]) + " %F",
            "Terminal=false",
            "Categories=System;Emulator;",
            "StartupWMClass=" + id,
        ]
        let types = mimeTypes
        if !types.isEmpty { lines.append("MimeType=" + types.map { $0 + ";" }.joined()) }
        // Marks it as bluebox install's (--force, --remove) and says which program.
        lines.append(desktopProgramKey + "=" + desktopString(program))
        return lines.joined(separator: "\n") + "\n"
    }

    /// mime/packages/<id>.xml, or nil when the program has no document types.
    var mimePackage: String? {
        guard !documents.isEmpty else { return nil }
        var xml = """
            <?xml version="1.0" encoding="UTF-8"?>
            <!-- Made by bluebox install: the document types of \(xmlEscape(name)). -->
            <mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">

            """
        for d in documents {
            let mime = classicMIMEType(creator: creator, type: d.type)
            xml += "  <mime-type type=\"\(mime)\">\n"
            xml += "    <comment>\(xmlEscape("\(name) document (\(fourCCText(d.type)))"))</comment>\n"
            if let host = hostMIMEType(for: d.type) { xml += "    <sub-class-of type=\"\(host)\"/>\n" }
            if !d.icons.isEmpty { xml += "    <icon name=\"\(mimeIconName(mime))\"/>\n" }
            xml += "  </mime-type>\n"
        }
        return xml + "</mime-info>\n"
    }

    /// Every file it writes, by its path under the data folder.
    func files() -> [(path: String, data: Data)] {
        var out: [(String, Data)] = [("applications/\(id).desktop", Data(desktopEntry.utf8))]
        if let xml = mimePackage { out.append(("mime/packages/\(id).xml", Data(xml.utf8))) }
        out += pngFiles(icons, folder: "apps", name: id)
        for d in documents {
            out += pngFiles(d.icons, folder: "mimetypes", name: mimeIconName(classicMIMEType(creator: creator, type: d.type)))
        }
        return out
    }

    private func pngFiles(_ icons: [IconImage], folder: String, name: String) -> [(String, Data)] {
        guard !icons.isEmpty else { return [] }
        return DesktopInstall.iconSizes.compactMap { size in
            guard let img = icon(icons, at: size), let png = pngData(rgba: img.rgba, width: size, height: size) else {
                return nil
            }
            return ("icons/hicolor/\(size)x\(size)/\(folder)/\(name).png", png)
        }
    }
}

/// The key in a desktop entry bluebox install made that names its program.
let desktopProgramKey = "X-BlueBox-Program"

/// local.bluebox.<name>: lowercase ASCII letters and digits, other runs a dash.
func desktopID(name: String) -> String {
    var slug = ""
    for ch in name.lowercased().unicodeScalars {
        if ch.isASCII, CharacterSet.alphanumerics.contains(ch) {
            slug.unicodeScalars.append(ch)
        } else if !slug.isEmpty, !slug.hasSuffix("-") {
            slug += "-"
        }
    }
    while slug.hasSuffix("-") { slug.removeLast() }
    if slug.isEmpty {
        slug = "program-" + name.utf8.map { String(format: "%02x", $0) }.joined()
    }
    return "local.bluebox." + slug
}

/// A FREF's file type that is a document's: not a folder, a disk or any file.
private func isDocumentType(_ type: UInt32) -> Bool {
    !["****", "fold", "disk", "APPL"].contains(fourCCText(type))
}

/// A four-character code in a MIME type: lowercase letters and digits as
/// they are, other bytes as _ and two hex digits (so "TEXT" is text, "MPG3"
/// mpg3, "W8BN" w8bn, "sfil" sfil, "rtf " rtf_20).
private func mimeCode(_ code: UInt32) -> String {
    (0..<4).map { i -> String in
        let b = UInt8((code >> UInt32(24 - i * 8)) & 0xFF)
        let lower = b >= 0x41 && b <= 0x5A ? b + 0x20 : b
        if (lower >= 0x61 && lower <= 0x7A) || (lower >= 0x30 && lower <= 0x39) {
            return String(UnicodeScalar(lower))
        }
        return String(format: "_%02x", b)
    }.joined()
}

/// The MIME type of one program's documents of one type.
func classicMIMEType(creator: UInt32, type: UInt32) -> String {
    "application/x-bluebox-\(mimeCode(creator))-\(mimeCode(type))"
}

/// A MIME type's icon name (shared-mime-info: its slash a dash).
func mimeIconName(_ mime: String) -> String { mime.replacingOccurrences(of: "/", with: "-") }

/// The host's MIME type for classic file types it also has, as freedesktop.org's
/// database names them (Internet Config's standard mappings, filemgr.c's).
func hostMIMEType(for type: UInt32) -> String? {
    switch fourCCText(type) {
    case "TEXT", "ttro": return "text/plain"
    case "PICT": return "image/x-pict"
    case "GIFf": return "image/gif"
    case "JPEG": return "image/jpeg"
    case "PNGf": return "image/png"
    case "TIFF": return "image/tiff"
    case "BMPp", "BMP ": return "image/bmp"
    case "AIFF": return "audio/x-aiff"
    case "AIFC": return "audio/x-aifc"
    case "WAVE": return "audio/x-wav"
    case "ULAW": return "audio/basic"
    case "Midi": return "audio/midi"
    case "MPG3": return "audio/mpeg"
    case "MooV": return "video/quicktime"
    case "MPEG": return "video/mpeg"
    case "PDF ": return "application/pdf"
    case "rtf ", "RTF ": return "application/rtf"
    case "W8BN": return "application/msword"
    default: return nil
    }
}

/// A desktop entry's string value: backslash, newline, tab and return escaped.
func desktopString(_ s: String) -> String {
    var out = ""
    for ch in s {
        switch ch {
        case "\\": out += "\\\\"
        case "\n": out += "\\n"
        case "\t": out += "\\t"
        case "\r": out += "\\r"
        default: out.append(ch)
        }
    }
    return out
}

/// An Exec line of arguments (no field codes): each with a reserved
/// character quoted, ", `, $ and \ escaped in the quotes, % doubled, then
/// escaped as a string value (so a backslash ends up as four).
func desktopExec(_ args: [String]) -> String {
    let reserved = Set(" \t\n\"'\\><~|&;$*?#()`")
    return desktopString(args.map { arg -> String in
        let a = arg.replacingOccurrences(of: "%", with: "%%")
        guard a.isEmpty || a.contains(where: { reserved.contains($0) }) else { return a }
        var q = "\""
        for ch in a {
            if "\"`$\\".contains(ch) { q.append("\\") }
            q.append(ch)
        }
        return q + "\""
    }.joined(separator: " "))
}

func xmlEscape(_ s: String) -> String {
    s.replacingOccurrences(of: "&", with: "&amp;").replacingOccurrences(of: "<", with: "&lt;")
        .replacingOccurrences(of: ">", with: "&gt;").replacingOccurrences(of: "\"", with: "&quot;")
}

/// The XDG data folder: $XDG_DATA_HOME when it is a full path, else
/// $HOME/.local/share (HOME as the environment has it, as Ingest.swift's
/// library: Foundation's home on Linux is the password file's).
func xdgDataHome() -> String {
    let env = ProcessInfo.processInfo.environment
    if let d = env["XDG_DATA_HOME"], d.hasPrefix("/") { return d }
    let home = env["HOME"].flatMap { $0.isEmpty ? nil : $0 } ?? FileManager.default.homeDirectoryForCurrentUser.path
    return home + "/.local/share"
}

enum DesktopInstallError: Error, CustomStringConvertible {
    case notOurs(String)
    case notInstalled(String)
    case io(String, Error)

    var description: String {
        switch self {
        case .notOurs(let p): return "\(p) exists and was not made by bluebox install (use --force to replace it)"
        case .notInstalled(let what): return "no program installed as \(what)"
        case .io(let p, let e): return "cannot write \(p): \(e)"
        }
    }
}

/// The program a desktop entry bluebox install made runs, or nil for
/// another entry (or none).
func desktopEntryProgram(at path: String) -> String? {
    guard let text = try? String(contentsOfFile: path, encoding: .utf8) else { return nil }
    for line in text.split(separator: "\n") where line.hasPrefix(desktopProgramKey + "=") {
        return unescapeDesktopString(String(line.dropFirst(desktopProgramKey.count + 1)))
    }
    return nil
}

private func unescapeDesktopString(_ s: String) -> String {
    var out = ""
    var escaped = false
    for ch in s {
        if escaped {
            switch ch {
            case "n": out += "\n"
            case "t": out += "\t"
            case "r": out += "\r"
            case "s": out += " "
            default: out.append(ch)
            }
            escaped = false
        } else if ch == "\\" {
            escaped = true
        } else {
            out.append(ch)
        }
    }
    return out
}

/// Writes the program's files into the data folder (replacing what an
/// earlier install of the same ID wrote); returns the paths written.
@discardableResult
func installDesktopFiles(_ inst: DesktopInstall, dataHome: String, force: Bool) throws -> [String] {
    let fm = FileManager.default
    let entry = dataHome + "/applications/\(inst.id).desktop"
    if fm.fileExists(atPath: entry) {
        guard force || desktopEntryProgram(at: entry) != nil else { throw DesktopInstallError.notOurs(entry) }
        removeDesktopFiles(id: inst.id, dataHome: dataHome)
    }
    var written: [String] = []
    for (rel, data) in inst.files() {
        let path = dataHome + "/" + rel
        do {
            try fm.createDirectory(atPath: (path as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
            try data.write(to: URL(fileURLWithPath: path))
        } catch {
            throw DesktopInstallError.io(path, error)
        }
        written.append(path)
    }
    return written
}

/// The ID of the installed program named by `given`: a name, a desktop ID
/// or the program's path.
func installedDesktopID(_ given: String, dataHome: String) -> String? {
    let apps = dataHome + "/applications"
    var ids = [given.hasSuffix(".desktop") ? String(given.dropLast(8)) : given, desktopID(name: given)]
    ids.append(desktopID(name: (given as NSString).lastPathComponent))
    for id in ids where desktopEntryProgram(at: "\(apps)/\(id).desktop") != nil { return id }
    let path = URL(fileURLWithPath: given).standardizedFileURL.path
    for file in (try? FileManager.default.contentsOfDirectory(atPath: apps))?.sorted() ?? [] where file.hasSuffix(".desktop") {
        if desktopEntryProgram(at: "\(apps)/\(file)") == path { return String(file.dropLast(8)) }
    }
    return nil
}

/// The ID of the launcher bluebox install made for exactly this program
/// (its X-BlueBox-Program), if any: a run of it started elsewhere (the
/// shell) says this ID, so the dock shows its windows as the launcher's.
func desktopLauncherID(program: String, dataHome: String) -> String? {
    let apps = dataHome + "/applications"
    let path = URL(fileURLWithPath: program).standardizedFileURL.path
    for file in (try? FileManager.default.contentsOfDirectory(atPath: apps))?.sorted() ?? []
    where file.hasSuffix(".desktop") && file != "\(shellAppID).desktop" {
        if desktopEntryProgram(at: "\(apps)/\(file)") == path { return String(file.dropLast(8)) }
    }
    return nil
}

/// Removes what installDesktopFiles wrote for the ID; returns the paths removed.
@discardableResult
func removeDesktopFiles(id: String, dataHome: String) -> [String] {
    let fm = FileManager.default
    var gone: [String] = []
    func remove(_ path: String) {
        if (try? fm.removeItem(atPath: path)) != nil { gone.append(path) }
    }
    // Its document types' icons, unless another program's package names the type too.
    let package = dataHome + "/mime/packages/\(id).xml"
    let packages = dataHome + "/mime/packages"
    if let xml = try? String(contentsOfFile: package, encoding: .utf8) {
        let others = ((try? fm.contentsOfDirectory(atPath: packages)) ?? []).filter { $0 != "\(id).xml" }
            .compactMap { try? String(contentsOfFile: "\(packages)/\($0)", encoding: .utf8) }
        for mime in mimeTypesDefined(in: xml) where !others.contains(where: { $0.contains("type=\"\(mime)\"") }) {
            for size in DesktopInstall.iconSizes {
                remove(dataHome + "/icons/hicolor/\(size)x\(size)/mimetypes/\(mimeIconName(mime)).png")
            }
        }
    }
    remove(package)
    for size in DesktopInstall.iconSizes { remove(dataHome + "/icons/hicolor/\(size)x\(size)/apps/\(id).png") }
    remove(dataHome + "/icons/hicolor/scalable/apps/\(id).svg") // the shell's (ShellLauncher.swift)
    remove(dataHome + "/applications/\(id).desktop")
    return gone
}

private func mimeTypesDefined(in xml: String) -> [String] {
    xml.components(separatedBy: "<mime-type type=\"").dropFirst().compactMap { $0.split(separator: "\"").first.map(String.init) }
}

/// The desktop's caches of the data folder brought up to date, with the
/// tools the host has (desktop-file-utils, shared-mime-info, GTK's); a
/// missing tool is skipped, one that fails is said.
func refreshDesktopDatabases(dataHome: String) {
    let runs: [(String, [String])] = [
        ("update-desktop-database", ["-q", dataHome + "/applications"]),
        ("update-mime-database", [dataHome + "/mime"]),
        ("gtk-update-icon-cache", ["-q", "-f", "-t", dataHome + "/icons/hicolor"]),
    ]
    for (tool, args) in runs {
        guard let exe = findOnPath(tool) else { continue }
        guard FileManager.default.fileExists(atPath: args.last!) else { continue }
        let p = Process()
        p.executableURL = URL(fileURLWithPath: exe)
        p.arguments = args
        do {
            try p.run()
            p.waitUntilExit()
            if p.terminationStatus != 0 { print("  note: \(tool) failed (\(p.terminationStatus))") }
        } catch {
            print("  note: cannot run \(tool): \(error)")
        }
    }
}

func findOnPath(_ tool: String) -> String? {
    let path = ProcessInfo.processInfo.environment["PATH"] ?? "/usr/local/bin:/usr/bin:/bin"
    for dir in path.split(separator: ":") where !dir.isEmpty {
        let p = "\(dir)/\(tool)"
        if FileManager.default.isExecutableFile(atPath: p) { return p }
    }
    return nil
}

#if !canImport(AppKit)
/// `bluebox install PROGRAM [--app name] [--name N] [--to folder] [--force]`
/// and `bluebox install --remove PROGRAM-OR-NAME [--to folder]` on Linux;
/// `bluebox install --shell [--remove] [--to folder] [--force]`: the shell's
/// own launcher (ShellLauncher.swift).
func installCommand(_ args: [String]) {
    var source: String?
    var appName: String?
    var name: String?
    var dataHome = xdgDataHome()
    var force = false
    var remove = false
    var shell = false
    var i = 0
    while i < args.count {
        switch args[i] {
        case "--remove": remove = true
        case "--force": force = true
        case "--name", "--app", "--to":
            let option = args[i]
            i += 1
            guard i < args.count, !args[i].isEmpty else { usage() }
            switch option {
            case "--name": name = args[i]
            case "--app": appName = args[i]
            default: dataHome = URL(fileURLWithPath: (args[i] as NSString).expandingTildeInPath).standardizedFileURL.path
            }
        case "--background", "--standalone", "--native", "--pretranslate", "--launch-for-terms":
            fail("install \(args[i]) is macOS's (a bundle); on Linux install makes a desktop launcher")
        case "--shell": shell = true
        default:
            if args[i].hasPrefix("-") || source != nil { usage() }
            source = args[i]
        }
        i += 1
    }
    if shell {
        // The shell's own launcher, for a build run from its source (the
        // packages install theirs in /usr/share).
        guard source == nil, name == nil, appName == nil else { usage() }
        if remove {
            guard installedDesktopID(shellAppID, dataHome: dataHome) != nil else {
                fail("no shell launcher installed in \(dataHome)/applications")
            }
            removeDesktopFiles(id: shellAppID, dataHome: dataHome)
            print("removed \(dataHome)/applications/\(shellAppID).desktop and its icon")
        } else {
            guard let blueBox = Bundle.main.executableURL?.resolvingSymlinksInPath().path else {
                fail("cannot find the bluebox executable")
            }
            do {
                try installShellDesktopFiles(blueBox: blueBox, dataHome: dataHome, force: force)
            } catch {
                fail("\(error)")
            }
            print(dataHome + "/applications/\(shellAppID).desktop")
        }
        refreshDesktopDatabases(dataHome: dataHome)
        exit(0)
    }
    guard let source else { usage() }
    if remove {
        guard let id = installedDesktopID(source, dataHome: dataHome) else {
            fail("\(DesktopInstallError.notInstalled(source)) in \(dataHome)/applications")
        }
        let gone = removeDesktopFiles(id: id, dataHome: dataHome)
        print("removed \(dataHome)/applications/\(id).desktop and its \(gone.count - 1) icons and MIME types")
        refreshDesktopDatabases(dataHome: dataHome)
        exit(0)
    }
    let program = URL(fileURLWithPath: resolveApplication(source, named: appName)).standardizedFileURL.path
    guard let blueBox = Bundle.main.executableURL?.resolvingSymlinksInPath().path else {
        fail("cannot find the bluebox executable")
    }
    let inst = DesktopInstall(program: program, name: name ?? (program as NSString).lastPathComponent, blueBox: blueBox)
    do {
        try installDesktopFiles(inst, dataHome: dataHome, force: force)
    } catch {
        fail("\(error)")
    }
    refreshDesktopDatabases(dataHome: dataHome)
    print(dataHome + "/applications/\(inst.id).desktop")
    if inst.icons.isEmpty { print("  note: no Finder icon found; the launcher has Blue Box's icon") }
    let types = inst.documents.map { fourCCText($0.type) }.joined(separator: ", ")
    if !types.isEmpty { print("  documents: \(types)") }
}
#endif
