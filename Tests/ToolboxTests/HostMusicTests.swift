import CPU68K
import Foundation
import Testing
import BlueBoxHost
import HostSound
import Toolbox

/// The pitch of the sound in `s` (Hz at `rate`) by autocorrelation, over
/// `window` seconds from `from`: the first lag (from the shortest) whose
/// correlation is near the best, so a tone's octave below never wins.
func autocorrelationPitch(_ s: [Float], rate: Double, from: Double = 0.1, window: Double = 0.2) -> Double? {
    let start = Int(from * rate), n = Int(window * rate)
    let lags = Int(rate / 2000)...Int(rate / 50)
    guard start + n + lags.upperBound + 2 <= s.count else { return nil }
    let x = Array(s[start..<(start + n + lags.upperBound + 2)])
    let energy = x[0..<n].reduce(0) { $0 + $1 * $1 }
    guard energy > 0 else { return nil }
    var r = [Float](repeating: 0, count: lags.upperBound + 2)
    for lag in lags.lowerBound...(lags.upperBound + 1) {
        var sum: Float = 0
        for i in 0..<n { sum += x[i] * x[i + lag] }
        r[lag] = sum / energy
    }
    let best = lags.map { r[$0] }.max() ?? 0
    guard best > 0.5 else { return nil }
    for lag in lags where r[lag] >= 0.9 * best && r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1] {
        // Between samples: the parabola through the peak and its neighbours.
        let a = r[lag - 1], b = r[lag], c = r[lag + 1]
        let d = a - 2 * b + c
        let shift = d != 0 ? 0.5 * (a - c) / d : 0
        return rate / (Double(lag) + Double(shift))
    }
    return nil
}

private func midiHz(_ note: Int) -> Double { 440 * pow(2, Double(note - 69) / 12) }

private func left(_ stereo: [Float]) -> [Float] { stride(from: 0, to: stereo.count, by: 2).map { stereo[$0] } }

private func hostMusicPlays() -> Bool {
    var path = [CChar](repeating: 0, count: 1024)
    return hs_fluidsynth_available(nil, 0) && hs_soundfont_path(&path, path.count)
}

extension BlueBox {
    /// The General MIDI synthesizer where the host has no DLS synth
    /// (Linux): FluidSynth with a General MIDI SoundFont.  Run only where
    /// both are installed (the Linux image has them).
    @Suite(.serialized, .enabled(if: hostMusicPlays(), "FluidSynth and a General MIDI SoundFont"))
    struct HostMusic {
        static let rate = 48_000.0

        func synth() -> OpaquePointer {
            var err = [CChar](repeating: 0, count: 256)
            let m = hs_music_new(Self.rate, nil, &err, err.count)
            #expect(m != nil, "\(String(cString: err))")
            #expect(hs_music_wait(m, &err, err.count), "\(String(cString: err))")
            return m!
        }

        func send(_ m: OpaquePointer, _ id: Int32, _ events: [(Int32, UInt8, UInt8, UInt8)]) {
            let list = events.map { hs_midi_event(delay_ms: $0.0, status: $0.1, data1: $0.2, data2: $0.3) }
            hs_music_send(m, id, list, Int32(list.count))
        }

        func render(_ m: OpaquePointer, seconds: Double) -> [Float] {
            let frames = Int(seconds * Self.rate)
            var out = [Float](repeating: 0, count: frames * 2)
            // In the output's cycles, as PipeWire pulls it.
            var at = 0
            while at < frames {
                let n = min(1024, frames - at)
                out.withUnsafeMutableBufferPointer { hs_music_render(m, $0.baseAddress! + 2 * at, Int32(n)) }
                at += n
            }
            return out
        }

