// Definition procedures by message: a WDEF, CDEF, MDEF or LDEF as a
// value with a closure for each message it handles, the rest answered as
// a plain definition would (or given to `other`).  Underneath each is one
// closure on the make...DefUPP of Closures.swift, so a definition made
// here is registered, set and disposed of as in C.
//
//     var swatches = MenuDefinition()
//     swatches.size = { _ in (width: 120, height: 7 * 18) }
//     swatches.draw = { menu, r in ... }
//     swatches.itemAt = { _, r, p in Int16((Int(p.v) - Int(r.top)) / 18 + 1) }
//     try setMenuDefinition(menu, swatches)

import BlueBoxSDK

/// A region handle given in a message's long (its high bit a flag).
@inline(__always)
func regionParam(_ param: Int) -> RgnHandle? { RgnHandle(bitPattern: UInt(truncatingIfNeeded: param) & 0x7FFF_FFFF) }

/// A point given in a message's long (v in the high word).
@inline(__always)
func pointParam(_ param: Int) -> Point {
    Point(v: Int16(truncatingIfNeeded: param >> 16), h: Int16(truncatingIfNeeded: param))
}

// MARK: - Windows

public struct WindowDefinition {
    /// wNew: the window was made (its variant in `GetWVariant`).
    public var new: ((WindowRef?) -> Void)?
    /// wDispose: the window is going.
    public var dispose: ((WindowRef?) -> Void)?
    /// wCalcRgns: set the structure and content regions
    /// (`GetWindowStructureRegion`, `GetWindowContentRegion`) for where the
    /// window is now.
    public var calcRegions: ((WindowRef?) -> Void)?
    /// wDraw: the frame (`part` 0), or a box's highlight toggled (`wInGoAway` ...).
    public var draw: ((WindowRef?, Int16) -> Void)?
    /// wHit: the part at a global point (`wNoHit`, `wInContent`, `wInDrag` ...).
    public var hit: ((WindowRef?, Point) -> Int16)?
    /// wGrow: the outline of the window at the size given (global).
    public var grow: ((WindowRef?, Rect) -> Void)?
    /// wDrawGIcon: the size box.
    public var drawGrowIcon: ((WindowRef?) -> Void)?
    /// Any other message, its answer the procedure's.
    public var other: WindowDefClosure?

    public init() {}

    func handle(_ variant: Int16, _ w: WindowRef?, _ message: Int16, _ param: Int) -> Int {
        switch Int(message) {
        case Int(wNew): new?(w)
        case Int(wDispose): dispose?(w)
        case Int(wCalcRgns): calcRegions?(w)
        case Int(wDraw): draw?(w, Int16(truncatingIfNeeded: param))
        case Int(wHit): return Int(hit?(w, pointParam(param)) ?? Int16(wNoHit))
        case Int(wGrow):
            if let r = UnsafePointer<Rect>(bitPattern: param) { grow?(w, r.pointee) }
        case Int(wDrawGIcon): drawGrowIcon?(w)
        default: return other?(variant, w, message, param) ?? 0
        }
        return 0
    }
}

public func makeWindowDefUPP(_ d: WindowDefinition) -> WindowDefUPP? {
    makeWindowDefUPP { d.handle($0, $1, $2, $3) }
}

/// The definition as WDEF `id` of the program's own: a window whose
/// procID is `id * 16 + variant` is drawn by it.  The UPP is the caller's
/// to keep (or dispose of after `RegisterWindowDefinition(id, nil)`).
@discardableResult
public func registerWindowDefinition(id: Int16, _ d: WindowDefinition) throws -> WindowDefUPP? {
    let upp = makeWindowDefUPP(d)
    var spec = WindowDefSpec(defType: UInt32(kWindowDefProcPtr), u: .init(defProc: upp))
    try check(RegisterWindowDefinition(id, &spec))
    return upp
}

// MARK: - Controls

public struct ControlDefinition {
    /// initCntl: the control was made (keep state with `SetControlReference`).
    public var initialize: ((ControlRef?) -> Void)?
    /// dispCntl: the control is going.
    public var dispose: ((ControlRef?) -> Void)?
    /// drawCntl: the whole control (`part` 0) or one part.
    public var draw: ((ControlRef?, Int16) -> Void)?
    /// testCntl: the part at a point of the window (0: none).  Without it,
    /// part 1 inside the control's bounds while it is active.
    public var test: ((ControlRef?, Point) -> Int16)?
    /// calcCRgns, calcCntlRgn, calcThumbRgn: the control's region (or the
    /// thumb's, `thumb` true) into `region`.  Without it, the bounds.
    public var region: ((ControlRef?, RgnHandle?, _ thumb: Bool) -> Void)?
    /// Any other message (a thumb's, the Appearance Manager's ...).
    public var other: ControlDefClosure?

