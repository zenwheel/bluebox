// The Blue Box Browser's Trash: items go there through HostTrash
// (BlueBoxHost: the Finder's on macOS, the freedesktop.org Trash on Linux,
// a sidecar under its file's name), and the browser shows the home Trash's
// files as its Trash place and tidies the .trashinfo files of items put
// back or emptied from it.

import BlueBoxHost
import ClassicFiles
import Foundation

enum BrowserTrash {
    /// Move the item to the Trash; where it is now.
    static func move(_ url: URL) throws -> URL { try HostTrash.trash(url) }

    /// The home Trash: $XDG_DATA_HOME/Trash, else ~/.local/share/Trash.
    static var root: String { FreedesktopTrash().homeTrash }

    /// Where trashed items are (the browser's Trash place on Linux).
    static var files: String { root + "/files" }

    /// Each .trashinfo whose item has left the Trash (emptied, put back)
    /// removed.
    static func tidy(root: String = root) {
        // (directoryEntries: macOS's FileManager leaves out "._" names.)
        for i in directoryEntries(root + "/info").map(\.name) where i.hasSuffix(".trashinfo") {
            let file = root + "/files/" + String(i.dropLast(".trashinfo".count))
            var st = stat()
            if lstat(file, &st) != 0 { unlink(root + "/info/" + i) }
        }
    }
}
