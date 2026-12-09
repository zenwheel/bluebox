import Foundation
import Testing
import BlueBoxHost
import HostSound
import Toolbox

private func cText(_ buf: [CChar]) -> String { buf.withUnsafeBufferPointer { String(cString: $0.baseAddress!) } }

/// The frequency of the sound in `s` (Hz at `rate`): its upward crossings
/// of zero, with a little hysteresis, over a quarter of a second from where
/// it starts being loud (a 10 ms way in, past any fade).
func soundFrequency(_ s: [Float], rate: Double, threshold: Float = 0.05) -> (hz: Double, peak: Float, start: Int)? {
    guard let first = s.firstIndex(where: { abs($0) > threshold }) else { return nil }
    let start = min(first + Int(rate / 100), s.count - 1)
    let end = min(start + Int(rate / 4), s.count - 1)
    var crossings: [Int] = []
    var low = false
    for i in start...end {
        if s[i] < -threshold / 2 { low = true } else if low && s[i] > threshold / 2 {
            low = false
            crossings.append(i)
        }
    }
    guard crossings.count > 2 else { return nil }
    let hz = Double(crossings.count - 1) / (Double(crossings.last! - crossings.first!) / rate)
    return (hz, s[start...end].map { abs($0) }.max() ?? 0, start)
}

extension BlueBox {
    /// HostSound's mixer: the Sound Manager's channels mixed for a host
    /// with only a stream to fill (Linux's PipeWire); plain C, tested on
    /// every host.
    @Suite struct HostSoundMixer {
        func render(_ m: OpaquePointer, _ frames: Int) -> [Float] {
            var out = [Float](repeating: 0, count: frames * 2)
            hs_mixer_render(m, &out, Int32(frames))
            return out
        }

        func sine(_ hz: Double, rate: Double, seconds: Double, amplitude: Double = 0.5, channels: Int = 1) -> [Int16] {
            let n = Int(rate * seconds)
            var pcm = [Int16](repeating: 0, count: n * channels)
            for i in 0..<n {
                let v = Int16(amplitude * 32767 * sin(2 * .pi * hz * Double(i) / rate))
                for ch in 0..<channels { pcm[i * channels + ch] = v }
            }
            return pcm
        }

        /// A mono buffer at half the output's rate is heard on both sides at
        /// its level, scaled by its volume; a stereo channel beside it adds
        /// its own left and right.
        @Test func resamplesMixesAndScales() {
            let m = hs_mixer_new(48_000)!
            defer { hs_mixer_free(m) }
            let mono = [Int16](repeating: 16384, count: 2400)   // 0.5, 0.1 s at 24 kHz
            hs_mixer_play(m, 1, mono, 2400, 1, 24_000, 0.5)
            var stereo = [Int16](repeating: 0, count: 4800 * 2)  // 0.1 s at 48 kHz
            for i in 0..<4800 { stereo[2 * i] = 8192; stereo[2 * i + 1] = -8192 }
            hs_mixer_play(m, 2, stereo, 4800, 2, 48_000, 1)
            #expect(hs_mixer_voices(m) == 2)
            let out = render(m, 4000)
            #expect(abs(out[2000] - (0.25 + 0.25)) < 0.001)       // left
            #expect(abs(out[2001] - (0.25 - 0.25)) < 0.001)       // right
            // Played out (0.1 s is 4800 frames), the rest is silence.
            _ = render(m, 800)
            let after = render(m, 2000)
            #expect(after.allSatisfy { $0 == 0 })
            #expect(hs_mixer_backlog(m, 1) == 0)
        }

