import CCore
import CPUPPC
import Testing
import Toolbox

extension BlueBox.OpenGL {
    static let GL_ACCUM: UInt32 = 0x0100, GL_LOAD: UInt32 = 0x0101, GL_RETURN: UInt32 = 0x0102
    static let GL_ACCUM_BUFFER_BIT: UInt32 = 0x0200, GL_COLOR_INDEX: UInt32 = 0x1900
    static let GL_COLOR_TABLE: UInt32 = 0x80D0, GL_CONVOLUTION_2D: UInt32 = 0x8011, GL_SEPARABLE_2D: UInt32 = 0x8012
    static let GL_HISTOGRAM: UInt32 = 0x8024, GL_MINMAX: UInt32 = 0x802E, GL_LUMINANCE: UInt32 = 0x1909
    static let GL_UNSIGNED_INT: UInt32 = 0x1405, GL_COMPILE: UInt32 = 0x1300

    /// A context with the pixel format's attributes `attrs` (AGL_NONE
    /// added), drawing into `w` by `h` of memory; the memory.
    func offscreen(_ attrs: [UInt32], _ w: UInt32 = 8, _ h: UInt32 = 8) -> (ctx: UInt32, mem: UInt32) {
        let pix = gl("aglChoosePixelFormat", [0, 0, words(attrs + [0])])
        #expect(pix != 0)
        let ctx = gl("aglCreateContext", [pix, 0])
        #expect(ctx != 0)
        gl("aglDestroyPixelFormat", [pix])
        #expect(gl("aglSetCurrentContext", [ctx]) == 1)
        let mem = tb_NewPtr(Int32(w * h * 4), false, true)
        #expect(gl("aglSetOffScreen", [ctx, w, h, w * 4, mem]) == 1)
        return (ctx, mem)
    }

    func integer(_ pname: UInt32) -> UInt32 {
        let v = tb_NewPtr(64, false, true)
        gl("glGetIntegerv", [pname, v])
        return rd32(v)
    }

    /// The colour buffer's pixel at (x, y) as bytes R, G, B, A.
    func readRGBA(_ x: UInt32, _ y: UInt32) -> [UInt8] {
        let p = tb_NewPtr(16, false, true)
        gl("glReadPixels", [x, y, 1, 1, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, p])
        return (0..<4).map { rd8(p + UInt32($0)) }
    }

    func bytes(_ values: [UInt8]) -> UInt32 {
        let p = tb_NewPtr(Int32(values.count + 4), false, true)
        for (i, v) in values.enumerated() { wr8(p + UInt32(i), v) }
        return p
    }

    func near(_ a: [UInt8], _ b: [UInt8], _ slack: Int = 2) -> Bool {
        a.count == b.count && zip(a, b).allSatisfy { abs(Int($0) - Int($1)) <= slack }
    }

