// The shell's own launcher on Linux: the "Blue Box" desktop entry that runs
// `bluebox shell`, as the packages install it (packaging/linux/
// local.bluebox.Shell.desktop, with the icon packaging/linux/bluebox.svg)
// and as `bluebox install --shell` writes it into the XDG data folder for a
// build run from its source.  One text: the tests check that the packaged
// files are what these make.

import Foundation

/// The shell's GTK application ID (its windows' Wayland app ID and X11
/// WM_CLASS) and its desktop entry's name: capitalised, so no program's
/// launcher (local.bluebox.<the name, lowercased>, desktopID) takes it.
let shellAppID = "local.bluebox.Shell"

/// The shell's desktop entry: `blueBox shell`, with the icon named.  The
/// packages' has bluebox on the PATH and their icon, bluebox.
func shellDesktopEntry(blueBox: String, icon: String) -> String {
    [
        "[Desktop Entry]",
        "Type=Application",
        "Version=1.5",
        "Name=Blue Box",
        "GenericName=Classic Mac OS Environment",
        "Comment=" + desktopString("Launch classic Mac applications, import them and change their settings"),
        "Icon=" + icon,
        "Exec=" + desktopExec([blueBox, "shell"]),
        "Terminal=false",
        "Categories=System;Emulator;",
        "Keywords=Mac;Macintosh;Classic;emulator;StuffIt;library;",
        // The shell's windows say this (shellAppID), so the dock shows them as this launcher's.
        "StartupWMClass=" + shellAppID,
        // Marks it as bluebox install's (--force, --remove).
        desktopProgramKey + "=shell",
    ].joined(separator: "\n") + "\n"
}

/// What `bluebox install --shell` writes under the data folder: the entry,
/// running this bluebox, and the icon.
func shellDesktopFiles(blueBox: String) -> [(path: String, data: Data)] {
    [("applications/\(shellAppID).desktop", Data(shellDesktopEntry(blueBox: blueBox, icon: shellAppID).utf8)),
     ("icons/hicolor/scalable/apps/\(shellAppID).svg", Data((blueBoxIconSVG + "\n").utf8))]
}

/// Writes them (replacing an earlier install's); the paths written.
@discardableResult
func installShellDesktopFiles(blueBox: String, dataHome: String, force: Bool) throws -> [String] {
    let fm = FileManager.default
    let entry = dataHome + "/applications/\(shellAppID).desktop"
    if fm.fileExists(atPath: entry), !force, desktopEntryProgram(at: entry) == nil {
        throw DesktopInstallError.notOurs(entry)
    }
    var written: [String] = []
    for (rel, data) in shellDesktopFiles(blueBox: blueBox) {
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

/// Blue Box's icon in SVG (packaging/linux/bluebox.svg, our own artwork).
let blueBoxIconSVG = #"""
<?xml version="1.0" encoding="UTF-8"?>
<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">
  <!-- Blue Box's icon, as Sources/BlueBoxShell/AppIcon.swift draws it for
       macOS (blueBoxIcon), in SVG for Linux desktops: a parcel, a box in
       deep blue taped shut with lighter blue tape, on a light blue tile.
       Keep the two alike when either changes.  The <svg> element stays
       first: GNOME's image loaders (glycin) tell an SVG by its first 256
       bytes, not its name, and take one with a comment first for XML. -->
  <defs>
    <linearGradient id="tile" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="#d5ebff"/>
      <stop offset="1" stop-color="#9fcefb"/>
    </linearGradient>
  </defs>
  <rect x="100" y="100" width="824" height="824" rx="185" fill="url(#tile)"/>
  <ellipse cx="512" cy="778" rx="280" ry="60" fill="#1e589e" fill-opacity="0.22"/>
  <g stroke="#051f66" stroke-opacity="0.55" stroke-width="6" stroke-linejoin="round">
    <polygon points="232,369 512,504 512,804 232,669" fill="#126de3"/>
    <polygon points="512,504 792,369 792,669 512,804" fill="#034cb3"/>
  </g>
  <polygon points="512,234 372,301.5 652,436.5 792,369" fill="#4f9dff"/>
  <polygon points="372,301.5 232,369 512,504 652,436.5" fill="#3d8df7"/>
  <polygon points="512,234 232,369 512,504 792,369" fill="none"
           stroke="#051f66" stroke-opacity="0.55" stroke-width="6" stroke-linejoin="round"/>
  <polygon points="330,321.75 414,281.25 694,416.25 610,456.75" fill="#bfe1ff"/>
  <line x1="372" y1="301.5" x2="652" y2="436.5" stroke="#7aa8eb" stroke-opacity="0.9" stroke-width="4"/>
  <line x1="374" y1="297.5" x2="654" y2="432.5" stroke="#e0f2ff" stroke-opacity="0.9" stroke-width="3"/>
  <polygon points="610,456.75 694,416.25 694,461.25 682,454.04 670,472.82 658,469.61 646,480.39 634,481.18 622,495.96 610,488.75"
           fill="#9fc8f7"/>
</svg>
"""#
