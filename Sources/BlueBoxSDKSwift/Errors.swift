// The Toolbox's errors as Swift errors: `try check(FSpCreate(...))`.

import BlueBoxSDK

/// An OSErr or OSStatus that was not noErr.
public struct MacOSError: Error, Equatable, CustomStringConvertible {
    public let code: OSStatus

    public init(_ code: OSStatus) { self.code = code }

    public var description: String {
        let names: [OSStatus: String] = [
            -34: "dskFulErr", -35: "nsvErr", -36: "ioErr", -37: "bdNamErr", -39: "eofErr", -43: "fnfErr",
            -48: "dupFNErr", -49: "opWrErr", -50: "paramErr", -54: "permErr", -108: "memFullErr",
            -109: "nilHandleErr", -117: "memLockedErr", -120: "dirNFErr", -128: "userCanceledErr",
            -192: "resNotFound", -205: "badChannel", -206: "badFormat", -1700: "errAECoercionFail",
            -1701: "errAEDescNotFound", -1708: "errAEEventNotHandled",
        ]
        return names[code].map { "\($0) (\(code))" } ?? "error \(code)"
    }
}

/// Throws unless `err` is noErr.
@inline(__always)
public func check(_ err: OSErr) throws {
    if err != 0 { throw MacOSError(OSStatus(err)) }
}

/// Throws unless `status` is noErr.
@inline(__always)
public func check(_ status: OSStatus) throws {
    if status != 0 { throw MacOSError(status) }
}

/// The value of a call that reports failure through MemError (NewPtr,
/// NewHandle ...), or the error: `let h = try checkMemory(NewHandle(n))`.
public func checkMemory<T>(_ value: T?) throws -> T {
    let err = MemError()
    guard let value, err == 0 else { throw MacOSError(OSStatus(err != 0 ? err : OSErr(memFullErr))) }
    return value
}
