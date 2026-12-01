import BlueBoxHost
import Foundation
import Testing
import Toolbox

/// Bits written most significant first, as Sorenson Video's frames are read.
struct BitWriter {
    var bytes: [UInt8] = []
    var count = 0

    mutating func put(_ value: Int, _ bits: Int) {
        for i in stride(from: bits - 1, through: 0, by: -1) {
            if count % 8 == 0 { bytes.append(0) }
            if (value >> i) & 1 != 0 { bytes[count / 8] |= UInt8(0x80 >> (count % 8)) }
            count += 1
        }
    }

    /// Padded with zero bytes (the decoder wants the frame longer than its header).
    func padded(_ n: Int = 8) -> [UInt8] { bytes + [UInt8](repeating: 0, count: n) }
}

/// Sorenson Video 1 through our video decoders (qt_codec_ff.c over the
/// FFDecoders target), with frames written here: a 16 by 16 picture is one
/// block of luma and one of each chroma, each block a mean alone.
@Suite(.trackedBlocks) struct QTSorensonVideo {
    static let svq1: UInt32 = 0x5356_5131

    init() { ClassicImages.install() }

    /// The intra means' codes (FFmpeg's svq1_vlc.h) for the values used here.
    static let intraMean: [Int: (Int, Int)] = [16: (0x01, 16), 128: (0x49, 8), 200: (0x31, 9), 235: (0x07, 11)]

    /// The frame header: frame code 0x20, the temporal reference, the type
    /// (0 key, 1 delta), for a key frame its size (code 7: 12 bits each).
    func header(_ w: inout BitWriter, key: Bool, width: Int = 16, height: Int = 16, tempref: Int = 0) {
        w.put(0x20, 22)
        w.put(tempref, 8)
        w.put(key ? 0 : 1, 2)
        if key {
            w.put(0, 5)
            w.put(7, 3)
            w.put(width, 12)
            w.put(height, 12)
        }
        w.put(0, 2) // no checksums, no extra fields
    }

    /// An intra block of one value: not split, mean only (stages 0 at level 5), its mean.
    func meanBlock(_ w: inout BitWriter, _ mean: Int) {
        w.put(0, 1)
        w.put(1, 1)
        let (code, len) = Self.intraMean[mean]!
        w.put(code, len)
    }

    func keyFrame(y: Int, u: Int, v: Int, width: Int = 16, height: Int = 16) -> [UInt8] {
        var w = BitWriter()
        header(&w, key: true, width: width, height: height)
        let blocks = [(width + 15) / 16 * ((height + 15) / 16), ((width / 4 + 15) / 16) * ((height / 4 + 15) / 16)]
        for _ in 0..<blocks[0] { meanBlock(&w, y) }
        for c in [u, v] { for _ in 0..<blocks[1] { meanBlock(&w, c) } }
        return w.padded()
    }

    /// A delta frame of blocks blocks: every one skipped (code 1), or the
    /// first intra (code 000) with a new mean.
    func deltaFrame(y: Int? = nil, blocks: Int = 3) -> [UInt8] {
        var w = BitWriter()
        header(&w, key: false, tempref: 1)
        if let y {
            w.put(0, 3)
            meanBlock(&w, y)
        } else {
            w.put(1, 1)
        }
        for _ in 1..<blocks { w.put(1, 1) }
        return w.padded()
    }

    /// BT.601's studio range to RGB.
    func rgb(_ y: Int, _ u: Int, _ v: Int) -> [Int] {
        let l = Double(y - 16) * 255 / 219, cb = Double(u - 128) * 255 / 224, cr = Double(v - 128) * 255 / 224
        return [l + 1.402 * cr, l - 0.344136 * cb - 0.714136 * cr, l + 1.772 * cb].map { max(0, min(255, Int($0.rounded()))) }
    }

    final class Decoder {
        let dec: OpaquePointer
        let width: Int, height: Int
        var frame: [UInt8]

        init(width: Int = 16, height: Int = 16) throws {
            var format = qt_video_format(format: QTSorensonVideo.svq1, width: Int32(width), height: Int32(height),
                                         depth: 24, palette: nil, desc: nil, desc_len: 0)
            dec = try #require(qt_vdec_new(&format))
            self.width = width
            self.height = height
            frame = [UInt8](repeating: 0, count: width * height * 4)
        }
        deinit { qt_vdec_free(dec) }

