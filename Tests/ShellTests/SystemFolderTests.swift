// M2b's System Folder and places in the shell's shared model: control
// panels, background applications and desk accessories as programs,
// Startup Items, extensions and their startup code, the library and the
// disk moved, granted folders, fonts from the user's own files.  Plain
// files in temporary folders, so these run on both platforms.

import CCore
import ClassicFiles
import ForkStore
import Foundation
import Testing
@testable import BlueBoxShell

/// A classic file: its data (none), Finder information and resources.
func writeMacFile(_ path: String, type: String, creator: String = "????", flags: UInt16 = 0,
                  resources: [(String, Int16, [UInt8])] = []) throws {
    try FileManager.default.createDirectory(atPath: (path as NSString).deletingLastPathComponent,
                                            withIntermediateDirectories: true)
    var meta = ClassicMeta()
    meta.type = fourCCValue(type)
    meta.creator = fourCCValue(creator)
    if flags != 0 { meta.flags = flags }
    if !resources.isEmpty {
        let buffers = resources.map { r -> UnsafeMutablePointer<UInt8> in
            let p = UnsafeMutablePointer<UInt8>.allocate(capacity: max(r.2.count, 1))
            p.initialize(from: r.2, count: r.2.count)
            return p
        }
        defer { buffers.forEach { $0.deallocate() } }
        var specs: [rsrc_spec] = []
        for (i, r) in resources.enumerated() {
            var spec = rsrc_spec()
            spec.type = fourCCValue(r.0)
            spec.id = r.1
            spec.data = UnsafePointer(buffers[i])
            spec.len = UInt32(r.2.count)
            specs.append(spec)
        }
        var out: UnsafeMutablePointer<UInt8>?
        var len = 0
        #expect(rsrc_build(specs, specs.count, &out, &len))
        if let out {
            meta.resourceFork = Array(UnsafeBufferPointer(start: out, count: len))
            bb_free(out)
        }
    }
    _ = FileManager.default.createFile(atPath: path, contents: Data())
    try meta.write(sidecarOf: path)
}

private func scratch(_ name: String) -> String {
    let dir = NSTemporaryDirectory() + "bluebox-m2b-\(name)-\(UUID().uuidString.prefix(8))"
    try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
    return (dir as NSString).resolvingSymlinksInPath
}

@Suite struct SystemFolderPrograms {
    @Test func controlPanelsBackgroundApplicationsAndDesksAccessoriesLaunch() {
        func item(_ type: String) -> SystemItem {
            SystemItem(path: "/sf/x", folder: "Control Panels", type: type, creator: "", architecture: "68k")
        }
        for type in ["APPL", "APPC", "cdev", "appe", "dfil", "FNDR"] { #expect(item(type).isLaunchable, "\(type)") }
        for type in ["INIT", "shlb", "TEXT", "FFIL"] { #expect(!item(type).isLaunchable, "\(type)") }
        #expect(item("APPC").kind == "control panel")
        #expect(ShellApp(path: "/l/Sound", place: "Library", folder: "", architecture: "68k", creator: 0,
                         type: fourCCValue("cdev")).kind == "control panel")
        #expect(ShellApp(path: "/l/App", place: "Library", folder: "", architecture: "68k", creator: 0).kind == nil)
    }

    /// The library lists control panels and background applications beside
    /// applications, but not those of a System Folder inside it (a Mac OS
    /// CD's), nor extensions.
    @Test func theLibraryListsControlPanels() throws {
        let root = scratch("library")
        defer { try? FileManager.default.removeItem(atPath: root) }
        let lib = root + "/Library", disk = root + "/Macintosh HD"
        let code: [(String, Int16, [UInt8])] = [("CODE", 0, [0, 0, 0, 0])]
        try writeMacFile(lib + "/Tidy/Tidy", type: "APPL", resources: code)
        try writeMacFile(lib + "/Tidy/Tidy Control", type: "cdev", resources: [("cdev", -4064, [0x4E, 0x75])])
        try writeMacFile(lib + "/Tidy/Tidy Helper", type: "appe", resources: code)
        try writeMacFile(lib + "/Tidy/Tidy Init", type: "INIT", resources: [("INIT", 0, [0x4E, 0x75])])
        try writeMacFile(lib + "/OS CD/System Folder/Control Panels/General", type: "cdev",
                         resources: [("cdev", -4064, [0x4E, 0x75])])
        try writeMacFile(disk + "/System Folder/Control Panels/Sound", type: "cdev", resources: [("cdev", -4064, [0x4E, 0x75])])
        try writeMacFile(disk + "/System Folder/Extensions/Thing", type: "INIT", resources: [("INIT", 0, [0x4E, 0x75])])
        let c = ShellContents.read(library: lib, systemFolder: disk + "/System Folder", disk: disk)
        #expect(c.apps.map(\.name) == ["Tidy", "Tidy Control", "Tidy Helper"])
        #expect(c.apps.map(\.kind) == [nil, "control panel", "background application"])
        let sound = try #require(c.systemItems.first { $0.name == "Sound" })
        #expect(sound.isLaunchable && sound.folder == "Control Panels")
        let thing = try #require(c.systemItems.first { $0.name == "Thing" })
        #expect(thing.loadable && !thing.isLaunchable && thing.detail == ExtensionKind.startup.rawValue)
    }

