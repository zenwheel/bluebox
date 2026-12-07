import CCore
import CPUPPC
import Testing
import Toolbox

extension BlueBox.OpenGL {
    static let GL_COLOR_LOGIC_OP: UInt32 = 0x0BF2, GL_INDEX_LOGIC_OP: UInt32 = 0x0BF1, GL_CLEAR: UInt32 = 0x1500

    /// OpenGL's sixteen logical operations (GL_CLEAR 0x1500 ... GL_SET
    /// 0x150F) on a source and destination value, as the specification's
    /// table has them.
    static func logicOp(_ op: UInt32, _ s: UInt8, _ d: UInt8) -> UInt8 {
        switch op - GL_CLEAR {
        case 0: return 0
        case 1: return s & d
        case 2: return s & ~d
        case 3: return s
        case 4: return ~s & d
        case 5: return d
        case 6: return s ^ d
        case 7: return s | d
        case 8: return ~(s | d)
        case 9: return ~(s ^ d)
        case 10: return ~d
        case 11: return s | ~d
        case 12: return ~s
        case 13: return ~s | d
        case 14: return ~(s & d)
        default: return 0xFF
        }
    }

    func fullQuad() {
        gl("glBegin", [Self.GL_QUADS])
        for (x, y) in [(-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)] { gl("glVertex2f", fp: [x, y]) }
        gl("glEnd")
    }

    /// The two ways the colour buffer is read: framebuffer fetch (the
    /// default where the GPU has it) and a copy made before the draws (as
    /// on GPUs without it).  Each test runs both and puts fetch back.
    static let readWays = [true, false]

    /// Each logical operation in RGBA mode, the fragment against what the
    /// colour buffer has, every component: blending is left out while one
    /// is on, the colour mask still holds, glClear is not one's, pixel
    /// rectangles are, and GL_LOGIC_OP as the blend equation is one too.
    @Test(arguments: readWays) func colourLogicOps(fetch: Bool) {
        launchTestApp()
        _ = initToolbox()
        r3dh_gl_set_fetch(fetch)
        defer { r3dh_gl_set_fetch(true) }
        let (ctx, _) = offscreen([4], 8, 8)
        let dst: [UInt8] = [0x5A, 0xC3, 0x0F, 0xF0], src: [UInt8] = [0x33, 0x99, 0xF0, 0xAA]
        func clear() {
            gl("glDisable", [Self.GL_COLOR_LOGIC_OP])
            gl("glClearColor", fp: dst.map { Double($0) / 255 })
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        }
        func source() { gl("glColor4ub", src.map { UInt32($0) }) }
        // blending on: the logical operation wins
        gl("glEnable", [0x0BE2 /* GL_BLEND */])
        gl("glBlendFunc", [1, 1]) // ONE, ONE
        for op in Self.GL_CLEAR...(Self.GL_CLEAR + 15) {
            clear()
            gl("glEnable", [Self.GL_COLOR_LOGIC_OP])
            gl("glLogicOp", [op])
            source()
            fullQuad()
            let want = zip(src, dst).map { Self.logicOp(op, $0, $1) }
            #expect(readRGBA(3, 3) == want, "op \(String(op, radix: 16))")
        }
        #expect(integer(0x0BF0 /* GL_LOGIC_OP_MODE */) == Self.GL_CLEAR + 15)
        gl("glDisable", [0x0BE2])

        // the colour mask: green kept
        clear()
        gl("glEnable", [Self.GL_COLOR_LOGIC_OP])
        gl("glLogicOp", [0x1506 /* GL_XOR */])
        gl("glColorMask", [1, 0, 1, 1])
        source()
        fullQuad()
        let masked: [UInt8] = [0x5A ^ 0x33, 0xC3, 0x0F ^ 0xF0, 0xF0 ^ 0xAA]
        #expect(readRGBA(3, 3) == masked)
        gl("glColorMask", [1, 1, 1, 1])
        // glClear writes its colour as it is
        gl("glClearColor", fp: src.map { Double($0) / 255 })
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        #expect(readRGBA(3, 3) == src)
        // a pixel rectangle is fragments too
        gl("glRasterPos2f", fp: [-1, -1])
        gl("glDrawPixels", [1, 1, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, bytes([0xFF, 0x0F, 0x00, 0x01])])
        let xored: [UInt8] = [0x33 ^ 0xFF, 0x99 ^ 0x0F, 0xF0, 0xAA ^ 0x01]
        #expect(readRGBA(0, 0) == xored)
        #expect(readRGBA(1, 0) == src)
        gl("glDisable", [Self.GL_COLOR_LOGIC_OP])

        // GL_LOGIC_OP as the blend equation (EXT_blend_logic_op): with
        // blending on, the logical operation
        clear()
        gl("glLogicOp", [0x150A /* GL_INVERT */])
        gl("glBlendEquation", [0x0BF1 /* GL_LOGIC_OP */])
        gl("glEnable", [0x0BE2])
        source()
        fullQuad()
        #expect(readRGBA(3, 3) == dst.map { ~$0 })
        gl("glDisable", [0x0BE2])
        gl("glBlendEquation", [0x8006 /* GL_FUNC_ADD */])
        #expect(gl("glGetError") == 0)
        gl("glLogicOp", [0x1510])
        #expect(gl("glGetError") == 0x0500) // GL_INVALID_ENUM
        gl("aglSetCurrentContext", [0])
        gl("aglDestroyContext", [ctx])
    }

