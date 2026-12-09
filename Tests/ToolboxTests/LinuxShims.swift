// The C library as the tests' socket code spells it on Darwin, given on
// Linux: Glibc for every file (Foundation doesn't bring it in there), its
// enum-typed socket and protocol constants as Int32, a sockaddr_in that
// takes a length, and the calls the tests name as Darwin's.

#if canImport(Glibc)
@_exported import Glibc

let SOCK_STREAM = Int32(Glibc.SOCK_STREAM.rawValue)
let SOCK_DGRAM = Int32(Glibc.SOCK_DGRAM.rawValue)
let SOCK_RAW = Int32(Glibc.SOCK_RAW.rawValue)
let IPPROTO_IP = Int32(Glibc.IPPROTO_IP)
let IPPROTO_TCP = Int32(Glibc.IPPROTO_TCP)
let IPPROTO_UDP = Int32(Glibc.IPPROTO_UDP)
let SHUT_RD = Int32(Glibc.SHUT_RD)
let SHUT_WR = Int32(Glibc.SHUT_WR)
let SHUT_RDWR = Int32(Glibc.SHUT_RDWR)

/// A macro Swift doesn't bring in from glibc's sys/stat.h.
let UTIME_OMIT = (1 << 30) - 2

/// Darwin's clock reads in nanoseconds; its uptime clock is Linux's raw
/// monotonic one.
let CLOCK_UPTIME_RAW = CLOCK_MONOTONIC_RAW
func clock_gettime_nsec_np(_ clock: clockid_t) -> UInt64 {
    var ts = timespec()
    clock_gettime(clock, &ts)
    return UInt64(ts.tv_sec) * 1_000_000_000 + UInt64(ts.tv_nsec)
}

/// A pty's other end (ptsname is XSI, which Glibc's module leaves out):
/// TIOCGPTN's number under /dev/pts.
func ptsname(_ fd: Int32) -> String {
    var n: UInt32 = 0
    _ = ioctl(fd, 0x8004_5430, &n) // TIOCGPTN
    return "/dev/pts/\(n)"
}

extension sockaddr_in {
    /// Linux's has no length; what is set is dropped.
    var sin_len: UInt8 {
        get { UInt8(MemoryLayout<sockaddr_in>.size) }
        set {}
    }
}

enum Darwin {
    typealias sockaddr = Glibc.sockaddr
    static func send(_ fd: Int32, _ buf: UnsafeRawPointer?, _ n: Int, _ flags: Int32) -> Int {
        Glibc.send(fd, buf, n, flags)
    }
    static func bind(_ fd: Int32, _ addr: UnsafePointer<sockaddr>?, _ len: socklen_t) -> Int32 {
        Glibc.bind(fd, addr, len)
    }
    static func connect(_ fd: Int32, _ addr: UnsafePointer<sockaddr>?, _ len: socklen_t) -> Int32 {
        Glibc.connect(fd, addr, len)
    }
}
#endif
