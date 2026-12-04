// `bluebox send --script SOURCE`: an AppleScript run on the host whose
// events go to a running classic program, as an installed bundle passes
// them on (ClassicAppleEvents), without Launch Services, an installed
// bundle or the Automation permission: the script is compiled and run by
// the host's AppleScript component with a send procedure of ours, and
// `tell current application` is the program.  Terms come from no
// dictionary, so the script says what it sends in raw codes:
//
//     tell current application to «event coregetd» «class cwor» 1 of «class docu» 1
//
// It checks the whole way from macOS's descriptors to the program and back
// (whose clauses, ranges, files and text included) headless.

#if canImport(AppKit)
import AppKit
import Carbon
import OSAKit
import BlueBoxHost
import Toolbox

/// Where the script's events go: a run's process ID and signature.
nonisolated(unsafe) private var scriptTarget = machine_ae_process()

private let scriptSendProc: OSASendProcPtr = { event, reply, mode, _, timeout, _, _, _ in
    guard let event, let reply else { return OSErr(paramErr) }
    var copy = AEDesc()
    AEDuplicateDesc(event, &copy)
    let ns = NSAppleEventDescriptor(aeDescNoCopy: &copy)
    let wait = mode & AESendMode(kAEWaitReply) == AESendMode(kAEWaitReply)
    let ms = timeout == kNoTimeOut ? -1 : timeout <= 0 ? 120_000 : Int32(timeout) * 1000 / 60
    let (r, err) = exchange(ns, wait: wait) { machineSend(scriptTarget, flat: $0, wait: wait, timeoutMs: ms) }
    guard let r else { return OSErr(err) }
    AEDisposeDesc(reply)
    return AEDuplicateDesc(r.aeDesc!, reply)
}

/// A flattened event sent to a run (machine_ae_send), and its flattened
/// reply when one was waited for.
func machineSend(_ target: machine_ae_process, flat: [UInt8], wait: Bool, timeoutMs: Int32) -> (reply: [UInt8]?, err: Int16) {
    var answer: UnsafeMutablePointer<UInt8>?
    var len: UInt32 = 0
    let err = flat.withUnsafeBufferPointer {
        machine_ae_send(target.pid, target.signature, $0.baseAddress, UInt32($0.count), wait ? 3 : 1, timeoutMs, &answer, &len)
    }
    defer { if let answer { bb_host_free(answer) } }
    return (answer.map { Array(UnsafeBufferPointer(start: $0, count: Int(len))) }, err)
}

/// A host Apple event sent to a classic program as the guest takes it
/// (ClassicAppleEvents), and the program's reply as a host reply event:
/// nil when none was waited for, or none came and the send failed (err).
func exchange(_ event: NSAppleEventDescriptor, wait: Bool,
              send: ([UInt8]) -> (reply: [UInt8]?, err: Int16)) -> (reply: NSAppleEventDescriptor?, err: Int16) {
    let flat = ClassicAppleEvents.flatten(event: event, wantsReply: wait)
    let (answer, err) = send(flat)
    if !wait || (answer == nil && err != 0) { return (nil, err) }
    let r = NSAppleEventDescriptor.appleEvent(withEventClass: fourCCValue("aevt"), eventID: fourCCValue("ansr"),
                                              targetDescriptor: nil, returnID: event.returnID, transactionID: 0)
    ClassicAppleEvents.fill(reply: r, flat: answer, error: err)
    return (r, err)
}

/// Run `source` with its events going to `target`; its result as text, or
/// the script's error.
func runScript(_ source: String, to target: machine_ae_process) -> (result: String, error: Int32) {
    scriptTarget = target
    guard let language = OSALanguage(forName: "AppleScript") else { return ("no AppleScript component", -1) }
    let instance = OSALanguageInstance(language: language)
    let ci = instance.componentInstance
    OSASetSendProc(ci, scriptSendProc, UnsafeMutableRawPointer(bitPattern: 1)!)
    var text = AEDesc()
    _ = source.withCString { AECreateDesc(fourCCValue("utf8"), $0, strlen($0), &text) }
    defer { AEDisposeDesc(&text) }
    var script = OSAID(kOSANullScript), result = OSAID(kOSANullScript)
    var err = OSACompile(ci, &text, Int32(kOSAModeNull), &script)
    if err == noErr { err = OSAExecute(ci, script, OSAID(kOSANullScript), Int32(kOSAModeNull), &result) }
    var out = AEDesc()
    if err == noErr {
        guard result != OSAID(kOSANullScript) else { return ("", 0) }
        OSADisplay(ci, result, fourCCValue("utf8"), Int32(kOSAModeNull), &out)
        return (NSAppleEventDescriptor(aeDescNoCopy: &out).stringValue ?? "", 0)
    }
    var number = AEDesc()
    let n = OSAScriptError(ci, fourCCValue("errn"), fourCCValue("long"), &number) == noErr
        ? NSAppleEventDescriptor(aeDescNoCopy: &number).int32Value : Int32(err)
    OSAScriptError(ci, fourCCValue("errs"), fourCCValue("utf8"), &out)
    return (NSAppleEventDescriptor(aeDescNoCopy: &out).stringValue ?? "", n == 0 ? Int32(err) : n)
}
#endif