    /// Colour index mode: GL_INDEX_LOGIC_OP's operations on the indexes,
    /// and the index writemask's bits (drawn and cleared).
    @Test(arguments: readWays) func indexLogicOps(fetch: Bool) {
        launchTestApp()
        _ = initToolbox()
        r3dh_gl_set_fetch(fetch)
        defer { r3dh_gl_set_fetch(true) }
        let w = tb_NewCWindow(0, rect(100, 100, 116, 116), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
        tb_SetPort(w)
        let pix = gl("aglChoosePixelFormat", [0, 0, words([2, 8, 0])]) // AGL_BUFFER_SIZE 8
        let ctx = gl("aglCreateContext", [pix, 0])
        gl("aglDestroyPixelFormat", [pix])
        #expect(gl("aglSetCurrentContext", [ctx]) == 1)
        #expect(gl("aglSetDrawable", [ctx, w]) == 1)
        let p = tb_NewPtr(8, false, true)
        func index() -> UInt8 {
            gl("glReadPixels", [4, 4, 1, 1, Self.GL_COLOR_INDEX, Self.GL_UNSIGNED_BYTE, p])
            return rd8(p)
        }
        let d: UInt8 = 0xA6, s: UInt8 = 0x3C
        for op in Self.GL_CLEAR...(Self.GL_CLEAR + 15) {
            gl("glDisable", [Self.GL_INDEX_LOGIC_OP])
            gl("glClearIndex", fp: [Double(d)])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            gl("glEnable", [Self.GL_INDEX_LOGIC_OP])
            gl("glLogicOp", [op])
            gl("glIndexi", [UInt32(s)])
            fullQuad()
            #expect(index() == Self.logicOp(op, s, d), "op \(String(op, radix: 16))")
        }
        // GL_COLOR_LOGIC_OP is RGBA mode's: no effect here
        gl("glDisable", [Self.GL_INDEX_LOGIC_OP])
        gl("glEnable", [Self.GL_COLOR_LOGIC_OP])
        gl("glLogicOp", [0x1506 /* GL_XOR */])
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        fullQuad()
        #expect(index() == s)
        gl("glDisable", [Self.GL_COLOR_LOGIC_OP])

        // the writemask: only its bits of the index written
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        gl("glIndexMask", [0x0F])
        gl("glIndexi", [0xF5])
        fullQuad()
        let drawn: UInt8 = (d & 0xF0) | 0x05
        #expect(index() == drawn)
        gl("glClearIndex", fp: [0x0A])
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        let cleared: UInt8 = (d & 0xF0) | 0x0A
        #expect(index() == cleared)
        gl("glIndexMask", [0xFF])
        #expect(gl("glGetError") == 0)
        gl("aglSetCurrentContext", [0])
        gl("aglDestroyContext", [ctx])
        tb_DisposeWindow(w)
    }

    /// A primitive reads what the ones before it drew, in its own draw
    /// too: the same quad XORed twice in one glBegin leaves the buffer as
    /// it was, three times XORs it once; so do points and lines, and a
    /// draw after a plain one reads what that drew.  (Read from a copy,
    /// the copy is made again before each overlapping primitive.)
    @Test(arguments: readWays) func overlappingPrimitives(fetch: Bool) {
        launchTestApp()
        _ = initToolbox()
        r3dh_gl_set_fetch(fetch)
        defer { r3dh_gl_set_fetch(true) }
        let (ctx, _) = offscreen([4], 8, 8)
        let dst: [UInt8] = [0x5A, 0xC3, 0x0F, 0xF0], src: [UInt8] = [0x33, 0x99, 0xF0, 0xAA]
        let xored = zip(src, dst).map { $0 ^ $1 }
        func clear() {
            gl("glDisable", [Self.GL_COLOR_LOGIC_OP])
            gl("glClearColor", fp: dst.map { Double($0) / 255 })
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            gl("glEnable", [Self.GL_COLOR_LOGIC_OP])
            gl("glLogicOp", [0x1506 /* GL_XOR */])
            gl("glColor4ub", src.map { UInt32($0) })
        }
        func quads(_ n: Int) {
            gl("glBegin", [Self.GL_QUADS])
            for _ in 0..<n {
                for (x, y) in [(-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)] { gl("glVertex2f", fp: [x, y]) }
            }
            gl("glEnd")
        }
        clear()
        quads(2)
        #expect(readRGBA(3, 3) == dst)
        #expect(readRGBA(0, 7) == dst)
        clear()
        quads(3)
        #expect(readRGBA(3, 3) == xored)
        // points: the pixel at (2, 5) twice, (6, 1) once
        clear()
        gl("glBegin", [0 /* GL_POINTS */])
        for (x, y) in [(2.5, 5.5), (6.5, 1.5), (2.5, 5.5)] { gl("glVertex2f", fp: [x / 4 - 1, y / 4 - 1]) }
        gl("glEnd")
        #expect(readRGBA(2, 5) == dst)
        #expect(readRGBA(6, 1) == xored)
        #expect(readRGBA(4, 4) == dst)
        // lines: a row drawn twice, then once more over half of it
        clear()
        gl("glBegin", [1 /* GL_LINES */])
        for (x0, x1) in [(0.0, 8.0), (0.0, 8.0), (0.0, 4.0)] {
            gl("glVertex2f", fp: [x0 / 4 - 1, 3.5 / 4 - 1])
            gl("glVertex2f", fp: [x1 / 4 - 1, 3.5 / 4 - 1])
        }
        gl("glEnd")
        #expect(readRGBA(2, 3) == xored)
        #expect(readRGBA(6, 3) == dst)
        // a plain draw between two: the second reads what it drew
        clear()
        quads(1)
        gl("glDisable", [Self.GL_COLOR_LOGIC_OP])
        gl("glColor4ub", [0, 0, 0, 0])
        gl("glBegin", [Self.GL_QUADS])
        for (x, y) in [(-1.0, -1.0), (0.0, -1.0), (0.0, 0.0), (-1.0, 0.0)] { gl("glVertex2f", fp: [x, y]) }
        gl("glEnd")
        gl("glEnable", [Self.GL_COLOR_LOGIC_OP])
        gl("glColor4ub", src.map { UInt32($0) })
        quads(1)
        #expect(readRGBA(1, 1) == src)
        #expect(readRGBA(6, 6) == dst)
        gl("glDisable", [Self.GL_COLOR_LOGIC_OP])
        #expect(gl("glGetError") == 0)
        gl("aglSetCurrentContext", [0])
        gl("aglDestroyContext", [ctx])
    }
}