        /// A tone keeps its pitch through the resampling (a classic 22 kHz
        /// sound on a 48 kHz output), and two buffers of it play on from
        /// each other without a seam.
        @Test func toneKeepsItsPitchAcrossBuffers() {
            let m = hs_mixer_new(48_000)!
            defer { hs_mixer_free(m) }
            let rate = 22_254.545454
            let pcm = sine(1000, rate: rate, seconds: 0.5)
            let half = pcm.count / 2
            pcm.withUnsafeBufferPointer { p in
                hs_mixer_play(m, 7, p.baseAddress, Int32(half), 1, rate, 1)
                hs_mixer_play(m, 7, p.baseAddress! + half, Int32(pcm.count - half), 1, rate, 1)
            }
            let out = render(m, 24_000)
            let left = stride(from: 0, to: out.count, by: 2).map { out[$0] }
            let f = soundFrequency(left, rate: 48_000)
            #expect(f != nil && abs(f!.hz - 1000) < 5)
            #expect(f != nil && abs(f!.peak - 0.5) < 0.02)
            // No jump at the seam (a sample's worth of the tone at most).
            let seam = Int(Double(half) / rate * 48_000)
            let jump = (seam - 3..<seam + 3).map { abs(left[$0 + 1] - left[$0]) }.max()!
            #expect(jump < 0.08)
        }

        /// Stopping a channel drops what it had; all of them, everything.
        @Test func stopDropsWhatWaits() {
            let m = hs_mixer_new(44_100)!
            defer { hs_mixer_free(m) }
            let pcm = [Int16](repeating: 1000, count: 4410)
            hs_mixer_play(m, 1, pcm, 4410, 1, 44_100, 1)
            hs_mixer_play(m, 2, pcm, 4410, 1, 44_100, 1)
            hs_mixer_stop(m, 1)
            #expect(hs_mixer_backlog(m, 1) == 0 && hs_mixer_backlog(m, 2) > 0.09)
            hs_mixer_play(m, 1, nil, 0, 1, 44_100, 1) // a nil buffer stops it too
            hs_mixer_stop_all(m)
            #expect(render(m, 1000).allSatisfy { $0 == 0 })
        }

        /// Sound that fell more than half a second behind is dropped when
        /// the next buffer comes, which plays at once.
        @Test func aBacklogPastHalfASecondIsDropped() {
            let m = hs_mixer_new(44_100)!
            defer { hs_mixer_free(m) }
            let second = [Int16](repeating: 1000, count: 44_100)
            hs_mixer_play(m, 1, second, 44_100, 1, 44_100, 1)
            #expect(abs(hs_mixer_backlog(m, 1) - 1.0) < 0.001)    // a whole second: the first is kept
            let tenth = [Int16](repeating: -2000, count: 4410)
            hs_mixer_play(m, 1, tenth, 4410, 1, 44_100, 1)
            #expect(abs(hs_mixer_backlog(m, 1) - 0.1) < 0.001)
            #expect(abs(render(m, 10)[0] - (-2000 / 32768)) < 0.0001)
        }

        /// A buffer in another format than the channel's last starts it
        /// afresh (a new player on macOS).
        @Test func anotherFormatStartsAfresh() {
            let m = hs_mixer_new(44_100)!
            defer { hs_mixer_free(m) }
            hs_mixer_play(m, 3, [Int16](repeating: 1000, count: 2205), 2205, 1, 22_050, 1)
            hs_mixer_play(m, 3, [Int16](repeating: 3000, count: 882), 441, 2, 44_100, 1)
            #expect(abs(hs_mixer_backlog(m, 3) - 0.01) < 0.0001)
            #expect(abs(render(m, 1)[0] - 3000 / 32768) < 0.0001)
        }

        /// Paused (the program suspended), nothing plays and nothing is
        /// lost: it goes on from where it was.
        @Test func pausedHoldsItsPlace() {
            let m = hs_mixer_new(44_100)!
            defer { hs_mixer_free(m) }
            hs_mixer_play(m, 1, [Int16](repeating: 1000, count: 4410), 4410, 1, 44_100, 1)
            _ = render(m, 441)
            hs_mixer_set_paused(m, true)
            #expect(render(m, 441).allSatisfy { $0 == 0 })
            #expect(abs(hs_mixer_backlog(m, 1) - 0.09) < 0.0001)
            hs_mixer_set_paused(m, false)
            #expect(render(m, 441)[0] > 0)
            #expect(abs(hs_mixer_backlog(m, 1) - 0.08) < 0.0001)
        }

