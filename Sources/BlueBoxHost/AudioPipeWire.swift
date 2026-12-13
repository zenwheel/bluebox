// Sound output where there is no AVAudioEngine (Linux): the same interface
// as Audio.swift's, over HostSound's mixer (a voice for each of the
// machine's channels, resampled and mixed to stereo) and a PipeWire stream
// that pulls it.
//
// As on macOS the emulator never waits for the host: buffers are copied
// into the mixer on the calling thread, and PipeWire's data thread mixes
// what is there when it wants the next cycle.  With no PipeWire server
// (a container, a headless machine) nothing is installed and the run is
// as silent as a headless one.

#if !canImport(AVFoundation)
import Foundation
import HostSound
import Toolbox

public final class ClassicAudio: @unchecked Sendable {
    public static let shared = ClassicAudio()

    /// PipeWire's usual graph rate: the stream converts if the graph runs at another.
    static let outputRate = 48_000.0
    /// Frames a cycle asked of PipeWire (11 ms at 48 kHz, about what macOS's
    /// output unit takes; 1024 put another 11 ms between a key and the
    /// sound it starts); the machine keeps about a tenth of a second ahead.
    static let latency: Int32 = 512

    private let lock = NSLock()
    /* Under `lock`. */
    private var mixer: OpaquePointer?
    private var stream: OpaquePointer?
    private var renderer: MixerOfflineRenderer?

    /// The voices the mixer has (for tests): one for each channel heard
    /// lately, as the players on macOS.
    public var playerCount: Int { lock.withLock { mixer.map { Int(hs_mixer_voices($0)) } ?? 0 } }

    /// Route the machine's sound to the host (PipeWire); `offline`, mixed
    /// to nowhere as the machine's clock goes, with no server.  False when
    /// there is no server: the machine is left without a sound host.
    @discardableResult
    public func install(offline: Bool = false) -> Bool {
        let ok: Bool = lock.withLock {
            if mixer == nil { mixer = hs_mixer_new(offline ? MixerOfflineRenderer.rate : Self.outputRate) }
            guard let mixer else { return false }
            if offline {
                if renderer == nil { renderer = MixerOfflineRenderer(mixer: mixer, name: "sound") }
                return true
            }
            if stream != nil { return true }
            var err = [CChar](repeating: 0, count: 256)
            stream = hs_output_open("Blue Box", mixer, Self.latency, &err, err.count)
            if stream == nil {
                FileHandle.standardError.write(Data("sound: \(hostSoundText(err)); the run is silent\n".utf8))
                return false
            }
            return true
        }
        guard ok else { return false }
        machine_set_sound_handler({ channel, pcm, frames, channels, rate, volume, _ in
            guard let m = ClassicAudio.shared.mixerForPlay else { return }
            hs_mixer_play(m, channel, pcm, frames, channels, rate, volume) // nil pcm stops the channel
        }, nil)
        return true
    }

    /// The mixer, read without the lock on the machine's thread: set once
    /// by install and never freed.
    private var mixerForPlay: OpaquePointer? { mixer }

    /// The mixer playing on the host, for the music to be mixed into
    /// (ClassicMusic); nil when no stream plays it.
    var playingMixer: OpaquePointer? { lock.withLock { stream != nil ? mixer : nil } }

    /// Hold the sound still while the program is suspended, and go on.
    public func setSuspended(_ on: Bool) {
        lock.withLock {
            hs_mixer_set_paused(mixer, on)
            if let stream { hs_stream_set_active(stream, !on) }
        }
    }

    /// Everything given to the voices dropped (a save point put back:
    /// what they hold is the timeline left behind).
    public func stopAll() { lock.withLock { hs_mixer_stop_all(mixer) } }

    /// What the offline mix rendered (seconds, and seconds not silent).
    public func offlineReport() -> String? { lock.withLock { renderer }?.report() }
}

/// A C string HostSound wrote into a buffer.
func hostSoundText(_ buf: [CChar]) -> String { buf.withUnsafeBufferPointer { String(cString: $0.baseAddress!) } }

/// The mixer pulled on a queue of its own a slice at a time as the
/// machine's clock goes (a headless run's follows its instructions, faster
/// than the wall's), and thrown away; as Audio.swift's OfflineRenderer.
final class MixerOfflineRenderer: @unchecked Sendable {
    static let rate = 44_100.0
    private let mixer: OpaquePointer
    private let name: String
    private let queue = DispatchQueue(label: "bluebox.sound.offline")
    private let slice = 1024
    private var buffer: [Float]
    private var timer: DispatchSourceTimer?
    /* On `queue`. */
    private var started: UInt64 = 0
    private var frames: UInt64 = 0, loud: UInt64 = 0
    private var audible = Set<Int>() // the machine's seconds with sound in them

    init(mixer: OpaquePointer, name: String) {
        self.mixer = mixer
        self.name = name
        buffer = [Float](repeating: 0, count: slice * 2)
        queue.sync { started = machine_time_ns() }
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now(), repeating: .milliseconds(2))
        t.setEventHandler { [weak self] in self?.render() }
        t.resume()
        timer = t
    }

    private func render() {
        let now = machine_time_ns()
        let due = now > started ? UInt64(Double(now - started) / 1e9 * Self.rate) : 0
        while frames + UInt64(slice) <= due {
            let second = Int((Double(started) / 1e9 + Double(frames) / Self.rate).rounded(.down))
            let peak = buffer.withUnsafeMutableBufferPointer { out -> Float in
                hs_mixer_render(mixer, out.baseAddress, Int32(slice))
                return out.reduce(0) { max($0, abs($1)) }
            }
            frames += UInt64(slice)
            if peak > 1.0 / 32768 {
                loud += UInt64(slice)
                audible.insert(second)
            }
        }
    }

    /// Rendered up to the machine's now, and what was heard (the
    /// machine's seconds, as ranges).
    func report() -> String {
        queue.sync {
            render()
            var ranges: [(Int, Int)] = []
            for sec in audible.sorted() {
                if let last = ranges.last, last.1 == sec - 1 { ranges[ranges.count - 1].1 = sec } else { ranges.append((sec, sec)) }
            }
            let heard = ranges.map { $0.0 == $0.1 ? "\($0.0)" : "\($0.0)-\($0.1)" }
            func s(_ v: Double) -> String { String(format: "%.1f", v) }
            return "\(name): rendered \(s(Double(frames) / Self.rate)) s offline from \(s(Double(started) / 1e9)) s, "
                + "\(s(Double(loud) / Self.rate)) s of it not silent; heard at "
                + "\(heard.isEmpty ? "none" : heard.joined(separator: ",")) s"
        }
    }
}
#endif