        func decode(_ sample: [UInt8]) -> Bool {
            sample.withUnsafeBufferPointer { s in
                frame.withUnsafeMutableBufferPointer { qt_vdec_decode(dec, s.baseAddress, s.count, $0.baseAddress) }
            }
        }

        func pixel(_ x: Int, _ y: Int) -> [Int] { (0..<3).map { Int(frame[(y * width + x) * 4 + $0]) } }
    }

    func close(_ a: [Int], _ b: [Int]) -> Bool { zip(a, b).allSatisfy { abs($0 - $1) <= 1 } }

    @Test func decodersAreOurs() {
        #expect(qt_vdec_supported(Self.svq1, 24))
        #expect(qt_codec_decodes(Self.svq1))
        #expect(qt_codec_type_name(Self.svq1).map { String(cString: $0) } == "Sorenson Video")
    }

    @Test func aKeyFrameOfMeans() throws {
        let d = try Decoder()
        #expect(d.decode(keyFrame(y: 200, u: 128, v: 235)))
        let want = rgb(200, 128, 235)
        for (x, y) in [(0, 0), (15, 0), (7, 9), (15, 15)] { #expect(close(d.pixel(x, y), want)) }
        #expect(d.frame[3] == 255)
    }

    @Test func deltaFramesKeepAndChangeThePicture() throws {
        let d = try Decoder()
        #expect(d.decode(keyFrame(y: 128, u: 16, v: 200)))
        let first = d.frame
        #expect(d.decode(deltaFrame()))
        #expect(d.frame == first) // all skipped
        #expect(d.decode(deltaFrame(y: 235)))
        #expect(close(d.pixel(4, 4), rgb(235, 16, 200)))
    }

    @Test func aDeltaFrameNeedsAKeyFrameFirst() throws {
        let d = try Decoder()
        #expect(!d.decode(deltaFrame()))
        #expect(d.decode(keyFrame(y: 128, u: 128, v: 128)))
        #expect(d.decode(deltaFrame()))
    }

    @Test func damagedFramesFail() throws {
        let d = try Decoder()
        var bad = keyFrame(y: 128, u: 128, v: 128)
        bad[0] = 0xFF // not a frame code
        #expect(!d.decode(bad))
        #expect(!d.decode([]))
        #expect(!d.decode(Array(keyFrame(y: 128, u: 128, v: 128).prefix(3))))
        #expect(d.decode(keyFrame(y: 128, u: 128, v: 128)))
    }

    /// A key frame larger than the description: the decoder grows, the
    /// frame shows its top left.
    @Test func aLargerKeyFrame() throws {
        let d = try Decoder()
        #expect(d.decode(keyFrame(y: 200, u: 128, v: 128, width: 48, height: 32)))
        #expect(close(d.pixel(15, 15), rgb(200, 128, 128)))
        #expect(d.decode(deltaFrame(blocks: 6 + 2)))
    }
}

/// QDesign Music 1 and 2: parameters from the 'wave' atom, packets decoded
/// through our sound formats (qt_codec.c, qt_codec_ff.c).
@Suite(.trackedBlocks) struct QTQDesignMusic {
    init() { ClassicImages.install() }

    static func atom(_ type: String, _ body: [UInt8]) -> [UInt8] {
        let n = body.count + 8
        return [UInt8(n >> 24), UInt8((n >> 16) & 255), UInt8((n >> 8) & 255), UInt8(n & 255)] + Array(type.utf8) + body
    }
    static func be32(_ v: Int) -> [UInt8] { [UInt8((v >> 24) & 255), UInt8((v >> 16) & 255), UInt8((v >> 8) & 255), UInt8(v & 255)] }

    /// A 'wave' atom: 'frma' naming the format, 'QDCA' with the parameters
    /// (1, channels, rate, bit rate, block size, FFT size, packet bytes).
    static func wave(_ format: String, channels: Int, rate: Int, bitRate: Int, block: Int, fft: Int, packet: Int) -> [UInt8] {
        atom("wave", atom("frma", Array(format.utf8)) +
            atom("QDCA", [1, channels, rate, bitRate, block, fft, packet].flatMap(be32)) + be32(8) + be32(0))
    }

