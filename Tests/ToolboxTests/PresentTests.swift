#if canImport(QuartzCore) || os(Linux) // the host framework it checks against or builds its data with
import CCore
import CPU68K
import Foundation
#if canImport(QuartzCore)
import QuartzCore
#endif
import Testing
import Toolbox

/// The presenter's ways of reaching the GPU on this system.
let presentPaths = linuxPresent ? ["gl"] : ["zero-copy", "shared", "managed"]
#if os(Linux)
let linuxPresent = true
/// A surface's layer that takes its pictures and lets go of them.
let testGLLayer: UnsafeMutablePointer<present_gl_layer> = {
    let p = UnsafeMutablePointer<present_gl_layer>.allocate(capacity: 1)
    p.initialize(to: present_gl_layer(drawn: { _, _, _, _, _, sync in present_gl_release_sync(sync) }, ctx: nil))
    return p
}()

/// A surface shown on the host (its layer kept with it).
func testSurface() -> (OpaquePointer?, AnyObject?) { (present_surface_new(testGLLayer), nil) }

func threadCPUNanoseconds() -> UInt64 {
    var t = timespec()
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t)
    return UInt64(t.tv_sec) * 1_000_000_000 + UInt64(t.tv_nsec)
}

#else
let linuxPresent = false
func testSurface() -> (OpaquePointer?, AnyObject?) {
    let layer = CAMetalLayer()
    return (present_surface_new(Unmanaged.passUnretained(layer).toOpaque()), layer)
}

func threadCPUNanoseconds() -> UInt64 { clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) }
#endif

/// A 3D frame shown on the GPU without reading it back (present_*_3d_*,
/// r3d_end_shown): `draw` ends a frame for the screen.  The screen's pixels
/// (x, y, w, h) as the presenter draws them with the frame shown, the same
/// once something wanted the frame in memory (late_frames_finish) as the
/// CPU converts them, and whether the screen's memory was left as it was
/// until then, and the pixels before the frame.  At a scale (the window's
/// 1.5x or 2x) the presenter's two drawings are that many times the size,
/// the CPU's stays 1x.  Nil where the presenter can't show frames so.
func shownOnTheGPU(_ x: Int32, _ y: Int32, _ w: Int32, _ h: Int32, scale: Double = 1,
                   draw: () -> Void) -> (gpu: [UInt8], cpu: [UInt8], after: [UInt8], before: [UInt8], untouched: Bool)? {
    #if os(Linux)
    guard present_force_path("gl") else { return nil }
    #else
    guard present_start() else { return nil }
    #endif
    present_3d_test(true)
    defer { present_3d_test(false) }
    #if os(Linux)
    guard present_gl_3d_display() != nil else { return nil }
    #else
    guard present_metal_3d_device() != nil else { return nil }
    #endif
    let base = rd32(UInt32(LM_ScrnBase)), rb = qd_screen_row_bytes()
    func rows() -> [UInt8] { Array(UnsafeBufferPointer(start: gptr(base + UInt32(y) * rb), count: Int(rb) * Int(h))) }
    let before = rows()
    var shown = [UInt8](repeating: 0, count: Int(w * h * 4))
    machine_screen_rgba(x, y, w, h, &shown)
    draw()
    let untouched = rows() == before
    let ow = Int32((Double(w) * scale).rounded()), oh = Int32((Double(h) * scale).rounded())
    var gpu = [UInt8](repeating: 0, count: Int(ow * oh * 4))
    guard present_offscreen(Double(x), Double(y), Double(w), Double(h), ow, oh, nil, false, &gpu) else { return nil }
    late_frames_finish()
    var cpu = [UInt8](repeating: 0, count: Int(w * h * 4))
    machine_screen_rgba(x, y, w, h, &cpu)
    var after = [UInt8](repeating: 0, count: Int(ow * oh * 4))
    _ = present_offscreen(Double(x), Double(y), Double(w), Double(h), ow, oh, nil, false, &after)
    return (gpu, cpu, after, shown, untouched)
}

extension BlueBox {
    /// The screen on the host's display (present.h): which rows changed,
    /// their conversion on the CPU, and the GPU's drawing of them, which
    /// at 1x must be machine_screen_rgba's pixels exactly.
    @Suite struct Presenting {
        func screenSize() -> (Int32, Int32) {
            var w: Int32 = 0, h: Int32 = 0
            machine_screen_size(&w, &h)
            return (w, h)
        }

        func cpu(_ x: Int32, _ y: Int32, _ w: Int32, _ h: Int32) -> [UInt8] {
            var px = [UInt8](repeating: 0, count: Int(w) * Int(h) * 4)
            machine_screen_rgba(x, y, w, h, &px)
            return px
        }

        func gpu(_ x: Double, _ y: Double, _ w: Double, _ h: Double, _ ow: Int, _ oh: Int,
                 shape: [UInt8]? = nil, desktop: Bool = false) -> [UInt8]? {
            var px = [UInt8](repeating: 0, count: ow * oh * 4)
            let ok = shape.map { s in s.withUnsafeBufferPointer { present_offscreen(x, y, w, h, Int32(ow), Int32(oh), $0.baseAddress, desktop, &px) } }
                ?? present_offscreen(x, y, w, h, Int32(ow), Int32(oh), nil, desktop, &px)
            return ok ? px : nil
        }

