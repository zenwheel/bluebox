import CCore
import CPUPPC
import Testing
import Toolbox

extension BlueBox {
    /// Blue Box's own OpenGL 1.2 (bbgl.c, on the Metal renderer, no
    /// OpenGL.framework), through OpenGLLibrary's exports as a program
    /// calls them: the fixed-function pipeline's pieces one by one, each
    /// read back with glReadPixels from a 32 x 32 offscreen context with
    /// depth and stencil buffers.
    @Suite struct OpenGLOnMetal {
        let G = OpenGL()
        static let W: UInt32 = 32

        // OpenGL's numbers used here
        static let COLOR: UInt32 = 0x4000, DEPTH: UInt32 = 0x0100, STENCIL: UInt32 = 0x0400
        static let TRIANGLES: UInt32 = 4, QUADS: UInt32 = 7, POLYGON: UInt32 = 9, LINES: UInt32 = 1
        static let DEPTH_TEST: UInt32 = 0x0B71, BLEND: UInt32 = 0x0BE2, CULL_FACE: UInt32 = 0x0B44
        static let STENCIL_TEST: UInt32 = 0x0B90, SCISSOR_TEST: UInt32 = 0x0C11, TEXTURE_2D: UInt32 = 0x0DE1
        static let LIGHTING: UInt32 = 0x0B50, LIGHT0: UInt32 = 0x4000, FOG: UInt32 = 0x0B60
        static let RGBA: UInt32 = 0x1908, UBYTE: UInt32 = 0x1401, FLOAT: UInt32 = 0x1406

        /// A context drawing into 32 x 32 pixels of memory; the memory.
        func context() -> (UInt32, UInt32) {
            launchTestApp()
            _ = initToolbox()
            // AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE 16, AGL_STENCIL_SIZE 8, AGL_NONE
            let pix = G.gl("aglChoosePixelFormat", [0, 0, G.words([4, 5, 12, 16, 13, 8, 0])])
            #expect(pix != 0)
            let ctx = G.gl("aglCreateContext", [pix, 0])
            #expect(ctx != 0)
            #expect(G.gl("aglSetCurrentContext", [ctx]) == 1)
            let mem = tb_NewPtr(Int32(Self.W * Self.W * 4), true, true)
            #expect(G.gl("aglSetOffScreen", [ctx, Self.W, Self.W, Self.W * 4, mem]) == 1)
            G.gl("glClearColor", fp: [0, 0, 0, 1])
            G.gl("glClear", [Self.COLOR | Self.DEPTH | Self.STENCIL])
            return (ctx, mem)
        }

        func done(_ ctx: UInt32) {
            #expect(G.gl("glGetError") == 0)
            G.gl("aglSetCurrentContext", [0])
            G.gl("aglDestroyContext", [ctx])
        }

        /// The pixel at (x, y) from the bottom left, R G B A.
        func px(_ x: UInt32, _ y: UInt32) -> [Int] {
            let p = tb_NewPtr(4, false, true)
            defer { tb_DisposePtr(p) }
            G.gl("glReadPixels", [x, y, 1, 1, Self.RGBA, Self.UBYTE, p])
            return (0..<4).map { Int(rd8(p + UInt32($0))) }
        }

        /// Doubles in guest memory, big-endian.
        func doubles(_ v: [Double]) -> UInt32 {
            G.words(v.flatMap { [UInt32($0.bitPattern >> 32), UInt32($0.bitPattern & 0xFFFF_FFFF)] })
        }

        func near(_ a: [Int], _ b: [Int], _ tol: Int = 3) -> Bool { zip(a, b).allSatisfy { abs($0 - $1) <= tol } }

        func quad(_ x0: Double, _ y0: Double, _ x1: Double, _ y1: Double, z: Double = 0) {
            G.gl("glBegin", [Self.QUADS])
            for (x, y) in [(x0, y0), (x1, y0), (x1, y1), (x0, y1)] { G.gl("glVertex3d", fp: [x, y, z]) }
            G.gl("glEnd")
        }

        func color(_ r: Double, _ g: Double, _ b: Double, _ a: Double = 1) { G.gl("glColor4d", fp: [r, g, b, a]) }

