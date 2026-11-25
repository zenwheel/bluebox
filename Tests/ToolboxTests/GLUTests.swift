import CCore
import CPUPPC
import Foundation
import Testing
import Toolbox

/// What the program's GLU routines (native transition vectors here) were
/// called with: kind and arguments.
nonisolated(unsafe) private var gluLog: [(String, [UInt32])] = []
nonisolated(unsafe) private var gluCombines = 0

private func argWord(_ c: UnsafeMutablePointer<ppc_cpu>, _ i: Int) -> UInt32 {
    withUnsafeBytes(of: c.pointee.gpr) { $0.load(fromByteOffset: (3 + i) * 4, as: UInt32.self) }
}

private func logged(_ name: String, _ n: Int) -> @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void {
    switch (name, n) {
    case ("begin", 1): return { c in gluLog.append(("begin", [argWord(c!, 0)])); c!.pointee.pc = c!.pointee.lr }
    case ("begin", 2): return { c in gluLog.append(("begin", [argWord(c!, 0), argWord(c!, 1)])); c!.pointee.pc = c!.pointee.lr }
    case ("vertex", 1): return { c in gluLog.append(("vertex", [argWord(c!, 0)])); c!.pointee.pc = c!.pointee.lr }
    case ("vertex", 2): return { c in gluLog.append(("vertex", [argWord(c!, 0), argWord(c!, 1)])); c!.pointee.pc = c!.pointee.lr }
    case ("end", 0): return { c in gluLog.append(("end", [])); c!.pointee.pc = c!.pointee.lr }
    case ("end", 1): return { c in gluLog.append(("end", [argWord(c!, 0)])); c!.pointee.pc = c!.pointee.lr }
    case ("error", 1): return { c in gluLog.append(("error", [argWord(c!, 0)])); c!.pointee.pc = c!.pointee.lr }
    case ("edge", 1): return { c in gluLog.append(("edge", [argWord(c!, 0)])); c!.pointee.pc = c!.pointee.lr }
    case ("normal", 1): return { c in gluLog.append(("normal", [argWord(c!, 0)])); c!.pointee.pc = c!.pointee.lr }
    default: return { c in c!.pointee.pc = c!.pointee.lr }
    }
}

/// combine(coords, data[4], weight[4], &out): a new vertex, its data its
/// coordinates (three doubles), as the input vertices' are.
private let combineProc: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    let coords = argWord(c!, 0), out = argWord(c!, 3)
    let p = tb_NewPtr(24, false, true)
    for i in 0..<24 { wr8(p + UInt32(i), rd8(coords + UInt32(i))) }
    wr32(out, p)
    gluCombines += 1
    c!.pointee.pc = c!.pointee.lr
}

private func getDouble(_ a: UInt32) -> Double { Double(bitPattern: UInt64(rd32(a)) << 32 | UInt64(rd32(a + 4))) }
private func getFloat(_ a: UInt32) -> Float { Float(bitPattern: rd32(a)) }

extension BlueBox {
    /// GLU's tessellators and NURBS (glu.c, SGI's tessellator in
    /// Sources/GLUTess), called as a PowerPC program would, the program's
    /// routines native transition vectors.
    @Suite struct GLU {
        static let GLU_TESS_BEGIN: UInt32 = 100100, GLU_TESS_VERTEX: UInt32 = 100101, GLU_TESS_END: UInt32 = 100102
        static let GLU_TESS_ERROR: UInt32 = 100103, GLU_TESS_EDGE_FLAG: UInt32 = 100104, GLU_TESS_COMBINE: UInt32 = 100105
        static let GLU_TESS_BEGIN_DATA: UInt32 = 100106, GLU_TESS_VERTEX_DATA: UInt32 = 100107
        static let GLU_TESS_END_DATA: UInt32 = 100108
        static let GLU_TESS_WINDING_RULE: UInt32 = 100140, GLU_TESS_BOUNDARY_ONLY: UInt32 = 100141
        static let ODD: UInt32 = 100130, NONZERO: UInt32 = 100131, POSITIVE: UInt32 = 100132
        static let NEGATIVE: UInt32 = 100133, ABS_GEQ_TWO: UInt32 = 100134

