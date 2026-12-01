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

@_cdecl("sdk_swift_definition_checks")
public func sdkSwiftDefinitionChecks() -> UnsafePointer<CChar>? { report(overlayDefinitionChecks()) }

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

/// Definition procedures by message (a WDEF, CDEF, MDEF and LDEF as
/// values of closures), and the scoped calls, handles, menu choices and
/// events of Idioms.swift (a machine launched).
func overlayDefinitionChecks() -> String? {
    BBAttachToMachine()
    defer { BBDetachFromMachine() }

    // Values first.
    let choice = MenuChoice(0x0081_0003)
    guard choice.menu == 129, choice.item == 3, !choice.isNone, MenuChoice(0).isNone else { return fail("MenuChoice") }
    var ev = EventRecord()
    ev.what = Int16(keyDown)
    ev.message = 0x0000_0D61 // 'a', key code 13
    ev.modifiers = Int16(cmdKey | shiftKey)
    guard ev.character == 0x61, ev.keyCode == 13, ev.commandDown, ev.shiftDown, !ev.optionDown else {
        return fail("EventRecord's character and modifiers")
    }
    guard let h = try? newHandle([1, 2, 3, 4]), handleBytes(h) == [1, 2, 3, 4] else { return fail("newHandle") }
    let before = HGetState(h)
    let sum = try? withLockedHandle(h) { bytes -> Int in
        bytes[0] = 9
        return bytes.reduce(0) { $0 + Int($1) }
    }
    guard sum == 18, handleBytes(h) == [9, 2, 3, 4], HGetState(h) == before else { return fail("withLockedHandle") }
    DisposeHandle(h)

    // A window of a WDEF: its regions, and the part a point is in.
    var wd = (news: 0, calcs: 0, hits: 0, disposes: 0)
    let frame = Rect(left: 60, top: 80, width: 200, height: 100)
    var windows = WindowDefinition()
    windows.new = { _ in wd.news += 1 }
    windows.calcRegions = { w in
        wd.calcs += 1
        var r = frame
        RectRgn(GetWindowContentRegion(w), &r)
        var s = frame.insetBy(dh: -4, dv: -4)
        RectRgn(GetWindowStructureRegion(w), &s)
    }
    windows.hit = { _, p in
        wd.hits += 1
        return frame.contains(p) ? Int16(wInContent) : Int16(wNoHit)
    }
    windows.dispose = { _ in wd.disposes += 1 }
    guard (try? registerWindowDefinition(id: 210, windows)) != nil else { return fail("registerWindowDefinition") }
    var wr = frame
    guard let w = NewWindow(nil, &wr, pascal("Swift WDEF"), true, 210 * 16, WindowRef(bitPattern: -1), true, 0) else {
        return fail("NewWindow on the WDEF")
    }
    var found: WindowRef?
    guard wd.news == 1, wd.calcs >= 1, FindWindow(Point(h: 100, v: 100), &found) == Int16(inContent), found == w,
          wd.hits >= 1 else {
        return fail("the WDEF: \(wd)")
    }

    // withPort and withPenState put things back.
    var outer: GrafPtr?
    GetPort(&outer)
    var inner: GrafPtr?
    withPort(w) {
        GetPort(&inner)
        withPenState { PenSize(5, 5) }
    }
    var now: GrafPtr?
    GetPort(&now)
    var pen = PenState()
    withPort(w) { GetPenState(&pen) }
    guard inner == w, now == outer, pen.pnSize.h == 1 else { return fail("withPort, withPenState") }

    // A control of a CDEF: drawn, hit-tested by the closure, disposed of.
    SetPort(w)
    var cd = (inits: 0, draws: 0, disposes: 0)
    var controls = ControlDefinition()
    controls.initialize = { _ in cd.inits += 1 }
    controls.draw = { _, _ in cd.draws += 1 }
    controls.test = { c, p in
        var r = Rect()
        GetControlBounds(c, &r)
        return r.contains(p) ? 22 : 0
    }
    controls.dispose = { _ in cd.disposes += 1 }
    guard (try? registerControlDefinition(id: 211, controls)) != nil else { return fail("registerControlDefinition") }
    var cr = Rect(left: 10, top: 10, width: 60, height: 20)
    let c = NewControl(w, &cr, pascal("Swift"), true, 0, 0, 1, 211 * 16, 0)
    Draw1Control(c)
    guard c != nil, cd.inits == 1, cd.draws >= 1, TestControl(c, Point(h: 20, v: 15)) == 22,
          TestControl(c, Point(h: 200, v: 15)) == 0 else {
        return fail("the CDEF: \(cd)")
    }
    DisposeControl(c)
    guard cd.disposes == 1 else { return fail("the CDEF's dispose") }

    // A menu measured by an MDEF; its items' text.
    let menu = addMenu(220, "Swift", "One;Two;Three")
    guard menuItemText(menu, 2) == "Two" else { return fail("menuItemText") }
    var menus = MenuDefinition()
    menus.size = { m in (width: 99, height: Int(CountMItems(m)) * 11) }
    guard (try? setMenuDefinition(menu, menus)) != nil, GetMenuWidth(menu) == 99, GetMenuHeight(menu) == 33 else {
        return fail("the MDEF's size: \(GetMenuWidth(menu)) by \(GetMenuHeight(menu))")
    }
    DeleteMenu(220)

    // A list of an LDEF: a cell's bytes given to the closure.
    var drawn: [UInt8] = []
    var hilites = 0
    var lists = ListDefinition()
    lists.draw = { _, _, _, bytes, _ in drawn = bytes }
    lists.hilite = { _, _, _, _ in hilites += 1 }
    let list = try? makeCustomList(view: Rect(left: 10, top: 40, width: 140, height: 50),
                                   dataBounds: Rect(left: 0, top: 0, width: 1, height: 0),
                                   cellSize: Point(h: 140, v: 16), lists, in: w, scrollVert: false)
    guard let list else { return fail("makeCustomList") }
    _ = LAddRow(1, 0, list)
    let cell = Point(h: 0, v: 0)
    LSetCell("gamma", 5, cell, list)
    LDraw(cell, list)
    LSetSelect(true, cell, list)
    guard String(decoding: drawn, as: UTF8.self) == "gamma", hilites >= 1 else {
        return fail("the LDEF drew \(drawn), hilited \(hilites)")
    }
    LDispose(list)

    DisposeWindow(w)
    _ = RegisterWindowDefinition(210, nil)
    _ = RegisterControlDefinition(211, nil, nil)
    guard wd.disposes == 1 else { return fail("the WDEF's dispose") }
    return nil
}