        @Test func depthTestAndFunctions() {
            let (ctx, _) = context()
            G.gl("glEnable", [Self.DEPTH_TEST])
            color(1, 0, 0)
            quad(-1, -1, 1, 1, z: -0.5) // near
            color(0, 1, 0)
            quad(-1, -1, 0, 1, z: 0.5)  // far, the left half
            #expect(near(px(4, 16), [255, 0, 0, 255]))
            G.gl("glDepthFunc", [0x0204 /* GREATER */])
            color(0, 0, 1)
            quad(-1, -1, 0, 1, z: 0.0)  // farther than the red: passes
            #expect(near(px(4, 16), [0, 0, 255, 255]))
            quad(0, -1, 1, 1, z: -0.9)  // nearer: fails
            #expect(near(px(28, 16), [255, 0, 0, 255]))
            G.gl("glDepthMask", [0])
            G.gl("glDepthFunc", [0x0207 /* ALWAYS */])
            color(1, 1, 0)
            quad(0, -1, 1, 1, z: 0.9)
            #expect(near(px(28, 16), [255, 255, 0, 255]))
            G.gl("glDepthMask", [1])
            // The depth buffer as glReadPixels reads it.
            let d = tb_NewPtr(4, false, true)
            G.gl("glReadPixels", [4, 16, 1, 1, 0x1902 /* DEPTH_COMPONENT */, Self.FLOAT, d])
            #expect(abs(Float(bitPattern: rd32(d)) - 0.5) < 0.01)
            done(ctx)
        }

        @Test func blendingAndAlphaTest() {
            let (ctx, _) = context()
            color(0, 0, 1)
            quad(-1, -1, 1, 1)
            G.gl("glEnable", [Self.BLEND])
            G.gl("glBlendFunc", [0x0302 /* SRC_ALPHA */, 0x0303 /* ONE_MINUS_SRC_ALPHA */])
            color(1, 0, 0, 0.5)
            quad(-1, -1, 0, 1)
            #expect(near(px(4, 16), [128, 0, 127, 191], 4)) // (alpha blended too: 0.25 + 0.5)
            G.gl("glDisable", [Self.BLEND])
            G.gl("glEnable", [0x0BC0 /* ALPHA_TEST */])
            G.gl("glAlphaFunc", [0x0204 /* GREATER */], fp: [0.6])
            color(0, 1, 0, 0.5) // fails the test
            quad(0, -1, 1, 1)
            #expect(near(px(28, 16), [0, 0, 255, 255]))
            G.gl("glDisable", [0x0BC0])
            done(ctx)
        }

        @Test func scissorColorMaskAndStencil() {
            let (ctx, _) = context()
            G.gl("glEnable", [Self.SCISSOR_TEST])
            G.gl("glScissor", [0, 0, 16, 32])
            G.gl("glClearColor", fp: [1, 0, 0, 1])
            G.gl("glClear", [Self.COLOR])
            G.gl("glDisable", [Self.SCISSOR_TEST])
            #expect(near(px(4, 4), [255, 0, 0, 255]) && near(px(28, 4), [0, 0, 0, 255]))
            G.gl("glColorMask", [0, 1, 0, 1])
            color(1, 1, 1)
            quad(-1, -1, 1, 1)
            G.gl("glColorMask", [1, 1, 1, 1])
            #expect(near(px(4, 4), [255, 255, 0, 255]) && near(px(28, 4), [0, 255, 0, 255]))
            // A stencil mask: the left half, then only there.
            G.gl("glEnable", [Self.STENCIL_TEST])
            G.gl("glStencilFunc", [0x0207 /* ALWAYS */, 1, 0xFF])
            G.gl("glStencilOp", [0x1E00, 0x1E00, 0x1E01 /* KEEP KEEP REPLACE */])
            G.gl("glColorMask", [0, 0, 0, 0])
            quad(-1, -1, 0, 1)
            G.gl("glColorMask", [1, 1, 1, 1])
            G.gl("glStencilFunc", [0x0202 /* EQUAL */, 1, 0xFF])
            G.gl("glStencilOp", [0x1E00, 0x1E00, 0x1E00])
            color(0, 0, 1)
            quad(-1, -1, 1, 1)
            G.gl("glDisable", [Self.STENCIL_TEST])
            #expect(near(px(4, 4), [0, 0, 255, 255]) && near(px(28, 4), [0, 255, 0, 255]))
            let s = tb_NewPtr(2, false, true)
            G.gl("glReadPixels", [4, 4, 2, 1, 0x1901 /* STENCIL_INDEX */, Self.UBYTE, s])
            #expect(rd8(s) == 1)
            done(ctx)
        }