        @discardableResult
        func call(_ name: String, _ args: [UInt32] = [], fp: [Double] = []) -> UInt32 {
            let block = tb_NewPtr(4096, false, true), stack = block + 3072
            withUnsafeMutableBytes(of: &g_ppc.gpr) { $0.storeBytes(of: stack, toByteOffset: 4, as: UInt32.self) }
            for (i, a) in args.enumerated() {
                if i < 8 {
                    withUnsafeMutableBytes(of: &g_ppc.gpr) { $0.storeBytes(of: a, toByteOffset: (3 + i) * 4, as: UInt32.self) }
                } else {
                    wr32(stack + 24 + UInt32(4 * i), a)
                }
            }
            for (i, f) in fp.enumerated() { ppc_set_fpr(&g_ppc, Int32(1 + i), f) }
            guard let fn = cfm_export_fn(name) else {
                Issue.record("\(name) is not exported")
                return 0xFFFF_FFFF
            }
            fn(&g_ppc)
            tb_DisposePtr(block)
            return g_ppc.gpr.3
        }

        func setUp() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            g_ppc_mode = true
            gluLog = []
            gluCombines = 0
        }

        func proc(_ f: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void, _ name: String) -> UInt32 {
            cfm_native_tvector(f, name)
        }

        /// A tessellator with begin, vertex, end, error and combine routines.
        func tess(data: Bool = false, edgeFlag: Bool = false, combine: Bool = true) -> UInt32 {
            let t = call("gluNewTess")
            #expect(t != 0)
            if data {
                call("gluTessCallback", [t, Self.GLU_TESS_BEGIN_DATA, proc(logged("begin", 2), "begin")])
                call("gluTessCallback", [t, Self.GLU_TESS_VERTEX_DATA, proc(logged("vertex", 2), "vertex")])
                call("gluTessCallback", [t, Self.GLU_TESS_END_DATA, proc(logged("end", 1), "end")])
            } else {
                call("gluTessCallback", [t, Self.GLU_TESS_BEGIN, proc(logged("begin", 1), "begin")])
                call("gluTessCallback", [t, Self.GLU_TESS_VERTEX, proc(logged("vertex", 1), "vertex")])
                call("gluTessCallback", [t, Self.GLU_TESS_END, proc(logged("end", 0), "end")])
            }
            call("gluTessCallback", [t, Self.GLU_TESS_ERROR, proc(logged("error", 1), "error")])
            if edgeFlag { call("gluTessCallback", [t, Self.GLU_TESS_EDGE_FLAG, proc(logged("edge", 1), "edge")]) }
            if combine { call("gluTessCallback", [t, Self.GLU_TESS_COMBINE, proc(combineProc, "combine")]) }
            return t
        }

        /// A vertex: its coordinates in guest memory, which is also its data.
        func point(_ x: Double, _ y: Double) -> UInt32 {
            let p = tb_NewPtr(24, false, true)
            for (i, v) in [x, y, 0].enumerated() {
                wr32(p + UInt32(8 * i), UInt32(v.bitPattern >> 32))
                wr32(p + UInt32(8 * i + 4), UInt32(v.bitPattern & 0xFFFF_FFFF))
            }
            return p
        }

        func polygon(_ t: UInt32, _ contours: [[(Double, Double)]], data: UInt32 = 0) {
            call("gluTessBeginPolygon", [t, data])
            for c in contours {
                call("gluTessBeginContour", [t])
                for (x, y) in c {
                    let p = point(x, y)
                    call("gluTessVertex", [t, p, p])
                }
                call("gluTessEndContour", [t])
            }
            call("gluTessEndPolygon", [t])
        }

        /// The logged primitives as triangles (each three vertices' data),
        /// and the kinds of primitive seen.
        func triangles() -> (tris: [[UInt32]], kinds: Set<UInt32>) {
            var tris: [[UInt32]] = [], kinds = Set<UInt32>(), mode: UInt32 = 0, vs: [UInt32] = []
            func flush() {
                switch mode {
                case 4: for i in stride(from: 0, to: vs.count - 2, by: 3) { tris.append([vs[i], vs[i + 1], vs[i + 2]]) }
                case 5: if vs.count >= 3 { for i in 0..<(vs.count - 2) { tris.append([vs[i], vs[i + 1], vs[i + 2]]) } }
                case 6: if vs.count >= 3 { for i in 1..<(vs.count - 1) { tris.append([vs[0], vs[i], vs[i + 1]]) } }
                default: break
                }
                vs = []
            }
            for (kind, a) in gluLog {
                switch kind {
                case "begin": mode = a[0]; kinds.insert(mode); vs = []
                case "vertex": vs.append(a[0])
                case "end": flush()
                default: break
                }
            }
            return (tris, kinds)
        }

