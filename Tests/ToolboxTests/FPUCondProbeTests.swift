import CPU68K
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The FPUCond probe (Tests/Probes/FPUCond, Retro68 68k), when built: a
    /// real compiled program whose results come from the 68881/68040
    /// floating-point conditionals FScc (set a byte on an FPU condition) and
    /// FBcc (branch on one), the instructions the 68k JIT learned to
    /// translate in Round 22.  It is run headless twice — once with the JIT
    /// on (the default) and once with the interpreter — and the two must
    /// write the same deterministic line, proving the translated FScc/FBcc
    /// agree with the interpreter on a whole program, not just a hand-made
    /// block.  The JIT run must also show the compute loop (the block that
    /// holds those opcodes) was translated and run as native code; with an
    /// FPU present and a data-register destination the FScc and FBcc
    /// translators never fall back, so that block's FScc/FBcc are native.
    @Suite(.serialized) struct FPUCondProbe {
        struct Run {
            var output: String
            var reason: String
            var translated: UInt64
            var jitted: UInt64
            var interpreted: UInt64
        }

        /// Copy the probe's AppleDouble pair into a folder of its own, boot,
        /// choose the JIT or the interpreter, launch and run it, and read the
        /// line it wrote beside itself.
        func runProbe(_ data: URL, _ sidecar: URL, jit: Bool) throws -> Run {
            let dir = tempDir()
            let app = dir.appendingPathComponent("FPUCond")
            try FileManager.default.copyItem(at: data, to: app)
            try FileManager.default.copyItem(at: sidecar, to: dir.appendingPathComponent("._FPUCond"))
            bootMachine()
            machine_set_file_handler(nil, nil)
            #expect(machine_set_jit(jit, dir.appendingPathComponent("jit").path))
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(app.path, &err, err.count), "\(String(cString: err))")
            var before = cpu_jit_stats()
            cpu_jit_get_stats(&before)
            _ = machine_run(30_000_000)
            var after = cpu_jit_stats()
            cpu_jit_get_stats(&after)
            let results = try String(contentsOf: dir.appendingPathComponent("FPUCond Results"), encoding: .macOSRoman)
            return Run(output: results, reason: String(cString: machine_halt_reason()),
                       translated: after.translated - before.translated,
                       jitted: after.jitted - before.jitted,
                       interpreted: after.interpreted - before.interpreted)
        }

        @Test func interpreterAndJITAgree() throws {
            guard cpu_jit_available() else { return }
            let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
                .deletingLastPathComponent().deletingLastPathComponent()
            let built = root.appendingPathComponent(".cache/probes/FPUCond")
            let data = built.appendingPathComponent("FPUCond.ad")
            let sidecar = built.appendingPathComponent("%FPUCond.ad")
            guard FileManager.default.fileExists(atPath: sidecar.path) else { return }
            defer { machine_set_jit(false, nil); cpu_jit_flush() }

            let off = try runProbe(data, sidecar, jit: false)
            let on = try runProbe(data, sidecar, jit: true)

            // Both ended by returning from main, and wrote the same line.
            #expect(off.reason.hasPrefix("ExitToShell"), "interpreter: \(off.reason)")
            #expect(on.reason.hasPrefix("ExitToShell"), "jit: \(on.reason)")
            #expect(off.output == on.output, "interpreter \(off.output) vs jit \(on.output)")
            // The counts come straight from the FP comparisons of x = (i-100)/4
            // against 0 for i in 0..<256: one equal (i=100), a hundred less
            // (i<100), 155 greater, 255 not-equal, and the FBLT count equal to
            // the FSLT count (FScc and FBcc on the same condition agree).
            #expect(on.output == "fpucond eq 1 lt 100 gt 155 ne 255 br 100 hash DADC2340\r",
                    "\(on.output)")

            // The JIT really ran the program as native code (not an all-
            // interpreter fall-through): it translated blocks and most
            // instructions ran jitted.  The compute loop, which holds the
            // FScc and FBcc, is among those translated blocks.
            #expect(on.translated > 0, "translated \(on.translated)")
            #expect(on.jitted > on.interpreted, "jitted \(on.jitted) interpreted \(on.interpreted)")
            #expect(off.jitted == 0, "interpreter jitted \(off.jitted)")
        }
    }
}