    /// `bluebox run` finds a control panel by its name, as an application,
    /// or by its path on the disk; an extension it does not.
    @Test func runFindsControlPanelsByNameAndDiskPath() throws {
        let root = scratch("byname")
        defer { try? FileManager.default.removeItem(atPath: root) }
        let lib = root + "/Library", disk = root + "/Macintosh HD"
        try FileManager.default.createDirectory(atPath: lib, withIntermediateDirectories: true)
        let sound = disk + "/System Folder/Control Panels/Sound"
        try writeMacFile(sound, type: "cdev", resources: [("cdev", -4064, [0x4E, 0x75])])
        try writeMacFile(disk + "/System Folder/Extensions/Thing", type: "INIT", resources: [("INIT", 0, [0x4E, 0x75])])
        #expect(findListedApplication("Sound", library: lib, disk: disk) == sound)
        #expect(findListedApplication("System Folder/Control Panels/Sound", library: lib, disk: disk) == sound)
        #expect(findListedApplication("Thing", library: lib, disk: disk) == nil)
    }
}

@Suite struct StartupItemsModel {
    @Test func eachItemOpensAsTheFinderOpenedIt() throws {
        let disk = scratch("startup") + "/Macintosh HD"
        defer { try? FileManager.default.removeItem(atPath: (disk as NSString).deletingLastPathComponent) }
        let sys = disk + "/System Folder", items = sys + "/Startup Items"
        try writeMacFile(disk + "/Apps/Clock", type: "APPL", creator: "CLCK")
        try writeMacFile(disk + "/Apps/Tool", type: "APPL", creator: "TOOL")
        try writeMacFile(sys + "/Control Panels/Sound", type: "cdev")
        try writeMacFile(items + "/B Clock", type: "APPL", creator: "CLCK")
        try writeMacFile(items + "/A Note", type: "TEXT", creator: "ttxt")
        try writeMacFile(items + "/D Chime", type: "sfil", creator: "movr")
        try FileManager.default.createDirectory(atPath: items + "/E Folder", withIntermediateDirectories: true)
        try writeMacFile(items + "/F Orphan", type: "TEXT", creator: "zzzz")
        func alias(_ name: String, host: String, mac: String) throws {
            let rec = ClassicAlias.record(hostPath: host, macPath: Array(mac.utf8), isFolder: false)
            try writeMacFile(items + "/" + name, type: "adrp", flags: FinderFlags.isAlias)
            var meta = try #require(ClassicMeta.read(items + "/" + name))
            meta.resourceFork = ClassicAlias.resourceFork(record: rec)
            try meta.write(sidecarOf: items + "/" + name)
        }
        try alias("C Sound alias", host: sys + "/Control Panels/Sound", mac: "Macintosh HD:System Folder:Control Panels:Sound")
        try alias("G Tool alias", host: "/nowhere/Tool", mac: "Macintosh HD:Apps:Tool") // by its Mac path
        try alias("H Gone alias", host: "/nowhere/Gone", mac: "Macintosh HD:Gone")
        let found = startupItems(systemFolder: sys, disk: disk) { creator in
            creator == fourCCValue("ttxt") ? ["/lib/SimpleText"] : []
        }
        #expect(found.map(\.name) == ["A Note", "B Clock", "C Sound alias", "D Chime", "E Folder", "F Orphan",
                                      "G Tool alias", "H Gone alias"])
        #expect(found[0].program == "/lib/SimpleText" && found[0].documents == [items + "/A Note"])
        #expect(found[1].program == items + "/B Clock")
        #expect(found[2].program == sys + "/Control Panels/Sound")
        #expect(found[3].program == nil && found[3].skipped?.hasPrefix("a sound") == true)
        #expect(found[4].skipped == "a folder")
        #expect(found[5].program == nil && found[5].skipped?.contains("zzzz") == true)
        #expect(found[6].program == disk + "/Apps/Tool")
        #expect(found[7].program == nil)
        #expect(startupRunArguments(found) == [["/lib/SimpleText", items + "/A Note"], [items + "/B Clock"],
                                               [sys + "/Control Panels/Sound"], [disk + "/Apps/Tool"]])
        #expect(startupDetail(found[0]) == "opens with SimpleText at startup")
        #expect(startupDetail(found[1]) == "opens at startup")
        #expect(startupDetail(found[2]) == "opens Sound at startup")
    }

    /// Only when asked, and only as the classic Mac starts up (nothing
    /// running yet), not when the shell is opened again beside programs.
    @Test func theShellOpensThemOnlyWhenAskedAndNothingRuns() {
        #expect(!shellOpensStartupItems(preferences: BlueBoxPreferences(), running: []))
        let on = BlueBoxPreferences(startupItems: true)
        #expect(shellOpensStartupItems(preferences: on, running: []))
        #expect(!shellOpensStartupItems(preferences: on, running: ["SimpleText"]))
    }
}