    /// An accumulation buffer, which the Metal frame lacks, kept by Blue
    /// Box: asked for by the pixel format, half of one frame and half of
    /// another made one.  Without one, glAccum is an error.
    @Test func accumulationBuffer() {
        launchTestApp()
        _ = initToolbox()
        // AGL_RGBA, AGL_ACCUM_RED_SIZE ... ALPHA 16
        let (ctx, _) = offscreen([4, 14, 16, 15, 16, 16, 16, 17, 16])
        let v = tb_NewPtr(4, false, true)
        let pix = gl("aglChoosePixelFormat", [0, 0, words([4, 14, 16, 0])])
        #expect(gl("aglDescribePixelFormat", [pix, 14, v]) == 1 && rd32(v) == 16)
        gl("aglDestroyPixelFormat", [pix])
        #expect(integer(0x0D58 /* GL_ACCUM_RED_BITS */) == 16)

        gl("glClearAccum", fp: [0, 0, 0, 0])
        gl("glClear", [Self.GL_ACCUM_BUFFER_BIT])
        gl("glClearColor", fp: [1, 0, 0, 1])
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        gl("glAccum", [Self.GL_LOAD], fp: [0.5])
        gl("glClearColor", fp: [0, 0, 1, 1])
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        gl("glAccum", [Self.GL_ACCUM], fp: [0.5])
        #expect(readRGBA(3, 3) == [0, 0, 255, 255]) // the buffer, not the frame, so far
        gl("glAccum", [Self.GL_RETURN], fp: [1])
        #expect(near(readRGBA(3, 3), [128, 0, 128, 255]))
        // GL_MULT and GL_ADD on the buffer, then back, the colour mask kept
        gl("glAccum", [0x0103 /* GL_MULT */], fp: [0.5])
        gl("glAccum", [0x0104 /* GL_ADD */], fp: [0.25])
        gl("glColorMask", [1, 0, 1, 1])
        gl("glClearColor", fp: [0, 1, 0, 1])
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        gl("glAccum", [Self.GL_RETURN], fp: [1])
        // (0.5, 0, 0.5, 1) halved, a quarter added: red, blue and alpha back;
        // green masked (neither the clear nor the return wrote it)
        #expect(near(readRGBA(3, 3), [128, 0, 128, 191]))
        gl("glColorMask", [1, 1, 1, 1])
        #expect(gl("glGetError") == 0)
        gl("aglSetCurrentContext", [0])
        gl("aglDestroyContext", [ctx])

        // none asked for
        let (plain, _) = offscreen([4])
        #expect(integer(0x0D58) == 0)
        gl("glAccum", [Self.GL_LOAD], fp: [1])
        #expect(gl("glGetError") == 0x0502) // GL_INVALID_OPERATION
        gl("aglSetCurrentContext", [0])
        gl("aglDestroyContext", [plain])
    }

