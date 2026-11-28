// Rect and Point conveniences.  The records are the C ones (on macOS the
// same as MacTypes.h's); these add nothing to their layout.

import BlueBoxSDK

extension Point {
    public init(h: Int, v: Int) { self.init(v: Int16(truncatingIfNeeded: v), h: Int16(truncatingIfNeeded: h)) }

    public static func + (a: Point, b: Point) -> Point { Point(v: a.v &+ b.v, h: a.h &+ b.h) }
    public static func - (a: Point, b: Point) -> Point { Point(v: a.v &- b.v, h: a.h &- b.h) }
}

extension Rect {
    public init(left: Int, top: Int, width: Int, height: Int) {
        self.init(top: Int16(truncatingIfNeeded: top), left: Int16(truncatingIfNeeded: left),
                  bottom: Int16(truncatingIfNeeded: top + height), right: Int16(truncatingIfNeeded: left + width))
    }

    public init(_ a: Point, _ b: Point) {
        self.init(top: min(a.v, b.v), left: min(a.h, b.h), bottom: max(a.v, b.v), right: max(a.h, b.h))
    }

    public var width: Int { Int(right) - Int(left) }
    public var height: Int { Int(bottom) - Int(top) }
    public var isEmpty: Bool { bottom <= top || right <= left }
    public var topLeft: Point { Point(v: top, h: left) }
    public var bottomRight: Point { Point(v: bottom, h: right) }
    public var center: Point { Point(h: (Int(left) + Int(right)) / 2, v: (Int(top) + Int(bottom)) / 2) }

    /// Whether `p` is inside, as PtInRect has it (the bottom and right edges outside).
    public func contains(_ p: Point) -> Bool { p.v >= top && p.v < bottom && p.h >= left && p.h < right }

    public func offsetBy(dh: Int, dv: Int) -> Rect {
        Rect(left: Int(left) + dh, top: Int(top) + dv, width: width, height: height)
    }

    public func insetBy(dh: Int, dv: Int) -> Rect {
        Rect(left: Int(left) + dh, top: Int(top) + dv, width: width - 2 * dh, height: height - 2 * dv)
    }

    public func union(_ r: Rect) -> Rect {
        Rect(top: min(top, r.top), left: min(left, r.left), bottom: max(bottom, r.bottom), right: max(right, r.right))
    }

    /// The rectangles' common part, or nil.
    public func intersection(_ r: Rect) -> Rect? {
        let s = Rect(top: max(top, r.top), left: max(left, r.left), bottom: min(bottom, r.bottom),
                     right: min(right, r.right))
        return s.isEmpty ? nil : s
    }
}

/// Rect and Point compared by value (on macOS MacTypes' records have no
/// Equatable of their own).
public func == (a: Rect, b: Rect) -> Bool {
    a.top == b.top && a.left == b.left && a.bottom == b.bottom && a.right == b.right
}

public func == (a: Point, b: Point) -> Bool { a.v == b.v && a.h == b.h }