@Suite struct ExtensionsModel {
    @Test func eachExtensionSaysWhatItIs() {
        #expect(extensionKind(type: "INIT", resourceTypes: ["INIT"]) == .startup)
        #expect(extensionKind(type: "cdev", resourceTypes: ["INIT"]) == .startup)
        #expect(extensionKind(type: "shlb", resourceTypes: ["cfrg"]) == .library)
        #expect(extensionKind(type: "INIT", resourceTypes: ["cfrg"]) == .library)
        #expect(extensionKind(type: "thng", resourceTypes: ["thng"]) == .component)
        #expect(extensionKind(type: "PRER", resourceTypes: []) == .driver)
        #expect(extensionKind(type: "osax", resourceTypes: []) == .scripting)
        #expect(extensionKind(type: "appe", resourceTypes: []) == .background)
        #expect(extensionKind(type: "TEXT", resourceTypes: []) == .other)
    }

    @Test func startupCodeLoadsWhenTheDefaultsSaySo() throws {
        let sys = scratch("extensions") + "/System Folder"
        defer { try? FileManager.default.removeItem(atPath: (sys as NSString).deletingLastPathComponent) }
        try writeMacFile(sys + "/Extensions/Patch", type: "INIT", creator: "PtCh", resources: [("INIT", 0, [0x4E, 0x75])])
        try writeMacFile(sys + "/Extensions/Lib", type: "shlb", creator: "Libr", resources: [("cfrg", 0, [0])])
        let items = extensionItems(systemFolder: sys)
        #expect(items.map(\.name) == ["Lib", "Patch"])
        #expect(items.map(\.kind) == [.library, .startup])
        let patch = items[1]
        #expect(!extensionLoads(patch, in: nil))
        var s = settingExtension(patch, loads: true, in: AppSettings())
        #expect(s.extensions == ["Patch"] && extensionLoads(patch, in: s))
        s.extensions = ["Other", " Patch"] // as typed in the form
        #expect(extensionLoads(patch, in: s))
        s = settingExtension(patch, loads: false, in: s)
        #expect(s.extensions == ["Other"])
        #expect(settingExtension(patch, loads: false, in: AppSettings(extensions: ["Patch"])).extensions == nil)
    }

    /// The program checks run startup code before: CODE 0's jump table to
    /// CODE 1's _ExitToShell.
    @Test func theQuitProgramOnlyQuits() throws {
        let dir = scratch("quit")
        defer { try? FileManager.default.removeItem(atPath: dir) }
        try writeQuitProgram(to: dir + "/Quit")
        let meta = try #require(ClassicMeta.read(dir + "/Quit"))
        #expect(fourCCString(meta.type) == "APPL")
        let fork = try #require(meta.resourceFork.withUnsafeBufferPointer { ResourceFork(fork: $0.baseAddress, length: $0.count) })
        #expect(fork["CODE", 1] == [0, 0, 0, 1, 0xA9, 0xF4])
        #expect(fork["CODE", 0]?.count == 24)
    }