    public init() {}

    func handle(_ variant: Int16, _ c: ControlRef?, _ message: Int16, _ param: Int) -> Int {
        switch Int(message) {
        case Int(initCntl): initialize?(c)
        case Int(dispCntl): dispose?(c)
        case Int(drawCntl): draw?(c, Int16(truncatingIfNeeded: param))
        case Int(testCntl):
            let p = pointParam(param)
            if let test { return Int(test(c, p)) }
            var r = Rect()
            GetControlBounds(c, &r)
            return GetControlHilite(c) != 255 && r.contains(p) ? 1 : 0
        case Int(calcCRgns), Int(calcCntlRgn), Int(calcThumbRgn):
            let thumb = message == Int16(calcThumbRgn) || (message == Int16(calcCRgns) && param < 0)
            let rgn = regionParam(param)
            if let region {
                region(c, rgn, thumb)
            } else if !thumb {
                var r = Rect()
                GetControlBounds(c, &r)
                RectRgn(rgn, &r)
            }
        default: return other?(variant, c, message, param) ?? 0
        }
        return 0
    }
}

public func makeControlDefUPP(_ d: ControlDefinition) -> ControlDefUPP? {
    makeControlDefUPP { d.handle($0, $1, $2, $3) }
}

/// The definition as CDEF `id`: a control whose procID is
/// `id * 16 + variant` is drawn and hit-tested by it.
@discardableResult
public func registerControlDefinition(id: Int16, _ d: ControlDefinition) throws -> ControlDefUPP? {
    let upp = makeControlDefUPP(d)
    var spec = ControlDefSpec(defType: UInt32(kControlDefProcPtr), u: .init(defProc: upp))
    try check(RegisterControlDefinition(id, &spec, nil))
    return upp
}

// MARK: - Menus

public struct MenuDefinition {
    /// mSizeMsg: the menu's width and height (set on the menu for you).
    public var size: ((MenuRef?) -> (width: Int, height: Int))?
    /// mDrawMsg: the items, in `menuRect` of the current port.
    public var draw: ((MenuRef?, Rect) -> Void)?
    /// For mChooseMsg: the item at a point in `menuRect` (0: none).  A
    /// disabled item is not chosen.
    public var itemAt: ((MenuRef?, Rect, Point) -> Int16)?
    /// For mChooseMsg: an item's highlight drawn on or off.  Without it,
    /// nothing is drawn.
    public var hilite: ((MenuRef?, Rect, Int16, Bool) -> Void)?
    /// mPopUpMsg: where a pop-up menu goes, given where `item` is to be
    /// (top-left, global).  Without it, the menu's top-left at that point.
    public var popUp: ((MenuRef?, Point, Int16) -> Rect)?
    /// Any other message (mDrawItemMsg, mCalcItemMsg ...).
    public var other: MenuDefClosure?

    public init() {}

    func handle(_ message: Int16, _ menu: MenuRef?, _ rect: UnsafeMutablePointer<Rect>?, _ hitPt: Point,
                _ which: UnsafeMutablePointer<Int16>?) {
        switch Int(message) {
        case Int(mSizeMsg):
            if let s = size?(menu) {
                SetMenuWidth(menu, Int16(clamping: s.width))
                SetMenuHeight(menu, Int16(clamping: s.height))
            }
        case Int(mDrawMsg):
            if let rect { draw?(menu, rect.pointee) }
        case Int(mChooseMsg):
            guard let rect, let which else { return }
            let old = which.pointee
            var new: Int16 = 0
            if rect.pointee.contains(hitPt), let i = itemAt?(menu, rect.pointee, hitPt), i > 0,
               i <= CountMItems(menu), bool(IsMenuItemEnabled(menu, UInt16(i))) {
                new = i
            }
            if new != old {
                if old > 0 { hilite?(menu, rect.pointee, old, false) }
                if new > 0 { hilite?(menu, rect.pointee, new, true) }
                which.pointee = new
            }
        case Int(mPopUpMsg):
            guard let rect else { return }
            let item = which?.pointee ?? 1
            if let popUp {
                rect.pointee = popUp(menu, hitPt, item)
            } else {
                rect.pointee = Rect(left: Int(hitPt.h), top: Int(hitPt.v), width: Int(GetMenuWidth(menu)),
                                    height: Int(GetMenuHeight(menu)))
            }
            which?.pointee = rect.pointee.top // (TopMenuItem, as the Menu Manager reads it back)
        default:
            other?(message, menu, rect, hitPt, which)
        }
    }
}

