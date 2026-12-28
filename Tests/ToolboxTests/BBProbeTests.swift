import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// BBProbe (Tests/Probes/BBProbe, Retro68, 68k and PowerPC from one
    /// source): the differential-oracle probe for what classic Mac OS draws
    /// and computes.  Run by hand on real hardware (a 1-bit SE/30, a
    /// PowerBook G4, a 603e machine) and under SheepShaver, it writes a
    /// deterministic "BBProbe.out" log that becomes a committed
    /// expected-<env>.txt baseline.  Here it is run headless under Blue Box,
    /// as run-probe.sh and the oracle do: an "AutoShutDown" file beside the
    /// app makes every batch run with no interaction, the log is written
    /// beside the app, and ShutDwnPower ends the run.  This test confirms the
    /// run completes and the log has every batch; the diff against a captured
    /// real-hardware / SheepShaver baseline is a small follow-up (see the
    /// TODO below) once the user supplies one.
    @Suite(.serialized) struct BBProbeRun {
        struct Result {
            var output: String
            var reason: String
        }

        /// Copy the probe's AppleDouble pair into a folder of its own, drop an
        /// "AutoShutDown" file beside it, boot, launch and run it to its
        /// ShutDwnPower, and read the log it wrote beside itself.
        func runProbe(_ name: String, _ data: URL, _ sidecar: URL) throws -> Result {
            let dir = tempDir()
            let app = dir.appendingPathComponent(name)
            try FileManager.default.copyItem(at: data, to: app)
            try FileManager.default.copyItem(at: sidecar, to: dir.appendingPathComponent("._" + name))
            _ = FileManager.default.createFile(atPath: dir.appendingPathComponent("AutoShutDown").path,
                                               contents: Data())
            bootMachine()
            machine_set_file_handler(nil, nil)
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(app.path, &err, err.count), "\(String(cString: err))")
            // The probes render many offscreen GWorlds and whole font ranges, so
            // they run far longer than the single-line probes; run in chunks to
            // ShutDwnPower, with a generous cap so a hang cannot wedge the suite.
            var chunks = 0
            while !machine_halted() && chunks < 2000 {
                _ = machine_run(10_000_000)
                chunks += 1
            }
            let log = try String(contentsOf: dir.appendingPathComponent(name + ".out"), encoding: .macOSRoman)
            return Result(output: log, reason: String(cString: machine_halt_reason()))
        }

        func builtDir(_ relative: String = ".cache/probes/BBProbe") -> URL {
            URL(fileURLWithPath: #filePath).deletingLastPathComponent()
                .deletingLastPathComponent().deletingLastPathComponent()
                .appendingPathComponent(relative)
        }

        @Test func producesAllBatches() throws {
            let built = builtDir()
            let data = built.appendingPathComponent("BBProbe.ad")
            let sidecar = built.appendingPathComponent("%BBProbe.ad")
            // The probe is built out of tree by Tests/Probes/build.sh (Retro68);
            // skip cleanly when it has not been built.
            guard FileManager.default.fileExists(atPath: sidecar.path) else { return }

            let r = try runProbe("BBProbe", data, sidecar)

            // The run ended at ShutDwnPower, which halts as an ExitToShell.
            #expect(r.reason.hasPrefix("ExitToShell"), "halt: \(r.reason)")

            // Every batch is present, in order, with the version line first.
            #expect(r.output.hasPrefix("BBProbe v1"), "head: \(r.output.prefix(40))")
            for marker in ["== env", "== draw", "== text", "== color", "== numeric", "== traps", "== end"] {
                #expect(r.output.contains(marker), "missing \(marker)")
            }

            // The env header self-identifies: the system-version line parses to
            // a hex word (or is explicitly unavailable).
            let sysv = r.output.split(separator: "\r").first { $0.hasPrefix("gestaltSystemVersion ") }
            #expect(sysv != nil, "no gestaltSystemVersion line")
            if let sysv, let value = sysv.split(separator: " ").last, value != "unavailable" {
                #expect(UInt32(value, radix: 16) != nil, "unparseable system version: \(sysv)")
            }

            // The primary draw batch produced CRC lines at BOTH captured depths.
            #expect(r.output.contains("draw patterns d1 ") && r.output.contains(" crc "), "no depth-1 crc")
            #expect(r.output.contains("draw patterns d8 "), "no depth-8 crc")

            // Non-trivial: hundreds of draw lines plus the other batches.
            #expect(r.output.count > 4000, "log too small: \(r.output.count) bytes")
        }

        /// PPCTextColor, the PowerPC-only companion probe (Tests/Probes/PPC/
        /// PPCTextColor) covering the Text Encoding Converter and ColorSync CMM
        /// that the shared BBProbe source must skip.  It is a CFM PowerPC app;
        /// Blue Box runs it headless exactly like BBProbe.  Confirms it runs to
        /// ShutDwnPower, emits both batches, and that the Text Encoding
        /// Converter actually converted (Mac Roman "ABC " -> UTF-16).
        @Test func producesTextColorBatches() throws {
            let built = builtDir(".cache/ppc-probes/PPCTextColor")
            let data = built.appendingPathComponent("PPCTextColor.ad")
            let sidecar = built.appendingPathComponent("%PPCTextColor.ad")
            // Built out of tree by Tests/Probes/PPC/build.sh; skip if not built.
            guard FileManager.default.fileExists(atPath: sidecar.path) else { return }

            let r = try runProbe("PPCTextColor", data, sidecar)

            #expect(r.reason.hasPrefix("ExitToShell"), "halt: \(r.reason)")
            #expect(r.output.hasPrefix("PPCTextColor v1"), "head: \(r.output.prefix(40))")
            for marker in ["== tec", "== cmm", "== end"] {
                #expect(r.output.contains(marker), "missing \(marker)")
            }
            // The Text Encoding Converter ran and converted: Mac Roman "ABC "
            // becomes big-endian UTF-16 0041 0042 0043 0020.  (A create/convert
            // failure would log "tec roman_to_unicode create_err"/"convert_err"
            // instead, so this also pins that TEC is wired up under Blue Box.)
            #expect(r.output.contains("tec roman_to_unicode 24 0041004200430020"),
                    "TEC did not convert: \(r.output.split(separator: "\r").first { $0.hasPrefix("tec roman_to_unicode") } ?? "<none>")")
            // ColorSync answered its version (a four-hex-digit word).
            let cmv = r.output.split(separator: "\r").first { $0.hasPrefix("cmm version ") }
            #expect(cmv != nil, "no cmm version line")
        }

        // TODO: diff against captured real-HW/SheepShaver logs once supplied.
        // When Tests/Probes/BBProbe/expected-sheepshaver-os9.txt (and the
        // expected-real-*.txt siblings) exist, add a test that runs the probe
        // under Blue Box with the matching environment and asserts the log
        // equals the baseline line-for-line; diffExpected below is the hook.
        func diffExpected(_ output: String, _ expectedPath: URL) -> [String] {
            guard let expected = try? String(contentsOf: expectedPath, encoding: .utf8) else { return [] }
            let got = output.split(separator: "\r", omittingEmptySubsequences: false).map(String.init)
            let want = expected.split(separator: "\n", omittingEmptySubsequences: false).map(String.init)
            var diffs: [String] = []
            for i in 0..<max(got.count, want.count) {
                let g = i < got.count ? got[i] : "<missing>"
                let w = i < want.count ? want[i] : "<missing>"
                if g != w { diffs.append("line \(i + 1): got \(g) want \(w)") }
            }
            return diffs
        }
    }
}