    @Test func aCheckReadsWhatWasPatched() {
        let out = """
            GetTrapAddress(A9C9, tool) = 0040A000
            SetTrapAddress(A9C9) = 00123456
            SetTrapAddress(0050) = 00123500
            SetTrapAddress(A9C9) = 00123456
            stopped: ExitToShell
            """
        let c = readExtensionCheck(out)
        #expect(c.ran && c.patched == ["$A9C9", "$0050"] && c.stop == "ExitToShell")
        #expect(!readExtensionCheck("stopped: illegal instruction at $1234").ran)
    }
}

@Suite struct Locations {
    @Test func theLibraryMovesAndBack() throws {
        let root = scratch("locations")
        defer { try? FileManager.default.removeItem(atPath: root) }
        let data = root + "/Blue Box", home = data + "/" + BlueBoxPreferences.libraryName
        try writeMacFile(home + "/Game/Game", type: "APPL")
        try "{}".write(toFile: home + "/Settings.json", atomically: true, encoding: .utf8)
        let dest = try moveStorage(.library, into: root + "/Big Disk", dataFolder: data)
        #expect(dest == root + "/Big Disk/" + BlueBoxPreferences.libraryName)
        #expect(storagePath(.library, dataFolder: data) == dest)
        #expect(FileManager.default.fileExists(atPath: dest + "/Game/._Game"))
        #expect(FileManager.default.fileExists(atPath: dest + "/Settings.json"))
        // The old place links to the new one.
        #expect((try? FileManager.default.destinationOfSymbolicLink(atPath: home)) == dest)
        #expect(FileManager.default.fileExists(atPath: home + "/Game/Game"))
        // Not again into the same folder, nor into itself.
        #expect(throws: LocationError.self) { try moveStorage(.library, into: root + "/Big Disk", dataFolder: data) }
        #expect(throws: LocationError.self) { try moveStorage(.library, into: dest + "/Inner", dataFolder: data) }
        // Back to the data folder: the link goes, the folder is there.
        let back = try moveStorage(.library, into: data, dataFolder: data)
        #expect(back == home && BlueBoxPreferences.read(dataFolder: data).library == nil)
        #expect((try? FileManager.default.destinationOfSymbolicLink(atPath: home)) == nil)
        #expect(FileManager.default.fileExists(atPath: home + "/Game/._Game"))
        #expect(!FileManager.default.fileExists(atPath: dest))
    }

    /// Across volumes it is copied, checked and the original removed; the
    /// catalog goes with the disk.
    @Test func theDiskMovesWithItsCatalogByCopying() throws {
        let root = scratch("disk")
        defer { try? FileManager.default.removeItem(atPath: root) }
        let data = root + "/Blue Box", disk = data + "/Macintosh HD"
        try writeMacFile(disk + "/System Folder/Preferences/Prefs", type: "pref")
        try "catalog".write(toFile: data + "/Catalog.sqlite", atomically: true, encoding: .utf8)
        let dest = try moveStorage(.disk, into: root + "/Other", dataFolder: data, copy: true)
        #expect(dest == root + "/Other/Macintosh HD")
        #expect(BlueBoxPreferences.read(dataFolder: data).disk == dest)
        #expect(FileManager.default.fileExists(atPath: dest + "/System Folder/Preferences/._Prefs"))
        #expect((try? String(contentsOfFile: root + "/Other/Catalog.sqlite", encoding: .utf8)) == "catalog")
        #expect(!FileManager.default.fileExists(atPath: data + "/Catalog.sqlite"))
        #expect(!FileManager.default.fileExists(atPath: root + "/Other/Macintosh HD.moving"))
        #expect((try? FileManager.default.destinationOfSymbolicLink(atPath: disk)) == dest)
    }

