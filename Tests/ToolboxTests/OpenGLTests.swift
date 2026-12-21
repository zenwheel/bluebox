import CCore
import CPUPPC
import Testing
import Toolbox

extension BlueBox {
    /// Apple's OpenGL for Mac OS 9 (OpenGLLibrary's gl and agl calls) on
    /// the host's: the exports called as a PowerPC caller would, integers
    /// and pointers in r3 on (past r10 on the stack), floating point in f1 on.
    @Suite struct OpenGL {
        static let GL_COLOR_BUFFER_BIT: UInt32 = 0x4000, GL_TRIANGLES: UInt32 = 4, GL_QUADS: UInt32 = 7
        static let GL_FLOAT: UInt32 = 0x1406, GL_UNSIGNED_BYTE: UInt32 = 0x1401, GL_RGBA: UInt32 = 0x1908
        static let GL_RGB: UInt32 = 0x1907, GL_TEXTURE_2D: UInt32 = 0x0DE1, GL_VERTEX_ARRAY: UInt32 = 0x8074

        /// Call an export: `args` are the general-register slots in order
        /// (a float takes one, a double two), `fp` the floating-point ones.
        @discardableResult
        func gl(_ name: String, _ args: [UInt32] = [], fp: [Double] = []) -> UInt32 {
            // r1 well inside its block: a callee pushes its frames below it, the
            // parameter area is above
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

        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(bitPattern: Int16(v))) }
            return p
        }

        func words(_ values: [UInt32]) -> UInt32 {
            let p = tb_NewPtr(Int32(values.count * 4 + 4), false, true)
            for (i, v) in values.enumerated() { wr32(p + UInt32(4 * i), v) }
            return p
        }

        func floats(_ values: [Float]) -> UInt32 { words(values.map { $0.bitPattern }) }

        /// A current context: RGBA, double-buffered, with a depth buffer.
        func context() -> UInt32 {
            // AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE 16, AGL_NONE
            let pix = gl("aglChoosePixelFormat", [0, 0, words([4, 5, 12, 16, 0])])
            #expect(pix != 0)
            let ctx = gl("aglCreateContext", [pix, 0])
            #expect(ctx != 0)
            #expect(gl("aglDestroyPixelFormat", [pix]) == 0)
            #expect(gl("aglSetCurrentContext", [ctx]) == 1)
            return ctx
        }

        func pixel(_ h: Int, _ v: Int) -> (UInt16, UInt16, UInt16) {
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(Int16(h), Int16(v), c)
            defer { tb_DisposePtr(c) }
            return (rd16(c), rd16(c + 2), rd16(c + 4))
        }

        /// sixtyforce's way in: the version and the one renderer, then a
        /// window cleared blue with a red triangle, shown by
        /// aglSwapBuffers and not before.
        @Test func drawsIntoAWindow() {
            launchTestApp()
            let ver = tb_NewPtr(8, false, true)
            gl("aglGetVersion", [ver, ver + 4])
            #expect(rd32(ver) == 2 && rd32(ver + 4) == 0)
            let rend = gl("aglQueryRendererInfo", [0, 0])
            #expect(rend != 0)
            #expect(gl("aglDescribeRenderer", [rend, 73 /* AGL_ACCELERATED */, ver]) == 1 && rd32(ver) == 1)
            #expect(gl("aglNextRendererInfo", [rend]) == 0)
            gl("aglDestroyRendererInfo", [rend])
            #expect(gl("aglGetError") == 0)

            _ = initToolbox()
            let w = tb_NewCWindow(0, rect(100, 100, 148, 164), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            let ctx = context()
            #expect(gl("aglSetDrawable", [ctx, w]) == 1)
            let vp = tb_NewPtr(16, false, true)
            gl("glGetIntegerv", [0x0BA2 /* GL_VIEWPORT */, vp])
            #expect([rd32(vp), rd32(vp + 4), rd32(vp + 8), rd32(vp + 12)] == [0, 0, 64, 48])

            gl("glClearColor", fp: [0, 0, 1, 1])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            gl("glColor3f", fp: [1, 0, 0])
            gl("glBegin", [Self.GL_TRIANGLES])
            gl("glVertex2f", fp: [-1, -1])
            gl("glVertex2f", fp: [1, -1])
            gl("glVertex2f", fp: [-1, 1])
            gl("glEnd")
            #expect(pixel(2, 45) == (0xFFFF, 0xFFFF, 0xFFFF)) // not yet swapped
            #expect(gl("aglSwapBuffers", [ctx]) == 0)
            tb_SetPort(w)
            #expect(pixel(2, 45) == (0xFFFF, 0, 0))   // bottom left: the triangle
            #expect(pixel(61, 2) == (0, 0, 0xFFFF))   // top right: the clear colour
            #expect(gl("glGetError") == 0)

            #expect(gl("aglSetCurrentContext", [0]) == 1)
            #expect(gl("aglDestroyContext", [ctx]) == 1)
            #expect(gl("aglDestroyContext", [ctx]) == 0)
            #expect(gl("aglGetError") == 10004) // AGL_BAD_CONTEXT
            #expect(gl("aglGetError") == 0)
            tb_DisposeWindow(w)
        }

        /// A swap into a window on the screen is read back without waiting
        /// for the GPU and shown a frame late (lateframe.c): the screen's
        /// pixels hold the frame before until the next swap, or until
        /// something wants them (a read of the screen, a screenshot), or the
        /// program goes idle at its event polls a tick on.
        @Test func swapShowsAFrameLate() {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewCWindow(0, rect(100, 100, 148, 164), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            let ctx = context()
            #expect(gl("aglSetDrawable", [ctx, w]) == 1)
            // The screen's own pixels at the window's (2, 45), read as the
            // program's loads would, without the Toolbox.
            let d = qd_port_pixels(w)
            let bpp = UInt32(d.depth / 8)
            let at = d.base + UInt32(45 - Int(d.bounds.top)) * d.row_bytes + UInt32(2 - Int(d.bounds.left)) * bpp
            func raw() -> UInt32 { bpp == 4 ? rd32(at) & 0xFFFFFF : UInt32(rd16(at)) }
            func frame(_ r: Double, _ g: Double, _ b: Double) {
                gl("glClearColor", fp: [r, g, b, 1])
                gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
                #expect(gl("aglSwapBuffers", [ctx]) == 0)
            }
            let white = raw()
            frame(0, 0, 1)
            #expect(raw() == white)                     // blue waits
            frame(1, 0, 0)
            #expect(raw() != white)                     // blue shown, red waits
            #expect(pixel(2, 45) == (0xFFFF, 0, 0))     // a read of the screen: red first
            frame(0, 1, 0)
            let red = raw()
            // Idle: event polls, twice, once a tick has passed.
            late_frames_poll(Int32(PACE_EVENT))
            late_frames_poll(Int32(PACE_EVENT))
            #expect(raw() == red)
            machine_skip_time(20_000_000)
            late_frames_poll(Int32(PACE_EVENT))
            #expect(raw() != red)
            tb_SetPort(w)
            #expect(pixel(2, 45) == (0, 0xFFFF, 0))
            // A screenshot (on the machine's thread) holds the last frame.
            frame(1, 1, 0)
            screen_dirty_machine_thread()
            let shot = UnsafeMutablePointer<UInt8>.allocate(capacity: 4)
            machine_screen_rgba(102, 145, 1, 1, shot)
            #expect(shot[0] == 0xFF && shot[1] == 0xFF && shot[2] == 0)
            shot.deallocate()
            // Wanted between the program's glBegin and glEnd (a screenshot
            // comes at any instruction): read through a context of its own.
            frame(1, 0, 1)
            let yellow = raw()
            gl("glBegin", [Self.GL_TRIANGLES])
            late_frames_finish()
            gl("glEnd")
            #expect(raw() != yellow)
            #expect(gl("glGetError") == 0)
            tb_SetPort(w)
            #expect(pixel(2, 45) == (0xFFFF, 0, 0xFFFF))
            // Destroyed with a frame waiting: shown first, then gone.
            frame(0, 1, 1)
            #expect(gl("aglSetCurrentContext", [0]) == 1)
            #expect(gl("aglDestroyContext", [ctx]) == 1)
            tb_SetPort(w)
            #expect(pixel(2, 45) == (0, 0xFFFF, 0xFFFF))
            tb_DisposeWindow(w)
        }

        #if canImport(QuartzCore) || os(Linux)
        /// A swap into a window on the screen shown on the GPU (the Metal
        /// presenter, or Linux's GTK host's): not read back, and drawn by
        /// the presenter as the CPU's path shows it once it is in memory,
        /// through the window's visible region (another window in front of
        /// part of it), at 32 and 16 bits; and at the window's 1.5x and 2x
        /// as the presenter draws the screen's memory after.
        @Test func swapShownOnTheGPUAsInMemory() {
            launchTestApp()
            _ = initToolbox()
            for depth: Int32 in [32, 16] {
                #expect(qd_screen_set_depth(depth))
                let w = tb_NewCWindow(0, rect(100, 100, 148, 164), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
                let front = tb_NewCWindow(0, rect(130, 140, 170, 200), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
                tb_SetPort(w)
                let ctx = context()
                #expect(gl("aglSetDrawable", [ctx, w]) == 1)
                for scale in [1, 1.5, 2] {
                    let r = shownOnTheGPU(90, 90, 120, 90, scale: scale) { triangle(ctx) }
                    if let r {
                        #expect(r.untouched, "read back at \(depth) bits")
                        if scale == 1 {
                            #expect(r.gpu == r.cpu, "the GPU's frame against the memory's at \(depth) bits")
                            #expect(r.after == r.cpu)
                            #expect(r.cpu != r.before, "the frame changed nothing")
                        } else {
                            #expect(r.gpu == r.after, "the GPU's frame against the memory's at \(depth) bits, \(scale)x")
                        }
                    }
                }
                #expect(gl("aglSetCurrentContext", [0]) == 1)
                #expect(gl("aglDestroyContext", [ctx]) == 1)
                tb_DisposeWindow(front)
                tb_DisposeWindow(w)
            }
        }

        /// A frame of colours that differ in every channel's low bits,
        /// swapped.
        func triangle(_ ctx: UInt32) {
            gl("glClearColor", fp: [0.1, 0.2, 0.3, 1])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            gl("glBegin", [Self.GL_TRIANGLES])
            gl("glColor3f", fp: [0.9, 0.33, 0.05])
            gl("glVertex2f", fp: [-1, -1])
            gl("glColor3f", fp: [0.15, 0.8, 0.45])
            gl("glVertex2f", fp: [1, -1])
            gl("glColor3f", fp: [0.6, 0.1, 0.97])
            gl("glVertex2f", fp: [-1, 1])
            gl("glEnd")
            #expect(gl("aglSwapBuffers", [ctx]) == 0)
        }

        /// A full screen at a size smaller than any Mac's keeps the
        /// screen's size and its frame is scaled to fill it (by CopyBits,
        /// to memory): shown on the GPU, not read back, scaled as CopyBits
        /// scales it, pixel for pixel, at 32 and 16 bits, and at the
        /// window's 1.5x and 2x as the presenter draws the memory after.
        @Test func scaledFullScreenSwapShownOnTheGPUAsInMemory() {
            launchTestApp()
            _ = initToolbox()
            var sw: Int32 = 0, sh: Int32 = 0
            machine_screen_size(&sw, &sh)
            for depth: Int32 in [32, 16] {
                #expect(qd_screen_set_depth(depth))
                let ctx = context()
                #expect(gl("aglSetFullScreen", [ctx, 300, 220, 0, 0]) == 1)
                for scale in [1, 1.5, 2] {
                    let r = shownOnTheGPU(0, 0, sw, sh, scale: scale) { triangle(ctx) }
                    if let r {
                        #expect(r.untouched, "read back at \(depth) bits")
                        if scale == 1 {
                            #expect(r.gpu == r.cpu, "the GPU's scaled frame against the memory's at \(depth) bits")
                            #expect(r.after == r.cpu)
                            #expect(r.cpu != r.before, "the frame changed nothing")
                        } else {
                            #expect(r.gpu == r.after, "the GPU's scaled frame against the memory's at \(depth) bits, \(scale)x")
                        }
                    }
                }
                #expect(gl("aglSetDrawable", [ctx, 0]) == 1)
                #expect(gl("aglSetCurrentContext", [0]) == 1)
                #expect(gl("aglDestroyContext", [ctx]) == 1)
            }
        }
        #endif

        /// An offscreen drawable's memory is the program's to read: its
        /// swap is there when the call returns, as before.
        @Test func offscreenSwapIsThereAtOnce() {
            launchTestApp()
            _ = initToolbox()
            let ctx = context()
            let mem = tb_NewPtr(16 * 8 * 4, true, true)
            #expect(gl("aglSetOffScreen", [ctx, 16, 8, 64, mem]) == 1)
            gl("glClearColor", fp: [1, 0, 0, 1])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            #expect(gl("aglSwapBuffers", [ctx]) == 0)
            #expect(rd32(mem) & 0xFFFFFF == 0xFF0000 && rd32(mem + 64 * 8 - 4) & 0xFFFFFF == 0xFF0000)
            #expect(gl("aglSetCurrentContext", [0]) == 1)
            #expect(gl("aglDestroyContext", [ctx]) == 1)
        }

        /// The full screen is the display, not a window of the program's:
        /// set again it stays the same (glTron goes full screen on each
        /// activate event), and uncovered it is redrawn with the last frame,
        /// with no update event for the program to handle.
        @Test func fullScreenStaysAndRedrawsItself() {
            launchTestApp()
            _ = initToolbox()
            let ctx = context()
            #expect(gl("aglSetFullScreen", [ctx, 0, 0, 0, 0]) == 1)
            let w = tb_FrontWindow()
            #expect(w != 0)
            gl("glClearColor", fp: [0, 0, 1, 1])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            #expect(gl("aglSwapBuffers", [ctx]) == 0)
            tb_SetPort(w) // below the menu bar
            #expect(pixel(100, 100) == (0, 0, 0xFFFF))
            #expect(gl("aglSetFullScreen", [ctx, 0, 0, 0, 0]) == 1)
            #expect(tb_FrontWindow() == w)

            tb_SetPort(w)
            let r = rect(50, 50, 150, 150)
            tb_EraseRect(r)
            #expect(pixel(100, 100) == (0xFFFF, 0xFFFF, 0xFFFF))
            tb_InvalRect(r)
            let ev = tb_NewPtr(16, true, true)
            #expect(tb_CheckUpdate(ev) == 0)
            tb_SetPort(w)
            #expect(pixel(100, 100) == (0, 0, 0xFFFF))

            #expect(gl("aglSetDrawable", [ctx, 0]) == 1)
            #expect(tb_FrontWindow() != w)
            #expect(gl("aglSetCurrentContext", [0]) == 1)
            #expect(gl("aglDestroyContext", [ctx]) == 1)
        }

        /// agl_macro.h's way in (Cro-Mag Rally): gl through the context's
        /// own table, the renderer word first, each entry a transition
        /// vector; clear_color is the thirteenth, read_pixels's eighth
        /// argument comes in r10.
        @Test func macroDispatchThroughTheContext() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let ctx = context()
            let mem = tb_NewPtr(8 * 8 * 4, false, true)
            #expect(gl("aglSetOffScreen", [ctx, 8, 8, 32, mem]) == 1)
            let rend = rd32(ctx)
            func entry(_ i: UInt32) -> UInt32 { rd32(ctx + 4 + 4 * i) }
            #expect(entry(0) != 0 && entry(335) != 0 && rd32(entry(12) + 4) == 12)
            for (i, f) in [0.0, 1.0, 0.0, 1.0].enumerated() { ppc_set_fpr(&g_ppc, Int32(1 + i), f) }
            _ = ppc_call(entry(12), [rend], 1)                                   // glClearColor
            _ = ppc_call(entry(10), [rend, Self.GL_COLOR_BUFFER_BIT], 2)         // glClear
            let px = tb_NewPtr(4, false, true)
            _ = ppc_call(entry(237), [rend, 0, 0, 1, 1, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, px], 8) // glReadPixels
            #expect([rd8(px), rd8(px + 1), rd8(px + 2), rd8(px + 3)] == [0, 255, 0, 255])
            #expect(ppc_call(entry(102), [rend], 1) == 0)                         // glGetError
            #expect(gl("aglDestroyContext", [ctx]) == 1)
        }

        /// Big-endian data both ways: a 16-bit texture (the host swapping
        /// its pixels, the ninth argument on the stack), a float vertex
        /// array, a matrix read back, and glReadPixels; drawn off screen.
        @Test func guestByteOrder() {
            launchTestApp()
            let ctx = context()
            let mem = tb_NewPtr(8 * 8 * 4, false, true)
            #expect(gl("aglSetOffScreen", [ctx, 8, 8, 32, mem]) == 1)
            gl("glClearColor", fp: [0, 0, 0, 1])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])

            gl("glTranslatef", fp: [0.5, 0.25, 0])
            let m = tb_NewPtr(64, false, true)
            gl("glGetFloatv", [0x0BA6 /* GL_MODELVIEW_MATRIX */, m])
            #expect(Float(bitPattern: rd32(m + 48)) == 0.5 && Float(bitPattern: rd32(m + 52)) == 0.25)
            #expect(Float(bitPattern: rd32(m)) == 1)
            gl("glLoadIdentity")

            // A 1x1 green texture as GL_UNSIGNED_SHORT_5_6_5, big-endian.
            let tex = tb_NewPtr(4, false, true), name = tb_NewPtr(4, false, true)
            wr16(tex, 0x07E0)
            gl("glGenTextures", [1, name])
            #expect(rd32(name) != 0)
            gl("glBindTexture", [Self.GL_TEXTURE_2D, rd32(name)])
            gl("glTexParameteri", [Self.GL_TEXTURE_2D, 0x2801 /* MIN_FILTER */, 0x2600 /* NEAREST */])
            gl("glTexImage2D", [Self.GL_TEXTURE_2D, 0, Self.GL_RGB, 1, 1, 0, Self.GL_RGB, 0x8363 /* 5_6_5 */, tex])
            gl("glEnable", [Self.GL_TEXTURE_2D])
            // The left half by a vertex array of big-endian floats.
            let verts = floats([-1, -1, 0, -1, 0, 1, -1, 1])
            gl("glVertexPointer", [2, Self.GL_FLOAT, 0, verts])
            gl("glEnableClientState", [Self.GL_VERTEX_ARRAY])
            gl("glDrawArrays", [Self.GL_QUADS, 0, 4])
            gl("glDisableClientState", [Self.GL_VERTEX_ARRAY])
            gl("glDisable", [Self.GL_TEXTURE_2D])
            #expect(gl("glGetError") == 0)

            // glReadPixels: bottom row, RGBA bytes.
            let px = tb_NewPtr(32, false, true)
            gl("glReadPixels", [0, 0, 8, 1, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, px])
            #expect(rd32(px) == 0x00FF_00FF && rd32(px + 28) == 0x0000_00FF)
            // 32-bit unsigned ints come back big-endian.
            gl("glReadPixels", [0, 0, 1, 1, Self.GL_RGBA, 0x1405 /* GL_UNSIGNED_INT */, px])
            #expect(rd32(px) == 0 && rd32(px + 4) == 0xFFFF_FFFF)

            // Off screen, the frame lands in memory as xRGB, top row first.
            gl("glFlush")
            #expect(rd32(mem) == 0) // nothing yet: double-buffered
            gl("aglSwapBuffers", [ctx])
            #expect(rd32(mem) & 0x00FF_FFFF == 0x0000_FF00)
            #expect(rd32(mem + 7 * 32 + 28) & 0x00FF_FFFF == 0)
            gl("aglDestroyContext", [ctx])
        }

        /// aglUseFont: QuickDraw's characters as bitmap display lists,
        /// drawn by glCallLists from a string of bytes.
        @Test func useFont() {
            launchTestApp()
            _ = initToolbox()
            let ctx = context()
            let mem = tb_NewPtr(64 * 32 * 4, false, true)
            #expect(gl("aglSetOffScreen", [ctx, 64, 32, 256, mem]) == 1)
            #expect(gl("aglUseFont", [ctx, 0, 0, 12, 0, 128, 1000]) == 1)
            gl("glClearColor", fp: [0, 0, 0, 1])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            gl("glMatrixMode", [0x1701]); gl("glLoadIdentity")
            gl("glOrtho", fp: [0, 64, 0, 32, -1, 1])
            gl("glColor3f", fp: [1, 1, 1])
            gl("glRasterPos2i", [4, 10])
            gl("glListBase", [1000])
            let text = tb_NewPtr(4, false, true)
            for (i, b) in Array("HI".utf8).enumerated() { wr8(text + UInt32(i), b) }
            gl("glCallLists", [2, Self.GL_UNSIGNED_BYTE, text])
            #expect(gl("glGetError") == 0)
            gl("aglSwapBuffers", [ctx])
            let lit = (0..<(64 * 32)).filter { rd32(mem + UInt32(4 * $0)) & 0xFFFFFF == 0xFFFFFF }.count
            #expect(lit > 20 && lit < 400)
            gl("aglDestroyContext", [ctx])
        }

        /// Call aglShdLib's export of a name, as Conix's OpenGL had it.
        @discardableResult
        func conix(_ name: String, _ args: [UInt32] = []) -> UInt32 {
            guard let fn = cfm_library_export_fn("aglShdLib", name) else {
                Issue.record("\(name) is not in aglShdLib")
                return 0xFFFF_FFFF
            }
            let block = tb_NewPtr(4096, false, true), stack = block + 3072
            withUnsafeMutableBytes(of: &g_ppc.gpr) { $0.storeBytes(of: stack, toByteOffset: 4, as: UInt32.self) }
            for (i, a) in args.enumerated() {
                withUnsafeMutableBytes(of: &g_ppc.gpr) { $0.storeBytes(of: a, toByteOffset: (3 + i) * 4, as: UInt32.self) }
            }
            fn(&g_ppc)
            tb_DisposePtr(block)
            return g_ppc.gpr.3
        }

        /// Conix's OpenGL (aglShdLib, gluShdLib, glMemory: X-Plane 4.21
        /// carries them) is ours for programs linked against its 1.x, and a
        /// later one's is left to the program's own copy.
        @Test func conixLibrariesAreOurs() {
            #expect(cfm_answers_library("aglShdLib", 0, 1))
            #expect(cfm_answers_library("gluShdLib", 0, 1))
            #expect(cfm_answers_library("glMemory", 0, 0))
            #expect(!cfm_answers_library("aglShdLib", 2, 2))
            #expect(cfm_answers_library("OpenGLLibrary", 0, 0))
            #expect(!cfm_answers_library("aglShdLibrary", 0, 1))
            // The calls whose forms differ are Conix's; the others Apple's.
            #expect(cfm_library_export_fn("aglShdLib", "aglSwapBuffers") != nil)
            #expect(cfm_export_fn("aglMakeCurrent") == nil)
            #expect(cfm_library_export_fn("aglShdLib", "aglMakeCurrent") != nil)
            #expect(cfm_library_export_fn("aglShdLib", "glBegin") != nil)
            #expect(cfm_library_export_fn("OpenGLLibrary", "aglMakeCurrent") == nil)
        }

        /// X-Plane 4.21's way in: aglChoosePixelFormat for the main device,
        /// aglCreateContext, aglMakeCurrent(window, context), then each
        /// frame aglSwapBuffers() with no arguments, on the current context.
        @Test func conixAGLDrawsIntoAWindow() {
            launchTestApp()
            _ = initToolbox()
            let ver = tb_NewPtr(8, false, true)
            #expect(conix("aglQueryVersion", [ver, ver + 4]) == 1)
            #expect(rd32(ver) == 1 && rd32(ver + 4) == 0)
            let rend = conix("aglGetRendererInfos")
            #expect(rend != 0)
            #expect(conix("aglDescribeRenderer", [rend, 73 /* AGL_ACCELERATED */, ver]) == 1 && rd32(ver) == 1)
            #expect(conix("aglNextRendererInfo", [rend]) == 0)
            #expect(conix("aglSwapBuffers") == 0)      // no current context
            #expect(conix("aglGetError") == 10004)     // AGL_BAD_CONTEXT
            #expect(conix("aglGetVirtualScreen") == 0xFFFF_FFFF)
            _ = conix("aglGetError")

            let w = tb_NewCWindow(0, rect(100, 100, 148, 164), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            let dev = words([tb_GetMainDevice()])
            let pix = conix("aglChoosePixelFormat", [dev, 1, words([4, 5, 12, 16, 0])])
            #expect(pix != 0)
            let ctx = conix("aglCreateContext", [pix, 0])
            #expect(ctx != 0)
            #expect(conix("aglMakeCurrent", [0, ctx]) == 0)
            #expect(conix("aglGetError") == 10005)     // AGL_BAD_DRAWABLE
            #expect(conix("aglMakeCurrent", [w, ctx]) == 1)
            #expect(conix("aglGetCurrentContext") == ctx)
            #expect(conix("aglGetCurrentDrawable") == w)
            #expect(conix("aglGetVirtualScreen") == 0)
            #expect(conix("aglSetVirtualScreen", [1]) == 0)
            #expect(conix("aglGetError") == 10009)
            #expect(conix("aglUpdateCurrent") == 1)
            let vp = tb_NewPtr(16, false, true)
            gl("glGetIntegerv", [0x0BA2 /* GL_VIEWPORT */, vp])
            #expect([rd32(vp + 8), rd32(vp + 12)] == [64, 48])

            gl("glClearColor", fp: [0, 0, 1, 1])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            gl("glColor3f", fp: [1, 0, 0])
            gl("glBegin", [Self.GL_TRIANGLES])
            gl("glVertex2f", fp: [-1, -1])
            gl("glVertex2f", fp: [1, -1])
            gl("glVertex2f", fp: [-1, 1])
            gl("glEnd")
            #expect(pixel(2, 45) == (0xFFFF, 0xFFFF, 0xFFFF)) // not yet swapped
            #expect(conix("aglSwapBuffers") == 1)
            tb_SetPort(w)
            #expect(pixel(2, 45) == (0xFFFF, 0, 0))
            #expect(pixel(61, 2) == (0, 0, 0xFFFF))

            // aglSwapHint's rectangle (from the bottom left), used while
            // aglSetOptions has bit 0 set: only the bottom left 8x8 again.
            gl("glClearColor", fp: [0, 1, 0, 1])
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            #expect(conix("aglSwapHint", [0, 0, 8, 8]) == 1)
            #expect(conix("aglSetOptions", [1]) == 1)
            #expect(conix("aglSwapBuffers") == 1)
            tb_SetPort(w)
            #expect(pixel(2, 45) == (0, 0xFFFF, 0))
            #expect(pixel(61, 2) == (0, 0, 0xFFFF))
            #expect(conix("aglSetOptions", [0]) == 1)
            #expect(conix("aglSwapBuffers") == 1)
            tb_SetPort(w)
            #expect(pixel(61, 2) == (0, 0xFFFF, 0))

            // Characters as display lists, on the current context.
            #expect(conix("aglUseFont", [0, 0, 12, 32, 96, 2000]) == 1)
            #expect(gl("glIsList", [2000 + 1]) == 1) // "!", the second of 32 on
            #expect(conix("aglGetError") == 0)

            #expect(conix("aglMakeCurrent", [0, 0]) == 1)
            #expect(conix("aglGetCurrentContext") == 0)
            #expect(conix("aglGetCurrentDrawable") == 0)
            #expect(conix("aglDestroyContext", [ctx]) == 1)
            tb_DisposeWindow(w)
        }

        /// glGetString's strings are the program's to read, and gl calls
        /// with no current context do nothing.
        @Test func stringsAndNoContext() {
            launchTestApp()
            gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
            #expect(gl("glGetString", [0x1F02]) == 0)
            let ctx = context()
            let s = gl("glGetString", [0x1F02 /* GL_VERSION */])
            #expect(s != 0 && rd8(s) == UInt8(ascii: "1") && rd8(s + 1) == UInt8(ascii: "."))
            let e = gl("glGetString", [0x1F03 /* GL_EXTENSIONS */])
            #expect(e != 0)
            gl("aglDestroyContext", [ctx])
        }

        /// GL 1.3's texture combiner (GL_TEXTURE_ENV_MODE = GL_COMBINE): the
        /// COMBINE_RGB/ALPHA functions, their argument sources and operands,
        /// and the scales actually change the drawn colour. A 1x1 texture is
        /// combined with a known primary colour, drawn off screen full-frame,
        /// and read back with glReadPixels (bytes R, G, B, A; +/- 2 for the
        /// rounding of 8-bit colour).
        @Test func textureCombiner() {
            launchTestApp()
            let ctx = context()
            let mem = tb_NewPtr(8 * 8 * 4, false, true)
            #expect(gl("aglSetOffScreen", [ctx, 8, 8, 32, mem]) == 1)

            let ENV: UInt32 = 0x2300, ENV_MODE: UInt32 = 0x2200, ENV_COLOR: UInt32 = 0x2201
            let COMBINE: UInt32 = 0x8570, COMBINE_RGB: UInt32 = 0x8571, COMBINE_ALPHA: UInt32 = 0x8572
            let RGB_SCALE: UInt32 = 0x8573, SUBTRACT: UInt32 = 0x84E7, DOT3_RGB: UInt32 = 0x86AE
            let CONSTANT: UInt32 = 0x8576, PRIMARY: UInt32 = 0x8577
            let SRC0_RGB: UInt32 = 0x8580, SRC1_RGB: UInt32 = 0x8581
            let SRC0_ALPHA: UInt32 = 0x8588
            let OPERAND0_RGB: UInt32 = 0x8590
            let ONE_MINUS_SRC_COLOR: UInt32 = 0x0301
            let MODULATE: UInt32 = 0x2100, ADD: UInt32 = 0x0104, REPLACE: UInt32 = 0x1E01
            let TEXTURE: UInt32 = 0x1702

            let tex = tb_NewPtr(4, false, true), name = tb_NewPtr(4, false, true)
            func texColor(_ r: UInt8, _ g: UInt8, _ b: UInt8, _ a: UInt8) {
                wr8(tex, r); wr8(tex + 1, g); wr8(tex + 2, b); wr8(tex + 3, a)
                gl("glTexImage2D", [Self.GL_TEXTURE_2D, 0, Self.GL_RGBA, 1, 1, 0, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, tex])
            }
            gl("glGenTextures", [1, name])
            gl("glBindTexture", [Self.GL_TEXTURE_2D, rd32(name)])
            gl("glTexParameteri", [Self.GL_TEXTURE_2D, 0x2801 /* MIN */, 0x2600 /* NEAREST */])
            gl("glTexParameteri", [Self.GL_TEXTURE_2D, 0x2800 /* MAG */, 0x2600 /* NEAREST */])
            gl("glEnable", [Self.GL_TEXTURE_2D])
            gl("glColor4f", fp: [0.5, 0.5, 0.5, 1])

            func env(_ pname: UInt32, _ v: UInt32) { gl("glTexEnvi", [ENV, pname, v]) }
            // A full-frame quad drawn over black; the bottom-left pixel read back.
            func draw() -> (Int, Int, Int, Int) {
                gl("glClearColor", fp: [0, 0, 0, 1])
                gl("glClear", [Self.GL_COLOR_BUFFER_BIT])
                gl("glBegin", [Self.GL_QUADS])
                gl("glVertex2f", fp: [-1, -1]); gl("glVertex2f", fp: [1, -1])
                gl("glVertex2f", fp: [1, 1]); gl("glVertex2f", fp: [-1, 1])
                gl("glEnd")
                #expect(gl("glGetError") == 0)
                let px = tb_NewPtr(4, false, true)
                gl("glReadPixels", [0, 0, 1, 1, Self.GL_RGBA, Self.GL_UNSIGNED_BYTE, px])
                let p = rd32(px)
                return (Int(p >> 24 & 0xFF), Int(p >> 16 & 0xFF), Int(p >> 8 & 0xFF), Int(p & 0xFF))
            }
            func near(_ c: (Int, Int, Int, Int), _ r: Int, _ g: Int, _ b: Int, _ a: Int) -> Bool {
                abs(c.0 - r) <= 2 && abs(c.1 - g) <= 2 && abs(c.2 - b) <= 2 && abs(c.3 - a) <= 2
            }

            texColor(100, 40, 200, 255)
            env(ENV_MODE, COMBINE)

            // REPLACE: the texture's colour, straight through.
            env(COMBINE_RGB, REPLACE)
            env(SRC0_RGB, TEXTURE)
            #expect(near(draw(), 100, 40, 200, 255))

            // MODULATE of the default sources (texture * previous, previous
            // being the primary colour for the first unit): halved.
            env(COMBINE_RGB, MODULATE)
            env(SRC0_RGB, TEXTURE)
            env(SRC1_RGB, 0x8578 /* PREVIOUS */)
            #expect(near(draw(), 50, 20, 100, 255))

            // RGB_SCALE 2 undoes the half.
            env(RGB_SCALE, 2)
            #expect(near(draw(), 100, 40, 200, 255))
            env(RGB_SCALE, 1)

            // ADD: texture + primary (0.5), the blue clamped to 1.
            env(COMBINE_RGB, ADD)
            env(SRC1_RGB, PRIMARY)
            #expect(near(draw(), 227, 168, 255, 255))

            // ONE_MINUS_SRC_COLOR operand: (1 - texture) * primary.
            env(COMBINE_RGB, MODULATE)
            env(OPERAND0_RGB, ONE_MINUS_SRC_COLOR)
            #expect(near(draw(), 78, 107, 28, 255))
            env(OPERAND0_RGB, 0x0300 /* SRC_COLOR */)

            // SUBTRACT: primary - texture, the blue clamped to 0.
            env(COMBINE_RGB, SUBTRACT)
            env(SRC0_RGB, PRIMARY)
            env(SRC1_RGB, TEXTURE)
            #expect(near(draw(), 28, 87, 0, 255))

            // DOT3_RGB against a constant colour: white texture dotted with a
            // white constant is 4 * 0.75 = 1 (white); against black, 0.
            texColor(255, 255, 255, 255)
            env(COMBINE_RGB, DOT3_RGB)
            env(SRC0_RGB, TEXTURE)
            env(SRC1_RGB, CONSTANT)
            gl("glTexEnvfv", [ENV, ENV_COLOR, floats([1, 1, 1, 1])])
            #expect(near(draw(), 255, 255, 255, 255))
            gl("glTexEnvfv", [ENV, ENV_COLOR, floats([0, 0, 0, 1])])
            let dot = draw()
            #expect(dot.0 <= 2 && dot.1 <= 2 && dot.2 <= 2)

            // COMBINE_ALPHA on its own: REPLACE from the texture's alpha.
            texColor(10, 20, 30, 160)
            env(COMBINE_RGB, REPLACE)
            env(SRC0_RGB, TEXTURE)
            env(COMBINE_ALPHA, REPLACE)
            env(SRC0_ALPHA, TEXTURE)
            #expect(near(draw(), 10, 20, 30, 160))

            gl("aglDestroyContext", [ctx])
        }
    }
}