        /// Voices whose sound played out a second ago go when another
        /// channel comes, past sixteen of them.
        @Test func playedOutVoicesGo() {
            let m = hs_mixer_new(44_100)!
            defer { hs_mixer_free(m) }
            let pcm = [Int16](repeating: 1000, count: 100)
            for id in 1...20 { hs_mixer_play(m, Int32(id), pcm, 100, 1, 44_100, 1) }
            #expect(hs_mixer_voices(m) == 20)
            Thread.sleep(forTimeInterval: 1.1)
            hs_mixer_play(m, 21, pcm, 100, 1, 44_100, 1)
            #expect(hs_mixer_voices(m) == 1)
        }

        /// Without PipeWire (macOS, or no server) the streams are not made
        /// and say why.
        @Test func noServerNoStream() {
            guard !hs_pipewire_available(nil, 0) else { return }
            var why = [CChar](repeating: 0, count: 200)
            #expect(!hs_pipewire_available(&why, why.count) && !cText(why).isEmpty)
            let m = hs_mixer_new(48_000)!
            defer { hs_mixer_free(m) }
            #expect(hs_output_open("test", m, 1024, nil, 0) == nil)
        }
    }

    /// Sound through a PipeWire server: what is played reaches the default
    /// sink with its samples, and what the sink plays can be captured.  Run
    /// only where a server answers (on Linux, linux.sh with
    /// BLUEBOX_LINUX_SOUND=1: a null sink and source).
    @Suite(.serialized, .enabled(if: hs_pipewire_available(nil, 0), "a PipeWire server"))
    struct PipeWireSound {
        nonisolated(unsafe) static var captured: [Float] = []
        nonisolated(unsafe) static var capturedRate = 0.0
        static let capturedLock = NSLock()

        /// Capture what the default sink plays (mono) for `seconds` while
        /// `body` plays.
        func capturing(seconds: Double, _ body: () -> Void) -> [Float] {
            Self.capturedLock.withLock { Self.captured = [] }
            var err = [CChar](repeating: 0, count: 200)
            let input = hs_input_open("bluebox-test-monitor", 1, 48_000, true, { pcm, frames, _, rate, _ in
                guard let pcm else { return }
                PipeWireSound.capturedLock.withLock {
                    PipeWireSound.captured += UnsafeBufferPointer(start: pcm, count: Int(frames))
                    PipeWireSound.capturedRate = rate
                }
            }, nil, &err, err.count)
            #expect(input != nil, "\(cText(err))")
            defer { hs_stream_close(input) }
            waitStreaming(input)
            body()
            Thread.sleep(forTimeInterval: seconds)
            return Self.capturedLock.withLock { Self.captured }
        }

        func waitStreaming(_ s: OpaquePointer?) {
            for _ in 0..<100 where !hs_stream_streaming(s) { Thread.sleep(forTimeInterval: 0.02) }
            #expect(hs_stream_streaming(s))
        }

