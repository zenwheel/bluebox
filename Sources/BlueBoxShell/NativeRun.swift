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