    /// A version 1 sound description holding the atom.
    static func description(_ format: String, channels: Int, wave: [UInt8]) -> [UInt8] {
        var d = [UInt8](repeating: 0, count: 52)
        d[4..<8] = ArraySlice(Array(format.utf8))
        d[17] = 1 // version 1
        d[25] = UInt8(channels)
        d[27] = 16
        d[32] = 0xAC; d[33] = 0x44 // 44100
        d += wave
        d[0..<4] = ArraySlice(be32(d.count))
        return d
    }

    /// A description's format, its cookie pointing into memory of its own.
    final class Format {
        let bytes: UnsafeMutableBufferPointer<UInt8>
        var f = qt_sound_format()

        init(_ desc: [UInt8]) {
            bytes = .allocate(capacity: desc.count)
            _ = bytes.initialize(from: desc)
            f.format = UInt32(desc[4]) << 24 | UInt32(desc[5]) << 16 | UInt32(desc[6]) << 8 | UInt32(desc[7])
            f.channels = Int32(desc[25])
            f.bits = 16
            f.rate = 44100
            qt_sound_desc_extras(bytes.baseAddress, UInt32(desc.count), &f)
        }
        deinit { bytes.deallocate() }
    }

    @Test func qdm2Parameters() {
        let desc = Self.description("QDM2", channels: 1, wave: Self.wave("QDM2", channels: 1, rate: 44100, bitRate: 12000,
                                                                          block: 4096, fft: 256, packet: 138))
        let fmt = Format(desc)
        #expect(fmt.f.frames_per_packet == 4096 && fmt.f.bytes_per_packet == 138 && fmt.f.cookie != nil)
        #expect(qt_adec_supported(&fmt.f) && qt_adec_stateful(&fmt.f) && !qt_adec_host(&fmt.f))
        #expect(qt_adec_bytes(&fmt.f, 4096 * 3) == 138 * 3)
        #expect(qt_adec_bytes(&fmt.f, 4097) == 138 * 2)
        // empty packets decode to silence, a packet's frames each
        let data = [UInt8](repeating: 0, count: 138 * 3)
        var pcm: UnsafeMutablePointer<Int16>?
        let n = data.withUnsafeBufferPointer { qt_adec_decode(&fmt.f, $0.baseAddress, $0.count, &pcm) }
        defer { bb_free(pcm) }
        #expect(n == 4096 * 3)
        if let pcm { #expect((0..<Int(n)).allSatisfy { pcm[$0] == 0 }) }
    }

    /// A run goes on from chunk to chunk; a save point put back over it
    /// closes its decoder (the host's), and the next chunk starts afresh.
    @Test func aRunForgetsItsDecoder() {
        let fmt = Format(Self.description("QDM2", channels: 1, wave: Self.wave("QDM2", channels: 1, rate: 44100,
                                                                                bitRate: 12000, block: 4096, fft: 256,
                                                                                packet: 138)))
        let data = [UInt8](repeating: 0, count: 138 * 2)
        var run: OpaquePointer?
        defer { qt_adec_run_free(run) }
        var pcm: UnsafeMutablePointer<Int16>?
        let n = data.withUnsafeBufferPointer {
            qt_adec_run_decode(&run, &fmt.f, 0, nil, 0, $0.baseAddress, $0.count, nil, 0, &pcm)
        }
        bb_free(pcm)
        #expect(n == 4096 * 2)
        #expect(qt_adec_run_preroll(run, &fmt.f, 1) == 0) // the next chunk follows on
        qt_adec_run_forget_host(run)
        #expect(qt_adec_run_preroll(run, &fmt.f, 1) == 138 * 2)
        let again = data.withUnsafeBufferPointer {
            qt_adec_run_decode(&run, &fmt.f, 1, $0.baseAddress, $0.count, $0.baseAddress, $0.count, nil, 0, &pcm)
        }
        bb_free(pcm)
        #expect(again == 4096 * 2)
    }

    @Test func qdmcParametersComeFromTheAtom() {
        // the description says mono; the parameters, stereo at 22050
        let desc = Self.description("QDMC", channels: 1, wave: Self.wave("QDMC", channels: 2, rate: 22050, bitRate: 48000,
                                                                          block: 8192, fft: 256, packet: 1114))
        let fmt = Format(desc)
        #expect(fmt.f.channels == 2 && fmt.f.rate == 22050)
        #expect(fmt.f.frames_per_packet == 4096 && fmt.f.bytes_per_packet == 1114) // 4096 frames at 16-32 kHz
        #expect(qt_adec_supported(&fmt.f) && qt_adec_stateful(&fmt.f))
    }

    @Test func badParametersAreRefused() {
        // an FFT size the decoder doesn't know
        let desc = Self.description("QDM2", channels: 1, wave: Self.wave("QDM2", channels: 1, rate: 44100, bitRate: 12000,
                                                                          block: 4096, fft: 1024, packet: 138))
        let fmt = Format(desc)
        #expect(!qt_adec_supported(&fmt.f))
        // no atom at all
        let none = Format(Self.description("QDM2", channels: 1, wave: []))
        #expect(!qt_adec_supported(&none.f))
    }
}

/// Corpus movies (skipped when the corpus isn't there): a compressed
/// header with Sorenson Video 1 and QDesign Music 2 (Mac OS 9.1's help
/// sample), and Sorenson with QDesign Music 1 (MACup's iMac spot), played
/// by the native player.  Their frames and sound were checked against
/// FFmpeg 7.1's: the pictures' YUV the same, the sound within one step.
@Suite(.trackedBlocks) struct QTSorensonQDesignCorpus {
    static let corpus = NSHomeDirectory() + "/VAM/corpus/"
    static let helpSample = corpus + "batch-0013/Mac OS 9.1 Update/Mac OS 9.1 Update/Mac OS 9.1 Update/Software Installers/"
        + "System Software/Help/Mac Help/System Folder/Help/Mac Help/mm/shrd/Sample Movie"
    static let iMacSpot = corpus + "batch-0012/MACup_CD_4-99.iso_/MACup CD 4:99/Apple Software/Movies/iMac KinoSpot.mov"

