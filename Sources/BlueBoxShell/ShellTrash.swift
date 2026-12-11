// The shells' one way to the Trash: a file or folder moved where the
// desktop can put it back from: HostTrash (BlueBoxHost), the Finder's on
// macOS, the freedesktop.org Trash specification's on Linux.

import BlueBoxHost
import Foundation

/// Move what is at path to the Trash.
func moveToTrash(_ path: String) throws {
    try HostTrash.trash(URL(fileURLWithPath: path))
}