        /// Every byte of the screen something, and every colour of the
        /// video hardware's table.
        func scramble(seed: UInt32 = 1) {
            let (_, h) = screenSize()
            let base = rd32(UInt32(LM_ScrnBase)), n = qd_screen_row_bytes() * UInt32(h)
            var v = seed
            for i in 0..<n {
                v = v &* 1_664_525 &+ 1_013_904_223
                wr8(base + i, UInt8(truncatingIfNeeded: v >> 24))
            }
            for i in 0..<256 {
                let rgb: [UInt16] = [UInt16(i * 257), UInt16((255 - i) * 257), UInt16((i * 7 & 255) * 257)]
                rgb.withUnsafeBufferPointer { qd_screen_set_hw_entry(Int32(i), $0.baseAddress!) }
            }
        }

        func paths() -> [String] {
            presentPaths.filter { present_force_path($0) }
        }

        // MARK: Changed rows

        @Test func changedRowsAreBands() {
            launchTestApp()
            _ = initToolbox()
            let (w, h) = screenSize()
            var shadow = [UInt8](repeating: 0, count: machine_screen_shadow_size(0, 0, w, h))
            var bands = [Int32](repeating: 0, count: 16)
            func changed() -> [Int32] {
                machine_screen_publish() // as the machine's slice ends
                let n = shadow.withUnsafeMutableBufferPointer { s in
                    bands.withUnsafeMutableBufferPointer { machine_screen_changed_rows(0, 0, w, h, s.baseAddress!, s.count, $0.baseAddress!, 8) }
                }
                return Array(bands.prefix(Int(n) * 2))
            }
            #expect(changed() == [0, h], "the first time, everything")
            #expect(changed() == [])
            let base = rd32(UInt32(LM_ScrnBase)), rb = qd_screen_row_bytes()
            // The Toolbox's own writes.
            wr8(base + 100 * rb + 3, rd8(base + 100 * rb + 3) ^ 1)
            wr8(base + 101 * rb + 9, rd8(base + 101 * rb + 9) ^ 1)
            wr8(base + 300 * rb, rd8(base + 300 * rb) ^ 1)
            #expect(changed() == [100, 102, 300, 301])
            // QuickDraw's.
            let r = tb_NewPtr(8, false, true)
            wr16(r, 50); wr16(r + 2, 10); wr16(r + 4, 60); wr16(r + 6, 40)
            tb_InvertRect(r)
            #expect(changed() == [50, 60])
            // The processor's own stores: MOVE.B #$5A,(A0) and (A0+row).
            let a = base + 200 * rb + 7
            let reason = run68k([0x207C, UInt16(a >> 16), UInt16(a & 0xFFFF), // MOVEA.L #a,A0
                                 0x10BC, 0x005A,                                // MOVE.B #$5A,(A0)
                                 0x117C, 0x005A, UInt16(rb),                    // MOVE.B #$5A,(rb,A0)
                                 0xA9F4])
            #expect(reason.contains("ExitToShell"))
            #expect(changed() == [200, 202])
            // More bands than asked for: the last widens.
            for y in stride(from: 0, to: 40, by: 2) { wr8(base + UInt32(y) * rb, rd8(base + UInt32(y) * rb) ^ 0xFF) }
            #expect(changed() == [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 39])
            // The page shown moved: everything.
            qd_screen_set_display_base(base + rb)
            #expect(changed() == [0, h])
            qd_screen_set_display_base(base)
            #expect(changed() == [0, h])
        }

        @Test func bandsConvertAsTheWholeRect() {
            launchTestApp()
            _ = initToolbox()
            #expect(qd_screen_set_depth(8))
            scramble()
            let x: Int32 = 30, y: Int32 = 40, w: Int32 = 200, h: Int32 = 100
            var shape = [UInt8](repeating: 1, count: Int(w * h))
            for k in stride(from: 0, to: shape.count, by: 7) { shape[k] = 0 }
            var want = cpu(x, y, w, h)
            for k in 0..<shape.count where shape[k] == 0 { want.replaceSubrange(k * 4..<k * 4 + 4, with: [0, 0, 0, 0]) }
            var got = [UInt8](repeating: 0xEE, count: Int(w * h) * 4)
            let bands: [Int32] = [0, 50, 60, 70, 130, 500]
            machine_screen_rgba_bands(x, y, w, h, bands, 3, shape, false, &got)
            for r in 0..<Int(h) {
                let row = Int(y) + r
                let inBand = (row >= 40 && row < 50) || (row >= 60 && row < 70) || (row >= 130 && row < 140)
                let slice = got[r * Int(w) * 4..<(r + 1) * Int(w) * 4]
                if inBand {
                    #expect(Array(slice) == Array(want[r * Int(w) * 4..<(r + 1) * Int(w) * 4]), "row \(row)")
                } else {
                    #expect(slice.allSatisfy { $0 == 0xEE }, "row \(row) untouched")
                }
            }
        }

        // MARK: The GPU's pixels

        @Test(arguments: [Int32(1), 2, 4, 8, 16, 32]) func everyDepthAsTheCPUShowsIt(depth: Int32) throws {
            guard present_start() else { return } // no GPU here: the CPU path
            launchTestApp()
            _ = initToolbox()
            #expect(qd_screen_set_depth(depth))
            scramble(seed: UInt32(depth))
            let (w, h) = screenSize()
            for p in paths() {
                #expect(present_force_path(p))
                #expect(gpu(0, 0, Double(w), Double(h), Int(w), Int(h)) == cpu(0, 0, w, h), "\(p) at \(depth) bits")
                #expect(String(cString: present_path()) == p, "no fallback")
                // A part, and one reaching off the screen (white there).
                #expect(gpu(100, 50, 300, 200, 300, 200) == cpu(100, 50, 300, 200), "\(p) part")
                #expect(gpu(Double(w) - 20, Double(h) - 10, 40, 30, 40, 30) == cpu(w - 20, h - 10, 40, 30), "\(p) edge")
            }
            #expect(present_force_path(presentPaths[0]) || present_force_path("shared"))
        }