        /// A flute's A (General MIDI's 74th) sounds at 440 Hz, and stops
        /// when let go.
        @Test func aNoteSoundsAtItsPitch() {
            let m = synth()
            defer { hs_music_free(m) }
            send(m, 1, [(0, 0xC0, 73, 0), (0, 0x90, 69, 100)])
            let held = left(render(m, seconds: 0.5))
            let hz = autocorrelationPitch(held, rate: Self.rate)
            #expect(hz != nil && abs(hz! - 440) < 440 * 0.01, "\(String(describing: hz)) Hz")
            #expect((held.map { abs($0) }.max() ?? 0) > 0.05)
            send(m, 1, [(0, 0x80, 69, 0)])
            _ = render(m, seconds: 2.5) // its release, and the reverb's tail
            #expect(render(m, seconds: 0.1).allSatisfy { abs($0) < 0.001 })
        }

        /// A message sent ahead waits its delay, counted in the output's
        /// frames.
        @Test func aDelayedNoteWaitsItsTime() {
            let m = synth()
            defer { hs_music_free(m) }
            send(m, 1, [(0, 0xC0, 73, 0), (250, 0x90, 72, 100)])
            #expect(hs_music_queued(m) == 2)
            let out = left(render(m, seconds: 0.6))
            let onset = out.firstIndex { abs($0) > 0.005 } ?? 0
            #expect(abs(Double(onset) / Self.rate - 0.25) < 0.03, "starts at \(Double(onset) / Self.rate) s")
            let hz = autocorrelationPitch(out, rate: Self.rate, from: 0.35)
            #expect(hz != nil && abs(hz! - midiHz(72)) < midiHz(72) * 0.01, "\(String(describing: hz)) Hz")
        }

        /// Silencing one of the machine's synthesizers stops its notes and
        /// what it has waiting, and leaves another's playing: each has its
        /// own sixteen channels.
        @Test func silenceIsTheSynthesizersOwn() {
            let m = synth()
            defer { hs_music_free(m) }
            send(m, 1, [(0, 0xC0, 73, 0), (0, 0x90, 69, 100), (300, 0x90, 81, 100)])
            send(m, 2, [(0, 0xC0, 73, 0), (0, 0x90, 76, 100)])
            _ = render(m, seconds: 0.1)
            hs_music_send(m, 1, nil, 0)
            #expect(hs_music_queued(m) > 0) // the notes off, due now; the A at 300 ms gone
            _ = render(m, seconds: 1.5)
            #expect(hs_music_queued(m) == 0)
            let hz = autocorrelationPitch(left(render(m, seconds: 0.4)), rate: Self.rate, from: 0.05)
            #expect(hz != nil && abs(hz! - midiHz(76)) < midiHz(76) * 0.01, "\(String(describing: hz)) Hz")
        }

        /// The tenth channel of each synthesizer is General MIDI's drums:
        /// its F#1 is a closed hi-hat, noise with no steady pitch.
        @Test func theTenthChannelIsDrums() {
            let m = synth()
            defer { hs_music_free(m) }
            send(m, 5, [(0, 0x99, 42, 120)])
            let out = left(render(m, seconds: 0.3))
            #expect((out.map { abs($0) }.max() ?? 0) > 0.05)
            #expect(autocorrelationPitch(out, rate: Self.rate, from: 0.01, window: 0.1) == nil)
        }

        /// The mixer renders the music with its voices, and paused holds it.
        @Test func theMixerPlaysTheMusic() {
            let m = synth()
            let mixer = hs_mixer_new(Self.rate)!
            defer { hs_mixer_set_music(mixer, nil); hs_mixer_free(mixer); hs_music_free(m) }
            hs_mixer_set_music(mixer, m)
            send(m, 1, [(0, 0xC0, 73, 0), (0, 0x90, 69, 100)])
            hs_mixer_set_paused(mixer, true)
            var out = [Float](repeating: 0, count: 2 * 24_000)
            hs_mixer_render(mixer, &out, 24_000)
            #expect(out.allSatisfy { $0 == 0 })
            #expect(hs_music_queued(m) == 2)
            hs_mixer_set_paused(mixer, false)
            hs_mixer_render(mixer, &out, 24_000)
            let hz = autocorrelationPitch(left(out), rate: Self.rate)
            #expect(hz != nil && abs(hz! - 440) < 440 * 0.01, "\(String(describing: hz)) Hz")
        }