    /// Colour index mode: a pixel format of an 8-bit buffer with no
    /// AGL_RGBA.  The frame keeps indexes (cleared, drawn, lit by the
    /// material's indexes, read back as GL_COLOR_INDEX), shown through the
    /// screen's colour table.
    @Test func colourIndexMode() {
        launchTestApp()
        _ = initToolbox()
        let pix = gl("aglChoosePixelFormat", [0, 0, words([2, 8, 0])]) // AGL_BUFFER_SIZE 8
        let v = tb_NewPtr(4, false, true)
        #expect(gl("aglDescribePixelFormat", [pix, 4 /* AGL_RGBA */, v]) == 1 && rd32(v) == 0)
        #expect(gl("aglDescribePixelFormat", [pix, 2, v]) == 1 && rd32(v) == 8)
        gl("aglDestroyPixelFormat", [pix])

        let w = tb_NewCWindow(0, rect(100, 100, 132, 132), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
        tb_SetPort(w)
        let p2 = gl("aglChoosePixelFormat", [0, 0, words([2, 8, 0])])
        let ctx = gl("aglCreateContext", [p2, 0])
        gl("aglDestroyPixelFormat", [p2])
        #expect(gl("aglSetCurrentContext", [ctx]) == 1)
        #expect(gl("aglSetDrawable", [ctx, w]) == 1)
        #expect(integer(0x0C30 /* GL_INDEX_MODE */) == 1)
        #expect(integer(0x0C31 /* GL_RGBA_MODE */) == 0)
        #expect(integer(0x0D51 /* GL_INDEX_BITS */) == 8)

        gl("glClearIndex", fp: [5])
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        gl("glIndexi", [200])
        gl("glBegin", [Self.GL_QUADS])
        for (x, y) in [(-1.0, -1.0), (0.0, -1.0), (0.0, 1.0), (-1.0, 1.0)] { gl("glVertex2f", fp: [x, y]) }
        gl("glEnd")
        let p = tb_NewPtr(8, false, true)
        gl("glReadPixels", [4, 4, 1, 1, Self.GL_COLOR_INDEX, Self.GL_UNSIGNED_BYTE, p])
        gl("glReadPixels", [28, 4, 1, 1, Self.GL_COLOR_INDEX, Self.GL_UNSIGNED_BYTE, p + 1])
        #expect(rd8(p) == 200 && rd8(p + 1) == 5)

        // Lit: the material's ambient, diffuse and specular indexes; a light
        // straight on mixes towards the diffuse one.
        gl("glMaterialfv", [0x0404 /* GL_FRONT */, 0x1603 /* GL_COLOR_INDEXES */, floats([10, 100, 250])])
        gl("glEnable", [0x0B50 /* GL_LIGHTING */])
        gl("glEnable", [0x4000 /* GL_LIGHT0 */])
        gl("glLightfv", [0x4000, 0x1203 /* GL_POSITION */, floats([0, 0, 1, 0])])
        gl("glLightfv", [0x4000, 0x1202 /* GL_SPECULAR */, floats([0, 0, 0, 1])])
        gl("glNormal3f", fp: [0, 0, 1])
        gl("glBegin", [Self.GL_QUADS])
        for (x, y) in [(0.0, -1.0), (1.0, -1.0), (1.0, 1.0), (0.0, 1.0)] { gl("glVertex2f", fp: [x, y]) }
        gl("glEnd")
        gl("glReadPixels", [28, 4, 1, 1, Self.GL_COLOR_INDEX, Self.GL_UNSIGNED_BYTE, p])
        #expect(rd8(p) == 100) // am + 1 * (dm - am): the light's diffuse luminance is 1
        #expect(gl("glGetError") == 0)

        // Shown: the indexes' colours from the standard colour table.
        #expect(gl("aglSwapBuffers", [ctx]) == 0)
        tb_SetPort(w)
        let ct = tb_GetCTable(8)
        func entry(_ i: UInt32) -> (UInt16, UInt16, UInt16) {
            let e = rd32(ct) + 8 + 8 * i
            return (rd16(e + 2) & 0xFF00 | rd16(e + 2) >> 8, rd16(e + 4) & 0xFF00 | rd16(e + 4) >> 8,
                    rd16(e + 6) & 0xFF00 | rd16(e + 6) >> 8)
        }
        #expect(pixel(4, 27) == entry(200))
        #expect(pixel(28, 27) == entry(100))
        gl("aglSetCurrentContext", [0])
        gl("aglDestroyContext", [ctx])
        tb_DisposeWindow(w)
    }

    /// The imaging subset: Apple's OpenGLLibrary 1.2.1 exports it, and the
    /// pixel transfer goes through its colour table, convolution, colour
    /// matrix, histogram and minmax.
    @Test func imagingSubset() {
        launchTestApp()
        _ = initToolbox()
        for name in ["glColorTable", "glColorSubTable", "glColorTableParameterfv", "glColorTableParameteriv",
                     "glCopyColorTable", "glCopyColorSubTable", "glGetColorTable", "glGetColorTableParameterfv",
                     "glGetColorTableParameteriv", "glConvolutionFilter1D", "glConvolutionFilter2D",
                     "glConvolutionParameterf", "glConvolutionParameterfv", "glConvolutionParameteri",
                     "glConvolutionParameteriv", "glCopyConvolutionFilter1D", "glCopyConvolutionFilter2D",
                     "glGetConvolutionFilter", "glGetConvolutionParameterfv", "glGetConvolutionParameteriv",
                     "glGetSeparableFilter", "glSeparableFilter2D", "glGetHistogram", "glGetHistogramParameterfv",
                     "glGetHistogramParameteriv", "glGetMinmax", "glGetMinmaxParameterfv", "glGetMinmaxParameteriv",
                     "glHistogram", "glMinmax", "glResetHistogram", "glResetMinmax"] {
            #expect(cfm_export_fn(name) != nil, "\(name)")
        }
        let (ctx, _) = offscreen([4], 8, 8)
        gl("glClearColor", fp: [0, 0, 0, 1])
        gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
        gl("glPixelStorei", [0x0CF5 /* GL_UNPACK_ALIGNMENT */, 1])
        gl("glRasterPos2f", fp: [-1, -1])

        // A colour table that inverts.
        let table = bytes((0..<256).flatMap { i -> [UInt8] in let v = UInt8(255 - i); return [v, v, v] })
        gl("glColorTable", [Self.GL_COLOR_TABLE, Self.GL_RGB, 256, Self.GL_RGB, Self.GL_UNSIGNED_BYTE, table])
        let v = tb_NewPtr(16, false, true)
        gl("glGetColorTableParameteriv", [Self.GL_COLOR_TABLE, 0x80D9 /* WIDTH */, v])
        #expect(rd32(v) == 256)
        gl("glEnable", [Self.GL_COLOR_TABLE])
        gl("glDrawPixels", [1, 1, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, bytes([51, 102, 153, 255])])
        gl("glDisable", [Self.GL_COLOR_TABLE])
        #expect(near(readRGBA(0, 0), [204, 153, 102, 255]))

        // A 3×3 box filter over a 3×3 image with one bright pixel: REDUCE
        // leaves one pixel, a ninth of it.
        gl("glConvolutionFilter2D", [Self.GL_CONVOLUTION_2D, Self.GL_LUMINANCE, 3, 3, Self.GL_LUMINANCE, Self.GL_FLOAT,
                                     floats(Array(repeating: 1.0 / 9, count: 9))])
        gl("glEnable", [Self.GL_CONVOLUTION_2D])
        var img = [UInt8](repeating: 0, count: 9 * 4)
        img[4 * 4] = 225
        for i in 0..<9 { img[i * 4 + 3] = 255 }
        gl("glRasterPos2f", fp: [-0.5, -0.5]) // pixel (2, 2)
        gl("glDrawPixels", [3, 3, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, bytes(img)])
        gl("glDisable", [Self.GL_CONVOLUTION_2D])
        #expect(near(readRGBA(2, 2), [25, 0, 0, 255]))
        #expect(readRGBA(3, 2) == [0, 0, 0, 255]) // nothing past the one pixel
        let wh = tb_NewPtr(8, false, true)
        gl("glGetConvolutionParameteriv", [Self.GL_CONVOLUTION_2D, 0x8018 /* WIDTH */, wh])
        #expect(rd32(wh) == 3)

        // The histogram and minmax of what is drawn, the histogram keeping
        // it (sink): nothing drawn.
        gl("glHistogram", [Self.GL_HISTOGRAM, 4, Self.GL_LUMINANCE, 1])
        gl("glMinmax", [Self.GL_MINMAX, Self.GL_RGB, 0])
        gl("glEnable", [Self.GL_HISTOGRAM])
        gl("glEnable", [Self.GL_MINMAX])
        gl("glRasterPos2f", fp: [0.5, 0.5]) // pixel (6, 6)
        gl("glDrawPixels", [2, 1, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, bytes([0, 0, 0, 255, 255, 128, 0, 255])])
        gl("glDisable", [Self.GL_HISTOGRAM])
        gl("glDisable", [Self.GL_MINMAX])
        #expect(readRGBA(6, 6) == [0, 0, 0, 255] && readRGBA(7, 6) == [0, 0, 0, 255])
        let counts = tb_NewPtr(16, false, true)
        gl("glGetHistogram", [Self.GL_HISTOGRAM, 1, Self.GL_LUMINANCE, Self.GL_UNSIGNED_INT, counts])
        #expect((0..<4).map { rd32(counts + UInt32(4 * $0)) } == [1, 0, 0, 1]) // red 0 and 1
        let mm = tb_NewPtr(8, false, true)
        gl("glGetMinmax", [Self.GL_MINMAX, 1, Self.GL_RGB, Self.GL_UNSIGNED_BYTE, mm])
        #expect((0..<6).map { rd8(mm + UInt32($0)) } == [0, 0, 0, 255, 128, 0])

        // The colour matrix: red and blue swapped.
        gl("glMatrixMode", [0x80B1 /* GL_COLOR_MATRIX */])
        gl("glLoadMatrixf", [floats([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1])])
        gl("glRasterPos2f", fp: [-1, 0.5]) // pixel (0, 6)
        gl("glDrawPixels", [1, 1, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, bytes([255, 0, 0, 255])])
        gl("glLoadIdentity")
        gl("glMatrixMode", [0x1700 /* GL_MODELVIEW */])
        #expect(readRGBA(0, 6) == [0, 0, 255, 255])

        // Compiled into a display list: the table, a separable filter.
        gl("glNewList", [1, Self.GL_COMPILE])
        gl("glColorTable", [Self.GL_COLOR_TABLE, Self.GL_RGB, 2, Self.GL_RGB, Self.GL_UNSIGNED_BYTE,
                            bytes([10, 20, 30, 40, 50, 60])])
        gl("glSeparableFilter2D", [Self.GL_SEPARABLE_2D, Self.GL_LUMINANCE, 2, 2, Self.GL_LUMINANCE, Self.GL_FLOAT,
                                   floats([1, 2]), floats([3, 4])])
        gl("glEndList")
        gl("glCallList", [1])
        gl("glGetColorTableParameteriv", [Self.GL_COLOR_TABLE, 0x80D9, v])
        #expect(rd32(v) == 2)
        let row = tb_NewPtr(16, false, true), col = tb_NewPtr(16, false, true)
        gl("glGetSeparableFilter", [Self.GL_SEPARABLE_2D, Self.GL_LUMINANCE, Self.GL_FLOAT, row, col, 0])
        func f(_ a: UInt32) -> Float { Float(bitPattern: rd32(a)) }
        #expect([f(row), f(row + 4), f(col), f(col + 4)] == [1, 2, 3, 4])
        #expect(gl("glGetError") == 0)
        gl("aglSetCurrentContext", [0])
        gl("aglDestroyContext", [ctx])
    }

    /// aglSetFullScreen's resolution: the Mac's screen takes it (the host's
    /// display is never changed) and is put back when the context leaves
    /// the screen; a size the screen can't be keeps it, the frame scaled.
    @Test func fullScreenSetsTheScreensResolution() {
        launchTestApp()
        _ = initToolbox()
        var w0: Int32 = 0, h0: Int32 = 0
        machine_screen_size(&w0, &h0)
        let ctx = context()
        #expect(gl("aglSetFullScreen", [ctx, 640, 480, 0, 0]) == 1)
        var w: Int32 = 0, h: Int32 = 0
        machine_screen_size(&w, &h)
        #expect(w == 640 && h == 480)
        let vp = tb_NewPtr(16, false, true)
        gl("glGetIntegerv", [0x0BA2 /* GL_VIEWPORT */, vp])
        #expect(rd32(vp + 8) == 640 && rd32(vp + 12) == 480)
        // Another size while full screen.
        #expect(gl("aglSetFullScreen", [ctx, 800, 600, 0, 0]) == 1)
        machine_screen_size(&w, &h)
        #expect(w == 800 && h == 600)
        // Back as it was when the context leaves the screen.
        #expect(gl("aglSetDrawable", [ctx, 0]) == 1)
        machine_screen_size(&w, &h)
        #expect(w == w0 && h == h0)
        // Too small for a Mac's screen: kept, the frame scaled.
        #expect(gl("aglSetFullScreen", [ctx, 400, 300, 0, 0]) == 1)
        machine_screen_size(&w, &h)
        #expect(w == w0 && h == h0)
        gl("aglSetCurrentContext", [0])
        gl("aglDestroyContext", [ctx])
    }
}