        #if os(Linux)
        /// The probe's ladder (BLUEBOX_PRESENT_GL_PROBE): every step right
        /// on a working driver, the screen shader's two forms at every
        /// depth among them.
        @Test func theProbePasses() throws {
            guard present_start() else { return }
            #expect(present_gl_probe() == 0)
        }
        #endif

        @Test func gammaFadesBrightnessAndMasks() throws {
            guard present_start() else { return }
            launchTestApp()
            _ = initToolbox()
            #expect(qd_screen_set_depth(8))
            scramble(seed: 9)
            let (w, h) = screenSize()
            video_fade(40, 0)
            qd_screen_set_brightness(100)
            defer {
                video_fade(100, 0)
                qd_screen_set_brightness(255)
            }
            #expect(gpu(0, 0, Double(w), Double(h), Int(w), Int(h)) == cpu(0, 0, w, h))
            // A window's shape and the desktop left out.
            let x: Int32 = 64, y: Int32 = 30, sw: Int32 = 128, sh: Int32 = 90
            var shape = [UInt8](repeating: 1, count: Int(sw * sh))
            for k in 0..<shape.count where (k % 13) < 3 { shape[k] = 0 }
            var want = [UInt8](repeating: 0, count: Int(sw * sh) * 4)
            let all: [Int32] = [0, h]
            machine_screen_rgba_bands(x, y, sw, sh, all, 1, shape, true, &want)
            #expect(gpu(Double(x), Double(y), Double(sw), Double(sh), Int(sw), Int(sh), shape: shape, desktop: true) == want)
        }

        /// The processor's conversion in each vector form (qd_simd.c) is the
        /// C loops', at every depth, with and without a fade's table and
        /// the screen dimmed, the whole screen and a part off its edge.
        @Test func everyVectorFormConvertsAsTheCLoops() {
            launchTestApp()
            _ = initToolbox()
            let was = qd_simd_level()
            defer {
                _ = qd_simd_force(was)
                video_fade(100, 0)
                qd_screen_set_brightness(255)
            }
            for depth: Int32 in [1, 2, 4, 8, 16, 32] {
                #expect(qd_screen_set_depth(depth))
                scramble(seed: UInt32(depth))
                let (w, h) = screenSize()
                // A fade's table, After Dark's dimming, both and neither.
                for (fade, bright): (Int32, Int32) in [(100, 255), (40, 255), (100, 100), (40, 177), (100, 0)] {
                    video_fade(fade, 0)
                    qd_screen_set_brightness(bright)
                    _ = qd_simd_force(Int32(QD_SIMD_C))
                    let whole = cpu(0, 0, w, h), part = cpu(-5, 3, 77, 40)
                    for l in 1..<Int32(QD_SIMD_COUNT) where qd_simd_has(l) {
                        _ = qd_simd_force(l)
                        let name = String(cString: qd_simd_name(l)), what = "fade \(fade), brightness \(bright)"
                        #expect(cpu(0, 0, w, h) == whole, "\(name) at \(depth) bits, \(what)")
                        #expect(cpu(-5, 3, 77, 40) == part, "\(name) at \(depth) bits, \(what), off the edge")
                    }
                }
            }
        }

        /// A held window move's conversion (present_hold_rgba, the CPU path
        /// while a window is dragged) in each vector form is the pixel at a
        /// time way's, at every depth, faded and dimmed: the screen held,
        /// a part reaching off its edge, and the moved window's own page
        /// where it was and where it went.
        @Test func aHeldMoveConvertsAsThePixelLoop() {
            launchTestApp()
            _ = initToolbox()
            let was = qd_simd_level()
            defer {
                present_hold_end()
                _ = qd_simd_force(was)
                video_fade(100, 0)
                qd_screen_set_brightness(255)
            }
            func held(_ x: Int32, _ y: Int32, _ w: Int32, _ h: Int32) -> [UInt8]? {
                var px = [UInt8](repeating: 0, count: Int(w) * Int(h) * 4)
                // In two bands, as a presenter asks for the rows it needs.
                let half = y + h / 2
                guard present_hold_rgba(x, y, w, h, y, half, &px), present_hold_rgba(x, y, w, h, half, y + h, &px) else {
                    return nil
                }
                return px
            }
            for depth: Int32 in [1, 2, 4, 8, 16, 32] {
                #expect(qd_screen_set_depth(depth))
                scramble(seed: UInt32(depth) + 40)
                let (w, h) = screenSize()
                let n = Int(qd_screen_row_bytes()) * Int(h), base = rd32(UInt32(LM_ScrnBase))
                func page(_ flip: UInt8) -> UnsafeMutablePointer<UInt8> {
                    let p = bb_host_malloc(n)!.assumingMemoryBound(to: UInt8.self)
                    for i in 0..<n { p[i] = gptr(base + UInt32(i))!.pointee ^ flip }
                    return p
                }
                // A window at (40, 30) 200 by 120, moved by (-60, 25): its
                // own page another picture than the screen's.
                present_hold_begin(page(0), page(0x5A), 40, 30, 200, 120)
                present_hold_moved(-60, 25)
                for (fade, bright): (Int32, Int32) in [(100, 255), (40, 255), (100, 100), (40, 177), (100, 0)] {
                    video_fade(fade, 0)
                    qd_screen_set_brightness(bright)
                    let rects: [(Int32, Int32, Int32, Int32)] = [(0, 0, w, h), (-5, 3, 77, 40), (w - 20, h - 10, 40, 30),
                                                                 (40, 30, 200, 120), (-20, 55, 200, 120)]
                    _ = qd_simd_force(Int32(QD_SIMD_C))
                    let want = rects.map { held($0.0, $0.1, $0.2, $0.3) }
                    #expect(want.allSatisfy { $0 != nil })
                    for l in 1..<Int32(QD_SIMD_COUNT) where qd_simd_has(l) {
                        _ = qd_simd_force(l)
                        let name = String(cString: qd_simd_name(l)), what = "fade \(fade), brightness \(bright)"
                        for (r, rect) in rects.enumerated() {
                            #expect(held(rect.0, rect.1, rect.2, rect.3) == want[r], "\(name) at \(depth) bits, \(what), \(rect)")
                        }
                    }
                }
                present_hold_end()
            }
        }

