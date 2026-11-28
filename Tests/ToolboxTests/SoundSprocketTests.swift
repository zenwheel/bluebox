import CCore
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// SoundSprocketLib's listeners and sources, called as a PowerPC game
    /// calls them, and SSpSource_CalcLocalization's SSpLocalizationData.
    @Suite struct SoundSprocket {
        @discardableResult
        func call(_ name: String, _ args: [UInt32] = [], fp: [Double] = []) -> Int32 {
            for (i, a) in args.enumerated() {
                withUnsafeMutableBytes(of: &g_ppc.gpr) { $0.storeBytes(of: a, toByteOffset: (3 + i) * 4, as: UInt32.self) }
            }
            for (i, f) in fp.enumerated() { ppc_set_fpr(&g_ppc, Int32(1 + i), f) }
            guard let fn = cfm_export_fn(name) else {
                Issue.record("\(name) is not exported")
                return -1
            }
            fn(&g_ppc)
            return Int32(bitPattern: g_ppc.gpr.3)
        }

        func rdf(_ a: UInt32) -> Float { Float(bitPattern: rd32(a)) }
        func wrf(_ a: UInt32, _ f: Float) { wr32(a, f.bitPattern) }
        func vec(_ xs: [Float]) -> UInt32 {
            let p = tb_NewPtr(Int32(4 * xs.count), false, true)
            for (i, x) in xs.enumerated() { wrf(p + UInt32(4 * i), x) }
            return p
        }

        func new(_ kind: String) -> UInt32 {
            let ref = tb_NewPtr(4, false, true)
            #expect(call("SSp\(kind)_New", [ref]) == 0)
            return rd32(ref)
        }

        @Test func aSourceToTheLeftIsHeardThere() {
            bootMachine()
            let l = new("Listener"), s = new("Source")
            #expect(l != 0 && s != 0)
            // The listener at the origin facing -z; the source 10 units to
            // its left (-x), facing it.
            #expect(call("SSpListener_SetMetersPerUnit", [l], fp: [0.5]) == 0)
            #expect(call("SSpSource_SetPosition3f", [s], fp: [-10, 0, 0]) == 0)
            #expect(call("SSpSource_SetOrientation", [s, vec([1, 0, 0])]) == 0)
            #expect(call("SSpSource_SetReferenceDistance", [s], fp: [2]) == 0)
            #expect(call("SSpSource_SetAngularAttenuation", [s], fp: [1, 6]) == 0)
            let d = tb_NewPtr(196, false, true)
            #expect(call("SSpSource_CalcLocalization", [s, l, d]) == 0)
            #expect(rd32(d + 24) == 1) // localized
            #expect(abs(rdf(d + 28) - 1) < 1e-6) // 2 units in meters
            #expect(abs(rdf(d + 32) - cos(0.5)) < 1e-6)
            #expect(rdf(d + 36) == 6)
            #expect(abs(rdf(d + 40)) < 1e-6) // level
            #expect(abs(rdf(d + 44) - Float.pi / 2) < 1e-5) // azimuth: left
            #expect(abs(rdf(d + 48) - 5) < 1e-5) // 10 units, 5 m
            #expect(abs(rdf(d + 52) - 1) < 1e-6) // facing the listener
            // To the right, behind, above.
            call("SSpSource_SetPosition3f", [s], fp: [10, 0, 0])
            call("SSpSource_CalcLocalization", [s, l, d])
            #expect(abs(rdf(d + 44) + Float.pi / 2) < 1e-5)
            #expect(abs(rdf(d + 52) + 1) < 1e-6) // facing away
            call("SSpSource_SetPosition3f", [s], fp: [0, 0, 10])
            call("SSpSource_CalcLocalization", [s, l, d])
            #expect(abs(abs(rdf(d + 44)) - Float.pi) < 1e-5)
            call("SSpSource_SetPosition3f", [s], fp: [0, 10, 0])
            call("SSpSource_CalcLocalization", [s, l, d])
            #expect(abs(rdf(d + 40) - Float.pi / 2) < 1e-5)
        }

        @Test func theListenersFrameTurnsWithIt() {
            bootMachine()
            let l = new("Listener"), s = new("Source")
            // Facing +x with +y up: a source at -z is on its left.
            call("SSpListener_SetCameraPlacementfv", [l, vec([0, 0, 0]), vec([5, 0, 0]), vec([0, 1, 0])])
            call("SSpSource_SetPosition", [s, vec([0, 0, -3])])
            let d = tb_NewPtr(196, false, true)
            #expect(call("SSpSource_CalcLocalization", [s, l, d]) == 0)
            #expect(abs(rdf(d + 44) - Float.pi / 2) < 1e-5)
            #expect(abs(rdf(d + 48) - 3) < 1e-5)
            // The transform it answers has the right, up and back axes as rows.
            let m = tb_NewPtr(64, false, true)
            #expect(call("SSpListener_GetTransform", [l, m]) == 0)
            let rows = (0..<16).map { rdf(m + UInt32(4 * $0)) }
            #expect(rows == [0, 0, 1, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 0, 1])
            // Set back, it is the same placement.
            let l2 = new("Listener")
            #expect(call("SSpListener_SetTransform", [l2, m]) == 0)
            let o = tb_NewPtr(12, false, true)
            call("SSpListener_GetOrientation", [l2, o])
            #expect([rdf(o), rdf(o + 4), rdf(o + 8)] == [1, 0, 0])
            // An up vector along where it faces is no frame.
            call("SSpListener_SetUpVector3f", [l2], fp: [1, 0, 0])
            #expect(call("SSpSource_CalcLocalization", [s, l2, d]) == -30343)
            #expect(call("SSpListener_Dispose", [l2]) == 0)
            #expect(call("SSpListener_Dispose", [l2]) == -50)
        }

        @Test func velocitiesAndTheRest() {
            bootMachine()
            let l = new("Listener"), s = new("Source")
            call("SSpSource_SetPosition3f", [s], fp: [0, 0, -10])
            // Coming towards the listener at 2 units a second.
            call("SSpSource_SetVelocity3f", [s], fp: [0, 0, 2])
            call("SSpListener_SetVelocity3f", [l], fp: [0, 0, -1])
            let d = tb_NewPtr(196, false, true)
            call("SSpSource_CalcLocalization", [s, l, d])
            #expect(abs(rdf(d + 56) - 2) < 1e-5)
            #expect(abs(rdf(d + 60) - 1) < 1e-5)
            // With no velocity set, the change in position over the ticks.
            call("SSpSource_SetVelocity3f", [s], fp: [0, 0, 0])
            let ticks = rd32(UInt32(LM_Ticks))
            call("SSpSource_SetPosition3f", [s], fp: [0, 0, -10])
            wr32(UInt32(LM_Ticks), ticks &+ 60)
            call("SSpSource_SetPosition3f", [s], fp: [0, 0, -9])
            let v = tb_NewPtr(12, false, true)
            call("SSpSource_GetActualVelocity", [s, v])
            #expect(abs(rdf(v + 8) - 60.15 / 60) < 1e-4)
            // A box: the distance is to its nearest face.
            call("SSpSource_SetSize", [s], fp: [4, 0, 0]) // 4 long, along where it faces (-z)
            call("SSpSource_CalcLocalization", [s, l, d])
            #expect(abs(rdf(d + 48) - 7) < 1e-5)
            let a = tb_NewPtr(12, false, true)
            call("SSpSource_GetSize", [s, a, a + 4, a + 8])
            #expect([rdf(a), rdf(a + 4), rdf(a + 8)] == [4, 0, 0])
            // Medium, reverb, CPU load and mode pass through.
            call("SSpListener_SetMedium", [l, 1], fp: [0.25])
            call("SSpListener_SetReverb", [l], fp: [3, 0.5, 2])
            call("SSpSource_SetCPULoad", [s, 2])
            #expect(call("SSpSource_SetMode", [s, 4]) == -50)
            call("SSpSource_SetMode", [s, 2])
            call("SSpSource_CalcLocalization", [s, l, d])
            #expect(rd32(d) == 2 && rd32(d + 4) == 1 && rdf(d + 8) == 0.25)
            #expect(rdf(d + 12) == 3 && rdf(d + 16) == 0.5 && rdf(d + 20) == 2 && rd32(d + 24) == 2)
            #expect(rd32(d + 80) == 0) // no reflections
            let lim = tb_NewPtr(4, false, true)
            wr32(lim, 99)
            #expect(call("SSpGetCPULoadLimit", [lim]) == 0 && rd32(lim) == 0)
        }
    }
}
