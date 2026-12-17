import CCore
import Foundation
import CPUPPC
import Testing
import Toolbox

/// Helpers for QuickDraw 3D's and RAVE's exports, called as a PowerPC
/// caller would: `args` the general-register slots (a float takes one),
/// `fp` the floating-point registers.
struct Q3Call {
    @discardableResult
    static func call(_ name: String, _ args: [UInt32] = [], fp: [Double] = []) -> UInt32 {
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

    /// The float a call returned (in f1).
    static var f1: Double { ppc_fpr(&g_ppc, 1) }

    static func words(_ values: [UInt32]) -> UInt32 {
        let p = tb_NewPtr(Int32(values.count * 4 + 4), false, true)
        for (i, v) in values.enumerated() { wr32(p + UInt32(4 * i), v) }
        return p
    }

    static func floats(_ values: [Float]) -> UInt32 { words(values.map { $0.bitPattern }) }

    static func float(_ a: UInt32) -> Float { Float(bitPattern: rd32(a)) }
}

extension BlueBox {
    /// RAVE (QuickDraw™ 3D Accelerator) on the host's renderer: the one
    /// engine, a draw context on a memory device, its method table.
    @Suite struct RAVE {
        typealias Q = Q3Call

        /// A 32-bit memory device of w by h and a draw context covering it.
        func context(_ w: Int, _ h: Int, flags: UInt32 = 0) -> (dc: UInt32, pixels: UInt32) {
            let pixels = tb_NewPtr(Int32(w * h * 4), false, true)
            // TQADevice: memory, rowBytes, kQAPixel_RGB32, width, height, baseAddr
            let dev = Q.words([0, UInt32(w * 4), 3, UInt32(w), UInt32(h), pixels])
            let engine = Q.call("QADeviceGetFirstEngine", [dev])
            #expect(engine != 0)
            let rect = Q.words([0, UInt32(w), 0, UInt32(h)]) // left, right, top, bottom
            let out = Q.words([0])
            #expect(Q.call("QADrawContextNew", [dev, rect, 0, engine, flags, out]) == 0)
            let dc = rd32(out)
            #expect(dc != 0)
            return (dc, pixels)
        }

        /// A method of the draw context (TQADrawMethodTag order).
        func method(_ dc: UInt32, _ tag: UInt32) -> UInt32 { rd32(dc + 8 + 4 * tag) }

        func px(_ pixels: UInt32, _ w: Int, _ x: Int, _ y: Int) -> UInt32 { rd32(pixels + UInt32((y * w + x) * 4)) & 0xFFFFFF }

        @Test func engineGestalt() {
            launchTestApp()
            let dev = Q.words([0, 64, 3, 16, 16, tb_NewPtr(1024, false, true)])
            let engine = Q.call("QADeviceGetFirstEngine", [dev])
            #expect(engine != 0)
            // Apple's software engine after it, fast at nothing.
            let sw = Q.call("QADeviceGetNextEngine", [dev, engine])
            #expect(sw != 0 && sw != engine)
            #expect(Q.call("QADeviceGetNextEngine", [dev, sw]) == 0)
            let fast = Q.words([0])
            #expect(Q.call("QAEngineGestalt", [sw, 1 /* FastFeatures */, fast]) == 0 && rd32(fast) == 0)
            #expect(Q.call("QAEngineGestalt", [engine, 1, fast]) == 0 && rd32(fast) & 4 != 0)
            #expect(Q.call("QADeviceGetFirstEngine", [0]) == engine) // any device
            #expect(Q.call("QAEngineCheckDevice", [engine, dev]) == 0)
            let r = Q.words([0, 0])
            #expect(Q.call("QAEngineGestalt", [engine, 0 /* OptionalFeatures */, r]) == 0)
            #expect(rd32(r) & 2 != 0) // kQAOptional_Texture
            #expect(Q.call("QAEngineGestalt", [engine, 5 /* ASCIINameLength */, r]) == 0)
            #expect(rd32(r) > 0)
            #expect(Q.call("QAEngineGestalt", [engine, 999, r]) == 6) // kQAGestaltUnknown
            // A CL8 device isn't one we can draw.
            let cl8 = Q.words([0, 16, 6, 16, 16, tb_NewPtr(256, false, true)])
            #expect(Q.call("QADeviceGetFirstEngine", [cl8]) == 0)
        }

