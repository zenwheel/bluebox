// A native program's windowed run (M11, docs/SDK.md): BBRun without
// --headless hands the shell its stub application, the run's options and
// the program's main (BlueBoxSDKWindowed registers bb_shell_run_native
// with the SDK).  The shell runs the stub as `bluebox run` runs a program,
// rootless unless the options say otherwise, and its host's emulator
// thread calls the program's main in place of the machine's own run; the
// Event Manager's waits for host input (machine_attach_host) do the rest.

#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif
import Foundation
import BlueBoxHost
import CCore
import Toolbox

/// A native program's main, as the emulator thread's body (nil for a
/// classic program's run, whose body is runMachine).
nonisolated(unsafe) var nativeRunBody: (@Sendable () -> Void)?

/// Whether this run is a native program's.
var isNativeRun: Bool { nativeRunBody != nil }

/// Run the stub application `app` with `options` (bluebox run's) and the
/// program's main as the emulator thread's body.  Never returns: the run
/// ends the process as a classic program's does.
package func runNativeProgram(app: String, options: [String], body: @escaping @Sendable () -> Void) -> Never {
    nativeRunBody = body
    if currentExport == nil { migrateDataFolder() }
    exitOnSignals() // its temporary files and sockets go with a signal too
    runCommand([app] + options)
    exit(0)
}

/// The SDK's windowed host (BBWindowedHostProc in BlueBoxSDK.h).
@_cdecl("bb_shell_run_native")
package func shellRunNative(_ app: UnsafePointer<CChar>, _ count: Int32,
                            _ options: UnsafePointer<UnsafePointer<CChar>?>?,
                            _ body: @convention(c) () -> Void) {
    let given = (0..<Int(count)).compactMap { options?[$0].map { String(cString: $0) } }
    runNativeProgram(app: String(cString: app), options: given) { body() }
}

// MARK: - Launching from a native run

/// Whether path is a native program (a host executable: Mach-O or ELF),
/// not a classic application.
func isNativeProgram(_ path: String) -> Bool {
    guard FileManager.default.isExecutableFile(atPath: path), let h = FileHandle(forReadingAtPath: path) else { return false }
    defer { try? h.close() }
    // read(upToCount:), not readData: on Linux a folder opens and its read throws.
    let m = [UInt8]((try? h.read(upToCount: 4)) ?? Data())
    guard m.count == 4 else { return false }
    let be = UInt32(m[0]) << 24 | UInt32(m[1]) << 16 | UInt32(m[2]) << 8 | UInt32(m[3])
    return [0xCFFA_EDFE, 0xCEFA_EDFE, 0xFEED_FACF, 0xFEED_FACE, 0xCAFE_BABE, 0x7F45_4C46].contains(be)
}

/// Blue Box's own executable, for a run LaunchApplication starts: this
/// one, unless this run is a native program's (whose executable is the
/// program): then $BLUEBOX, the bluebox beside the program, or the PATH's.
func blueBoxExecutable() -> URL {
    if !isNativeRun {
        let me = URL(fileURLWithPath: CommandLine.arguments[0]).standardizedFileURL
        return (Bundle.main.executableURL ?? me).resolvingSymlinksInPath()
    }
    if let env = ProcessInfo.processInfo.environment["BLUEBOX"], !env.isEmpty { return URL(fileURLWithPath: env) }
    if let me = Bundle.main.executableURL?.resolvingSymlinksInPath() {
        let beside = me.deletingLastPathComponent().appendingPathComponent("bluebox")
        if FileManager.default.isExecutableFile(atPath: beside.path) { return beside }
    }
    for dir in (ProcessInfo.processInfo.environment["PATH"] ?? "").split(separator: ":") {
        let p = URL(fileURLWithPath: String(dir)).appendingPathComponent("bluebox")
        if FileManager.default.isExecutableFile(atPath: p.path) { return p }
    }
    return URL(fileURLWithPath: "/usr/local/bin/bluebox")
}

/// What LaunchApplication runs for path: a native program itself, its
/// documents as --open; a classic one with Blue Box, `run path docs`.
/// classic says which (only a classic run takes the launcher's options).
func launchCommand(_ path: String, documents: [String]) -> (exe: URL, args: [String], classic: Bool) {
    if isNativeProgram(path) {
        return (URL(fileURLWithPath: path), documents.flatMap { ["--open", $0] }, false)
    }
    return (blueBoxExecutable(), ["run", path] + documents, true)
}

/// The SDK's PDF renderer for a headless native run's --print-to
/// (BBPrintToFileProc; BlueBoxSDKWindowed registers it).
@_cdecl("bb_shell_print_pdf")
package func shellPrintPDF(_ job: UnsafeRawPointer?, _ path: UnsafePointer<CChar>?) -> UInt8 {
    guard let job, let path else { return 0 }
    let j = job.assumingMemoryBound(to: machine_print_job.self)
    let title = withUnsafeBytes(of: j.pointee.title) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
    let url = pdfDestination(String(cString: path), title: title.isEmpty ? ProcessInfo.processInfo.processName : title)
    do {
        try ClassicPrint.pdf(j).write(to: url)
        print("printed \(j.pointee.npages) page(s) to \(url.path)")
        fflush(bb_stdout())
        return 1
    } catch {
        eprint("could not write \(url.path): \(error)\n")
        return 0
    }
}