        func area(_ tris: [[UInt32]]) -> Double {
            tris.reduce(0) { sum, t in
                let (ax, ay) = (getDouble(t[0]), getDouble(t[0] + 8))
                let (bx, by) = (getDouble(t[1]), getDouble(t[1] + 8))
                let (cx, cy) = (getDouble(t[2]), getDouble(t[2] + 8))
                return sum + abs((bx - ax) * (cy - ay) - (cx - ax) * (by - ay)) / 2
            }
        }

        func errors() -> [UInt32] { gluLog.filter { $0.0 == "error" }.map { $0.1[0] } }

        /// A concave polygon (an L) is filled exactly, from its own vertices.
        @Test func concavePolygon() {
            setUp()
            let t = tess()
            polygon(t, [[(0, 0), (3, 0), (3, 1), (1, 1), (1, 3), (0, 3)]])
            let (tris, _) = triangles()
            #expect(tris.count == 4)
            #expect(abs(area(tris) - 5) < 1e-9)
            #expect(errors().isEmpty && gluCombines == 0)
            call("gluDeleteTess", [t])
        }

        /// A square with a square hole, through the _DATA routines (each
        /// given the polygon's data), and as the old GLU 1.0 calls.
        @Test func polygonWithAHole() {
            setUp()
            let t = tess(data: true)
            polygon(t, [[(0, 0), (4, 0), (4, 4), (0, 4)], [(1, 1), (1, 3), (3, 3), (3, 1)]], data: 0x1234)
            #expect(abs(area(triangles().tris) - 12) < 1e-9)
            #expect(gluLog.filter { $0.0 != "error" }.allSatisfy { $0.1.last == 0x1234 })
            call("gluDeleteTess", [t])

            gluLog = []
            let o = tess()
            call("gluBeginPolygon", [o])
            for (x, y) in [(0.0, 0.0), (4, 0), (4, 4), (0, 4)] { let p = point(x, y); call("gluTessVertex", [o, p, p]) }
            call("gluNextContour", [o, 100121 /* GLU_CCW */])
            for (x, y) in [(1.0, 1.0), (1, 3), (3, 3), (3, 1)] { let p = point(x, y); call("gluTessVertex", [o, p, p]) }
            call("gluEndPolygon", [o])
            #expect(abs(area(triangles().tris) - 12) < 1e-9)
            #expect(errors().isEmpty)
            call("gluDeleteTess", [o])
        }

        /// A pentagram crosses itself: each crossing a vertex the combine
        /// routine makes, and each winding rule its own region.
        @Test func selfIntersectingWindingRules() {
            setUp()
            let star = (0..<5).map { k -> (Double, Double) in
                let a = (90 + 144 * Double(k)) * Double.pi / 180
                return (cos(a), sin(a))
            }
            let r = cos(72 * Double.pi / 180) / cos(36 * Double.pi / 180)
            let whole = 5 * r * sin(36 * Double.pi / 180), centre = 2.5 * r * r * sin(72 * Double.pi / 180)
            let expected: [(UInt32, Double)] = [(Self.ODD, whole - centre), (Self.NONZERO, whole), (Self.POSITIVE, whole),
                                                (Self.NEGATIVE, 0), (Self.ABS_GEQ_TWO, centre)]
            for (rule, want) in expected {
                gluLog = []
                gluCombines = 0
                let t = tess()
                call("gluTessProperty", [t, Self.GLU_TESS_WINDING_RULE], fp: [Double(rule)])
                let got = tb_NewPtr(8, false, true)
                call("gluGetTessProperty", [t, Self.GLU_TESS_WINDING_RULE, got])
                #expect(getDouble(got) == Double(rule))
                polygon(t, [star])
                #expect(gluCombines == 5, "rule \(rule)")
                #expect(abs(area(triangles().tris) - want) < 1e-6, "rule \(rule)")
                #expect(errors().isEmpty)
                call("gluDeleteTess", [t])
            }
        }