    init() { ClassicImages.install() }

    /// The movie's player and length (ms), from its header as QuickTime reads it.
    static func open(_ path: String) throws -> (OpaquePointer, Int64)? {
        guard FileManager.default.fileExists(atPath: path) else { return nil }
        var len: UInt32 = 0
        let moov = try #require(qt_moov_of_file(path, &len))
        defer { bb_free(moov) }
        let m = Array(UnsafeBufferPointer(start: moov, count: Int(len)))
        let r = try #require(m.indices.first { $0 + 4 <= m.count && m[$0..<$0 + 4].elementsEqual("mvhd".utf8) })
        func be32(_ o: Int) -> Int64 { Int64(m[o]) << 24 | Int64(m[o + 1]) << 16 | Int64(m[o + 2]) << 8 | Int64(m[o + 3]) }
        let scale = be32(r + 16), duration = be32(r + 20)
        let p = try #require(qt_native_open(moov, len, path, Int32(scale), nil, 0))
        return (p, duration * 1000 / scale)
    }

    /// FNV-1a over the frames shown every step ms.
    static func framesHash(_ p: OpaquePointer, _ ms: Int64, step: Int64) -> (UInt64, Int) {
        var hash: UInt64 = 0xCBF2_9CE4_8422_2325, n = 0, serial: UInt32 = 0, w: Int32 = 0, h: Int32 = 0
        var rgba: UnsafeMutablePointer<UInt8>?
        defer { bb_free(rgba) }
        for t in stride(from: Int64(1), to: ms, by: Int(step)) where qt_native_frame(p, t, &serial, &rgba, &w, &h) {
            for i in 0..<Int(w * h * 4) { hash = (hash ^ UInt64(rgba![i])) &* 0x100_0000_01B3 }
            n += 1
        }
        return (hash, n)
    }