        /// A tone given to the mixer is heard at the sink at its pitch and
        /// level: the stream's format, rate and channels are right.
        @Test func aToneReachesTheSink() {
            let m = hs_mixer_new(48_000)!
            var err = [CChar](repeating: 0, count: 200)
            let output = hs_output_open("bluebox-test", m, 1024, &err, err.count)
            #expect(output != nil, "\(cText(err))")
            defer { hs_stream_close(output); hs_mixer_free(m) }
            waitStreaming(output)
            let rate = 22_050.0
            let pcm = (0..<Int(rate * 0.6)).map { Int16(0.5 * 32767 * sin(2 * .pi * 440 * Double($0) / rate)) }
            let heard = capturing(seconds: 1.0) { hs_mixer_play(m, 1, pcm, Int32(pcm.count), 1, rate, 1) }
            #expect(hs_stream_cycles(output) > 10)
            let f = soundFrequency(heard, rate: Self.capturedRate)
            #expect(f != nil, "nothing heard in \(heard.count) frames")
            if let f {
                #expect(abs(f.hz - 440) < 3)
                #expect(abs(f.peak - 0.5) < 0.05)
                // About as long as it was (0.6 s), give or take a cycle or two.
                let first = heard.firstIndex(where: { abs($0) > 0.05 })!
                let loud = heard.lastIndex(where: { abs($0) > 0.05 })! - first
                #expect(abs(Double(loud) / Self.capturedRate - 0.6) < 0.06)
            }
        }

        #if !canImport(AVFoundation)
        /// A classic program's sound, end to end: a 'snd ' played with
        /// SndPlay goes through ClassicAudio to the sink, and the Sound
        /// Input Manager, its source the sink's monitor, records it back at
        /// the pitch it had.
        @Test func sndPlayIsHeardAndRecordedBack() {
            launchTestApp()
            #expect(ClassicAudio.shared.install())
            ClassicSoundInput.shared.hearsOutput = true
            #expect(ClassicSoundInput.shared.install())
            defer {
                machine_set_sound_handler(nil, nil)
                machine_set_sound_input_handler(nil, nil)
                ClassicSoundInput.shared.hearsOutput = false
            }
            // A second of a 660 Hz tone, 8-bit offset binary at 22 kHz.
            let rate = 22_254.545454, n = 22_254
            let body = (0..<n).map { UInt8(128 + Int(90 * sin(2 * .pi * 660 * Double($0) / rate))) }
            let header = cat(be32(0), be32(UInt32(n)), be32(0x56EE_8BA3), be32(0), be32(0), [0, 60])
            let snd = cat(be16(1), be16(1), be16(5), be32(0), be16(1),
                          be16(0x8000 | 81), be16(0), be32(20), header, body)
            let h = tb_NewHandle(Int32(snd.count), false, false)
            for (i, b) in snd.enumerated() { wr8(rd32(h) + UInt32(i), b) }

            // Record 1.5 s asynchronously from the "Built-in" device.
            let r = tb_NewPtr(4, false, true)
            #expect(tb_SPBOpenDevice(0, 1, r) == 0)
            let refnum = rd32(r)
            let count: UInt32 = 33_000
            let pb = tb_NewPtr(38, false, true), buffer = tb_NewPtr(Int32(count), false, true)
            wr32(pb, refnum)
            wr32(pb + 4, count)
            wr32(pb + 12, count)
            wr32(pb + 16, buffer)
            #expect(tb_SPBRecord(pb, 1) == 0)
            Thread.sleep(forTimeInterval: 0.2) // the capture stream reaching the graph
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
            #expect(tb_SndPlay(rd32(chanp), h, 1) == 0) // asynchronously: the machine's clock stays
            Thread.sleep(forTimeInterval: 1.4)
            machine_skip_time(2_000_000_000)
            sound_pump()
            #expect(rd16(pb + 32) == 0 && rd32(pb + 4) == count)
            let recorded = (0..<Int(count)).map { (Float(rd8(buffer + UInt32($0))) - 128) / 128 }
            let f = soundFrequency(recorded, rate: rate)
            #expect(f != nil, "nothing recorded")
            if let f {
                #expect(abs(f.hz - 660) < 5)
                #expect(f.peak > 0.3 && f.peak < 0.9)
            }
            #expect(tb_SPBCloseDevice(Int32(bitPattern: refnum)) == 0)
            #expect(tb_SndDisposeChannel(rd32(chanp), 1) == 0)
        }
        #endif
    }
}