        /// With no combine routine a crossing is GLU_TESS_NEED_COMBINE_CALLBACK.
        @Test func crossingNeedsCombine() {
            setUp()
            let t = tess(combine: false)
            polygon(t, [[(0, 0), (2, 2), (2, 0), (0, 2)]])
            #expect(errors().contains(100156))
            call("gluDeleteTess", [t])
        }

        /// An edge flag routine gets separate triangles, flagged; boundary
        /// only gets the outlines as line loops.
        @Test func edgeFlagsAndBoundaries() {
            setUp()
            let t = tess(edgeFlag: true)
            polygon(t, [[(0, 0), (4, 0), (4, 4), (0, 4)], [(1, 1), (1, 3), (3, 3), (3, 1)]])
            let (tris, kinds) = triangles()
            #expect(kinds == [4])
            #expect(abs(area(tris) - 12) < 1e-9)
            #expect(gluLog.contains { $0.0 == "edge" && $0.1[0] == 1 })
            call("gluDeleteTess", [t])

            gluLog = []
            let b = tess()
            call("gluTessProperty", [b, Self.GLU_TESS_BOUNDARY_ONLY], fp: [1])
            polygon(b, [[(0, 0), (4, 0), (4, 4), (0, 4)], [(1, 1), (1, 3), (3, 3), (3, 1)]])
            let begins = gluLog.filter { $0.0 == "begin" }
            #expect(begins.count == 2 && begins.allSatisfy { $0.1[0] == 2 /* GL_LINE_LOOP */ })
            #expect(gluLog.filter { $0.0 == "vertex" }.count == 8)
            call("gluDeleteTess", [b])
        }

        /// Calls out of order are the program's errors, as SGI's GLU says them.
        @Test func stateErrors() {
            setUp()
            let t = tess()
            let p = point(0, 0)
            call("gluTessVertex", [t, p, p])
            #expect(errors() == [100151, 100152]) // missing begin polygon, then contour
            call("gluTessProperty", [t, Self.GLU_TESS_WINDING_RULE], fp: [5])
            #expect(errors().last == 100901) // GLU_INVALID_VALUE
            call("gluTessEndPolygon", [t])
            #expect(errors().contains(100154)) // missing end contour
            call("gluDeleteTess", [t])
        }

        /// GLU's strings: version 1.3 with Apple's extensions, the
        /// tessellator's and NURBS errors.
        @Test func strings() {
            setUp()
            func text(_ a: UInt32) -> String {
                var s = "", p = a
                while rd8(p) != 0 { s.append(Character(UnicodeScalar(rd8(p)))); p += 1 }
                return s
            }
            #expect(text(call("gluGetString", [100800])) == "1.3")
            let ext = call("gluGetString", [100801])
            #expect(text(ext).contains("GLU_EXT_nurbs_tessellator"))
            let name = tb_NewPtr(32, false, true)
            for (i, ch) in "GLU_EXT_object_space_tess".utf8.enumerated() { wr8(name + UInt32(i), ch) }
            #expect(call("gluCheckExtension", [name, ext]) == 1)
            wr8(name + 8, UInt8(ascii: "x"))
            #expect(call("gluCheckExtension", [name, ext]) == 0)
            #expect(text(call("gluErrorString", [100156])) == "need combine callback")
            #expect(text(call("gluErrorString", [100251])) == "spline order un-supported")
            #expect(text(call("gluErrorString", [100281])) == "unconnected trim curves")
            #expect(text(call("gluErrorString", [100900])) == "invalid enumerant")
        }

        func floats(_ v: [Float]) -> UInt32 {
            let p = tb_NewPtr(Int32(v.count * 4 + 4), false, true)
            for (i, f) in v.enumerated() { wr32(p + UInt32(4 * i), f.bitPattern) }
            return p
        }

