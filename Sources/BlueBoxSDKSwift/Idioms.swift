// The Toolbox's save-and-restore habits as scoped calls, handles as byte
// buffers, and events and menu choices as values.
//
//     withPort(window) { withPenState { PenSize(3, 3); FrameRect(&r) } }
//     let choice = MenuChoice(MenuSelect(ev.where))
//     try withLockedHandle(h) { bytes in bytes[0] = 1 }

import BlueBoxSDK

// MARK: - Ports and the pen

/// `body` with `port` as the current port, the one before put back after.
@discardableResult
public func withPort<R>(_ port: GrafPtr?, _ body: () throws -> R) rethrows -> R {
    var saved: GrafPtr?
    GetPort(&saved)
    SetPort(port)
    defer { SetPort(saved) }
    return try body()
}

/// `body` with the pen (location, size, mode, pattern) and the foreground
/// and background colours put back as they were after.
@discardableResult
public func withPenState<R>(_ body: () throws -> R) rethrows -> R {
    var pen = PenState()
    var fore = RGBColor(), back = RGBColor()
    GetPenState(&pen)
    GetForeColor(&fore)
    GetBackColor(&back)
    defer {
        SetPenState(&pen)
        RGBForeColor(&fore)
        RGBBackColor(&back)
    }
    return try body()
}

/// `body` drawing in `colour`, the foreground colour put back after.
@discardableResult
public func withForeColor<R>(_ colour: RGBColor, _ body: () throws -> R) rethrows -> R {
    var saved = RGBColor(), c = colour
    GetForeColor(&saved)
    RGBForeColor(&c)
    defer { RGBForeColor(&saved) }
    return try body()
}

// MARK: - Handles

/// `body` with a handle's bytes, locked for the call (its state put back
/// after, as HGetState and HSetState keep it).
@discardableResult
public func withLockedHandle<R>(_ h: Handle, _ body: (UnsafeMutableRawBufferPointer) throws -> R) throws -> R {
    let size = GetHandleSize(h)
    try check(MemError())
    let state = HGetState(h)
    HLock(h)
    defer { HSetState(h, state) }
    return try body(UnsafeMutableRawBufferPointer(start: h.pointee.map(UnsafeMutableRawPointer.init), count: size))
}

/// A new handle holding `bytes`.
public func newHandle(_ bytes: [UInt8]) throws -> Handle {
    let h = try checkMemory(NewHandle(bytes.count))
    if !bytes.isEmpty, let p = h.pointee { UnsafeMutableRawPointer(p).copyMemory(from: bytes, byteCount: bytes.count) }
    return h
}

/// A handle's bytes, copied.
public func handleBytes(_ h: Handle) -> [UInt8] {
    let size = GetHandleSize(h)
    guard size > 0, let p = h.pointee else { return [] }
    return Array(UnsafeRawBufferPointer(start: UnsafeRawPointer(p), count: size))
}

/// A handle the Toolbox made (a dialog item's text, TEGetText's), copied.
public func handleBytes(_ h: TBHandle?) -> [UInt8] {
    let size = Int(TBGetHandleSize(h))
    guard size > 0 else { return [] }
    var bytes = [UInt8](repeating: 0, count: size)
    let n = Int(TBHandleCopy(h, &bytes, size))
    return Array(bytes.prefix(n))
}

// MARK: - Menus

/// MenuSelect's or MenuKey's answer: the menu's ID and the item (0, 0 when
/// nothing was chosen).
public struct MenuChoice: Equatable {
    public var menu: Int16
    public var item: Int16

    public init(menu: Int16, item: Int16) {
        self.menu = menu
        self.item = item
    }

    public init(_ choice: Int32) {
        menu = Int16(truncatingIfNeeded: choice >> 16)
        item = Int16(truncatingIfNeeded: choice)
    }

    public var isNone: Bool { menu == 0 }
}

/// A menu item's text.
public func menuItemText(_ menu: MenuRef?, _ item: Int16) -> String {
    var s = [UInt8](repeating: 0, count: 256)
    GetMenuItemText(menu, item, &s)
    return s.withUnsafeBufferPointer { String(pascal: $0.baseAddress!) }
}

/// A menu of `items` (AppendMenu's metacharacters: ";" between items, "/K"
/// a command key, "(" disabled, "-" a line), inserted before `before`
/// (0: at the end).
@discardableResult
public func addMenu(_ id: Int16, _ title: String, _ items: String, before: Int16 = 0) -> MenuRef? {
    let m = NewMenu(id, pascal(title))
    AppendMenu(m, pascal(items))
    InsertMenu(m, before)
    return m
}

// MARK: - Events

extension EventRecord {
    /// A key event's character and key code.
    public var character: UInt8 { UInt8(truncatingIfNeeded: message & Int32(charCodeMask)) }
    public var keyCode: UInt8 { UInt8(truncatingIfNeeded: (message & Int32(keyCodeMask)) >> 8) }

    public var commandDown: Bool { Int(modifiers) & Int(cmdKey) != 0 }
    public var shiftDown: Bool { Int(modifiers) & Int(shiftKey) != 0 }
    public var optionDown: Bool { Int(modifiers) & Int(optionKey) != 0 }
    public var controlDown: Bool { Int(modifiers) & Int(controlKey) != 0 }

    /// An update or activate event's window.
    public var window: WindowRef? {
        withUnsafePointer(to: self) { BBEventWindow($0) }
    }
}
