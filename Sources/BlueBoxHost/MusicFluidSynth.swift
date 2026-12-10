// QuickTime's music and the MIDI Manager's notes where there is no Apple
// DLS synthesizer (Linux): the same interface as Music.swift's, over
// HostSound's FluidSynth synthesizer, mixed into ClassicAudio's mixer with
// the Sound Manager's channels (or, offline, a mixer of its own rendered to
// nowhere, as macOS's engine for music is its own).
//
// Without libfluidsynth or a General MIDI SoundFont there is no music,
// and the first time a program plays some the run says why on stderr.

#if !canImport(AVFoundation)
import Foundation
import HostSound
import Toolbox

public final class ClassicMusic: @unchecked Sendable {
    public static let shared = ClassicMusic()

    private let lock = NSLock()
    /* Under `lock`. */
    private var music: OpaquePointer?
    private var mixer: OpaquePointer?          // offline: the music's own
    private var attached: OpaquePointer?       // the mixer it plays in
    private var renderer: MixerOfflineRenderer?
    private var why: String?
    private var said = false

    /// Hold the music still while the program is suspended, and go on (on
    /// the host's output it is paused with ClassicAudio's mixer).
    public func setSuspended(_ on: Bool) {
        lock.withLock { if let mixer { hs_mixer_set_paused(mixer, on) } }
    }

    /// The machine's General MIDI synthesizer on FluidSynth, mixed with
    /// ClassicAudio's sound on the host's output (installed before), or
    /// `offline` rendered to nowhere as the machine's clock goes.  False
    /// when there is none (no library, no SoundFont, or no output); the
    /// MIDI is then taken and dropped, said once on stderr.
    @discardableResult
    public func install(offline: Bool = false) -> Bool {
        let target: OpaquePointer? = lock.withLock {
            if offline {
                if mixer == nil { mixer = hs_mixer_new(MixerOfflineRenderer.rate) }
                return mixer
            }
            return ClassicAudio.shared.playingMixer
        }
        guard let target else {
            lock.withLock { if music == nil { why = "no sound output" } }
            machine_set_midi_handler({ id, events, n, _ in
                ClassicMusic.shared.play(id: id, events: events, count: Int(n))
            }, nil)
            return false
        }
        let ok = install(mixer: target)
        if ok && offline {
            lock.withLock { if renderer == nil { renderer = MixerOfflineRenderer(mixer: target, name: "music") } }
        }
        return ok
    }

    /// The same, mixed into `target` (tests render a mixer of their own);
    /// a synthesizer already made moves there.
    @discardableResult
    public func install(mixer target: OpaquePointer) -> Bool {
        let ok: Bool = lock.withLock {
            if let music {
                if let attached, attached != target { hs_mixer_set_music(attached, nil) }
                hs_mixer_set_music(target, music)
                attached = target
                return true
            }
            var err = [CChar](repeating: 0, count: 256)
            guard let m = hs_music_new(hs_mixer_rate(target), nil, &err, err.count) else {
                why = hostSoundText(err)
                return false
            }
            music = m
            hs_mixer_set_music(target, m)
            attached = target
            return true
        }
        machine_set_midi_handler({ id, events, n, _ in
            ClassicMusic.shared.play(id: id, events: events, count: Int(n))
        }, nil)
        return ok
    }

    /// On the machine's thread.
    private func play(id: Int32, events: UnsafePointer<machine_midi_event>?, count: Int) {
        guard let m = musicForPlay else {
            let say: String? = lock.withLock {
                guard !said, let why else { return nil }
                said = true
                return why
            }
            if let say { FileHandle.standardError.write(Data("music: \(say); the run has no music\n".utf8)) }
            return
        }
        let list = (0..<count).compactMap { events?[$0] }.map {
            hs_midi_event(delay_ms: $0.delay_ms, status: $0.status, data1: $0.data1, data2: $0.data2)
        }
        hs_music_send(m, id, list, Int32(list.count))
    }

    /// The synthesizer, read without the lock on the machine's thread: set
    /// once by install and never freed.
    private var musicForPlay: OpaquePointer? { music }

    /// Waits for the SoundFont to load (for tests): whether it did.
    public func waitLoaded() -> Bool { lock.withLock { music }.map { hs_music_wait($0, nil, 0) } ?? false }

    /// What the offline mix of the music rendered.
    public func offlineReport() -> String? { lock.withLock { renderer }?.report() }
}
#endif