        /// A NURBS object whose output is the program's routines, sampling
        /// steps per unit of the domain.
        func nurbsTessellator(step: Float) -> UInt32 {
            let n = call("gluNewNurbsTessellatorEXT")
            #expect(n != 0)
            call("gluNurbsCallback", [n, 100164, proc(logged("begin", 1), "nbegin")])
            call("gluNurbsCallback", [n, 100165, proc(logged("vertex", 1), "nvertex")])
            call("gluNurbsCallback", [n, 100169, proc(logged("end", 0), "nend")])
            call("gluNurbsCallback", [n, 100103, proc(logged("error", 1), "nerror")])
            call("gluNurbsProperty", [n, 100205 /* GLU_SAMPLING_METHOD */], fp: [100217 /* GLU_DOMAIN_DISTANCE */])
            call("gluNurbsProperty", [n, 100206 /* GLU_U_STEP */], fp: [Double(step)])
            call("gluNurbsProperty", [n, 100207 /* GLU_V_STEP */], fp: [Double(step)])
            return n
        }

        /// A rational quadratic: a quarter of the unit circle, each point
        /// evaluated on it, as a line strip of the steps asked for.
        @Test func nurbsCurveEvaluated() {
            setUp()
            let n = nurbsTessellator(step: 8)
            let w = Float(sqrt(0.5))
            let knots = floats([0, 0, 0, 1, 1, 1])
            let ctl = floats([1, 0, 0, 1, w, w, 0, w, 0, 1, 0, 1])
            let got = tb_NewPtr(4, false, true)
            call("gluGetNurbsProperty", [n, 100206, got])
            #expect(getFloat(got) == 8)
            call("gluBeginCurve", [n])
            call("gluNurbsCurve", [n, 6, knots, 4, ctl, 3, 0x0D98 /* GL_MAP1_VERTEX_4 */])
            call("gluEndCurve", [n])
            let begins = gluLog.filter { $0.0 == "begin" }
            #expect(begins.count == 1 && begins[0].1[0] == 3) // GL_LINE_STRIP
            #expect(gluLog.filter { $0.0 == "vertex" }.count == 9)
            #expect(errors().isEmpty)
            call("gluDeleteNurbsTessellatorEXT", [n])
        }