public func makeMenuDefUPP(_ d: MenuDefinition) -> MenuDefUPP? {
    makeMenuDefUPP { d.handle($0, $1, $2, $3, $4) }
}

/// The menu drawn and chosen from by the definition from now on (it is
/// measured at once).
@discardableResult
public func setMenuDefinition(_ menu: MenuRef?, _ d: MenuDefinition) throws -> MenuDefUPP? {
    let upp = makeMenuDefUPP(d)
    var spec = MenuDefSpec(defType: UInt32(kMenuDefProcPtr), u: .init(defProc: upp))
    try check(SetMenuDefinition(menu, &spec))
    return upp
}

/// The definition as MDEF `id`, for a MENU resource that names it.
@discardableResult
public func registerMenuDefinition(id: Int16, _ d: MenuDefinition) throws -> MenuDefUPP? {
    let upp = makeMenuDefUPP(d)
    var spec = MenuDefSpec(defType: UInt32(kMenuDefProcPtr), u: .init(defProc: upp))
    try check(RegisterMenuDefinition(id, &spec))
    return upp
}

// MARK: - Lists

public struct ListDefinition {
    /// lInitMsg: the list was made.
    public var initialize: ((ListHandle?) -> Void)?
    /// lDrawMsg: a cell, its data's bytes (read with LGetCell), selected or not.
    public var draw: ((ListHandle?, Rect, Cell, [UInt8], Bool) -> Void)?
    /// lHiliteMsg: a cell's selection drawn.  Without it, inverted.
    public var hilite: ((ListHandle?, Rect, Cell, Bool) -> Void)?
    /// lCloseMsg: the list is going.
    public var close: ((ListHandle?) -> Void)?

    public init() {}

    func handle(_ message: Int16, _ selected: Bool, _ rect: UnsafeMutablePointer<Rect>?, _ cell: Cell,
                _ offset: Int16, _ length: Int16, _ list: ListHandle?) {
        switch Int(message) {
        case Int(lInitMsg): initialize?(list)
        case Int(lCloseMsg): close?(list)
        case Int(lDrawMsg):
            guard let rect, let draw else { return }
            var bytes = [UInt8](repeating: 0, count: max(Int(length), 0))
            var n = length
            if n > 0 { LGetCell(&bytes, &n, cell, list) }
            draw(list, rect.pointee, cell, Array(bytes.prefix(max(Int(n), 0))), selected)
        case Int(lHiliteMsg):
            guard let rect else { return }
            if let hilite {
                hilite(list, rect.pointee, cell, selected)
            } else {
                var r = rect.pointee
                InvertRect(&r)
            }
        default: break
        }
    }
}

public func makeListDefUPP(_ d: ListDefinition) -> ListDefUPP? {
    makeListDefUPP { d.handle($0, $1, $2, $3, $4, $5, $6) }
}

/// The definition as LDEF `id`, for LNew's procID.
@discardableResult
public func registerListDefinition(id: Int16, _ d: ListDefinition) throws -> ListDefUPP? {
    let upp = makeListDefUPP(d)
    var spec = ListDefSpec(defType: UInt32(kListDefUserProcType), u: .init(userProc: upp))
    try check(RegisterListDefinition(id, &spec))
    return upp
}

/// A list drawn by the definition (CreateCustomList).
public func makeCustomList(view: Rect, dataBounds: Rect, cellSize: Point, _ d: ListDefinition, in window: WindowRef?,
                           drawIt: Bool = true, hasGrow: Bool = false, scrollHoriz: Bool = false,
                           scrollVert: Bool = true) throws -> ListHandle? {
    var v = view, b = dataBounds
    var spec = ListDefSpec(defType: UInt32(kListDefUserProcType), u: .init(userProc: makeListDefUPP(d)))
    var list: ListHandle?
    try check(CreateCustomList(&v, &b, cellSize, &spec, window, boolean(drawIt), boolean(hasGrow),
                               boolean(scrollHoriz), boolean(scrollVert), &list))
    return list
}