        @Test func aCompactMacsScreenOffItsPage() throws {
            guard present_start() else { return }
            withMachine("plus") {
                launchTestApp()
                _ = initToolbox()
                scramble(seed: 3)
                let (w, h) = screenSize()
                let base = rd32(UInt32(LM_ScrnBase))
                #expect(base & 0x3FFF != 0, "the test wants a screen inside a page")
                for p in paths() {
                    #expect(present_force_path(p))
                    #expect(gpu(0, 0, Double(w), Double(h), Int(w), Int(h)) == cpu(0, 0, w, h), "\(p)")
                    #expect(String(cString: present_path()) == p, "no fallback")
                    // The alternate page, $8000 below.
                    qd_screen_set_display_base(base - 0x8000)
                    #expect(gpu(0, 0, Double(w), Double(h), Int(w), Int(h)) == cpu(0, 0, w, h), "\(p) alternate")
                    qd_screen_set_display_base(base)
                }
            }
        }

        @Test func aMacIIsSlotScreen() throws {
            guard present_start() else { return }
            withMachine("macii") {
                launchTestApp()
                _ = initToolbox()
                scramble(seed: 4)
                let (w, h) = screenSize()
                for p in paths() {
                    #expect(present_force_path(p))
                    #expect(gpu(0, 0, Double(w), Double(h), Int(w), Int(h)) == cpu(0, 0, w, h), "\(p)")
                    #expect(String(cString: present_path()) == p, "no fallback")
                }
            }
        }

