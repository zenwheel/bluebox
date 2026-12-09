// Sound input where there is no AVAudioEngine (Linux): the default
// PipeWire source for the Sound Input Manager, through a capture stream
// opened while a program has the device open, as SoundInput.swift's tap.
// With no PipeWire server there is no microphone (SimpleSound's Add... is
// off, and SndRecord says there is no sound input hardware).

#if !canImport(AVFoundation)
import Foundation
import HostSound
import Toolbox

public final class ClassicSoundInput: @unchecked Sendable {
    public static let shared = ClassicSoundInput()

    /// What is asked of the stream; PipeWire converts the source's to it,
    /// and the machine resamples to the device's rate.
    static let rate = 48_000.0
    static let channels: Int32 = 1

    private let lock = NSLock()
    /* Under `lock`. */
    private var stream: OpaquePointer?
    private var monitor = false

    /// Capture what the host's default output plays instead of its default
    /// source (from the next capture on; for tests, a loopback).
    public var hearsOutput: Bool {
        get { lock.withLock { monitor } }
        set { lock.withLock { monitor = newValue } }
    }

    /// Give the machine the default source, when there is a server; false
    /// if there is none.
    @discardableResult
    public func install() -> Bool {
        guard hs_pipewire_available(nil, 0) else { return false }
        machine_set_sound_input_handler({ start, _ in
            ClassicSoundInput.shared.capture(start)
        }, nil)
        return true
    }

    /// Start or stop capturing; false when there is nothing to capture from.
    func capture(_ on: Bool) -> Bool {
        lock.withLock {
            guard on else {
                hs_stream_close(stream)
                stream = nil
                return true
            }
            if stream != nil { return true }
            var err = [CChar](repeating: 0, count: 256)
            stream = hs_input_open("Blue Box sound input", Self.channels, Self.rate, monitor, { pcm, frames, channels, rate, _ in
                machine_sound_input(pcm, frames, channels, rate)
            }, nil, &err, err.count)
            if stream == nil {
                FileHandle.standardError.write(Data("sound input: \(hostSoundText(err))\n".utf8))
            }
            return stream != nil
        }
    }
}
#endif