        /// The ATI engine is there only when the program is given it: then
        /// first, saying ATI's vendor, its Rage Pro engine's ID and
        /// revision, and plenty of texture memory; Blue Box's and Apple's
        /// software engine after it.
        @Test func atiEngineOnlyWhenOptedIn() {
            func engines(_ dev: UInt32) -> [UInt32] {
                var all: [UInt32] = []
                var e = Q.call("QADeviceGetFirstEngine", [dev])
                while e != 0 && all.count < 8 {
                    all.append(e)
                    e = Q.call("QADeviceGetNextEngine", [dev, e])
                }
                return all
            }
            func gestalt(_ e: UInt32, _ sel: UInt32) -> UInt32 {
                let r = Q.words([0])
                #expect(Q.call("QAEngineGestalt", [e, sel, r]) == 0)
                return rd32(r)
            }
            machine_set_rave_engine(0)
            launchTestApp()
            let dev = Q.words([0, 64, 3, 16, 16, tb_NewPtr(1024, false, true)])
            let standard = engines(dev)
            #expect(standard.count == 2)
            #expect(standard.allSatisfy { gestalt($0, 2 /* VendorID */) == 0 })
            #expect(machine_rave_engine() == 0)

            machine_set_rave_engine(1)
            defer { machine_set_rave_engine(0) }
            launchTestApp()
            let dev2 = Q.words([0, 64, 3, 16, 16, tb_NewPtr(1024, false, true)])
            let all = engines(dev2)
            #expect(all.count == 3)
            guard all.count == 3 else { return }
            let ati = all[0]
            #expect(gestalt(ati, 2) == 1)   // kQAVendor_ATI
            #expect(gestalt(ati, 3) == 4)   // ATI's engine ID
            #expect(gestalt(ati, 4) == 43)  // revision: ATI RAVE Engine 4.4.3
            #expect(gestalt(ati, 7) >= 8 << 20 && gestalt(ati, 8) >= 8 << 20) // texture memory
            #expect(gestalt(ati, 0) == gestalt(all[1], 0)) // the features Blue Box's engine has
            #expect(gestalt(ati, 1) & 4 != 0)               // fast texturing
            #expect(gestalt(all[1], 2) == 0 && gestalt(all[1], 3) == 0x426C7565) // Blue Box's
            #expect(gestalt(all[2], 3) == 0)                // kQAEngine_AppleSW
            let name = tb_NewPtr(64, true, true)
            #expect(Q.call("QAEngineGestalt", [ati, 6, name]) == 0)
            #expect(String(cString: Array((0..<Int(gestalt(ati, 5))).map { CChar(bitPattern: rd8(name + UInt32($0))) }) + [0])
                        .hasPrefix("ATI 3D Rage Pro"))
            // ATI's selector 1000: the ATI context drawing on a device.
            let r = Q.words([dev2])
            #expect(Q.call("QAEngineGestalt", [ati, 1000, r]) == 0 && rd32(r) == 0)
            let rect = Q.words([0, 16, 0, 16]), out = Q.words([0])
            #expect(Q.call("QADrawContextNew", [dev2, rect, 0, ati, 0, out]) == 0)
            wr32(r, dev2)
            #expect(Q.call("QAEngineGestalt", [ati, 1000, r]) == 0 && rd32(r) == rd32(out))
            #expect(Q.call("QAEngineGestalt", [ati, 1001, r]) == 6) // not known: kQAGestaltUnknown
            #expect(Q.call("QAEngineGestalt", [all[1], 1000, r]) == 6)
            Q.call("QADrawContextDelete", [rd32(out)])
        }

        /// ATI's own tags on an ATI context: its fog mode (numbered its
        /// way), colour, start and end fog as RAVE's do, after which RAVE's
        /// fog tags change nothing; depth writes; the chip ID; others kept.
        /// On Blue Box's engine they are not taken.
        @Test func atiTags() {
            machine_set_rave_engine(1)
            defer { machine_set_rave_engine(0) }
            launchTestApp()
            _ = cfm_ppc_cpu()
            let pixels = tb_NewPtr(16 * 16 * 4, false, true)
            let dev = Q.words([0, 64, 3, 16, 16, pixels])
            let ati = Q.call("QADeviceGetFirstEngine", [dev])
            let rect = Q.words([0, 16, 0, 16]), out = Q.words([0])
            #expect(Q.call("QADrawContextNew", [dev, rect, 0, ati, 0, out]) == 0)
            let dc = rd32(out)
            func setInt(_ tag: UInt32, _ v: UInt32) { _ = ppc_call(method(dc, 1), [dc, tag, v], 3) }
            func getInt(_ tag: UInt32) -> UInt32 { ppc_call(method(dc, 4), [dc, tag], 2) }
            func setFloat(_ tag: UInt32, _ v: Double) {
                ppc_set_fpr(&g_ppc, 1, v)
                _ = ppc_call(method(dc, 0), [dc, tag], 2)
            }
            #expect(getInt(1011) == 0x406) // a 3D Rage Pro
            setInt(1011, 0x500)
            #expect(getInt(1011) == 0x406)
            #expect(getInt(1022) == 1 && getInt(1027) == 6) // ATI's defaults
            // ATI's modes: 1 exponential, 2 squared, 3 alpha, 4 linear.
            for (ati, rave) in [(0, 0), (1, 3), (2, 4), (3, 1), (4, 2), (9, 2)] as [(UInt32, UInt32)] {
                setInt(1002, ati)
                #expect(getInt(17) == rave)
            }
            setInt(1002, 4)
            #expect(getInt(1002) == 4)
            // Linear fog to green (its green clamped to 1) from z 0.5 to 1:
            // at 0.75, half of each.
            setFloat(1003, 0); setFloat(1004, 2); setFloat(1005, 0)
            setFloat(1008, 0.5); setFloat(1009, 1); setFloat(1007, 3)
            setInt(0, 7) // ZFunction True
            let far = Q.floats([-16, -16, 0.75, 1, 1, 0, 0, 1,  48, -16, 0.75, 1, 1, 0, 0, 1,  -16, 48, 0.75, 1, 1, 0, 0, 1])
            func drawFar() -> UInt32 {
                _ = ppc_call(method(dc, 13), [dc, 0, 0], 3)
                _ = ppc_call(method(dc, 8), [dc, far, far + 32, far + 64, 0], 5)
                _ = ppc_call(method(dc, 14), [dc, 0], 2)
                return px(pixels, 16, 8, 8)
            }
            func halfFogged(_ c: UInt32) -> Bool {
                abs(Int(c >> 16) - 0x80) <= 3 && abs(Int(c >> 8 & 0xFF) - 0x80) <= 3 && c & 0xFF == 0
            }
            #expect(halfFogged(drawFar()))
            // RAVE's fog tags no longer change the fog.
            setInt(17, 0); setFloat(22, 0.25); setFloat(20, 0)
            #expect(getInt(17) == 2)
            #expect(halfFogged(drawFar()))
            // Depth writes off and on; the triangle cache and compression kept.
            setInt(1022, 0)
            #expect(getInt(28) == 0)
            setInt(28, 1)
            #expect(getInt(1022) == 1)
            setInt(1000, 5); setInt(1027, 4); setInt(1013, 7)
            #expect(getInt(1000) == 1 && getInt(1027) == 4 && getInt(1013) == 7)
            setInt(1027, 5)
            #expect(getInt(1027) == 6)
            Q.call("QADrawContextDelete", [dc])
            // Blue Box's engine doesn't take them.
            let bb = Q.call("QADeviceGetNextEngine", [dev, ati])
            #expect(Q.call("QADrawContextNew", [dev, rect, 0, bb, 0, out]) == 0)
            let dc2 = rd32(out)
            _ = ppc_call(method(dc2, 1), [dc2, 1002, 4], 3)
            #expect(ppc_call(method(dc2, 4), [dc2, 17], 2) == 0)
            #expect(ppc_call(method(dc2, 4), [dc2, 1011], 2) == 0)
            Q.call("QADrawContextDelete", [dc2])
        }