        #if !canImport(AVFoundation)
        /// QuickTime's note allocator and tune player, called as a program
        /// would, heard through ClassicMusic in a mix: the note at its
        /// pitch, then the tune's.
        @Test func theNoteAllocatorAndATuneAreHeard() {
            bootMachine()
            let mixer = hs_mixer_new(Self.rate)!
            #expect(ClassicMusic.shared.install(mixer: mixer))
            #expect(ClassicMusic.shared.waitLoaded())
            defer { machine_set_midi_handler(nil, nil) }
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            g_cpu!.pointee.halted = false
            let qt = QTTune()
            func mix(_ seconds: Double) -> [Float] {
                var out = [Float](repeating: 0, count: 2 * Int(seconds * Self.rate))
                hs_mixer_render(mixer, &out, Int32(seconds * Self.rate))
                return left(out)
            }

            let na = qt.openDefault("nota")
            let ncp = tb_NewPtr(4, false, true)
            #expect(qt.component(na, 4, [qt.guestBytes(qt.noteRequest(gm: 74)), ncp]) == 0) // NANewNoteChannel: a flute
            #expect(qt.component(na, 13, [rd32(ncp), 69, 100]) == 0)                        // NAPlayNote
            var hz = autocorrelationPitch(mix(0.5), rate: Self.rate)
            #expect(hz != nil && abs(hz! - 440) < 440 * 0.01, "the note: \(String(describing: hz)) Hz")
            #expect(qt.component(na, 13, [rd32(ncp), 69, 0]) == 0)
            #expect(qt.component(na, 5, [rd32(ncp)]) == 0)
            _ = mix(2.5)

            let tp = qt.openDefault("tune")
            #expect(qt.component(tp, 4, [qt.header(gm: 74)]) == 0)                      // TuneSetHeader
            #expect(qt.component(tp, 10, [qt.sequence(pitch: 72), 0x10000, 0, 0x7FFF_FFFF, 0, 0, 0]) == 0)
            hz = autocorrelationPitch(mix(0.4), rate: Self.rate)
            #expect(hz != nil && abs(hz! - midiHz(72)) < midiHz(72) * 0.01, "the tune: \(String(describing: hz)) Hz")
            #expect(qt.component(tp, 13, [0]) == 0)                                     // TuneStop
            _ = mix(2.5)
            #expect(mix(0.1).allSatisfy { abs($0) < 0.001 })
            #expect(qt.call([0x7008, 0xA82A], [tp]) >> 16 == 0)
            hs_mixer_set_music(mixer, nil)
        }
        #endif
    }

    /// The MIDI Manager's host client's side of the ALSA sequencer, where
    /// libasound is (the container has no sequencer device, so the client
    /// itself is tried only where one opens).
    @Suite(.enabled(if: hs_midi_available(nil, 0), "libasound"))
    struct ALSAMIDI {
        /// Messages go out as the sequencer's events and come back the same
        /// bytes: channel messages, a pitch bend, System Exclusive.
        @Test func messagesKeepTheirBytes() {
            let bytes: [UInt8] = [0x90, 60, 100, 0x80, 60, 0, 0xB3, 7, 90, 0xC9, 5, 0xE0, 0, 64,
                                  0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7]
            var out = [UInt8](repeating: 0, count: 64)
            let n = hs_midi_reencode(bytes, Int32(bytes.count), &out, Int32(out.count))
            #expect(Array(out.prefix(Int(max(n, 0)))) == bytes)
        }

        /// A client opens where there is a sequencer, with its ports'
        /// connections counted; without one it says why.
        @Test func aClientOrWhyNot() {
            var err = [CChar](repeating: 0, count: 256)
            if let h = hs_midi_open("Blue Box test", nil, nil, &err, err.count) {
                #expect(hs_midi_destinations(h) >= 0 && hs_midi_sources(h) >= 0)
                if hs_midi_destinations(h) == 0 { #expect(!hs_midi_send(h, [0x90, 60, 100], 3)) }
                hs_midi_close(h)
            } else {
                #expect(String(cString: err).contains("sequencer"))
            }
        }
    }
}