        /// Counter-clockwise is the front, as OpenGL's default: culling the
        /// back keeps it, culling the front drops it.
        @Test func faceCullingAndWinding() {
            let (ctx, _) = context()
            G.gl("glEnable", [Self.CULL_FACE])
            color(1, 0, 0)
            quad(-1, -1, 1, 1) // counter-clockwise
            #expect(near(px(16, 16), [255, 0, 0, 255]))
            G.gl("glCullFace", [0x0404 /* FRONT */])
            color(0, 1, 0)
            quad(-1, -1, 1, 1)
            #expect(near(px(16, 16), [255, 0, 0, 255]))
            G.gl("glFrontFace", [0x0900 /* CW */])
            quad(-1, -1, 1, 1) // now its back
            #expect(near(px(16, 16), [0, 255, 0, 255]))
            G.gl("glDisable", [Self.CULL_FACE])
            done(ctx)
        }

        @Test func polygonModeLinesAndPoints() {
            let (ctx, _) = context()
            G.gl("glPolygonMode", [0x0408 /* FRONT_AND_BACK */, 0x1B01 /* LINE */])
            color(1, 1, 1)
            quad(-0.5, -0.5, 0.5, 0.5)
            #expect(near(px(16, 16), [0, 0, 0, 255]))             // inside: not filled
            #expect(px(8, 16)[0] > 200 || px(7, 16)[0] > 200)       // the left edge drawn
            G.gl("glPolygonMode", [0x0408, 0x1B02 /* FILL */])
            // A wide line: 5 pixels tall across the middle.
            G.gl("glLineWidth", fp: [5])
            color(0, 1, 0)
            G.gl("glBegin", [Self.LINES])
            G.gl("glVertex2d", fp: [-1, 0])
            G.gl("glVertex2d", fp: [1, 0])
            G.gl("glEnd")
            #expect(near(px(16, 14), [0, 255, 0, 255]) && near(px(16, 17), [0, 255, 0, 255]))
            #expect(near(px(16, 22), [0, 0, 0, 255]))
            done(ctx)
        }

        @Test func texturingEnvironments() {
            let (ctx, _) = context()
            // A 2 x 2 texture: red, green / blue, white with half alpha.
            let tex = G.words([0xFF00_00FF, 0x00FF_00FF, 0x0000_FFFF, 0xFFFF_FF80])
            let name = tb_NewPtr(4, false, true)
            G.gl("glGenTextures", [1, name])
            G.gl("glBindTexture", [Self.TEXTURE_2D, rd32(name)])
            G.gl("glTexParameteri", [Self.TEXTURE_2D, 0x2801, 0x2600]) // MIN NEAREST
            G.gl("glTexParameteri", [Self.TEXTURE_2D, 0x2800, 0x2600]) // MAG NEAREST
            G.gl("glTexImage2D", [Self.TEXTURE_2D, 0, Self.RGBA, 2, 2, 0, Self.RGBA, Self.UBYTE, tex])
            G.gl("glEnable", [Self.TEXTURE_2D])
            func draw() {
                G.gl("glBegin", [Self.QUADS])
                for (x, y, s, t) in [(-1.0, -1.0, 0.0, 0.0), (1.0, -1.0, 1.0, 0.0), (1.0, 1.0, 1.0, 1.0), (-1.0, 1.0, 0.0, 1.0)] {
                    G.gl("glTexCoord2d", fp: [s, t]); G.gl("glVertex2d", fp: [x, y])
                }
                G.gl("glEnd")
            }
            color(0.5, 0.5, 0.5)
            draw() // modulate
            #expect(near(px(4, 4), [128, 0, 0, 255], 4))       // red's row is t = 0: the bottom
            #expect(near(px(28, 28), [128, 128, 128, 128], 4))
            G.gl("glTexEnvi", [0x2300 /* TEXTURE_ENV */, 0x2200 /* MODE */, 0x1E01 /* REPLACE */])
            draw()
            #expect(near(px(28, 4), [0, 255, 0, 255]))
            G.gl("glTexEnvi", [0x2300, 0x2200, 0x2101 /* DECAL */])
            color(0, 0, 0)
            draw()
            #expect(near(px(28, 28), [128, 128, 128, 255], 4)) // white at half alpha over black
            G.gl("glTexEnvi", [0x2300, 0x2200, 0x0104 /* ADD */])
            color(0, 0, 0.5)
            draw()
            #expect(near(px(4, 4), [255, 0, 128, 255], 4))
            // A luminance texture by its base format: modulate takes L for rgb.
            G.gl("glTexEnvi", [0x2300, 0x2200, 0x2100 /* MODULATE */])
            let lum = tb_NewPtr(4, false, true)
            wr8(lum, 0x80); wr8(lum + 1, 0x80); wr8(lum + 2, 0x80); wr8(lum + 3, 0x80)
            G.gl("glPixelStorei", [0x0CF5 /* UNPACK_ALIGNMENT */, 1])
            G.gl("glTexImage2D", [Self.TEXTURE_2D, 0, 0x1909 /* LUMINANCE */, 2, 2, 0, 0x1909, Self.UBYTE, lum])
            color(1, 1, 1)
            draw()
            #expect(near(px(16, 16), [128, 128, 128, 255], 4))
            G.gl("glDisable", [Self.TEXTURE_2D])
            done(ctx)
        }

