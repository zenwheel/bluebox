// Reading a pipe or file to its end.  Foundation's readDataToEndOfFile
// stops the process on a read error, and on Linux a read interrupted by a
// signal (EINTR) is one: parallel test runs on amd64 stopped there.  This
// reads with read(2) and tries again when interrupted.

import Foundation
#if canImport(Glibc)
import Glibc
#endif

/// read(2), named apart from FileHandle's own read methods.
private func posixRead(_ fd: Int32, _ buffer: UnsafeMutableRawPointer?, _ count: Int) -> Int { read(fd, buffer, count) }

extension FileHandle {
    /// Everything left to read, to the end of the file or pipe (what was
    /// read before an error other than an interruption).
    public func readToEndRetrying() -> Data {
        var data = Data()
        var buffer = [UInt8](repeating: 0, count: 65536)
        let fd = fileDescriptor
        while true {
            let n = buffer.withUnsafeMutableBytes { posixRead(fd, $0.baseAddress, $0.count) }
            if n > 0 {
                data.append(contentsOf: buffer[0..<n])
            } else if n < 0 && errno == EINTR {
                continue
            } else {
                return data
            }
        }
    }
}
