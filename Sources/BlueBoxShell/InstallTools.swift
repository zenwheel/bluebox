// Install Command Line Tools (the shell's Blue Box menu) and `bluebox
// install-tools` on macOS, which has no package to put `bluebox` on the
// PATH: a link to Blue Box.app's own bluebox in a folder on the PATH, and
// links to the completion scripts the app carries (Contents/Resources/
// completions, scripts/make-app.sh) where bash, zsh and fish look, as
// BBEdit's command line tools are installed.  Removing takes away exactly
// those links: only links that point into a Blue Box.app.
//
// Every folder, the PATH, the home folder and how something is done as an
// administrator are given (ToolsInstaller), so the tests run it on scratch
// folders with a stand-in for the administrator's prompt.

import Foundation

/// The completion scripts' file names in a Blue Box.app's
/// Contents/Resources/completions, and the names each shell looks for.
let completionFiles = (bash: "bluebox.bash", zsh: "_bluebox", fish: "bluebox.fish")

struct ToolsInstaller {
    /// The bluebox to link to, and the folder of completion scripts.
    var binary: String
    var completions: String
    var path: [String]
    var home: String
    /// Homebrew's prefixes, then /usr/local: bin's candidates are their
    /// bin folders, the completions' their share and etc folders.
    var prefixes = ["/opt/homebrew", "/usr/local"]
    /// Where the link goes when no folder on the PATH is writable: made,
    /// with the link, as an administrator.
    var adminBin = "/usr/local/bin"
    var adminZsh = "/usr/local/share/zsh/site-functions"
    /// Runs a sh script as an administrator (the authorization prompt).
    var runAsAdmin: (String) throws -> Void
    var fm: FileManager = .default

    /// A link made: where, and what it points to.
    struct Link: Equatable {
        let path: String
        let target: String
    }

    /// What install did or would say: the links made and what the user is to
    /// add to their shell's startup file.
    struct Report {
        var links: [Link] = []
        var admin = false
        var notes: [String] = []
        var text: String {
            var lines = links.map { "\($0.path) -> \($0.target)" }
            if admin { lines.append("(made as an administrator)") }
            return (lines + notes).joined(separator: "\n")
        }
    }

    private func writable(_ dir: String) -> Bool {
        var isDir: ObjCBool = false
        return fm.fileExists(atPath: dir, isDirectory: &isDir) && isDir.boolValue && fm.isWritableFile(atPath: dir)
    }

    private func onPath(_ dir: String) -> Bool {
        path.contains { ($0 as NSString).standardizingPath == (dir as NSString).standardizingPath }
    }

    /// The folder for the bluebox link: --to's, else the first writable of
    /// Homebrew's and /usr/local's bin, then ~/.local/bin and ~/bin if they
    /// are on the PATH; nil when none is (then an administrator makes
    /// adminBin).
    func binFolder(to: String? = nil) -> String? {
        if let to { return to }
        for p in prefixes where writable(p + "/bin") { return p + "/bin" }
        for d in [home + "/.local/bin", home + "/bin"] where onPath(d) && writable(d) { return d }
        return nil
    }

    /// Whether path is a link into a Blue Box.app (what install makes and
    /// remove takes away).
    func isOurs(_ path: String) -> Bool {
        guard let dest = try? fm.destinationOfSymbolicLink(atPath: path) else { return false }
        return dest.contains(".app/Contents/")
    }

    /// Links name -> target in dir, replacing one of ours (or one that
    /// points at the same file); a file of someone else's there is kept
    /// and said.
    private func link(_ target: String, at path: String, report: inout Report) throws {
        if (try? fm.destinationOfSymbolicLink(atPath: path)) != nil {
            guard isOurs(path) else {
                report.notes.append("\(path) is someone else's link; left as it is")
                return
            }
            try fm.removeItem(atPath: path)
        } else if fm.fileExists(atPath: path) {
            report.notes.append("\(path) is already there (not a link of Blue Box's); left as it is")
            return
        }
        try fm.createSymbolicLink(atPath: path, withDestinationPath: target)
        report.links.append(Link(path: path, target: target))
    }