        @Test func lightingAndFog() {
            let (ctx, _) = context()
            G.gl("glEnable", [Self.LIGHTING]); G.gl("glEnable", [Self.LIGHT0])
            G.gl("glLightModelfv", [0x0B53 /* LIGHT_MODEL_AMBIENT */, G.floats([0, 0, 0, 1])])
            G.gl("glMaterialfv", [0x0408, 0x1201 /* DIFFUSE */, G.floats([1, 0, 0, 1])])
            G.gl("glMaterialfv", [0x0408, 0x1200 /* AMBIENT */, G.floats([0, 0, 0, 1])])
            G.gl("glNormal3d", fp: [0, 0, 1]) // facing the light at (0, 0, 1)
            quad(-1, -1, 0, 1)
            G.gl("glNormal3d", fp: [0, 0.8660254, 0.5]) // 60 degrees off: half the light
            quad(0, -1, 1, 1)
            #expect(near(px(4, 16), [255, 0, 0, 255]))
            #expect(near(px(28, 16), [128, 0, 0, 255], 4))
            G.gl("glDisable", [Self.LIGHTING])
            // Linear fog from 0 to 2 (eye distance), half way: half the fog's colour.
            G.gl("glEnable", [Self.FOG])
            G.gl("glFogi", [0x0B65 /* FOG_MODE */, 0x2601 /* LINEAR */])
            G.gl("glFogf", [0x0B63 /* START */], fp: [0])
            G.gl("glFogf", [0x0B64 /* END */], fp: [2])
            G.gl("glFogfv", [0x0B66 /* COLOR */, G.floats([0, 0, 1, 1])])
            G.gl("glMatrixMode", [0x1701 /* PROJECTION */])
            G.gl("glOrtho", fp: [-1, 1, -1, 1, 0, 10])
            G.gl("glMatrixMode", [0x1700])
            color(1, 0, 0)
            quad(-1, -1, 1, 1, z: -1) // eye distance 1
            #expect(near(px(16, 16), [128, 0, 127, 255], 4))
            G.gl("glDisable", [Self.FOG])
            done(ctx)
        }

        @Test func flatShadingAndClipPlanes() {
            let (ctx, _) = context()
            G.gl("glShadeModel", [0x1D00 /* FLAT */])
            G.gl("glBegin", [Self.TRIANGLES])
            color(1, 0, 0); G.gl("glVertex2d", fp: [-1, -1])
            color(0, 1, 0); G.gl("glVertex2d", fp: [1, -1])
            color(0, 0, 1); G.gl("glVertex2d", fp: [-1, 1]) // the provoking vertex: the last
            G.gl("glEnd")
            #expect(near(px(2, 2), [0, 0, 255, 255]))
            G.gl("glShadeModel", [0x1D01])
            // Clip plane x >= 0: only the right half drawn.
            G.gl("glClear", [Self.COLOR])
            G.gl("glClipPlane", [0x3000, doubles([1, 0, 0, 0])])
            G.gl("glEnable", [0x3000])
            color(1, 1, 1)
            quad(-1, -1, 1, 1)
            G.gl("glDisable", [0x3000])
            #expect(near(px(4, 16), [0, 0, 0, 255]) && near(px(28, 16), [255, 255, 255, 255]))
            done(ctx)
        }