        /// 1, 2 and 3 are whole pixels; 1.5 keeps every pixel's middle its
        /// own colour, blending only at the edges.
        @Test(arguments: [1.0, 1.5, 2.0, 3.0]) func scales(scale: Double) throws {
            guard present_start() else { return }
            launchTestApp()
            _ = initToolbox()
            #expect(qd_screen_set_depth(32))
            scramble(seed: 5)
            let sw: Int32 = 64, sh: Int32 = 48
            let ow = Int(Double(sw) * scale), oh = Int(Double(sh) * scale)
            let src = cpu(10, 10, sw, sh)
            guard let out = gpu(10, 10, Double(sw), Double(sh), ow, oh) else {
                Issue.record("no picture")
                return
            }
            let r = 0.5 - 0.5 / scale
            var exact = 0, blended = 0
            for oy in 0..<oh {
                for ox in 0..<ow {
                    let tx = (Double(ox) + 0.5) / scale, ty = (Double(oy) + 0.5) / scale
                    let fx = tx - tx.rounded(.down) - 0.5, fy = ty - ty.rounded(.down) - 0.5
                    let sx = Int(tx), sy = Int(ty)
                    let o = (oy * ow + ox) * 4
                    let got = Array(out[o..<o + 4])
                    if abs(fx) <= r + 1e-6 && abs(fy) <= r + 1e-6 {
                        let s = (sy * Int(sw) + sx) * 4
                        #expect(got == Array(src[s..<s + 4]), "at \(ox),\(oy) of \(scale)x")
                        exact += 1
                    } else {
                        // Between its neighbours'.
                        var lo = [255, 255, 255], hi = [0, 0, 0]
                        for ny in max(sy - 1, 0)...min(sy + 1, Int(sh) - 1) {
                            for nx in max(sx - 1, 0)...min(sx + 1, Int(sw) - 1) {
                                for k in 0..<3 {
                                    let v = Int(src[(ny * Int(sw) + nx) * 4 + k])
                                    lo[k] = min(lo[k], v)
                                    hi[k] = max(hi[k], v)
                                }
                            }
                        }
                        for k in 0..<3 { #expect(Int(got[k]) >= lo[k] - 1 && Int(got[k]) <= hi[k] + 1) }
                        blended += 1
                    }
                }
            }
            if scale == scale.rounded() { #expect(blended == 0) }
            #expect(exact > ow * oh / 4)
        }

        // MARK: Rootless windows' kept pixels

        /// The rect of a picture that changed (what goes up to the GPU).
        @Test func changedRect() {
            var copy = [UInt8](repeating: 0, count: 8 * 6 * 4)
            var now = copy
            var r: [Int32] = [0, 0, 0, 0]
            #expect(present_rect_update(&copy, now, 8, 6, 4, &r) == false)
            #expect(r == [0, 0, 0, 0])
            now[(2 * 8 + 3) * 4 + 1] = 9 // (3, 2)
            now[(4 * 8 + 5) * 4 + 3] = 9 // (5, 4)
            #expect(present_rect_update(&copy, now, 8, 6, 4, &r))
            #expect(r == [3, 2, 6, 5])
            #expect(copy == now)
            now[(0 * 8 + 7) * 4] = 1 // widened over what is still to go up
            #expect(present_rect_update(&copy, now, 8, 6, 4, &r))
            #expect(r == [3, 0, 8, 5])
        }

        /// Rootless, where a window's mask is 2 (a window in front covers
        /// it, or it waits for its update) the GPU shows the window's kept
        /// pixels, white where it has none, as the CPU path does
        /// (machine_screen_rgba_bands keeping what machine_window_kept put
        /// there), at 1x and scaled; and only what changed goes up.
        @Test(arguments: [1.0, 2.0, 1.5]) func keptPixelsUnderAWindowInFront(scale: Double) throws {
            guard present_start() else { return }
            launchTestApp()
            _ = initToolbox()
            #expect(qd_screen_set_depth(8))
            scramble(seed: 11)
            let x: Int32 = 40, y: Int32 = 24, sw = 96, sh = 64
            var mask = [UInt8](repeating: 1, count: sw * sh)
            for k in 0..<mask.count where (k % 17) < 2 { mask[k] = 0 }
            for yy in 20..<50 { for xx in 30..<80 { mask[yy * sw + xx] = 2 } } // under the window in front
            var kept = [UInt32](repeating: 0, count: sw * sh)
            for yy in 20..<50 { for xx in 30..<70 { kept[yy * sw + xx] = 0xFF00_0000 | UInt32(xx * 3) << 16 | UInt32(yy * 5) << 8 | 0x40 } }
            // (70..<80: nothing kept: white)
            func want(_ kept: [UInt32]) -> [UInt8] {
                var out = kept.withUnsafeBytes { [UInt8]($0) }
                let all: [Int32] = [y, y + Int32(sh)]
                machine_screen_rgba_bands(x, y, Int32(sw), Int32(sh), all, 1, mask, false, &out)
                return out
            }
            let (made, layer) = testSurface()
            let s = try #require(made)
            defer { present_surface_free(s); _ = layer }
            present_surface_set_visible(s, false) // (no refresh draws it)
            let ow = Int(Double(sw) * scale), oh = Int(Double(sh) * scale)
            present_surface_set(s, Double(x), Double(y), Double(sw), Double(sh), Int32(ow), Int32(oh))
            present_surface_set_shape(s, mask, Int32(sw), Int32(sh))
            func setKept() { kept.withUnsafeBytes { present_surface_set_kept(s, $0.baseAddress!.assumingMemoryBound(to: UInt8.self), Int32(sw), Int32(sh)) } }
            func draw() -> ([UInt8], [Int32]) {
                var px = [UInt8](repeating: 0, count: ow * oh * 4), up: [Int32] = [0, 0, 0, 0]
                #expect(present_surface_offscreen(s, Int32(ow), Int32(oh), &px, &up))
                return (px, up)
            }
            /// At whole scales every pixel is its source's; at others the
            /// middles of the pixels are (the sharp filter's flat squares).
            func check(_ got: [UInt8], _ want: [UInt8], _ what: String) {
                var bad = 0
                for oy in 0..<oh {
                    for ox in 0..<ow {
                        let tx = (Double(ox) + 0.5) / scale, ty = (Double(oy) + 0.5) / scale
                        let fx = tx - tx.rounded(.down) - 0.5, fy = ty - ty.rounded(.down) - 0.5
                        let r = 0.5 - 0.5 / scale
                        guard abs(fx) <= r + 1e-6 && abs(fy) <= r + 1e-6 else { continue }
                        let o = (oy * ow + ox) * 4, i = (Int(ty) * sw + Int(tx)) * 4
                        if got[o..<o + 4] != want[i..<i + 4] { bad += 1 }
                    }
                }
                #expect(bad == 0, "\(what) at \(scale)x")
            }
            // No kept pixels yet: white where the mask is 2.
            var (px, up) = draw()
            #expect(up == [0, 0, 0, 0])
            check(px, want([UInt32](repeating: 0, count: sw * sh)), "nothing kept")
            // Kept: all of it goes up once.
            setKept()
            (px, up) = draw()
            #expect(up == [0, 0, Int32(sw), Int32(sh)])
            check(px, want(kept), "kept")
            (px, up) = draw()
            #expect(up == [0, 0, 0, 0], "nothing changed, nothing goes up")
            // The window draws in its covered part: that rect alone goes up.
            for yy in 30..<33 { for xx in 40..<45 { kept[yy * sw + xx] = 0xFF12_3456 } }
            setKept()
            (px, up) = draw()
            #expect(up == [40, 30, 5, 3])
            check(px, want(kept), "changed")
            // The same again, and a new mask with the same kept pixels.
            setKept()
            for yy in 20..<50 { mask[yy * sw + 30] = 1 }
            present_surface_set_shape(s, mask, Int32(sw), Int32(sh))
            (px, up) = draw()
            #expect(up == [0, 0, 0, 0])
            check(px, want(kept), "uncovered")
            // None: white again.
            present_surface_set_kept(s, nil, 0, 0)
            kept = [UInt32](repeating: 0, count: sw * sh)
            (px, _) = draw()
            check(px, want(kept), "none")
        }

        // MARK: Guest memory moving

        /// The arena's pages mapped again (mem_discard over the screen) while
        /// the GPU reads it in place: the read is waited for and the buffer
        /// made again, never left reading pages gone.
        @Test func memoryRemappedWhilePresenting() throws {
            guard present_start(), present_force_path(presentPaths[0]) else { return }
            defer { _ = present_force_path(presentPaths[0]) }
            launchTestApp()
            _ = initToolbox()
            #expect(qd_screen_set_depth(32))
            let (w, h) = screenSize()
            let base = rd32(UInt32(LM_ScrnBase)), len = qd_screen_row_bytes() * UInt32(h)
            final class Flag: @unchecked Sendable { var stop = false; var frames = 0 }
            let flag = Flag()
            let done = DispatchSemaphore(value: 0)
            Thread.detachNewThread {
                var px = [UInt8](repeating: 0, count: 256 * 256 * 4)
                while !flag.stop {
                    _ = present_offscreen(0, 0, 256, 256, 256, 256, nil, false, &px)
                    flag.frames += 1
                    usleep(500) // a refresh's pace, not a tight loop holding the lock
                }
                done.signal()
            }
            // Discards while frames are being drawn, until enough of each.
            var i = 0
            let start = present_now_ns()
            while (i < 40 || flag.frames < 20) && present_now_ns() - start < 10_000_000_000 {
                mem_discard(base, len)
                wr32(base + UInt32(i % 256) * 4, 0x00FF_00FF)
                i += 1
                usleep(200)
            }
            flag.stop = true
            done.wait()
            #expect(flag.frames > 0)
            scramble(seed: 11)
            #expect(gpu(0, 0, Double(w), Double(h), Int(w), Int(h)) == cpu(0, 0, w, h))
        }

        // MARK: Frame pacing on the refreshes

        /// A trial timed on the wall clock, run again until it is on time,
        /// at most `tries` times: a loaded host (a full `swift test` beside
        /// other builds) keeps a thread off the processor for tens of
        /// milliseconds now and then, a pacing fault every time.  Nil once
        /// a trial was on time, else the last one's complaint.
        func onTimeOnce(_ tries: Int = 20, _ trial: () -> String?) -> String? {
            var last: String?
            for _ in 0..<tries {
                last = trial()
                if last == nil { return nil }
            }
            return last
        }

        /// How long refreshes count as coming (present.c's LIVE_NS) and a
        /// wait for one lasts at most (machine.c's two wall-clock refreshes).
        let liveNs: UInt64 = 50_000_000, waitLimitNs: UInt64 = 2_000_000_000 / 60

        /// A shown surface and refreshes coming: pacing goes by them, a wait
        /// ends when the refresh has read the screen; with the refreshes
        /// stopped it ends anyway, on the wall clock.
        @Test func pacingWaitsForTheRefreshAndNeverForever() throws {
            guard present_start() else { return }
            launchTestApp()
            _ = initToolbox()
            let (s, layer) = testSurface()
            defer { present_surface_free(s); _ = layer }
            present_surface_set(s, 0, 0, 64, 64, 64, 64)
            final class Flag: @unchecked Sendable { var stop = false }
            let flag = Flag()
            let ticker = DispatchSemaphore(value: 0)
            // The display link's thread, at the QoS of the presenter's.
            let link = Thread {
                while !flag.stop {
                    present_vsync(60)
                    usleep(16_000)
                }
                ticker.signal()
            }
            link.qualityOfService = .userInteractive
            let first = present_vsync_seq()
            link.start()
            // Coming: a few begun and read, the latest too (the first few
            // can take seconds, GL's shaders made by an emulated host's
            // llvmpipe as the surface is first drawn).
            func coming() -> Bool {
                let seq = present_vsync_seq()
                return present_live() && seq > first + 3 && present_read_done(seq)
            }
            let deadline = Date().addingTimeInterval(30)
            var came = coming()
            while !came && Date() < deadline {
                usleep(1000)
                came = coming()
            }
            #expect(came, "no refreshes")
            // Over once the next refresh has read the screen: within a
            // refresh (16 ms) and its read, before the wall clock's limit.
            let late = onTimeOnce {
                let (waited, read, early) = onMachineThread { () -> (UInt64, Bool, Bool) in
                    let seq = present_vsync_seq()
                    let t0 = present_now_ns()
                    _ = machine_pace_wait_vsync(seq + 1)
                    let waited = present_now_ns() - t0, read = present_read_done(seq + 1)
                    // Still live with no refresh begun since: live all along.
                    return (waited, read, !read && waited < waitLimitNs && present_vsync_seq() == seq && present_live())
                }
                // However late the threads ran: not over without the read
                // while the refreshes came, before the limit.
                #expect(!early, "the wait ended before the refresh read the screen, \(waited) ns in")
                if !read { return "the refreshes lapsed: the wait ended without one" }
                return waited < 30_000_000 ? nil : "waited \(waited) ns"
            }
            #expect(late == nil, "\(late ?? "")")
            flag.stop = true
            ticker.wait()
            // Stopped: no refresh begun for longer than they count as coming
            // (one asked for before the stop may still be on its way).
            let stopped = Date().addingTimeInterval(10)
            var seq: UInt64
            repeat {
                seq = present_vsync_seq()
                usleep(useconds_t(liveNs / 1000) + 10_000)
            } while present_vsync_seq() != seq && Date() < stopped
            #expect(!present_live(), "no refreshes: the wall clock")
            // ... and a wait for one over at once, not at the limit.
            let stuck = onTimeOnce {
                let waited = onMachineThread { () -> UInt64 in
                    let t1 = present_now_ns()
                    _ = machine_pace_wait_vsync(present_vsync_seq() + 5)
                    return present_now_ns() - t1
                }
                return waited < 30_000_000 ? nil : "waited \(waited) ns"
            }
            #expect(stuck == nil, "\(stuck ?? "")")
            // Hidden: a refresh begun after it has nothing shown: not live.
            let shown = Date().addingTimeInterval(10)
            present_vsync(60)
            present_surface_set_visible(s, false)
            let hidden = present_vsync_seq()
            present_vsync(60)
            while !(present_vsync_seq() > hidden && present_read_done(present_vsync_seq())) && Date() < shown {
                usleep(1000)
            }
            #expect(present_vsync_seq() > hidden)
            #expect(!present_live())
        }

        /// The CPU path's refreshes pace a program as the GPU's do: live
        /// while they come and something is seen, a wait over once the
        /// refresh has read (converted) the screen and not before, so the
        /// program's frames and the host's looks take turns.
        @Test func cpuRefreshesPaceTheProgram() throws {
            launchTestApp()
            _ = initToolbox()
            final class Box: @unchecked Sendable { var readAt: UInt64 = 0 }
            let late = onTimeOnce { () -> String? in
                // A refresh begun and not yet read holds a program waiting for it.
                let box = Box()
                let done = DispatchSemaphore(value: 0)
                // The host's refresh, on the display link's thread.
                let link = Thread {
                    usleep(4000)
                    let seq = present_cpu_refresh_begin()
                    usleep(6000) // the rows converted
                    box.readAt = present_now_ns()
                    present_cpu_refresh_done(seq, true)
                    done.signal()
                }
                link.qualityOfService = .userInteractive
                // Refreshes that came lately and were seen: live (if the
                // machine's thread is kept waiting 50 ms after them, not).
                let (live, target, tb, t0, t1) = onMachineThread { () -> (Bool, UInt64, UInt64, UInt64, UInt64) in
                    var tb: UInt64 = 0
                    for _ in 0..<3 {
                        tb = present_now_ns()
                        present_cpu_refresh_done(present_cpu_refresh_begin(), true)
                        usleep(5000)
                    }
                    let live = present_live(), target = present_vsync_seq() + 1
                    let t0 = present_now_ns()
                    link.start()
                    _ = machine_pace_wait_vsync(target)
                    return (live, target, tb, t0, present_now_ns())
                }
                done.wait()
                // However late the threads ran: live within 50 ms of the last
                // refresh, the read done, and the wait not over before it
                // unless at the limit or with the refreshes lapsed.
                #expect(live || t0 - tb >= liveNs, "not live \(t0 - tb) ns after a refresh")
                #expect(present_read_done(target))
                #expect(t1 >= box.readAt || t1 - t0 >= waitLimitNs || t1 - tb >= liveNs,
                        "the wait ended before the read, \(t1 - t0) ns in")
                if !live { return "no refresh lately: the machine's thread was late" }
                if t1 < box.readAt { return "the refresh was late: the wait ended without it" }
                return t1 - t0 < 30_000_000 ? nil : "waited \(t1 - t0) ns"
            }
            #expect(late == nil, "\(late ?? "")")
            // Nothing seen: not live, and the next wait is the wall clock's.
            // Seen again, then the refreshes stop: the wall clock after 50 ms.
            let (unseen, seen, age) = onMachineThread { () -> (Bool, Bool, UInt64) in
                present_cpu_refresh_done(present_cpu_refresh_begin(), false)
                let unseen = present_live()
                let tb = present_now_ns()
                present_cpu_refresh_done(present_cpu_refresh_begin(), true)
                return (unseen, present_live(), present_now_ns() - tb)
            }
            #expect(!unseen)
            #expect(seen || age >= liveNs, "not live \(age) ns after a refresh")
            usleep(60_000)
            #expect(!present_live())
        }
    }
}

extension BlueBox {
    /// BLUEBOX_PRESENT_BENCH=1: each way of presenting timed per frame, at
    /// the sizes of a few displays, for a frame that changed nothing, one
    /// that changed 16 rows and one that changed every row (printed;
    /// nothing checked).  hold: from the refresh to its read of the screen
    /// done (what a paced program waits); cpu: processor time a frame (the
    /// presenter's thread, or the converting thread on the CPU path);
    /// publish: the emulator thread's own time a frame, telling the
    /// presenters which rows changed (machine_screen_publish).
    @Suite struct PresentBench {
        @Test func timings() throws {
            guard ProcessInfo.processInfo.environment["BLUEBOX_PRESENT_BENCH"] == "1" else { return }
            defer { machine_set_screen(1024, 768) }
            func ms(_ ns: UInt64) -> Double { Double(ns) / 1e6 }
            func median(_ a: [Double]) -> Double { a.isEmpty ? 0 : a.sorted()[a.count / 2] }
            func pad(_ s: String, _ n: Int) -> String { s.padding(toLength: n, withPad: " ", startingAt: 0) }
            func threadCPU() -> UInt64 { threadCPUNanoseconds() }
            print("size       depth  path       frame       hold ms   cpu ms   publish ms")
            for (w, h, d) in [(1024, 768, 8), (1024, 768, 16), (1024, 768, 32), (2560, 1440, 32)] {
                machine_set_screen(Int32(w), Int32(h))
                launchTestApp()
                _ = initToolbox()
                #expect(qd_screen_set_depth(Int32(d)))
                let base = rd32(UInt32(LM_ScrnBase)), rb = qd_screen_row_bytes()
                // A frame: the program ran (its count moved on) and wrote rows,
                // each frame's bytes new.
                var serial = 0
                var publish = [Double]()
                func frame(_ rows: Int, _ f0: Int) {
                    serial += 1
                    let f = serial
                    g_cpu!.pointee.icount += 1
                    for r in 0..<rows {
                        let y = rows >= h ? r : (r * 37 + f * 5) % h
                        wr8(base + UInt32(y) * rb + UInt32((f * 13 + r) % Int(rb)), UInt8(truncatingIfNeeded: f &+ r &+ 1))
                    }
                    let t = threadCPU()
                    benchPublish()
                    publish.append(ms(threadCPU() - t))
                }
                let kinds: [(String, Int)] = [("unchanged", 0), ("16 rows", 16), ("all rows", h)]
                // The CPU path: the changed rows found and converted, and the
                // image's own copy, on the thread that shows them.
                var shadow = [UInt8](repeating: 0, count: machine_screen_shadow_size(0, 0, Int32(w), Int32(h)))
                var bands = [Int32](repeating: 0, count: 64)
                var rgba = [UInt8](repeating: 0, count: w * h * 4)
                func cpuFrame() {
                    let n = shadow.withUnsafeMutableBufferPointer { s in
                        bands.withUnsafeMutableBufferPointer {
                            machine_screen_changed_rows(0, 0, Int32(w), Int32(h), s.baseAddress!, s.count, $0.baseAddress!, 32)
                        }
                    }
                    if n > 0 {
                        rgba.withUnsafeMutableBytes { raw in
                            machine_screen_rgba_bands(0, 0, Int32(w), Int32(h), bands, n, nil, false,
                                                      raw.baseAddress!.assumingMemoryBound(to: UInt8.self))
                        }
                        _ = rgba.withUnsafeBytes { Data($0) }
                    }
                }
                cpuFrame()
                for (name, rows) in kinds {
                    var cpu = [Double]()
                    publish = []
                    for f in 0..<30 {
                        frame(rows, f)
                        let t = threadCPU()
                        cpuFrame()
                        cpu.append(ms(threadCPU() - t))
                    }
                    print(String(format: "%4dx%-4d  %2d    %@  %@  %@   %7.3f   %7.4f", w, h, d, pad("cpu", 9), pad(name, 10),
                                 pad("-", 7), median(cpu), median(publish)))
                }
                guard present_start() else { continue }
                for p in presentPaths where present_force_path(p) {
                    let (s, layer) = testSurface()
                    present_surface_set(s, 0, 0, Double(w), Double(h), Int32(w * 2), Int32(h * 2))
                    func refresh() -> (Double, Double) {
                        if linuxPresent { // drawn there and then, on this thread
                            let t = present_now_ns(), c = threadCPU()
                            present_vsync(60)
                            return (ms(present_now_ns() - t), ms(threadCPU() - c))
                        }
                        let seq = present_vsync_seq() + 1
                        let c = present_cpu_ns()
                        let t = present_now_ns()
                        present_vsync(60)
                        while !present_read_done(seq) { usleep(20) }
                        let hold = present_now_ns() - t
                        // The presenter's thread done with the refresh too.
                        var spins = 0
                        while present_cpu_ns() == c && spins < 2000 { usleep(20); spins += 1 }
                        return (ms(hold), ms(present_cpu_ns() - c))
                    }
                    _ = refresh()
                    usleep(16000)
                    for (name, rows) in kinds {
                        var hold = [Double](), cpu = [Double]()
                        publish = []
                        for f in 0..<30 {
                            frame(rows, f)
                            let (hh, cc) = refresh()
                            hold.append(hh)
                            cpu.append(cc)
                            usleep(16000)
                        }
                        print(String(format: "%4dx%-4d  %2d    %@  %@  %7.3f   %7.3f   %7.4f", w, h, d, pad(p, 9), pad(name, 10),
                                     median(hold), median(cpu), median(publish)))
                    }
                    present_surface_free(s)
                    _ = layer
                }
                _ = present_force_path(presentPaths[0])
            }
        }