    /// The command line tools installed: bluebox on the PATH, and the
    /// completions where each shell finds them.
    func install(to: String? = nil) throws -> Report {
        var report = Report()
        var admin = ""
        if let bin = binFolder(to: to) {
            if to != nil { try fm.createDirectory(atPath: bin, withIntermediateDirectories: true) }
            try link(binary, at: bin + "/bluebox", report: &report)
            if !onPath(bin) {
                report.notes.append("\(bin) is not on your PATH: add export PATH=\"\(bin):$PATH\" to your shell's startup file")
            }
        } else {
            admin += "mkdir -p \(shq(adminBin)) && ln -sf \(shq(binary)) \(shq(adminBin + "/bluebox"))"
            report.links.append(Link(path: adminBin + "/bluebox", target: binary))
            report.admin = true
            if !onPath(adminBin) {
                report.notes.append("\(adminBin) is not on your PATH: add export PATH=\"\(adminBin):$PATH\" to your shell's startup file")
            }
        }

        // zsh: a site-functions folder on its default fpath.
        let zsh = completions + "/" + completionFiles.zsh
        if let dir = prefixes.map({ $0 + "/share/zsh/site-functions" }).first(where: writable) {
            try link(zsh, at: dir + "/_bluebox", report: &report)
        } else if report.admin {
            admin += " && mkdir -p \(shq(adminZsh)) && ln -sf \(shq(zsh)) \(shq(adminZsh + "/_bluebox"))"
            report.links.append(Link(path: adminZsh + "/_bluebox", target: zsh))
        } else {
            let dir = home + "/.zfunc"
            try fm.createDirectory(atPath: dir, withIntermediateDirectories: true)
            try link(zsh, at: dir + "/_bluebox", report: &report)
            report.notes.append("zsh: add fpath=(~/.zfunc $fpath) before compinit in ~/.zshrc")
        }

        // bash: Homebrew's bash-completion folder, else bash-completion's own
        // per-user one.
        let bash = completions + "/" + completionFiles.bash
        if let dir = prefixes.map({ $0 + "/etc/bash_completion.d" }).first(where: writable) {
            try link(bash, at: dir + "/bluebox", report: &report)
        } else {
            let dir = home + "/.local/share/bash-completion/completions"
            try fm.createDirectory(atPath: dir, withIntermediateDirectories: true)
            try link(bash, at: dir + "/bluebox", report: &report)
            report.notes.append("bash: with bash-completion installed this is found by itself; "
                                + "else add source \(dir)/bluebox to ~/.bash_profile")
        }

        // fish: Homebrew's vendor completions, else the user's own (when
        // fish has a configuration folder: it is used here).
        let fish = completions + "/" + completionFiles.fish
        if let dir = prefixes.map({ $0 + "/share/fish/vendor_completions.d" }).first(where: writable) {
            try link(fish, at: dir + "/bluebox.fish", report: &report)
        } else if writable(home + "/.config/fish") {
            let dir = home + "/.config/fish/completions"
            try fm.createDirectory(atPath: dir, withIntermediateDirectories: true)
            try link(fish, at: dir + "/bluebox.fish", report: &report)
        }

        if !admin.isEmpty { try runAsAdmin(admin) }
        return report
    }

    /// Every link install could have made that points into a Blue Box.app,
    /// removed (as an administrator where its folder isn't writable).
    func remove(to: String? = nil) throws -> [String] {
        var places = prefixes.flatMap {
            [$0 + "/bin/bluebox", $0 + "/share/zsh/site-functions/_bluebox", $0 + "/etc/bash_completion.d/bluebox",
             $0 + "/share/fish/vendor_completions.d/bluebox.fish"]
        }
        places += [adminBin + "/bluebox", adminZsh + "/_bluebox", home + "/.local/bin/bluebox", home + "/bin/bluebox",
                   home + "/.zfunc/_bluebox", home + "/.local/share/bash-completion/completions/bluebox",
                   home + "/.config/fish/completions/bluebox.fish"]
        if let to { places.append(to + "/bluebox") }
        var removed: [String] = []
        var admin: [String] = []
        var seen = Set<String>()
        for p in places where seen.insert(p).inserted && isOurs(p) {
            if fm.isWritableFile(atPath: (p as NSString).deletingLastPathComponent) {
                try fm.removeItem(atPath: p)
            } else {
                admin.append(p)
            }
            removed.append(p)
        }
        if !admin.isEmpty { try runAsAdmin("rm -f " + admin.map(shq).joined(separator: " ")) }
        return removed
    }
}

/// A word for sh, in single quotes.
func shq(_ s: String) -> String { "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'" }

#if canImport(AppKit)
import AppKit

/// The installer for this Blue Box.app (nil when bluebox isn't running
/// from one: then there are no completions to link).
func appToolsInstaller() -> ToolsInstaller? {
    guard let exe = Bundle.main.executableURL?.resolvingSymlinksInPath().path,
          let range = exe.range(of: ".app/Contents/MacOS/") else { return nil }
    let bundle = String(exe[..<range.lowerBound]) + ".app"
    let completions = bundle + "/Contents/Resources/completions"
    guard FileManager.default.fileExists(atPath: completions) else { return nil }
    let env = ProcessInfo.processInfo.environment
    return ToolsInstaller(binary: exe, completions: completions,
                          path: (env["PATH"] ?? "").split(separator: ":").map(String.init),
                          home: env["HOME"] ?? NSHomeDirectory(), runAsAdmin: runScriptAsAdministrator)
}

/// A sh script run as an administrator, as BBEdit's tools are installed:
/// AppleScript's do shell script ... with administrator privileges, which
/// asks for an administrator's name and password.
func runScriptAsAdministrator(_ script: String) throws {
    let quoted = script.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
    var error: NSDictionary?
    NSAppleScript(source: "do shell script \"\(quoted)\" with administrator privileges")?.executeAndReturnError(&error)
    if let error {
        throw NSError(domain: "BlueBox", code: (error[NSAppleScript.errorNumber] as? Int) ?? 1,
                      userInfo: [NSLocalizedDescriptionKey: error[NSAppleScript.errorMessage] as? String ?? "not done"])
    }
}

/// bluebox install-tools [--remove] [--to folder].
func installToolsCommand(_ args: [String]) {
    var remove = false
    var to: String?
    var i = 0
    while i < args.count {
        switch args[i] {
        case "--remove": remove = true
        case "--to":
            i += 1
            guard i < args.count else { usage() }
            to = URL(fileURLWithPath: (args[i] as NSString).expandingTildeInPath).standardizedFileURL.path
        default: usage()
        }
        i += 1
    }
    guard let installer = appToolsInstaller() else {
        fail("install-tools is Blue Box.app's: run \"/Applications/Blue Box.app/Contents/MacOS/bluebox\" install-tools")
    }
    do {
        if remove {
            let gone = try installer.remove(to: to)
            print(gone.isEmpty ? "no command line tools of Blue Box's were installed" : gone.map { "removed \($0)" }.joined(separator: "\n"))
        } else {
            print(try installer.install(to: to).text)
        }
    } catch {
        fail("\(error.localizedDescription)")
    }
}
#endif