    /// The sound to ms, a second at a time (within the sound's edit), and its RMS.
    static func sound(_ p: OpaquePointer, _ ms: Int64, step: Int64 = 1000) -> ([Int16], Double) {
        var all: [Int16] = []
        for t in stride(from: Int64(0), to: ms, by: Int(step)) {
            var pcm: UnsafeMutablePointer<Int16>?, ch: Int32 = 0, rate = 0.0
            let n = qt_native_sound(p, t, min(t + step, ms), &pcm, &ch, &rate)
            if let pcm { all += UnsafeBufferPointer(start: pcm, count: Int(n) * Int(ch)) }
            bb_free(pcm)
        }
        let rms = (all.reduce(0.0) { $0 + Double($1) * Double($1) } / Double(max(all.count, 1))).squareRoot()
        return (all, rms)
    }

    /// Played in order a second at a time, or in pieces of another length,
    /// the sound is the same stream: the decoder goes on across chunks.
    func sameStream(_ a: [Int16], _ b: [Int16]) -> Bool {
        a.count == b.count && zip(a, b).allSatisfy { abs(Int($0) - Int($1)) <= 1 }
    }

    @Test func helpSampleMovie() throws {
        guard let (p, ms) = try Self.open(Self.helpSample) else { return }
        defer { qt_native_close(p) }
        #expect(qt_native_has_video(p) && qt_native_has_sound(p))
        let (hash, n) = Self.framesHash(p, ms, step: 1000 / 15)
        #expect(n == 45)
        #expect(hash == 3_782_016_141_062_288_160)
        let (pcm, rms) = Self.sound(p, 2000)
        #expect(pcm.count == 88200)
        #expect(abs(rms - 15328) < 15) // FFmpeg's: 15328
        let (other, _) = Self.sound(p, 2000, step: 370)
        #expect(sameStream(pcm, other))
    }

    @Test func iMacSpot() throws {
        guard let (p, ms) = try Self.open(Self.iMacSpot) else { return }
        defer { qt_native_close(p) }
        let (hash, n) = Self.framesHash(p, 3000, step: 1000 / 24)
        #expect(n > 60)
        #expect(hash == 14_736_938_981_611_741_332)
        let (pcm, rms) = Self.sound(p, min(ms, 30000))
        #expect(pcm.count == 1_323_000 * 2)
        #expect(abs(rms - 5955) < 6) // FFmpeg's: 5955
        let (other, _) = Self.sound(p, 5000, step: 230)
        #expect(sameStream(Array(pcm.prefix(other.count)), other))
    }
}

/// Opt in, for checking against FFmpeg: with BLUEBOX_SVQDM_DUMP set to a
/// movie and BLUEBOX_SVQDM_DIR to a folder, the native player's frames at
/// each step of BLUEBOX_SVQDM_FPS (15 if not set; dir/frame-NNNN.rgba) and
/// its sound (dir/sound.pcm, 16-bit native-endian) written out.
@Suite(.trackedBlocks) struct QTSorensonQDesignDump {
    @Test func dump() throws {
        let env = ProcessInfo.processInfo.environment
        guard let movie = env["BLUEBOX_SVQDM_DUMP"], let out = env["BLUEBOX_SVQDM_DIR"] else { return }
        ClassicImages.install()
        let fps = Double(ProcessInfo.processInfo.environment["BLUEBOX_SVQDM_FPS"] ?? "") ?? 15
        let (p, ms) = try #require(try QTSorensonQDesignCorpus.open(movie))
        defer { qt_native_close(p) }
        var serial: UInt32 = 0, w: Int32 = 0, h: Int32 = 0, i = 0
        var rgba: UnsafeMutablePointer<UInt8>?
        defer { bb_free(rgba) }
        let dir = URL(fileURLWithPath: out)
        while Double(i) * 1000 / fps < Double(ms) {
            serial = 0
            if qt_native_frame(p, Int64(Double(i) * 1000 / fps) + 1, &serial, &rgba, &w, &h), let px = rgba {
                try Data(UnsafeBufferPointer(start: px, count: Int(w * h * 4)))
                    .write(to: dir.appendingPathComponent(String(format: "frame-%04d.rgba", i)))
            }
            i += 1
        }
        let (pcm, rms) = QTSorensonQDesignCorpus.sound(p, ms)
        try pcm.withUnsafeBufferPointer { try Data(buffer: $0).write(to: dir.appendingPathComponent("sound.pcm")) }
        print("frames \(w)x\(h) \(i); sound \(pcm.count) rms \(rms)")
    }
}

extension BlueBox {
    /// SoundLib's Sound Converter taking QDesign Music: opened for the
    /// format, given the 'wave' atom's parameters by SoundConverterSetInfo,
    /// then converting whole packets.
    @Suite struct QDesignSoundConverter {
        init() { bootMachine() }