    @Test func aMoveIsRefusedWhenItIsNotSafe() throws {
        let root = scratch("refused")
        defer { try? FileManager.default.removeItem(atPath: root) }
        let data = root + "/Blue Box"
        try writeMacFile(data + "/Macintosh HD/File", type: "TEXT")
        #expect(throws: LocationError.self) {
            try moveStorage(.disk, into: root + "/New", dataFolder: data, running: ["SimpleText"])
        }
        #expect(throws: LocationError.self) { try moveStorage(.disk, into: root + "/New", dataFolder: data, snapshots: 2) }
        try writeMacFile(root + "/Full/Macintosh HD/Theirs", type: "TEXT")
        #expect(throws: LocationError.self) { try moveStorage(.disk, into: root + "/Full", dataFolder: data) }
        // Nothing moved by any of them.
        #expect(FileManager.default.fileExists(atPath: data + "/Macintosh HD/File"))
        #expect(BlueBoxPreferences.read(dataFolder: data) == BlueBoxPreferences())
        // With snapshots, when forced.
        #expect(try moveStorage(.disk, into: root + "/New", dataFolder: data, snapshots: 2, force: true)
            == root + "/New/Macintosh HD")
    }
}

@Suite struct GrantedFolders {
    @Test func eachFolderIsAVolumeOfItsOwnName() throws {
        let root = scratch("granted")
        defer { try? FileManager.default.removeItem(atPath: root) }
        for f in ["a/Shared", "b/Shared", "Macintosh HD"] {
            try FileManager.default.createDirectory(atPath: root + "/" + f, withIntermediateDirectories: true)
        }
        let v = grantedVolumes([root + "/a/Shared", " " + root + "/b/Shared", "", root + "/Macintosh HD", root + "/none"])
        #expect(v.map(\.name) == ["Shared", "Shared 2", "Macintosh HD 2", ""])
        #expect(v[3].missing == root + "/none")
        #expect(v[1].path == root + "/b/Shared")
    }

    @Test func theSettingAndItsField() throws {
        var s = AppSettings()
        try applySetting("folders", "~/Mac, /tmp", to: &s)
        #expect(s.folders == ["~/Mac", "/tmp"])
        try applySetting("folders", "none", to: &s)
        #expect(s.folders == nil)
        let form = SettingsFormModel(themes: [], printers: [], isDefault: false, fallback: AppSettings(),
                                     interfaces: [], serialDevices: [], userName: "Pat")
        let field = try #require(form.sections(s).flatMap(\.fields).first { $0.id == "folders" })
        field.set(&s, "/tmp,")      // a comma just typed stays
        #expect(field.get(s) == "/tmp,")
        #expect(field.valid?(s) == true)
        field.set(&s, "/tmp, /no/such/folder")
        #expect(field.valid?(s) == false)
        field.set(&s, "  ")
        #expect(s.folders == nil)
        #expect(AppSettings(folders: ["/a"]).over(AppSettings(folders: ["/b"])).folders == ["/a"])
        #expect(AppSettings().over(AppSettings(folders: ["/b"])).folders == ["/b"])
    }
}

@Suite struct FontFiles {
    /// A suitcase is copied in; a System file's fonts become a suitcase.
    @Test func suitcasesAndSystemFilesImport() throws {
        let root = scratch("fonts")
        defer { try? FileManager.default.removeItem(atPath: root) }
        let fond: [UInt8] = [UInt8](repeating: 0, count: 52) + [0, 0, 0, 12, 0, 0, 0x10, 0]
        try writeMacFile(root + "/In/Garamond", type: "FFIL", creator: "DMOV",
                         resources: [("FOND", 4096, fond), ("NFNT", 4108, [0, 1])])
        try writeMacFile(root + "/In/System", type: "zsys", creator: "MACS",
                         resources: [("FOND", 0, fond), ("NFNT", 12, [0, 1]), ("DRVR", 1, [0])])
        try writeMacFile(root + "/In/Note", type: "TEXT")
        let dest = root + "/Fonts"
        let added = try importFonts(from: root + "/In", into: dest)
        #expect(Set(added) == ["Garamond", "System Fonts"])
        let suitcase = try #require(ClassicMeta.read(dest + "/System Fonts"))
        #expect(fourCCString(suitcase.type) == "FFIL")
        let fork = try #require(suitcase.resourceFork.withUnsafeBufferPointer { ResourceFork(fork: $0.baseAddress, length: $0.count) })
        #expect(fork.ids("FOND") == [0] && fork.ids("DRVR").isEmpty)
        #expect(FileManager.default.fileExists(atPath: dest + "/._Garamond"))
        #expect(throws: (any Error).self) { try importFonts(from: root + "/In/Note", into: dest) }
    }
}