        /// A cleared frame with a Gouraud triangle, depth tested against
        /// a nearer one, appears in the device only at QARenderEnd.
        @Test func drawsTrianglesIntoMemory() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let (dc, pixels) = context(32, 32)
            #expect(rd32(dc + 4) == 4) // kQAVersion_1_6
            // Background blue.
            for (tag, v) in [(1, 1.0), (2, 0.0), (3, 0.0), (4, 1.0)] {
                ppc_set_fpr(&g_ppc, 1, v)
                _ = ppc_call(method(dc, 0), [dc, UInt32(tag)], 2) // setFloat
            }
            _ = ppc_call(method(dc, 13), [dc, 0, 0], 3) // renderStart
            // A red triangle over the left half at z 0.5, then a green one
            // behind it (z 0.9) over everything: it shows only on the right.
            let red = Q.floats([0, 0, 0.5, 1, 1, 0, 0, 1,  32, 0, 0.5, 1, 1, 0, 0, 1,  0, 32, 0.5, 1, 1, 0, 0, 1])
            _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5) // drawTriGouraud
            let green = Q.floats([-40, -40, 0.9, 1, 0, 1, 0, 1,  100, -40, 0.9, 1, 0, 1, 0, 1,  -40, 100, 0.9, 1, 0, 1, 0, 1])
            _ = ppc_call(method(dc, 8), [dc, green, green + 32, green + 64, 0], 5)
            #expect(px(pixels, 32, 2, 2) == 0) // nothing yet
            #expect(ppc_call(method(dc, 14), [dc, 0], 2) == 0) // renderEnd
            #expect(px(pixels, 32, 2, 2) == 0xFF0000)
            #expect(px(pixels, 32, 20, 20) == 0x00FF00)
            // Depth off: the green one drawn over everything.
            _ = ppc_call(method(dc, 1), [dc, 0, 7], 3) // setInt ZFunction True
            #expect(ppc_call(method(dc, 4), [dc, 0], 2) == 7) // getInt
            _ = ppc_call(method(dc, 13), [dc, 0, 0], 3)
            _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5)
            _ = ppc_call(method(dc, 8), [dc, green, green + 32, green + 64, 0], 5)
            _ = ppc_call(method(dc, 14), [dc, 0], 2)
            #expect(px(pixels, 32, 2, 2) == 0x00FF00)
            Q.call("QADrawContextDelete", [dc])
        }

        /// A 2 by 2 texture over the whole context, nearest-filtered:
        /// each quarter one texel, modulated by kd; v is 0 at the image's
        /// bottom, as QuickDraw 3D's (Tomb Raider II's walls).
        @Test func texturedTriangles() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let (dc, pixels) = context(16, 16)
            let engine = Q.call("QADeviceGetFirstEngine", [Q.words([0, 64, 3, 16, 16, pixels])])
            let image = Q.words([0xFFFF_0000, 0xFF00_FF00, 0xFF00_00FF, 0xFFFF_FFFF]) // ARGB32, top row first
            let images = Q.words([2, 2, 8, image])
            let out = Q.words([0])
            #expect(Q.call("QATextureNew", [engine, 0, 4 /* ARGB32 */, images, out]) == 0)
            let tex = rd32(out)
            #expect(tex != 0)
            _ = ppc_call(method(dc, 2), [dc, 13, tex], 3) // setPtr kQATag_Texture
            _ = ppc_call(method(dc, 1), [dc, 12, 1], 3)  // TextureOp modulate
            func v(_ x: Float, _ y: Float, _ u: Float, _ vv: Float) -> [Float] {
                [x, y, 0.5, 1, 1, 1, 1, 1, u, vv, 1, 1, 1, 0, 0, 0]
            }
            let quad = Q.floats(v(0, 0, 0, 1) + v(16, 0, 1, 1) + v(0, 16, 0, 0) + v(16, 0, 1, 1) + v(16, 16, 1, 0) + v(0, 16, 0, 0))
            _ = ppc_call(method(dc, 13), [dc, 0, 0], 3)
            _ = ppc_call(method(dc, 11), [dc, 6, 3 /* Tri */, quad, 0], 5) // drawVTexture
            _ = ppc_call(method(dc, 14), [dc, 0], 2)
            #expect(px(pixels, 16, 3, 3) == 0xFF0000)
            #expect(px(pixels, 16, 12, 3) == 0x00FF00)
            #expect(px(pixels, 16, 3, 12) == 0x0000FF)
            #expect(px(pixels, 16, 12, 12) == 0xFFFFFF)
            Q.call("QATextureDelete", [engine, tex])
            Q.call("QADrawContextDelete", [dc])
        }

        /// A bottom-up image (FlipOrigin): its first row is at v = 0. A
        /// NoCopy CL8 texture: its pixels read again when it is detached.
        /// The specular colour is added only with the highlight operation
        /// (Tomb Raider II leaves screen coordinates in it).
        @Test func flippedAndNoCopyTextures() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let (dc, pixels) = context(16, 16)
            let engine = Q.call("QADeviceGetFirstEngine", [Q.words([0, 64, 3, 16, 16, pixels])])
            func v(_ x: Float, _ y: Float, _ u: Float, _ vv: Float) -> [Float] {
                [x, y, 0.5, 1, 1, 1, 1, 1, u, vv, 1, 1, 1, 300, 200, 100]
            }
            let quad = Q.floats(v(0, 0, 0, 1) + v(16, 0, 1, 1) + v(0, 16, 0, 0) + v(16, 0, 1, 1) + v(16, 16, 1, 0) + v(0, 16, 0, 0))
            func draw(_ tex: UInt32) {
                _ = ppc_call(method(dc, 2), [dc, 13, tex], 3)
                _ = ppc_call(method(dc, 1), [dc, 12, 1], 3)
                _ = ppc_call(method(dc, 13), [dc, 0, 0], 3)
                _ = ppc_call(method(dc, 11), [dc, 6, 3, quad, 0], 5)
                _ = ppc_call(method(dc, 14), [dc, 0], 2)
            }
            let out = Q.words([0])
            let image = Q.words([0xFFFF_0000, 0xFF00_FF00, 0xFF00_00FF, 0xFFFF_FFFF])
            #expect(Q.call("QATextureNew", [engine, 64 /* FlipOrigin */, 4, Q.words([2, 2, 8, image]), out]) == 0)
            let flipped = rd32(out)
            draw(flipped)
            #expect(px(pixels, 16, 3, 12) == 0xFF0000 && px(pixels, 16, 12, 12) == 0x00FF00)
            #expect(px(pixels, 16, 3, 3) == 0x0000FF && px(pixels, 16, 12, 3) == 0xFFFFFF)
            // CL8, 2 by 2, indices 1 2 / 3 4, then changed to 4 3 / 2 1.
            let indices = Q.words([0x0102_0000, 0x0304_0000])
            #expect(Q.call("QATextureNew", [engine, 32 /* NoCopy */, 6 /* CL8 */, Q.words([2, 2, 4, indices]), out]) == 0)
            let cl = rd32(out)
            var entries = [UInt32](repeating: 0, count: 256)
            entries[1] = 0xFF0000; entries[2] = 0x00FF00; entries[3] = 0x0000FF; entries[4] = 0xFFFFFF
            #expect(Q.call("QAColorTableNew", [engine, 0 /* CL8_RGB32 */, Q.words(entries), 0, out]) == 0)
            let table = rd32(out)
            #expect(Q.call("QATextureBindColorTable", [engine, cl, table]) == 0)
            draw(cl)
            #expect(px(pixels, 16, 3, 3) == 0xFF0000 && px(pixels, 16, 12, 12) == 0xFFFFFF)
            wr32(indices, 0x0403_0000)
            wr32(indices + 4, 0x0201_0000)
            #expect(Q.call("QATextureDetach", [engine, cl]) == 0)
            draw(cl)
            #expect(px(pixels, 16, 3, 3) == 0xFFFFFF && px(pixels, 16, 12, 12) == 0xFF0000)
            Q.call("QAColorTableDelete", [engine, table])
            Q.call("QATextureDelete", [engine, flipped])
            Q.call("QATextureDelete", [engine, cl])
            Q.call("QADrawContextDelete", [dc])
        }

        /// A clear texel, blended, leaves the depth as it was: what is
        /// drawn after it at the same depth with a less-than test still
        /// shows (Tomb Raider's glyphs overlap at one depth).
        @Test func clearTexelsLeaveDepth() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let (dc, pixels) = context(16, 16)
            let engine = Q.call("QADeviceGetFirstEngine", [Q.words([0, 64, 3, 16, 16, pixels])])
            let out = Q.words([0])
            #expect(Q.call("QATextureNew", [engine, 0, 5 /* CL4 */, Q.words([2, 2, 4, Q.words([0, 0])]), out]) == 0)
            let tex = rd32(out)
            #expect(Q.call("QAColorTableNew", [engine, 1, Q.words([UInt32](repeating: 0xFFFFFF, count: 16)), 1, out]) == 0)
            let table = rd32(out)
            #expect(Q.call("QATextureBindColorTable", [engine, tex, table]) == 0)
            _ = ppc_call(method(dc, 2), [dc, 13, tex], 3)
            _ = ppc_call(method(dc, 1), [dc, 12, 1], 3)
            _ = ppc_call(method(dc, 1), [dc, 0, 1], 3) // ZFunction LT
            func t(_ x: Float, _ y: Float) -> [Float] { [x, y, 0.5, 1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 0, 0, 0] }
            let quad = Q.floats(t(0, 0) + t(16, 0) + t(0, 16) + t(16, 0) + t(16, 16) + t(0, 16))
            let red = Q.floats([0, 0, 0.5, 1, 1, 0, 0, 1,  32, 0, 0.5, 1, 1, 0, 0, 1,  0, 32, 0.5, 1, 1, 0, 0, 1])
            _ = ppc_call(method(dc, 13), [dc, 0, 0], 3)
            _ = ppc_call(method(dc, 11), [dc, 6, 3, quad, 0], 5) // all clear
            _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5)
            _ = ppc_call(method(dc, 14), [dc, 0], 2)
            #expect(px(pixels, 16, 2, 2) == 0xFF0000)
            Q.call("QAColorTableDelete", [engine, table])
            Q.call("QATextureDelete", [engine, tex])
            Q.call("QADrawContextDelete", [dc])
        }

        /// A CL4 texture drawn through the colour table bound to it, then
        /// through another, index 0 clear where the table says so.
        @Test func colourTableTextures() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let (dc, pixels) = context(16, 16)
            let engine = Q.call("QADeviceGetFirstEngine", [Q.words([0, 64, 3, 16, 16, pixels])])
            let r = Q.words([0])
            #expect(Q.call("QAEngineGestalt", [engine, 0, r]) == 0 && rd32(r) & (1 << 13) != 0) // kQAOptional_CL4
            // 2 by 2 texels: indices 1 2 / 3 0, high nibble first.
            let image = Q.words([0x1200_0000, 0x3000_0000])
            let out = Q.words([0])
            #expect(Q.call("QATextureNew", [engine, 0, 5 /* CL4 */, Q.words([2, 2, 4, image]), out]) == 0)
            let tex = rd32(out)
            var entries = [UInt32](repeating: 0, count: 16)
            entries[0] = 0xFFFFFF; entries[1] = 0xFF0000; entries[2] = 0x00FF00; entries[3] = 0x0000FF
            #expect(Q.call("QAColorTableNew", [engine, 1 /* CL4_RGB32 */, Q.words(entries), 0, out]) == 0)
            let table = rd32(out)
            #expect(Q.call("QATextureBindColorTable", [engine, tex, table]) == 0)
            _ = ppc_call(method(dc, 2), [dc, 13, tex], 3)
            _ = ppc_call(method(dc, 1), [dc, 12, 1], 3)
            func v(_ x: Float, _ y: Float, _ u: Float, _ vv: Float) -> [Float] {
                [x, y, 0.5, 1, 1, 1, 1, 1, u, vv, 1, 1, 1, 0, 0, 0]
            }
            let quad = Q.floats(v(0, 0, 0, 1) + v(16, 0, 1, 1) + v(0, 16, 0, 0) + v(16, 0, 1, 1) + v(16, 16, 1, 0) + v(0, 16, 0, 0))
            func draw() {
                _ = ppc_call(method(dc, 13), [dc, 0, 0], 3)
                _ = ppc_call(method(dc, 11), [dc, 6, 3, quad, 0], 5)
                _ = ppc_call(method(dc, 14), [dc, 0], 2)
            }
            draw()
            #expect(px(pixels, 16, 3, 3) == 0xFF0000 && px(pixels, 16, 12, 3) == 0x00FF00)
            #expect(px(pixels, 16, 3, 12) == 0x0000FF && px(pixels, 16, 12, 12) == 0xFFFFFF)
            // Another table, with index 0 clear: the background shows there.
            entries[1] = 0xFFFF00
            #expect(Q.call("QAColorTableNew", [engine, 1, Q.words(entries), 1, out]) == 0)
            #expect(Q.call("QATextureBindColorTable", [engine, tex, rd32(out)]) == 0)
            draw()
            #expect(px(pixels, 16, 3, 3) == 0xFFFF00)
            #expect(px(pixels, 16, 12, 12) == 0x000000) // cleared to the default background
            Q.call("QAColorTableDelete", [engine, table])
            Q.call("QAColorTableDelete", [engine, rd32(out)])
            Q.call("QATextureDelete", [engine, tex])
            Q.call("QADrawContextDelete", [dc])
        }

        /// The draw buffer and z buffer read mid-frame, changed and put
        /// back; a texture made from what the context drew.
        @Test func bufferAccess() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let (dc, pixels) = context(8, 8)
            _ = ppc_call(method(dc, 13), [dc, 0, 0], 3) // renderStart
            let red = Q.floats([0, 0, 0.5, 1, 1, 0, 0, 1,  8, 0, 0.5, 1, 1, 0, 0, 1,  0, 8, 0.5, 1, 1, 0, 0, 1])
            _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5)
            let buf = Q.words([0, 0, 0, 0, 0, 0])
            #expect(ppc_call(method(dc, 25), [dc, buf], 2) == 0) // accessDrawBuffer
            #expect(rd32(buf) == 32 && rd32(buf + 4) == 3 && rd32(buf + 8) == 8)
            let base = rd32(buf + 16)
            #expect(rd32(base) & 0xFFFFFF == 0xFF0000)        // drawn
            #expect(rd32(base + 4 * 63) & 0xFFFFFF == 0)      // not drawn
            wr32(base + 4 * 63, 0x00FF00)                      // the corner made green
            #expect(ppc_call(method(dc, 26), [dc, 0], 2) == 0) // accessDrawBufferEnd
            #expect(ppc_call(method(dc, 27), [dc, buf], 2) == 0) // accessZBuffer
            #expect(rd32(buf) == 8 && rd32(buf + 16) == 32 && rd32(buf + 20) == 1)
            let z = rd32(buf + 12)
            #expect(rd32(z) < 0x8100_0000 && rd32(z) > 0x7F00_0000) // 0.5
            #expect(rd32(z + 4 * 63) == 0xFFFF_FFFF)                // cleared: far
            wr32(z + 4 * 63, 0)                                     // nearest: nothing passes there
            #expect(ppc_call(method(dc, 28), [dc, 0], 2) == 0)
            let blue = Q.floats([-8, -8, 0.1, 1, 0, 0, 1, 1,  24, -8, 0.1, 1, 0, 0, 1, 1,  -8, 24, 0.1, 1, 0, 0, 1, 1])
            _ = ppc_call(method(dc, 8), [dc, blue, blue + 32, blue + 64, 0], 5)
            _ = ppc_call(method(dc, 14), [dc, 0], 2) // renderEnd
            #expect(px(pixels, 8, 1, 1) == 0x0000FF)
            #expect(px(pixels, 8, 7, 7) == 0x00FF00) // kept by its depth
            let out = Q.words([0])
            #expect(ppc_call(method(dc, 31), [dc, 0, out], 3) == 0) // textureFromContext
            #expect(rd32(out) != 0)
            let engine = Q.call("QADeviceGetFirstEngine", [0])
            Q.call("QATextureDelete", [engine, rd32(out)])
            Q.call("QADrawContextDelete", [dc])
        }

        /// RAVE 1.6's OpenGL blending (Bugdom's glows add with GL_SRC_ALPHA
        /// and GL_ONE), depth fog by its linear and exponential formulas,
        /// and the alpha test.
        @Test func blendingFogAndAlphaTest() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let (dc, pixels) = context(16, 16)
            func setInt(_ tag: UInt32, _ v: UInt32) { _ = ppc_call(method(dc, 1), [dc, tag, v], 3) }
            func setFloat(_ tag: UInt32, _ v: Double) {
                ppc_set_fpr(&g_ppc, 1, v)
                _ = ppc_call(method(dc, 0), [dc, tag], 2)
            }
            func tri(_ z: Float, _ r: Float, _ g: Float, _ b: Float, _ a: Float) -> UInt32 {
                Q.floats([-16, -16, z, 1, r, g, b, a,  48, -16, z, 1, r, g, b, a,  -16, 48, z, 1, r, g, b, a])
            }
            func frame(_ draw: () -> Void) {
                _ = ppc_call(method(dc, 13), [dc, 0, 0], 3)
                draw()
                _ = ppc_call(method(dc, 14), [dc, 0], 2)
            }
            func near(_ v: UInt32, _ want: UInt32) -> Bool {
                (0..<3).allSatisfy { k in
                    let a = Int(v >> (8 * UInt32(k)) & 0xFF), b = Int(want >> (8 * UInt32(k)) & 0xFF)
                    return abs(a - b) <= 3
                }
            }
            let r = Q.words([0])
            #expect(Q.call("QAEngineGestalt", [Q.call("QADeviceGetFirstEngine", [0]), 0, r]) == 0)
            #expect(rd32(r) & (1 << 17 | 1 << 18 | 1 << 23) == 1 << 17 | 1 << 18 | 1 << 23) // fog, alpha test
            setInt(0, 7) // ZFunction True: everything drawn
            let blue = tri(0.5, 0, 0, 1, 1), red = tri(0.5, 1, 0, 0, 0.5)
            // Additive: red at half alpha over blue, GL_SRC_ALPHA, GL_ONE.
            setInt(9, 2); setInt(109, 0x302); setInt(110, 1)
            frame {
                _ = ppc_call(method(dc, 8), [dc, blue, blue + 32, blue + 64, 0], 5)
                _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5)
            }
            #expect(near(px(pixels, 16, 8, 8), 0x8000FF))
            // GL_ZERO, GL_ONE_MINUS_SRC_COLOR multiplies: blue, drawn without
            // blending, times one less red is blue still.
            frame {
                setInt(9, 0)
                _ = ppc_call(method(dc, 8), [dc, blue, blue + 32, blue + 64, 0], 5)
                setInt(9, 2); setInt(109, 0); setInt(110, 0x301)
                _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5)
            }
            #expect(px(pixels, 16, 8, 8) == 0x0000FF)
            setInt(9, 0)
            // Linear fog to green from z 0.5 to 1: at 0.75, half of each.
            setInt(17, 2); setFloat(19, 0); setFloat(20, 1); setFloat(21, 0)
            setFloat(22, 0.5); setFloat(23, 1)
            let far = tri(0.75, 1, 0, 0, 1)
            frame { _ = ppc_call(method(dc, 8), [dc, far, far + 32, far + 64, 0], 5) }
            #expect(near(px(pixels, 16, 8, 8), 0x808000))
            // Exponential: exp(-2 * 0.75) of the colour kept.
            setInt(17, 3); setFloat(24, 2)
            frame { _ = ppc_call(method(dc, 8), [dc, far, far + 32, far + 64, 0], 5) }
            let kept = UInt32((exp(-1.5) * 255).rounded())
            #expect(near(px(pixels, 16, 8, 8), kept << 16 | (255 - kept) << 8))
            setInt(17, 0)
            // The alpha test: alpha 0.5 fails "greater than 0.6", passes "less than".
            setInt(31, 4); setFloat(46, 0.6)
            frame {
                _ = ppc_call(method(dc, 8), [dc, blue, blue + 32, blue + 64, 0], 5)
                _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5)
            }
            #expect(px(pixels, 16, 8, 8) == 0x0000FF)
            setInt(31, 1)
            setInt(9, 2); setInt(109, 1); setInt(110, 0) // GL_ONE, GL_ZERO: replace
            frame {
                _ = ppc_call(method(dc, 8), [dc, blue, blue + 32, blue + 64, 0], 5)
                _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5)
            }
            #expect(px(pixels, 16, 8, 8) == 0xFF0000)
            Q.call("QADrawContextDelete", [dc])
        }

        #if canImport(QuartzCore) || os(Linux)
        /// Where the presenter can show a frame from the renderer's own
        /// buffer (the GPU's presenter), a frame for the screen is
        /// not read back: the screen's memory is left as it was until
        /// something wants it, and what the presenter draws meanwhile is
        /// what the CPU's path shows once the frame is there, pixel for
        /// pixel, at 32 and 16 bits, through the clip region.
        @Test func screenFrameShownOnTheGPUAsInMemory() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let gdh = rd32(UInt32(LM_MainDevice))
            for depth in [32, 16] {
                #expect(qd_screen_set_depth(Int32(depth)))
                let dev = Q.words([1, gdh]) // kQADeviceGDevice
                let engine = Q.call("QADeviceGetFirstEngine", [dev])
                let rect = Q.words([100, 140, 60, 80])
                let clip = tb_NewRgn()
                tb_SetRectRgn(clip, 100, 60, 120, 80)
                let out = Q.words([0])
                #expect(Q.call("QADrawContextNew", [dev, rect, Q.words([0, clip]), engine, 0, out]) == 0)
                let dc = rd32(out)
                let r = shownOnTheGPU(90, 55, 60, 30) {
                    _ = ppc_call(method(dc, 13), [dc, 0, 0], 3) // renderStart
                    // A triangle of colours that differ in every channel's low bits.
                    let tri = Q.floats([-10, -10, 0.5, 1, 0.9, 0.1, 0.33, 1, 90, -10, 0.5, 1, 0.2, 0.7, 0.05, 1,
                                        -10, 90, 0.5, 1, 0.4, 0.45, 0.95, 1])
                    _ = ppc_call(method(dc, 8), [dc, tri, tri + 32, tri + 64, 0], 5)
                    _ = ppc_call(method(dc, 14), [dc, 0], 2) // renderEnd
                }
                if let r {
                    #expect(r.untouched, "read back at \(depth) bits")
                    #expect(r.gpu == r.cpu, "the GPU's frame against the memory's at \(depth) bits")
                    #expect(r.after == r.cpu)
                    #expect(r.cpu != r.before, "the frame changed nothing")
                }
                Q.call("QADrawContextDelete", [dc])
                tb_DisposeHandle(clip)
            }
        }
        #endif

        #if os(Linux)
        /// BLUEBOX_PRESENT_BENCH=1: a 480 by 360 frame of the screen's,
        /// each way, timed per frame (printed; nothing checked): shown on
        /// the GPU or read back, the machine's thread's time for it (to
        /// its renderEnd) and the presenter's to draw the window's part
        /// of the screen after it.
        @Test func screenFrameTimings() {
            guard ProcessInfo.processInfo.environment["BLUEBOX_PRESENT_BENCH"] == "1" else { return }
            launchTestApp()
            _ = cfm_ppc_cpu()
            guard present_force_path("gl") else { return }
            let gdh = rd32(UInt32(LM_MainDevice))
            print("depth  frames        machine ms  present ms")
            for depth in [32, 16] {
                #expect(qd_screen_set_depth(Int32(depth)))
                let dev = Q.words([1, gdh])
                let engine = Q.call("QADeviceGetFirstEngine", [dev])
                let rect = Q.words([40, 520, 60, 420])
                let out = Q.words([0])
                #expect(Q.call("QADrawContextNew", [dev, rect, 0, engine, 0, out]) == 0)
                let dc = rd32(out)
                var px = [UInt8](repeating: 0, count: 480 * 360 * 4)
                for shown in [false, true] {
                    present_3d_test(shown)
                    var machine = [Double](), present = [Double]()
                    for i in 0..<130 {
                        let a = Float(i) * 0.05
                        let tri = Q.floats([240, 180, 0.5, 1, 0.9, 0.1, 0.33, 1,
                                            240 + 170 * cos(a), 180 + 170 * sin(a), 0.5, 1, 0.2, 0.7, 0.05, 1,
                                            240 + 170 * cos(a + 2), 180 + 170 * sin(a + 2), 0.5, 1, 0.4, 0.45, 0.95, 1])
                        let t0 = DispatchTime.now().uptimeNanoseconds
                        _ = ppc_call(method(dc, 13), [dc, 0, 0], 3)
                        _ = ppc_call(method(dc, 8), [dc, tri, tri + 32, tri + 64, 0], 5)
                        _ = ppc_call(method(dc, 14), [dc, 0], 2)
                        let t1 = DispatchTime.now().uptimeNanoseconds
                        _ = present_offscreen(40, 60, 480, 360, 480, 360, nil, false, &px)
                        let t2 = DispatchTime.now().uptimeNanoseconds
                        tb_DisposePtr(tri)
                        if i >= 10 {
                            machine.append(Double(t1 - t0) / 1e6)
                            present.append(Double(t2 - t1) / 1e6)
                        }
                    }
                    late_frames_finish()
                    present_3d_test(false)
                    func median(_ a: [Double]) -> Double { a.sorted()[a.count / 2] }
                    let way = (shown ? "shown on GPU" : "read back").padding(toLength: 12, withPad: " ", startingAt: 0)
                    print(String(format: "%5d  ", depth) + way + String(format: "  %10.3f  %10.3f", median(machine), median(present)))
                }
                Q.call("QADrawContextDelete", [dc])
            }
        }
        #endif

        /// A context on the screen's GDevice shows its frame there at the
        /// screen's depth, 32 and 16 bits, inside the clip region only, a
        /// frame late (lateframe.c).
        @Test func drawsIntoTheScreenThroughItsClip() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let gdh = rd32(UInt32(LM_MainDevice))
            for depth in [32, 16] {
                #expect(qd_screen_set_depth(Int32(depth)))
                let pm = rd32(rd32(rd32(gdh) + UInt32(GDevice_gdPMap_off)))
                let base = rd32(pm + UInt32(PixMap_baseAddr_off))
                let rowBytes = UInt32(rd16(pm + UInt32(PixMap_rowBytes_off)) & 0x3FFF)
                let dev = Q.words([1, gdh]) // kQADeviceGDevice
                let engine = Q.call("QADeviceGetFirstEngine", [dev])
                // 40 by 20 at (100, 60); the clip the left half (global).
                let rect = Q.words([100, 140, 60, 80])
                let clip = tb_NewRgn()
                tb_SetRectRgn(clip, 100, 60, 120, 80)
                let out = Q.words([0])
                #expect(Q.call("QADrawContextNew", [dev, rect, Q.words([0, clip]), engine, 0, out]) == 0) // TQAClip: a region
                let dc = rd32(out)
                for x in 90..<150 { for y in 55..<85 {
                    let a = base + UInt32(y) * rowBytes + UInt32(x * depth / 8)
                    if depth == 32 { wr32(a, 0) } else { wr16(a, 0) }
                } }
                _ = ppc_call(method(dc, 13), [dc, 0, 0], 3) // renderStart
                let red = Q.floats([-10, -10, 0.5, 1, 1, 0, 0, 1,  90, -10, 0.5, 1, 1, 0, 0, 1,  -10, 90, 0.5, 1, 1, 0, 0, 1])
                _ = ppc_call(method(dc, 8), [dc, red, red + 32, red + 64, 0], 5)
                _ = ppc_call(method(dc, 14), [dc, 0], 2) // renderEnd
                func at(_ x: Int, _ y: Int) -> UInt32 {
                    let a = base + UInt32(y) * rowBytes + UInt32(x * depth / 8)
                    return depth == 32 ? rd32(a) & 0xFFFFFF : UInt32(rd16(a))
                }
                let want: UInt32 = depth == 32 ? 0xFF0000 : 0x7C00
                // Shown a frame late, not waited for: there once wanted.
                #expect(at(110, 70) == 0)
                late_frames_finish()
                #expect(at(100, 60) == want && at(119, 79) == want && at(110, 70) == want)
                #expect(at(120, 70) == 0 && at(139, 70) == 0) // clipped
                #expect(at(99, 70) == 0 && at(110, 59) == 0 && at(110, 80) == 0) // outside
                Q.call("QADrawContextDelete", [dc])
                tb_DisposeHandle(clip)
            }
        }
    }
}
