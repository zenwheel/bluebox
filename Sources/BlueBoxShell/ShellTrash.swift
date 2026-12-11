// The shells' one way to the Trash: a file or folder moved where the
// desktop can put it back from.  macOS's is the Finder's (FileManager's
// trashItem).  Linux's is, for now, GIO's g_file_trash (the freedesktop.org
// Trash specification: ~/.local/share/Trash, or a volume's .Trash-UID), in
// HostGTK's gtkdesktop.c; Blue Box's own freedesktop.org Trash helper (the
// linuxcmds branch's) is meant to take its place here once both are in.

import Foundation
#if os(Linux)
import HostGTK
#endif

struct TrashError: LocalizedError, CustomStringConvertible {
    let description: String
    var errorDescription: String? { description }
}

/// Move what is at path to the Trash.
func moveToTrash(_ path: String) throws {
    #if os(Linux)
    var err = [CChar](repeating: 0, count: 512)
    guard bbshell_trash(path, &err, err.count) else {
        throw TrashError(description: str(err))
    }
    #else
    try FileManager.default.trashItem(at: URL(fileURLWithPath: path), resultingItemURL: nil)
    #endif
}