        func guest(_ bytes: [UInt8]) -> UInt32 {
            let p = tb_NewPtr(Int32(bytes.count), false, true)
            for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
            return p
        }

        @Test func convertsQDM2() {
            launchTestApp()
            let inf = tb_NewPtr(28, false, true), outf = tb_NewPtr(28, false, true)
            wr32(inf + 4, fourCC("QDM2")); wr16(inf + 8, 1); wr16(inf + 10, 16); wr32(inf + 12, 44100 << 16)
            wr32(outf + 4, fourCC("twos")); wr16(outf + 8, 1); wr16(outf + 10, 16); wr32(outf + 12, 44100 << 16)
            let sc = tb_NewPtr(4, false, true)
            #expect(ilCall16("SoundConverterOpen", [inf, outf, sc]) == 0)
            let wave = QTQDesignMusic.wave("QDM2", channels: 1, rate: 44100, bitRate: 12000, block: 4096, fft: 256, packet: 138)
            let bad = QTQDesignMusic.wave("QDM2", channels: 1, rate: 44100, bitRate: 12000, block: 4096, fft: 1024, packet: 138)
            #expect(ilCall16("SoundConverterSetInfo", [rd32(sc), fourCC("wave"), guest(bad)]) == -206)
            #expect(ilCall16("SoundConverterSetInfo", [rd32(sc), fourCC("wave"), guest(wave)]) == 0)
            // the atoms inside it do as well
            #expect(ilCall16("SoundConverterSetInfo", [rd32(sc), fourCC("wave"), guest(Array(wave[8...]))]) == 0)
            let frames = tb_NewPtr(4, false, true), bytes = tb_NewPtr(4, false, true), outBytes = tb_NewPtr(4, false, true)
            #expect(ilCall16("SoundConverterGetBufferSizes", [rd32(sc), 300, frames, bytes, outBytes]) == 0)
            #expect(rd32(frames) == 2 && rd32(bytes) == 276 && rd32(outBytes) == 2 * 4096 * 2)
            #expect(ilCall16("SoundConverterBeginConversion", [rd32(sc)]) == 0)
            let input = guest([UInt8](repeating: 0, count: 276)), output = tb_NewPtr(2 * 4096 * 2 + 64, false, true)
            wr16(output, 0x1234)
            #expect(ilCall16("SoundConverterConvertBuffer", [rd32(sc), input, 2, output, frames, outBytes]) == 0)
            #expect(rd32(frames) == 8192 && rd32(outBytes) == 16384)
            #expect(rd16(output) == 0) // silence
            #expect(ilCall16("SoundConverterClose", [rd32(sc)]) == 0)
        }

        @Test func otherFormatsTakeNoParameters() {
            launchTestApp()
            let inf = tb_NewPtr(28, false, true), outf = tb_NewPtr(28, false, true)
            wr32(inf + 4, fourCC("twos")); wr16(inf + 8, 1); wr16(inf + 10, 16); wr32(inf + 12, 22050 << 16)
            wr32(outf + 4, fourCC("twos")); wr16(outf + 8, 1); wr16(outf + 10, 16); wr32(outf + 12, 22050 << 16)
            let sc = tb_NewPtr(4, false, true)
            #expect(ilCall16("SoundConverterOpen", [inf, outf, sc]) == 0)
            let wave = QTQDesignMusic.wave("QDM2", channels: 1, rate: 44100, bitRate: 12000, block: 4096, fft: 256, packet: 138)
            #expect(ilCall16("SoundConverterSetInfo", [rd32(sc), fourCC("wave"), guest(wave)]) == -50)
            #expect(ilCall16("SoundConverterClose", [rd32(sc)]) == 0)
        }
    }
}