        /// The curve's points themselves, through a recording vertex routine.
        @Test func nurbsCurvePointsOnTheCircle() {
            setUp()
            let n = nurbsTessellator(step: 4)
            call("gluNurbsCallback", [n, 100165, proc(nurbsPointProc, "npoint")])
            nurbsPoints = []
            let w = Float(sqrt(0.5))
            call("gluNurbsCurve", [n, 6, floats([0, 0, 0, 1, 1, 1]), 4, floats([1, 0, 0, 1, w, w, 0, w, 0, 1, 0, 1]), 3, 0x0D98])
            #expect(nurbsPoints.count == 5)
            for p in nurbsPoints { #expect(abs(Double(p.0 * p.0 + p.1 * p.1) - 1) < 1e-5) }
            #expect(abs(nurbsPoints.first!.0 - 1) < 1e-6 && abs(nurbsPoints.last!.1 - 1) < 1e-6)
            call("gluDeleteNurbsRenderer", [n])
        }

        /// A bilinear patch over the unit square: filled whole, then with a
        /// clockwise square hole trimmed out (an outer loop around the
        /// domain first), its area what is left; a bad knot vector is an error.
        @Test func nurbsSurfaceTrimmed() {
            setUp()
            let n = nurbsTessellator(step: 4)
            call("gluNurbsCallback", [n, 100165, proc(nurbsPointProc, "npoint")])
            let knots = floats([0, 0, 1, 1])
            let ctl = floats([0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 1, 0])
            func surface(trim: Bool) -> Double {
                nurbsPoints = []
                gluLog = []
                call("gluBeginSurface", [n])
                call("gluNurbsSurface", [n, 4, knots, 4, knots, 6, 3, ctl, 2, 2, 0x0DB7 /* GL_MAP2_VERTEX_3 */])
                if trim {
                    call("gluBeginTrim", [n])
                    call("gluPwlCurve", [n, 5, floats([0, 0, 1, 0, 1, 1, 0, 1, 0, 0]), 2, 100210])
                    call("gluEndTrim", [n])
                    call("gluBeginTrim", [n])
                    call("gluPwlCurve", [n, 5, floats([0.3, 0.3, 0.3, 0.7, 0.7, 0.7, 0.7, 0.3, 0.3, 0.3]), 2, 100210])
                    call("gluEndTrim", [n])
                }
                call("gluEndSurface", [n])
                // triangles from the logged primitives and the points in order
                var total = 0.0, k = 0, mode: UInt32 = 0, vs: [(Float, Float)] = []
                func flush() {
                    var tris: [[(Float, Float)]] = []
                    if mode == 4 { for i in stride(from: 0, to: vs.count - 2, by: 3) { tris.append([vs[i], vs[i + 1], vs[i + 2]]) } }
                    if mode == 5 && vs.count >= 3 { for i in 0..<(vs.count - 2) { tris.append([vs[i], vs[i + 1], vs[i + 2]]) } }
                    for t in tris {
                        total += abs(Double((t[1].0 - t[0].0) * (t[2].1 - t[0].1) - (t[2].0 - t[0].0) * (t[1].1 - t[0].1))) / 2
                    }
                    vs = []
                }
                for (kind, a) in gluLog {
                    if kind == "begin" { mode = a[0]; vs = [] }
                    if kind == "vtx" { vs.append(nurbsPoints[k]); k += 1 }
                    if kind == "end" { flush() }
                }
                return total
            }
            #expect(abs(surface(trim: false) - 1) < 1e-5)
            #expect(abs(surface(trim: true) - 0.84) < 1e-5)
            #expect(errors().isEmpty)
            call("gluNurbsSurface", [n, 4, floats([1, 0, 0, 1]), 4, knots, 6, 3, ctl, 2, 2, 0x0DB7])
            #expect(errors() == [100254]) // decreasing knot sequence
            gluLog = []
            call("gluEndSurface", [n])
            #expect(errors() == [100263]) // gluBeginSurface() must precede gluEndSurface()
            call("gluDeleteNurbsRenderer", [n])
        }

        /// A NURBS renderer draws into the current context: a red square
        /// over the whole view, straight and through a display list.
        @Test func nurbsRendererDraws() {
            setUp()
            let attrs = tb_NewPtr(20, false, true)
            for (i, v) in [UInt32(4), 5, 0].enumerated() { wr32(attrs + UInt32(4 * i), v) } // AGL_RGBA, AGL_DOUBLEBUFFER
            let pix = call("aglChoosePixelFormat", [0, 0, attrs])
            let ctx = call("aglCreateContext", [pix, 0])
            #expect(ctx != 0)
            call("aglSetCurrentContext", [ctx])
            let mem = tb_NewPtr(8 * 8 * 4, false, true)
            #expect(call("aglSetOffScreen", [ctx, 8, 8, 32, mem]) == 1)
            let n = call("gluNewNurbsRenderer")
            let knots = floats([0, 0, 1, 1])
            let ctl = floats([-1, -1, 0, -1, 1, 0, 1, -1, 0, 1, 1, 0])
            func draw() {
                call("gluBeginSurface", [n])
                call("gluNurbsSurface", [n, 4, knots, 4, knots, 6, 3, ctl, 2, 2, 0x0DB7])
                call("gluEndSurface", [n])
            }
            func red() -> Bool {
                let px = tb_NewPtr(4, false, true)
                call("glReadPixels", [4, 4, 1, 1, 0x1908, 0x1401, px])
                return rd8(px) == 255 && rd8(px + 1) == 0
            }
            call("glClearColor", fp: [0, 0, 0, 1])
            call("glClear", [0x4000])
            call("glColor3f", fp: [1, 0, 0])
            draw()
            #expect(red())
            let list = call("glGenLists", [1])
            call("glNewList", [list, 0x1300 /* GL_COMPILE */])
            draw()
            call("glEndList")
            call("glClear", [0x4000])
            #expect(!red())
            call("glCallList", [list])
            #expect(red())
            #expect(call("glGetError") == 0)
            call("gluDeleteNurbsRenderer", [n])
            call("aglSetCurrentContext", [0])
            call("aglDestroyContext", [ctx])
        }
    }
}



nonisolated(unsafe) private var nurbsPoints: [(Float, Float)] = []
private let nurbsPointProc: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    let p = argWord(c!, 0)
    nurbsPoints.append((getFloat(p), getFloat(p + 4)))
    gluLog.append(("vtx", []))
    c!.pointee.pc = c!.pointee.lr
}
