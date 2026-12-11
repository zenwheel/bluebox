// Blue Box's own preferences, the few that are not a program's settings:
// where the library and the classic Mac's disk are kept (when the user has
// moved them out of Blue Box's data folder) and whether the shell opens
// the System Folder's Startup Items as it starts.  One small JSON file in
// the data folder (Application Support/Blue Box/Preferences.json, or
// ~/.local/share/bluebox/Preferences.json), which every Blue Box process
// reads: the command line, the shell, the Quick Look extensions and the
// screen saver, each finding the library and the disk where they are.

import Foundation

public struct BlueBoxPreferences: Codable, Equatable, Sendable {
    /// The library's folder (unset: Library in the data folder).
    public var library: String?
    /// The disk's folder, Macintosh HD itself (unset: Macintosh HD in the
    /// data folder); its catalog is beside it.
    public var disk: String?
    /// Open the System Folder's Startup Items when the shell starts
    /// (unset: off).
    public var startupItems: Bool?

    public init(library: String? = nil, disk: String? = nil, startupItems: Bool? = nil) {
        self.library = library
        self.disk = disk
        self.startupItems = startupItems
    }

    /// Blue Box's data folder for a home folder (and on Linux the XDG data
    /// folder, when the environment names one).
    public static func dataFolder(home: String, environment: [String: String] = ProcessInfo.processInfo.environment)
        -> String {
        #if os(macOS)
        return home + "/Library/Application Support/Blue Box"
        #else
        let data = environment["XDG_DATA_HOME"].flatMap { $0.isEmpty ? nil : $0 } ?? home + "/.local/share"
        return data + "/bluebox"
        #endif
    }

    public static func file(dataFolder: String) -> String { dataFolder + "/Preferences.json" }

    /// The preferences kept in a data folder (none when there is no file,
    /// or it can't be read).
    public static func read(dataFolder: String) -> BlueBoxPreferences {
        guard let data = FileManager.default.contents(atPath: file(dataFolder: dataFolder)),
              let p = try? JSONDecoder().decode(BlueBoxPreferences.self, from: data) else { return BlueBoxPreferences() }
        return p
    }

    /// Kept in the data folder, written whole and in place at once.
    public func write(dataFolder: String) throws {
        try FileManager.default.createDirectory(atPath: dataFolder, withIntermediateDirectories: true)
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try enc.encode(self).write(to: URL(fileURLWithPath: Self.file(dataFolder: dataFolder)), options: .atomic)
    }

    /// The library and the disk for a data folder: where the preferences
    /// put them, else their places in it.
    public func libraryPath(dataFolder: String) -> String { library ?? dataFolder + "/" + Self.libraryName }
    public func diskPath(dataFolder: String) -> String { disk ?? dataFolder + "/Macintosh HD" }

    #if os(macOS)
    public static let libraryName = "Library"
    #else
    public static let libraryName = "library"
    #endif
}