        /// A held window move's frame on the CPU path (present_hold_rgba
        /// over a 1024x768 screen): the pixel at a time way (the C loops')
        /// against the vector form chosen, plain, faded and dimmed.
        @Test func heldMoveTimings() throws {
            guard ProcessInfo.processInfo.environment["BLUEBOX_PRESENT_BENCH"] == "1" else { return }
            machine_set_screen(1024, 768)
            launchTestApp()
            _ = initToolbox()
            let was = qd_simd_level()
            defer {
                present_hold_end()
                _ = qd_simd_force(was)
                video_fade(100, 0)
                qd_screen_set_brightness(255)
            }
            func median(_ a: [Double]) -> Double { a.sorted()[a.count / 2] }
            print("held move  depth  colour     pixel loop ms  \(String(cString: qd_simd_name(was))) ms")
            var rgba = [UInt8](repeating: 0, count: 1024 * 768 * 4)
            for d: Int32 in [1, 8, 16, 32] {
                #expect(qd_screen_set_depth(d))
                let n = Int(qd_screen_row_bytes()) * 768
                let page = bb_host_malloc(n)!.assumingMemoryBound(to: UInt8.self)
                for i in 0..<n { page[i] = UInt8(truncatingIfNeeded: (i &* 2_654_435_761) >> 13) }
                present_hold_begin(page, nil, 0, 0, 0, 0)
                for (name, fade, bright): (String, Int32, Int32) in [("plain", 100, 255), ("faded", 40, 255),
                                                                     ("dimmed", 100, 100), ("both", 40, 177)] {
                    video_fade(fade, 0)
                    qd_screen_set_brightness(bright)
                    var times = [Double]()
                    for l in [Int32(QD_SIMD_C), was] {
                        _ = qd_simd_force(l)
                        var t = [Double]()
                        for _ in 0..<15 {
                            let c = threadCPUNanoseconds()
                            _ = present_hold_rgba(0, 0, 1024, 768, 0, 768, &rgba)
                            t.append(Double(threadCPUNanoseconds() - c) / 1e6)
                        }
                        times.append(median(t))
                    }
                    print(String(format: "1024x768   %2d     %@  %8.3f       %8.3f", d,
                                 name.padding(toLength: 9, withPad: " ", startingAt: 0), times[0], times[1]))
                }
                present_hold_end()
            }
        }
    }
}

/// The bench's frame told to the presenters, as the end of the machine's
/// slice tells them.
func benchPublish() { machine_screen_publish() }
#endif