        @Test func selectionAndFeedback() {
            let (ctx, _) = context()
            let buf = tb_NewPtr(64 * 4, true, true)
            G.gl("glSelectBuffer", [64, buf])
            G.gl("glRenderMode", [0x1C02 /* SELECT */])
            G.gl("glInitNames")
            G.gl("glPushName", [7])
            quad(-0.5, -0.5, 0.5, 0.5)
            G.gl("glLoadName", [8])
            quad(2, 2, 3, 3) // outside: no hit
            let hits = G.gl("glRenderMode", [0x1C00 /* RENDER */])
            #expect(hits == 1)
            #expect(rd32(buf) == 1 && rd32(buf + 12) == 7)
            // Feedback: a triangle as a polygon token with three 2D vertices.
            let fb = tb_NewPtr(64 * 4, true, true)
            G.gl("glFeedbackBuffer", [64, 0x0600 /* GL_2D */, fb])
            G.gl("glRenderMode", [0x1C01 /* FEEDBACK */])
            G.gl("glBegin", [Self.TRIANGLES])
            for (x, y) in [(-1.0, -1.0), (1.0, -1.0), (-1.0, 1.0)] { G.gl("glVertex2d", fp: [x, y]) }
            G.gl("glEnd")
            let n = G.gl("glRenderMode", [0x1C00])
            #expect(n == 8)
            #expect(Float(bitPattern: rd32(fb)) == Float(0x0703) /* POLYGON_TOKEN */ && Float(bitPattern: rd32(fb + 4)) == 3)
            #expect(Float(bitPattern: rd32(fb + 8)) == 0 && Float(bitPattern: rd32(fb + 16)) == 32)
            done(ctx)
        }

        @Test func displayListsAndPixels() {
            let (ctx, _) = context()
            let list = G.gl("glGenLists", [1])
            G.gl("glNewList", [list, 0x1300 /* COMPILE */])
            color(0, 1, 0)
            quad(-1, -1, 1, 1)
            G.gl("glEndList")
            #expect(near(px(16, 16), [0, 0, 0, 255])) // compiled, not drawn
            G.gl("glCallList", [list])
            #expect(near(px(16, 16), [0, 255, 0, 255]))
            // glDrawPixels at the raster position, zoomed 2x: a 2x2 image.
            G.gl("glRasterPos2d", fp: [0, 0])
            G.gl("glPixelZoom", fp: [2, 2])
            let img = G.words([0xFF00_00FF, 0x0000_FFFF, 0xFFFF_FFFF, 0x0000_00FF])
            G.gl("glDrawPixels", [2, 2, Self.RGBA, Self.UBYTE, img])
            G.gl("glPixelZoom", fp: [1, 1])
            #expect(near(px(16, 16), [255, 0, 0, 255]) && near(px(19, 16), [0, 0, 255, 255]))
            #expect(near(px(16, 19), [255, 255, 255, 255]) && near(px(19, 19), [0, 0, 0, 255]))
            // glCopyPixels of that block to the corner.
            G.gl("glRasterPos2d", fp: [-1, -1])
            G.gl("glCopyPixels", [16, 16, 4, 4, 0x1800 /* COLOR */])
            #expect(near(px(0, 0), [255, 0, 0, 255]) && near(px(3, 3), [0, 0, 0, 255]))
            // glBitmap: an 8x1 bitmap of alternate bits in the raster colour.
            color(1, 1, 0)
            G.gl("glRasterPos2d", fp: [-1, 0.5])
            let bits = tb_NewPtr(4, true, true)
            wr8(bits, 0xAA)
            G.gl("glPixelStorei", [0x0CF5, 1])
            G.gl("glBitmap", [8, 1, 0, 0, 0, 0, bits], fp: [0, 0, 8, 0])
            #expect(near(px(0, 24), [255, 255, 0, 255]) && near(px(1, 24), [0, 255, 0, 255]))
            done(ctx)
        }

        /// The swap shows the frame in the drawable as AGL had it: off
        /// screen, at once, top row first.
        @Test func swapIntoMemory() {
            let (ctx, mem) = context()
            color(1, 0, 0)
            quad(-1, 0, 1, 1) // the top half
            G.gl("aglSwapBuffers", [ctx])
            #expect(rd32(mem) & 0x00FF_FFFF == 0xFF_0000)
            #expect(rd32(mem + (Self.W * Self.W - 1) * 4) & 0x00FF_FFFF == 0)
            done(ctx)
        }
    }
}
