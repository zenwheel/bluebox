// The Swift overlay's checks (Tests/ToolboxTests/NativeSDKSwiftTests.swift
// runs them through sdk_tests.h): the overlay is imported only here, as
// the test target's own Swift sees Carbon's classic names, which the SDK's
// records would meet; the checks are C functions for that reason.  Each
// returns NULL when it passes, else what failed.

import BlueBoxSDKSwift
import SDKTestSupport

#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

/// A failure's text, kept for the caller (a C string that lasts).
private func report(_ s: String?) -> UnsafePointer<CChar>? {
    guard let s else { return nil }
    return UnsafePointer(strdup(s))
}

@_cdecl("sdk_swift_value_checks")
public func sdkSwiftValueChecks() -> UnsafePointer<CChar>? { report(overlayValueChecks()) }

@_cdecl("sdk_swift_closure_checks")
public func sdkSwiftClosureChecks() -> UnsafePointer<CChar>? { report(overlayClosureChecks()) }

private func fail(_ what: String, line: Int = #line) -> String { "OverlayChecks.swift:\(line): \(what)" }

/// Pascal strings, four-character codes, errors as throws, Rect and Point.
func overlayValueChecks() -> String? {
    let p = pascal("Caf\u{E9} \u{2022}")
    guard p.count == 256, p[0] == 6, p[4] == 0x8E, p[6] == 0xA5 else { return fail("MacRoman Pascal string") }
    guard p.withUnsafeBufferPointer({ String(pascal: $0.baseAddress!) }) == "Caf\u{E9} \u{2022}" else {
        return fail("String(pascal:)")
    }
    guard String(pascal: str255("Hello")) == "Hello" else { return fail("str255") }
    guard pascal(String(repeating: "x", count: 300))[0] == 255 else { return fail("255 at most") }
    guard fourCC("TEXT") == 0x5445_5854, fourCCString(0x5445_5854) == "TEXT", fourCC("ab") == 0x6162_2020 else {
        return fail("fourCC")
    }
    guard withPascalString("abc", { $0[0] }) == 3 else { return fail("withPascalString") }

    do { try check(OSErr(0)) } catch { return fail("noErr threw") }
    do {
        try check(OSErr(-43))
        return fail("fnfErr did not throw")
    } catch let e as MacOSError {
        guard e.code == -43, e.description == "fnfErr (-43)" else { return fail("MacOSError \(e)") }
    } catch {
        return fail("another error")
    }
    do {
        try check(OSStatus(-50))
        return fail("paramErr did not throw")
    } catch {}

    let r = Rect(left: 10, top: 20, width: 100, height: 50)
    guard r.top == 20, r.left == 10, r.bottom == 70, r.right == 110, r.width == 100, r.height == 50, !r.isEmpty else {
        return fail("Rect(left:top:width:height:)")
    }
    guard r.contains(Point(h: 10, v: 20)), !r.contains(Point(h: 110, v: 20)) else { return fail("contains") }
    guard r.center == Point(h: 60, v: 45) else { return fail("center") }
    guard r.insetBy(dh: 5, dv: 5) == Rect(left: 15, top: 25, width: 90, height: 40) else { return fail("insetBy") }
    guard r.intersection(r.offsetBy(dh: 200, dv: 0)) == nil, r.union(r.offsetBy(dh: 50, dv: 0)).width == 150 else {
        return fail("intersection, union")
    }
    guard Point(h: 1, v: 2) + Point(h: 3, v: 4) == Point(h: 4, v: 6) else { return fail("Point +") }
    return nil
}

/// A filter and a sound callback as closures, called by the Toolbox through
/// their UPPs' context (a machine launched).
func overlayClosureChecks() -> String? {
    var filtered = 0
    let heard = UnsafeMutablePointer<Int32>.allocate(capacity: 1) // (the C side reads it while the closure writes)
    heard.pointee = 0
    defer { heard.deallocate() }
    let initSeen = UnsafeMutablePointer<Int32>.allocate(capacity: 1) // the modifier's initCmd value
    initSeen.pointee = 0
    defer { initSeen.deallocate() }
    BBAttachToMachine()
    defer { BBDetachFromMachine() }
    let filter = makeModalFilterUPP { _, _, item in
        filtered += 1
        item?.pointee = 1
        return true
    }
    let callback = makeSndCallBackUPP { _, cmd in
        heard.pointee = Int32(cmd?.pointee.param1 ?? -1)
    }
    let modifier = makeSndModifierUPP { _, cmd, _ in
        if cmd?.pointee.cmd == UInt16(initCmd) { initSeen.pointee = Int32(truncatingIfNeeded: cmd?.pointee.param2 ?? -1) }
        return false
    }
    defer { // (before the machine is let go)
        releaseClosure(of: modifier)
        releaseClosure(of: filter)
        releaseClosure(of: callback)
    }
    if let r = sdk_test_swift_closures(UnsafeMutableRawPointer(filter), UnsafeMutableRawPointer(callback), heard,
                                        UnsafeMutableRawPointer(modifier), initSeen) {
        return String(cString: r)
    }
    guard filtered >= 1, heard.pointee == 3, initSeen.pointee == 55 else {
        return fail("closures called \(filtered), heard \(heard.pointee), modifier init \(initSeen.pointee)")
    }
    return nil
}
