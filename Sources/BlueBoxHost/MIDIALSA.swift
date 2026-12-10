// The MIDI Manager's host client on Linux's MIDI, as MIDI.swift's on
// CoreMIDI: what programs send goes to every ALSA sequencer destination
// (none, and the machine plays it on the General MIDI synthesizer
// instead), and every sequencer source plays into it.  HostSound's
// alsamidi.c does the sequencer's side; without libasound or a sequencer
// nothing is installed and the synthesizer plays everything.

#if !canImport(CoreMIDI)
import Foundation
import HostSound
import Toolbox

public final class ClassicMIDI: @unchecked Sendable {
    public static let shared = ClassicMIDI()

    private let lock = NSLock()
    private var host: OpaquePointer?

    /// Whether the client was made (a sequencer to talk to).
    @discardableResult
    public func install() -> Bool {
        let made: OpaquePointer? = lock.withLock {
            if host == nil {
                host = hs_midi_open("Blue Box", { bytes, n, _ in
                    if let bytes, n > 0 { machine_midi_in(bytes, n) }
                }, nil, nil, 0)
            }
            return host
        }
        guard made != nil else { return false }
        machine_set_midi_out_handler({ bytes, n, _ in
            guard let bytes, let h = ClassicMIDI.shared.hostForSend else { return false }
            return hs_midi_send(h, bytes, n)
        }, nil)
        return true
    }

    /// The client, read without the lock on the machine's thread: set once
    /// by install and never closed.
    private var hostForSend: OpaquePointer? { host }

    /// Destinations and sources connected now.
    public var destinations: Int { Int(hs_midi_destinations(lock.withLock { host })) }
    public var sources: Int { Int(hs_midi_sources(lock.withLock { host })) }
}
#endif
