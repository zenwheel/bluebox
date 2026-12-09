import CCore
import CPU68K
import Foundation
import Testing
import BlueBoxHost
import MACE
import Toolbox

extension BlueBox {
    /// MACE decoding (the LGPL target): six samples per packet, a packet
    /// being two bytes of MACE 3:1 or one of MACE 6:1 per channel.
    @Suite struct MACEDecoding {
        @Test func framesPerPacket() {
            let packets = [UInt8](repeating: 0x55, count: 64)
            var out = [Int16](repeating: 0, count: 64 * 6 * 2)
            #expect(mace_decode(packets, 64, 1, true, &out) == 64 / 2 * 6)    // MACE 3, mono
            #expect(mace_decode(packets, 64, 1, false, &out) == 64 * 6)       // MACE 6, mono
            #expect(mace_decode(packets, 64, 2, false, &out) == 64 / 2 * 6)   // MACE 6, stereo
        }
    }

    @Suite struct SoundManager {
        nonisolated(unsafe) static var played: [(frames: Int32, channels: Int32, rate: Double)] = []
        nonisolated(unsafe) static var callbacks = 0

        /// A format 1 'snd ': one sampled-synth modifier, bufferCmd to a standard header.
        static func snd(samples: Int) -> [UInt8] {
            let header = cat(be32(0), be32(UInt32(samples)), be32(0x56EE_8BA3), be32(0), be32(0), [0, 60])
            let body = [UInt8](repeating: 0x80, count: samples)
            let cmdOffset = 2 + 2 + 6 + 2 + 8
            return cat(be16(1), be16(1), be16(5), be32(0), be16(1),
                       be16(0x8000 | 81), be16(0), be32(UInt32(cmdOffset)), header, body)
        }

        static let callback: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)                               // command
            _ = cpu_pop32(c)                               // channel
            SoundManager.callbacks += 1
            cpu_push32(c, ret)
        }

        func install() {
            Self.played = []
            machine_set_sound_handler({ _, pcm, frames, channels, rate, _, _ in
                if pcm != nil { SoundManager.played.append((frames, channels, rate)) }
            }, nil)
        }

        /// SndPlayDoubleBuffer through the old selector (parameter size zero),
        /// as compiled with older interfaces: both ready buffers play and the
        /// doubleBack procedure is called for each.  One that ends in a plain
        /// RTS, leaving its arguments (Leisure Suit Larry 1 Enhanced's), leaves
        /// the caller's stack as it was too.
        @Test func doubleBufferPlaysReadyBuffersAndCallsBack() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            let count = tb_NewPtr(4, false, true)
            let bump: [UInt16] = [0x52B9, UInt16(count >> 16), UInt16(count & 0xFFFF)] // ADDQ.L #1,count
            let pascal: [UInt16] = [0x205F, 0x508F] + bump + [0x4ED0]  // MOVEA.L (SP)+,A0; ADDQ.L #8,SP; ...; JMP (A0)
            let rts: [UInt16] = bump + [0x4E75]
            for back in [pascal, rts] {
                Self.played = []
                wr32(count, 0)
                let stack = tb_NewPtr(65536, false, true)
                g_cpu!.pointee.a.7 = stack + 65536 - 16
                let chanp = tb_NewPtr(4, false, true)
                #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
                let chan = rd32(chanp)
                let backCode = tb_NewPtr(Int32(back.count * 2), false, false)
                for (i, w) in back.enumerated() { wr16(backCode + UInt32(i * 2), w) }
                let header = tb_NewPtr(24, false, true)
                wr16(header, 1); wr16(header + 2, 8)
                wr32(header + 8, 0x5622_0000) // 22050 Hz
                for i in 0..<2 {
                    let buf = tb_NewPtr(16 + 100, false, true)
                    wr32(buf, 100); wr32(buf + 4, 1) // ready
                    wr32(header + 12 + UInt32(i * 4), buf)
                }
                wr32(header + 20, backCode)
                // MOVE.L SP,D5; CLR.W -(SP); PEA chan; PEA header; MOVE.L #$00200008,D0; _SoundDispatch;
                // MOVE.W (SP)+,D7; MOVE.L SP,D4; _ExitToShell
                let words: [UInt16] = [0x2A0F, 0x4267, 0x4879, UInt16(chan >> 16), UInt16(chan & 0xFFFF),
                                       0x4879, UInt16(header >> 16), UInt16(header & 0xFFFF),
                                       0x203C, 0x0020, 0x0008, 0xA800, 0x3E1F, 0x280F, 0xA9F4]
                let code = tb_NewPtr(Int32(words.count * 2), false, false)
                for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
                g_cpu!.pointee.pc = code
                g_cpu!.pointee.halted = false
                _ = cpu_run(g_cpu, 100_000)
                #expect(String(cString: machine_halt_reason()) == "ExitToShell")
                #expect(g_cpu!.pointee.d.7 & 0xFFFF == 0)
                #expect(g_cpu!.pointee.d.4 == g_cpu!.pointee.d.5)
                #expect(Self.played.count == 2 && Self.played.allSatisfy { $0.frames == 100 })
                #expect(rd32(count) == 2)
                _ = tb_SndDisposeChannel(chan, 1)
            }
        }

        /// doubleBack(chan, buffer): the buffer ready again with 2205 frames, counted.
        nonisolated(unsafe) static var refills: UInt32 = 0
        static let refill: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            let buf = cpu_pop32(c)
            _ = cpu_pop32(c)
            wr32(buf, 2205)                                          // dbNumFrames
            wr32(buf + 4, 1)                                         // dbBufferReady
            SoundManager.refills += 1
            cpu_push32(c, ret)
        }

        /// The double buffer header is read when SndPlayDoubleBuffer is
        /// called: a program that passes one of its locals and returns
        /// (Remington Top Shot Demo) has its stack reused for other things,
        /// and the buffers still play and doubleBack is still called, not
        /// whatever the stack holds there by then.
        @Test func doubleBufferHeaderIsReadOnce() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            Self.refills = 0
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
            let chan = rd32(chanp)
            let header = tb_NewPtr(24, false, true)
            wr16(header, 1); wr16(header + 2, 8)
            wr32(header + 8, 0x5622_0000)                            // 22050 Hz
            for i in 0..<2 {
                let buf = tb_NewPtr(16 + 2205, false, true)
                wr32(buf, 2205); wr32(buf + 4, 1)
                wr32(header + 12 + UInt32(i * 4), buf)
            }
            wr32(header + 20, native_register(Self.refill, "doubleBack read once", 0))
            #expect(tb_SndPlayDoubleBuffer(chan, header) == 0)
            gmemset(header, 0xA5, 24)                                // the program's stack, reused
            for _ in 0..<10 {
                machine_skip_time(50_000_000)
                sound_pump()
            }
            #expect(Self.refills >= 4, "\(Self.refills) refills")
            #expect(Self.played.count >= 4 && Self.played.allSatisfy { $0.frames == 2205 && $0.channels == 1 })
            #expect(tb_SndDisposeChannel(chan, 1) == 0)
        }

        /// The System file's alert sounds: named 'snd ' resources a program
        /// lists (AppendResMenu) and picks from (MacRing-A-Ling's Random
        /// divides by their count), each one that SndPlay plays.
        @Test func systemAlertSounds() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            let type = Int32(bitPattern: 0x736E_6420)
            #expect(tb_CountResources(type) >= 4)
            let id = tb_NewPtr(2, false, true), name = tb_NewPtr(256, false, true)
            for i in 1...4 {
                let h = tb_GetResource(type, Int16(i))
                #expect(h != 0)
                tb_GetResInfo(h, id, 0, name)
                #expect(rd8(name) > 0, "snd \(i) has a name")
                let offset = tb_NewPtr(4, false, true)
                #expect(tb_GetSoundHeaderOffset(h, offset) == 0 && rd32(offset) == 20)
                #expect(tb_SndPlay(0, h, 0) == 0)
            }
            #expect(Self.played.count == 4 && Self.played.allSatisfy { $0.frames > 1000 })
        }

        /// UnsignedFixedMulDiv (SoundDispatch $060C0018): value times
        /// multiplier over divisor in unsigned 16.16; 3-D Cannon scales its
        /// sample rates with it.  Over zero, or past the largest, the largest.
        @Test func unsignedFixedMulDiv() {
            launchTestApp()
            #expect(tb_UnsignedFixedMulDiv(0x5622_0000, 0x0002_0000, 0x0001_0000) == 0xAC44_0000) // 22050 x 2
            #expect(tb_UnsignedFixedMulDiv(0xAC44_0000, 0x0001_0000, 0x0002_0000) == 0x5622_0000)
            #expect(tb_UnsignedFixedMulDiv(0x0001_0000, 0x0001_0000, 0) == 0xFFFF_FFFF)
            #expect(tb_UnsignedFixedMulDiv(0xFFFF_0000, 0x0010_0000, 0x0001_0000) == 0xFFFF_FFFF)
            // CLR.L -(SP); three longs; MOVE.L #$060C0018,D0; _SoundDispatch; MOVE.L (SP)+,D7; _ExitToShell
            func push(_ v: UInt32) -> [UInt16] { [0x2F3C, UInt16(v >> 16), UInt16(v & 0xFFFF)] }
            let words: [UInt16] = [0x2C0F, 0x42A7] + push(0x5622_0000) + push(0x0003_0000) + push(0x0002_0000)
                + [0x203C, 0x060C, 0x0018, 0xA800, 0x2E1F, 0x2A0F, 0xA9F4]
            #expect(run68k(words) == "ExitToShell")
            #expect(g_cpu!.pointee.d.7 == 0x8133_0000) // 22050 x 3 / 2 = 33075
            #expect(g_cpu!.pointee.d.5 == g_cpu!.pointee.d.6)
        }

        nonisolated(unsafe) static var firstSamples: [Int16] = []

        /// A compressed sound header in IMA 4:1 decodes to 64 samples a packet.
        @Test func ima4Decodes() {
            launchTestApp()
            Self.played = []
            Self.firstSamples = []
            machine_set_sound_handler({ _, pcm, frames, channels, rate, _, _ in
                guard let pcm else { return }
                SoundManager.played.append((frames, channels, rate))
                SoundManager.firstSamples = (0..<3).map { pcm[$0] }
            }, nil)
            defer { machine_set_sound_handler(nil, nil) }
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
            let h = tb_NewPtr(64 + 34, false, true)
            wr32(h + 4, 1)                          // mono
            wr32(h + 8, 0x5622_0000)                // 22050 Hz
            wr8(h + 20, 0xFE)                       // compressed
            wr32(h + 22, 1)                         // one packet
            wr32(h + 40, fourCC("ima4"))
            wr16(h + 56, 0xFFFF)                    // compressionID: use the format
            wr16(h + 62, 16)
            for k in 0..<32 { wr8(h + 64 + 2 + UInt32(k), 0x77) } // header 0: predictor 0, index 0
            let cmd = tb_NewPtr(8, false, true)
            wr16(cmd, 81); wr32(cmd + 4, h)         // bufferCmd
            #expect(tb_SndDoImmediate(rd32(chanp), cmd) == 0)
            #expect(Self.played.count == 1 && Self.played[0].frames == 64)
            // Nibble 7 each time: +11 (step 7), +30 (step 16), +63 (step 34) …
            #expect(Self.firstSamples == [11, 41, 104])
            _ = tb_SndDisposeChannel(rd32(chanp), 1)
        }

        @Test func synchronousPlayWaitsForTheSound() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            let data = Self.snd(samples: 2225)                   // about 0.1 s
            let h = tb_NewHandle(Int32(data.count), false, false)
            for (i, b) in data.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            let start = machine_time_ns()
            #expect(tb_SndPlay(0, h, 0) == 0)
            #expect(machine_time_ns() - start >= 90_000_000)    // the machine's clock moved past it
            #expect(Self.played.count == 1)
            #expect(Self.played.first?.frames == 2225)
            #expect(abs((Self.played.first?.rate ?? 0) - 22254.5) < 1)
        }

        /// freqCmd changes the pitch and takes none of the channel's time:
        /// MacMan sends one a frame for its siren, and waited in SndDoCommand
        /// once they filled the queue.  A noteCmd after them plays at once.
        @Test func freqCmdTakesNoTime() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 3, 0, 0) == 0)       // waveTableSynth
            let chan = rd32(chanp)
            let cmd = tb_NewPtr(8, false, true)
            let start = machine_time_ns()
            for i in 0..<300 {
                wr16(cmd, 42)                                    // freqCmd
                wr32(cmd + 4, UInt32(60 + i % 12))
                #expect(tb_SndDoCommand(chan, cmd, 0) == 0)
            }
            #expect(machine_time_ns() - start < 1_000_000)
            #expect(Self.played.count == 300)
            wr16(cmd, 40)                                        // noteCmd: half a second
            wr16(cmd + 2, 1000)
            wr32(cmd + 4, 69)
            #expect(tb_SndDoCommand(chan, cmd, 0) == 0)
            #expect(Self.played.count == 301)
            #expect(abs(Double(Self.played.last?.frames ?? 0) / (Self.played.last?.rate ?? 1) - 0.5) < 0.01)
            #expect(tb_SndDisposeChannel(chan, 1) == 0)
        }

        /// SetupSndHeader builds a 'snd ' a program fills with samples and plays.
        @Test func setupSndHeaderMakesAPlayableSound() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            let lenp = tb_NewPtr(2, false, true)
            let rate = Int32(bitPattern: 0x56EE_8BA3)            // 22254.5 Hz
            let h = tb_NewHandle(0, false, false)                // grows to fit
            #expect(tb_SetupSndHeader(h, 1, rate, 8, Int32(bitPattern: fourCC("NONE")), 60, 1000, lenp) == 0)
            #expect(rd16(lenp) == 42)                            // a standard header
            tb_SetHandleSize(h, 42 + 1000)
            for i in 0..<1000 { wr8(rd32(h) + 42 + UInt32(i), 0x80) }
            #expect(tb_SndPlay(0, h, 0) == 0)
            #expect(Self.played.first?.frames == 1000)
            // 16-bit stereo takes an extended header; MACE a compressed one.
            #expect(tb_SetupSndHeader(h, 2, rate, 16, Int32(bitPattern: fourCC("NONE")), 60, 4000, lenp) == 0)
            #expect(rd16(lenp) == 84 && rd8(rd32(h) + 40) == 0xFF && rd32(rd32(h) + 42) == 1000)
            #expect(tb_SetupSndHeader(h, 1, rate, 8, Int32(bitPattern: fourCC("MAC3")), 60, 600, lenp) == 0)
            #expect(rd8(rd32(h) + 40) == 0xFE && rd32(rd32(h) + 42) == 300 && rd32(rd32(h) + 60) == fourCC("MAC3"))
        }

        @Test func callbacksRunAfterTheSoundAtSafePoints() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            Self.callbacks = 0
            let proc = native_register(Self.callback, "test sound callback", 0)
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0, proc) == 0)
            let chan = rd32(chanp)
            let data = Self.snd(samples: 4450)                   // about 0.2 s
            let h = tb_NewHandle(Int32(data.count), false, false)
            for (i, b) in data.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            #expect(tb_SndPlay(chan, h, 1) == 0)
            let cmd = tb_NewPtr(8, false, true)
            wr16(cmd, 13)                                        // callBackCmd
            #expect(tb_SndDoCommand(chan, cmd, 0) == 0)
            _ = tb_TickCount()
            #expect(Self.callbacks == 0)                         // still playing
            machine_skip_time(250_000_000)                       // headless: the clock follows instructions
            _ = tb_TickCount()                                   // a safe point
            #expect(Self.callbacks == 1)
            #expect(tb_SndDisposeChannel(chan, 1) == 0)
        }

        /// SndChannelStatus fills an SCStatus: scChannelBusy at offset 12 and
        /// scChannelPaused at 14 (AmoebArena refilled its music queue while
        /// the busy flag, read from the wrong place, said idle), and the
        /// channel's initialization options as scChannelAttributes.
        @Test func channelStatusLayout() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0x80, 0) == 0)    // initMono
            let chan = rd32(chanp)
            let status = tb_NewPtr(24, false, true)
            gmemset(status, 0xFF, 24)
            #expect(tb_SndChannelStatus(chan, 24, status) == 0)
            #expect(rd8(status + 12) == 0 && rd8(status + 14) == 0 && rd32(status + 8) == 0 && rd32(status + 16) == 0x80)
            let data = Self.snd(samples: 4450)                   // about 0.2 s
            let h = tb_NewHandle(Int32(data.count), false, false)
            for (i, b) in data.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            #expect(tb_SndPlay(chan, h, 1) == 0)
            #expect(tb_SndChannelStatus(chan, 24, status) == 0)
            #expect(rd8(status + 12) == 1 && rd8(status + 8) == 0)
            let cmd = tb_NewPtr(8, false, true)
            wr16(cmd, 11)                                        // pauseCmd
            #expect(tb_SndDoImmediate(chan, cmd) == 0)
            #expect(tb_SndChannelStatus(chan, 24, status) == 0 && rd8(status + 14) == 1)
            wr16(cmd, 12)                                        // resumeCmd
            #expect(tb_SndDoImmediate(chan, cmd) == 0)
            machine_skip_time(250_000_000)
            #expect(tb_SndChannelStatus(chan, 24, status) == 0)
            #expect(rd8(status + 12) == 0 && rd8(status + 14) == 0)
            // A length short of an SCStatus is paramErr, nothing written
            // (Classic Daleks passes a stale 3 and then asks the queue).
            gmemset(status, 0xEE, 24)
            #expect(tb_SndChannelStatus(chan, 13, status) == -50 && rd8(status + 12) == 0xEE)
            #expect(tb_SndDisposeChannel(chan, 1) == 0)
        }

        nonisolated(unsafe) static var modified: [(cmd: UInt16, p1: Int16, p2: UInt32)] = []

        /// FUNCTION Modifier(chan; VAR cmd; mod): BOOLEAN.  It halves
        /// volumeCmd's volume, drops callBackCmd, and answers ampCmd by
        /// asking to send one of its own: volumeCmd at a quarter.
        static let modifier: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)                               // the stub
            let cmdp = cpu_pop32(c)
            _ = cpu_pop32(c)                               // the channel
            let cmd = rd16(cmdp), p1 = Int16(bitPattern: rd16(cmdp + 2))
            SoundManager.modified.append((cmd, p1, rd32(cmdp + 4)))
            var more = false
            switch cmd {
            case 46: wr32(cmdp + 4, 0x0080_0080)          // volumeCmd: half
            case 13: wr16(cmdp, 0)                         // callBackCmd: dropped
            case 43: more = true                           // ampCmd: then another
            case 21 where p1 == 1:                         // requestNextCmd
                wr16(cmdp, 46); wr32(cmdp + 4, 0x0040_0040)
            default: break
            }
            _ = cpu_pop16(c)
            cpu_push16(c, more ? 0x0100 : 0)
            cpu_push32(c, ret)
        }

        /// A modifier sees initCmd, then each command before the synthesizer,
        /// changing it, dropping it or adding to it; freeCmd at the end.
        @Test func modifiersChangeDropAndAddCommands() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            Self.modified = []
            Self.callbacks = 0
            let proc = native_register(Self.callback, "test sound callback", 0)
            let mod = native_register(Self.modifier, "test sound modifier", 0)
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0, proc) == 0)
            let chan = rd32(chanp)
            #expect(tb_SndAddModifier(chan, mod, 0, 1234) == 0)
            #expect(Self.modified.count == 1 && Self.modified[0].cmd == 1 && Self.modified[0].p2 == 1234)
            let stub = rd32(chan + UInt32(SndChannel_firstMod_off))
            #expect(stub != 0 && rd32(stub + 4) == mod)
            let cmd = tb_NewPtr(8, false, true), result = tb_NewPtr(4, false, true)
            func immediate(_ c: UInt16, _ p2: UInt32) {
                wr16(cmd, c); wr16(cmd + 2, 0); wr32(cmd + 4, p2)
                #expect(tb_SndDoImmediate(chan, cmd) == 0)
            }
            immediate(46, 0x0100_0100)                           // volumeCmd
            immediate(47, result)                                // getVolumeCmd
            #expect(rd32(result) == 0x0080_0080)
            immediate(13, 0)                                     // callBackCmd
            #expect(Self.callbacks == 0)
            immediate(43, 200)                                   // ampCmd
            immediate(47, result)
            #expect(rd32(result) == 0x0040_0040)                 // the modifier's own volumeCmd
            #expect(Self.modified.contains { $0.cmd == 21 && $0.p1 == 1 })
            #expect(tb_SndDisposeChannel(chan, 1) == 0)
            #expect(Self.modified.last?.cmd == 2)                // freeCmd
            // Without a routine, only a synthesizer's id: no 'snth' code runs here.
            #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
            #expect(tb_SndAddModifier(rd32(chanp), 0, 5, 0) == 0)
            #expect(tb_SndAddModifier(rd32(chanp), 0, 128, 0) == -204)
            #expect(tb_SndDisposeChannel(rd32(chanp), 1) == 0)
        }

        nonisolated(unsafe) static var volumes: [Float] = []

        /// SndGetInfo and SndSetInfo: the channel's volume and rate
        /// multiplier, and the output device's settings behind it.
        @Test func channelAndDeviceInfo() {
            launchTestApp()
            Self.played = []
            Self.volumes = []
            machine_set_sound_handler({ _, pcm, frames, channels, rate, volume, _ in
                guard pcm != nil else { return }
                SoundManager.played.append((frames, channels, rate))
                SoundManager.volumes.append(volume)
            }, nil)
            defer { machine_set_sound_handler(nil, nil) }
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
            let chan = rd32(chanp)
            let info = tb_NewPtr(16, false, true)
            func get(_ sel: String) -> Int16 { tb_SndGetInfo(chan, Int32(bitPattern: fourCC(sel)), info) }
            func set(_ sel: String) -> Int16 { tb_SndSetInfo(chan, Int32(bitPattern: fourCC(sel)), info) }
            #expect(get("srat") == 0 && rd32(info) == 0xAC44_0000)
            #expect(get("ssiz") == 0 && rd16(info) == 16)
            #expect(get("chan") == 0 && rd16(info) == 2)
            #expect(get("ssav") == 0 && rd16(info) == 2 && rd16(rd32(rd32(info + 2)) + 2) == 16)
            #expect(get("what") == -231)
            #expect(set("what") == -231)
            wr16(info, 12)
            #expect(set("ssiz") == -226)
            wr32(info, 0x0080_0080)
            #expect(set("volu") == 0)                            // the channel's
            #expect(get("volu") == 0 && rd32(info) == 0x0080_0080)
            wr32(info, 0x0080_0080)
            #expect(set("hvol") == 0)                            // the device's
            #expect(tb_GetDefaultOutputVolume(info) == 0 && rd32(info) == 0x0080_0080)
            wr32(info, 0x0002_0000)
            #expect(set("rmul") == 0)                            // twice as fast
            let cmd = tb_NewPtr(8, false, true)
            wr16(cmd, 87); wr32(cmd + 4, info)                   // getRateMultiplierCmd
            #expect(tb_SndDoImmediate(chan, cmd) == 0 && rd32(info) == 0x0002_0000)
            let data = Self.snd(samples: 2225)
            let h = tb_NewHandle(Int32(data.count), false, false)
            for (i, b) in data.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            #expect(tb_SndPlay(chan, h, 0) == 0)
            #expect(abs((Self.played.first?.rate ?? 0) - 2 * 22254.5) < 2)
            #expect(abs((Self.volumes.first ?? 0) - 0.25) < 0.01)  // half the channel's, half the device's
            wr16(info, 1)
            #expect(set("smut") == 0)
            #expect(tb_SndPlay(chan, h, 0) == 0)
            #expect(Self.volumes.last == 0)
            wr16(info, 0)
            #expect(set("smut") == 0)
            #expect(tb_SetDefaultOutputVolume(0x0100_0100) == 0)
            #expect(tb_SndDisposeChannel(chan, 1) == 0)
            #expect(tb_SndGetInfo(chan, Int32(bitPattern: fourCC("volu")), info) == -205)
        }

        /// A rate multiplier far past any real rate (128 times, on a 22 kHz
        /// sound) reaches the host at a rate its mixer takes: AVAudioEngine
        /// stopped the process with an exception for a player at more than
        /// 64 times its output's rate, so only a windowed run crashed.  The
        /// sound is as long as it was, its frames averaged down.
        @Test func aHugeRateMultiplierReachesTheHostAtARateItTakes() {
            launchTestApp()
            install()
            defer { machine_set_sound_handler(nil, nil) }
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
            let chan = rd32(chanp)
            let cmd = tb_NewPtr(8, false, true)
            wr16(cmd, 86); wr32(cmd + 4, 0x0080_0000)            // rateMultiplierCmd, 128.0
            #expect(tb_SndDoImmediate(chan, cmd) == 0)
            let data = Self.snd(samples: 22254)
            let h = tb_NewHandle(Int32(data.count), false, false)
            for (i, b) in data.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            #expect(tb_SndPlay(chan, h, 0) == 0)
            let p = Self.played.first
            #expect(p != nil && p!.rate > 0 && p!.rate <= 192_000)
            if let p { #expect(abs(Double(p.frames) / p.rate - 22254 / (128 * 22254.5)) < 0.001) }
            #expect(tb_SndDisposeChannel(chan, 1) == 0)
        }

        #if canImport(AVFoundation) // the host's sound engine (AVAudioEngine; PipeWire on Linux later)
        /// The host's players: each SndPlay with no channel opens a channel
        /// of its own, with an id of its own, and each had a player attached
        /// to the host's engine for good (thousands in an hour of a game's
        /// sound effects, each attach slower than the last).  Players whose
        /// sound has played out a while go when new ones come.  Through the
        /// real host, offline (--sound offline), so a headless test sees it.
        @Test func hostPlayersOfPlayedChannelsGo() {
            launchTestApp()
            ClassicAudio.shared.install(offline: true)
            defer { machine_set_sound_handler(nil, nil) }
            let data = Self.snd(samples: 100)
            let h = tb_NewHandle(Int32(data.count), false, false)
            for (i, b) in data.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            let before = ClassicAudio.shared.playerCount
            for _ in 0..<40 { #expect(tb_SndPlay(0, h, 0) == 0) }
            #expect(ClassicAudio.shared.playerCount >= before + 17)  // ids of their own
            Thread.sleep(forTimeInterval: 1.2)                       // played out, and a while since
            #expect(tb_SndPlay(0, h, 0) == 0)
            #expect(ClassicAudio.shared.playerCount <= 2)
        }
        #endif

        nonisolated(unsafe) static var placed: [(left: Int16, right: Int16, channels: Int32)] = []

        /// SoundSprocket's filter on a channel (Nightfall): the speakers
        /// set and read back, and a localized source to the left heard
        /// louder on the left, quieter for its distance.
        @Test func soundSprocketLocalizes() {
            launchTestApp()
            Self.placed = []
            machine_set_sound_handler({ _, pcm, frames, channels, _, _, _ in
                guard let pcm, frames > 0 else { return }
                SoundManager.placed.append((pcm[0], pcm[Int(channels) - 1], channels))
            }, nil)
            defer { machine_set_sound_handler(nil, nil) }
            let chanp = tb_NewPtr(4, false, true)
            #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
            let chan = rd32(chanp)
            let info = tb_NewPtr(64, false, true)
            func sel(_ s: String) -> Int32 { Int32(bitPattern: fourCC(s)) }
            wr32(info, 0)                                         // kSSpSpeakerKind_Stereo
            #expect(tb_SndSetInfo(chan, sel("3dst"), info) == 0)
            wr32(info, 7)
            #expect(tb_SndSetInfo(chan, sel("3dst"), info) == -50)
            #expect(tb_SndGetInfo(chan, sel("3dst"), info) == 0 && rd32(info) == 0)
            #expect(tb_SndGetInfo(chan, sel("3dll"), info) == 0)
            for i in 0..<16 { wr32(info + UInt32(4 * i), 0) }
            wr32(info + 24, 1)                                    // kSSpSourceMode_Localized
            wr32(info + 28, Float(1).bitPattern)                  // reference distance
            wr32(info + 32, Float(-1).bitPattern)                 // no cone
            wr32(info + 44, (Float.pi / 2).bitPattern)             // azimuth: all left
            wr32(info + 48, Float(2).bitPattern)                  // twice the reference distance
            #expect(tb_SndSetInfo(chan, sel("3dif"), info) == 0)
            var data = Self.snd(samples: 2225)
            for i in (data.count - 2225)..<data.count { data[i] = 0xC0 } // a loud constant
            let h = tb_NewHandle(Int32(data.count), false, false)
            for (i, b) in data.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            #expect(tb_SndPlay(chan, h, 0) == 0)
            #expect(Self.placed.first?.channels == 2)
            if let p = Self.placed.first {
                #expect(p.right == 0 && p.left != 0)
            }
            #expect(tb_SndDisposeChannel(chan, 1) == 0)
        }

        /// The Sound Driver: StartSound's asynchronous free-form write stays
        /// in progress while it plays, then completes (StuntCopter).
        @Test func soundDriverPlaysFreeFormAsynchronously() {
            launchTestApp()
            let rec = tb_NewPtr(6 + 2225, false, true) // a tenth of a second
            wr16(rec, 0)                               // ffMode
            wr32(rec + 2, 0x0001_0000)                 // the Mac's rate
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr32(pb + UInt32(IOParam_ioBuffer_off), rec)
            wr32(pb + UInt32(IOParam_ioReqCount_off), 6 + 2225)
            #expect(driver_call(pb, true, Int32(DRIVER_WRITE)) == 1)
            sound_pump()
            #expect(rd16(pb + UInt32(IOParam_ioResult_off)) == 1)
            machine_skip_time(200_000_000)
            sound_pump()
            #expect(rd16(pb + UInt32(IOParam_ioResult_off)) == 0)
        }
    }

    /// The Sound Input Manager: one device, recording what the host
    /// captures, and silence without it.
    @Suite struct SoundInput {
        /// An SPB recording `count` bytes into a buffer of its own.
        func spb(_ refnum: UInt32, count: UInt32) -> (pb: UInt32, buffer: UInt32) {
            let pb = tb_NewPtr(38, false, true), buffer = tb_NewPtr(Int32(count), false, true)
            wr32(pb, refnum)
            wr32(pb + 4, count)
            wr32(pb + 12, count)
            wr32(pb + 16, buffer)
            return (pb, buffer)
        }

        func open() -> UInt32 {
            let r = tb_NewPtr(4, false, true)
            #expect(tb_SPBOpenDevice(0, 1, r) == 0)
            #expect(rd32(r) != 0)
            return rd32(r)
        }

        @Test func theDeviceAndItsSettings() {
            launchTestApp()
            var answer: UInt32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("snd ")), &answer) == 0 && answer & 0x20 != 0)
            let name = tb_NewPtr(256, false, true), icon = tb_NewPtr(4, false, true)
            #expect(tb_SPBGetIndexedDevice(1, name, icon) == 0 && pstring(at: name) == "Built-in" && rd32(icon) != 0)
            // Past the last, siBadSoundInDevice (-221): MovieWorks' Sound counts
            // the devices until it.
            #expect(tb_SPBGetIndexedDevice(2, name, icon) == -221)
            // The default device, by name (System 6.0.8's Sound control panel)
            wr8(name, 0)
            #expect(tb_SPBGetDefaultDevice(name) == 0 && pstring(at: name) == "Built-in")
            #expect(tb_SPBSetDefaultDevice(name) == 0)
            wr8(name, 3)
            #expect(tb_SPBSetDefaultDevice(name) == -221)
            let refnum = open()
            let info = tb_NewPtr(16, false, true)
            #expect(tb_SPBGetDeviceInfo(Int32(bitPattern: refnum), Int32(bitPattern: fourCC("srat")), info) == 0)
            #expect(rd32(info) == 0x56EE_8BA3)
            wr16(info, 16)
            #expect(tb_SPBSetDeviceInfo(Int32(bitPattern: refnum), Int32(bitPattern: fourCC("ssiz")), info) == 0)
            wr16(info, 12)
            #expect(tb_SPBSetDeviceInfo(Int32(bitPattern: refnum), Int32(bitPattern: fourCC("ssiz")), info) == -226)
            wr32(info, 1000)
            #expect(tb_SPBMillisecondsToBytes(Int32(bitPattern: refnum), info) == 0 && rd32(info) == 22254 * 2)
            #expect(tb_SPBGetDeviceInfo(Int32(bitPattern: refnum), Int32(bitPattern: fourCC("what")), info) == -231)
            #expect(tb_SPBCloseDevice(Int32(bitPattern: refnum)) == 0)
            #expect(tb_SPBCloseDevice(Int32(bitPattern: refnum)) == -229)
        }

        /// Without a microphone, a synchronous recording is silence, as long as asked.
        @Test func recordingWithoutAMicrophoneIsSilence() {
            launchTestApp()
            let refnum = open()
            let (pb, buffer) = spb(refnum, count: 2000)
            wr8(buffer + 1999, 0x12)
            #expect(tb_SPBRecord(pb, 0) == 0)
            #expect(rd32(pb + 4) == 2000 && rd32(pb + 8) == 90 && rd16(pb + 32) == 0)
            #expect((0..<2000).allSatisfy { rd8(buffer + UInt32($0)) == 0x80 })
            #expect(tb_SPBCloseDevice(Int32(bitPattern: refnum)) == 0)
        }

        /// A count and a time both given: the longer, as far as the buffer
        /// goes (Audiocorder asks for a byte and a second of 16-bit sound
        /// into 5000 bytes); a count of less than a frame is one frame, not
        /// a recording without end that runs on past the buffer.
        @Test func countAndTimeTheLongerWithinTheBuffer() {
            launchTestApp()
            let refnum = open()
            let info = tb_NewPtr(2, false, true)
            wr16(info, 16)
            #expect(tb_SPBSetDeviceInfo(Int32(bitPattern: refnum), Int32(bitPattern: fourCC("ssiz")), info) == 0)
            let (pb, buffer) = spb(refnum, count: 5000)
            let after = tb_NewPtr(64, false, false)
            wr32(pb + 4, 1)
            wr32(pb + 8, 1000)
            wr8(buffer + 4999, 0x12)
            wr8(after, 0x34)
            #expect(tb_SPBRecord(pb, 1) == 0)
            machine_skip_time(2_000_000_000)
            sound_pump()
            #expect(rd16(pb + 32) == 0 && rd32(pb + 4) == 5000)
            #expect(rd8(buffer + 4999) == 0 && rd8(after) == 0x34)
            let (one, small) = spb(refnum, count: 1)
            wr8(small, 0x12)
            #expect(tb_SPBRecord(one, 0) == 0 && rd32(one + 4) == 0 && rd8(small) == 0x12)
            let (frame, _) = spb(refnum, count: 2)
            wr32(frame + 4, 1)
            #expect(tb_SPBRecord(frame, 0) == 0 && rd32(frame + 4) == 2)
            #expect(tb_SPBCloseDevice(Int32(bitPattern: refnum)) == 0)
        }

        /// What the host captures, resampled to the device's rate, fills an
        /// asynchronous recording, which then completes.
        @Test func asynchronousRecordingTakesTheHostsSamples() {
            launchTestApp()
            machine_set_sound_input_handler({ _, _ in true }, nil)
            defer { machine_set_sound_input_handler(nil, nil) }
            let refnum = open()
            let (pb, buffer) = spb(refnum, count: 1000)
            #expect(tb_SPBRecord(pb, 1) == 0)
            #expect(rd16(pb + 32) == 1) // in progress
            let half = [Float](repeating: 0.5, count: 2000) // 2000 frames at twice the rate
            machine_sound_input(half, 2000, 1, 22254.545454 * 2)
            machine_skip_time(100_000_000)
            sound_pump()
            #expect(rd16(pb + 32) == 0 && rd32(pb + 4) == 1000)
            #expect((4..<1000).allSatisfy { rd8(buffer + UInt32($0)) == 0xC0 })
            let status = tb_NewPtr(2, false, true)
            #expect(tb_SPBGetRecordingStatus(Int32(bitPattern: refnum), status, 0, 0, 0, 0, 0) == 0 && rd16(status) == 0)
            #expect(tb_SPBCloseDevice(Int32(bitPattern: refnum)) == 0)
        }

        /// SndRecord's dialog: Escape cancels it.
        @Test func sndRecordCancels() {
            launchTestApp()
            _ = initToolbox()
            machine_post_key(27, 0x35, 0, 1, 0)
            let h = tb_NewPtr(4, false, true)
            #expect(tb_SndRecord(0, 0, Int32(bitPattern: fourCC("best")), h) == -128)
            #expect(rd32(h) == 0)
        }
    }
}

extension BlueBox {
    @Suite struct StringsAndScripts {
        func compare(_ a: String, _ b: String, trap: UInt16, _ fn: (UnsafeMutablePointer<cpu68k>?, UInt16) -> Void) -> Int32 {
            let pa = tb_NewPtr(64, false, true), pb = tb_NewPtr(64, false, true)
            for (i, c) in a.utf8.enumerated() { wr8(pa + UInt32(i), c) }
            for (i, c) in b.utf8.enumerated() { wr8(pb + UInt32(i), c) }
            let c = g_cpu!
            c.pointee.a.0 = pa
            c.pointee.a.1 = pb
            c.pointee.d.0 = UInt32(a.utf8.count) << 16 | UInt32(b.utf8.count)
            fn(c, trap)
            return Int32(bitPattern: c.pointee.d.0)
        }

        @Test func cmpStringHonoursCaseFlag() {
            launchTestApp()
            #expect(compare("Hello", "hello", trap: 0xA03C, raw_CmpString) == 0)  // case-insensitive
            #expect(compare("Hello", "hello", trap: 0xA43C, raw_CmpString) == 1)  // case-sensitive
            #expect(compare("Hello", "Help", trap: 0xA03C, raw_CmpString) == 1)
        }

        @Test func relStringOrders() {
            launchTestApp()
            #expect(compare("apple", "banana", trap: 0xA050, raw_RelString) == -1)
            #expect(compare("pear", "pea", trap: 0xA050, raw_RelString) == 1)
            #expect(compare("Same", "same", trap: 0xA050, raw_RelString) == 0)
        }

        @Test func scriptManagerReportsRoman() {
            launchTestApp()
            #expect(tb_GetScriptManagerVariable(0) == 0x0710)
            #expect(tb_FontScript() == 0)
            #expect(tb_GetScriptVariable(0, 86) == (3 << 16 | 12))
            let t = tb_NewPtr(32, false, true)
            for (i, c) in "Aa1 .".utf8.enumerated() { wr8(t + UInt32(i), c) }
            #expect(tb_CharType(t, 0) == 0x4001)   // upper-case ASCII letter
            #expect(tb_CharType(t, 1) == 0x0001)
            #expect(tb_CharType(t, 2) == 0x0100)   // digit
            #expect(tb_CharType(t, 3) == 0x0300)   // blank
            for (i, c) in [0x83, 0xE7, 0x8E, 0xCA, 0x23].enumerated() { wr8(t + UInt32(i), UInt8(c)) }
            #expect(tb_CharType(t, 0) == 0x4007 && tb_CharType(t, 1) == 0x4007) // É, Á: upper-case Euro letters
            #expect(tb_CharType(t, 2) == 0x0007)   // é
            #expect(tb_CharType(t, 3) == 0x0200 && tb_CharType(t, 4) == 0x0200) // nonbreaking space and # are symbols
        }

        @Test func findWordFindsTheWordAroundAnOffset() {
            launchTestApp()
            let t = tb_NewPtr(32, false, true)
            let text = "hello brave world"
            for (i, c) in text.utf8.enumerated() { wr8(t + UInt32(i), c) }
            let offs = tb_NewPtr(12, false, true)
            tb_FindWord(t, Int16(text.utf8.count), 8, 1, 0, offs)
            #expect(rd16(offs) == 6 && rd16(offs + 2) == 11)
            // By the 'itl2' word-selection table: apostrophes and hyphens
            // between letters, and a number's point and commas, stay in it.
            func word(_ s: String, _ at: Int, _ breaks: UInt32 = 0) -> String {
                let bytes = Array(s.utf8)
                for (i, c) in bytes.enumerated() { wr8(t + UInt32(i), c) }
                tb_FindWord(t, Int16(bytes.count), Int16(at), 1, breaks, offs)
                return String(decoding: bytes[Int(rd16(offs))..<Int(rd16(offs + 2))], as: UTF8.self)
            }
            #expect(word("we don't stop", 4) == "don't")
            #expect(word("pi is 3,141.59 or so", 8) == "3,141.59")
            #expect(word("a well-known fact", 4) == "well-known")
            #expect(word("the end- or not", 6) == "end")
            #expect(word("cost $15 now", 5) == "$15")
            #expect(word("one   two", 4) == "   ")
            #expect(word("x, y", 1) == ",")
            // The line-break table (breaks = -1): a line may break after a hyphen.
            #expect(word("a well-known fact", 4, 0xFFFF_FFFF) == "well-")
            #expect(word("a well-known fact", 8, 0xFFFF_FFFF) == "known")
        }
    }
}

extension BlueBox {
    @Suite struct NotificationManager {
        nonisolated(unsafe) static var posted: [(Int32, String, Int32)] = []
        nonisolated(unsafe) static var responses = 0

        static let response: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            NotificationManager.responses += 1
            cpu_push32(c, ret)
        }

        func request(text: String?, resp: UInt32) -> UInt32 {
            let nm = tb_NewPtr(Int32(NMRec_SIZEOF), false, true)
            wr16(nm + UInt32(NMRec_qType_off), 8)
            wr16(nm + UInt32(NMRec_nmMark_off), 1)
            if let text {
                let s = tb_NewPtr(256, false, true)
                guestPString(text, at: s)
                wr32(nm + UInt32(NMRec_nmStr_off), s)
            }
            wr32(nm + UInt32(NMRec_nmResp_off), resp)
            return nm
        }

        @Test func requestsReachTheHostAndResponsesRun() {
            launchTestApp()
            Self.posted = []
            Self.responses = 0
            machine_set_notification_handler({ id, text, flags, _ in
                NotificationManager.posted.append((id, text.map { String(cString: $0) } ?? "", flags))
            }, nil)
            defer { machine_set_notification_handler(nil, nil) }
            let proc = native_register(Self.response, "test nm response", 0)
            let nm = request(text: "Backup finished", resp: proc)
            #expect(tb_NMInstall(nm) == 0)
            #expect(Self.posted.count == 1)
            #expect(Self.posted.first?.1 == "Backup finished")
            #expect(Self.posted.first?.2 == Int32(MACHINE_NOTIFY_MARK))
            let evt = tb_NewPtr(16, false, true)
            _ = tb_WaitNextEvent(-1, evt, 0, 0)
            #expect(Self.responses == 1)
            #expect(tb_NMRemove(nm) == 0)
            #expect(Self.posted.last?.0 == -1)                 // withdrawn
        }

        @Test func automaticRemoval() {
            launchTestApp()
            Self.posted = []
            machine_set_notification_handler({ id, _, _, _ in NotificationManager.posted.append((id, "", 0)) }, nil)
            defer { machine_set_notification_handler(nil, nil) }
            let nm = request(text: nil, resp: 0xFFFF_FFFF)
            #expect(tb_NMInstall(nm) == 0)
            let evt = tb_NewPtr(16, false, true)
            _ = tb_WaitNextEvent(-1, evt, 0, 0)
            #expect(Self.posted.map(\.0) == [1, -1])
            #expect(tb_NMRemove(nm) != 0)                      // already gone
        }
    }
}

extension BlueBox {
    @Suite struct QuickTimeStart {
        /// QuickTime is there; a movie that cannot be opened is reported, and
        /// asking about no movie says it is done, so applications carry on.
        @Test func moviesOpenOrFailCleanly() {
            launchTestApp()
            var v: UInt32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("qtim")), &v) == 0 && v >> 16 >= 0x0250)
            #expect(tb_EnterMovies() == 0)
            let mp = tb_NewPtr(4, false, true)
            #expect(tb_NewMovieFromFile(mp, 0, 0, 0, 0, 0) != 0)
            #expect(rd32(mp) == 0)
            #expect(tb_IsMovieDone(0) != 0)
        }
    }
}

extension BlueBox {
    /// The old Sound Driver (.Sound, reference number -4).
    @Suite struct SoundDriver {
        nonisolated(unsafe) static var frames = 0

        /// A free-form write reaches the host's sound handler: the Sound
        /// Driver's channel is not one of the Sound Manager's, and sending it
        /// out once read a SoundSprocket placement far outside its table
        /// (StuntCopter 1.2 crashed in a window; headless runs have no handler).
        @Test func freeFormWriteReachesTheHost() {
            launchTestApp()
            Self.frames = 0
            machine_set_sound_handler({ _, pcm, frames, _, _, _, _ in
                if pcm != nil { SoundDriver.frames += Int(frames) }
            }, nil)
            defer { machine_set_sound_handler(nil, nil) }
            let rec = tb_NewPtr(6 + 2225, false, true)  // free-form, a tenth of a second
            wr32(rec + 2, 0x0001_0000)
            for i in 0..<2225 { wr8(rec + 6 + UInt32(i), i & 8 == 0 ? 0x40 : 0xC0) }
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr32(pb + UInt32(IOParam_ioBuffer_off), rec)
            wr32(pb + UInt32(IOParam_ioReqCount_off), 6 + 2225)
            #expect(tb_PBWrite(pb, false) == 0)
            #expect(Self.frames > 0)
        }

        /// KillIO runs the completion of a write that has finished but whose
        /// completion has not run yet, before it returns: The Colony disposes
        /// of the parameter block straight after and reuses the memory.
        @Test func killIORunsWaitingCompletions() {
            launchTestApp()
            let flag = tb_NewPtr(2, false, true)
            let words: [UInt16] = [0x33FC, 0x0001, UInt16(flag >> 16), UInt16(flag & 0xFFFF), 0x4E75] // MOVE.W #1,flag; RTS
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let rec = tb_NewPtr(6 + 64, false, true)     // free-form: mode 0, rate, 64 samples
            wr32(rec + 2, 0x0001_0000)
            for i in 0..<64 { wr8(rec + 6 + UInt32(i), 128) }
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr32(pb + 12, code)                          // ioCompletion
            wr32(pb + UInt32(IOParam_ioBuffer_off), rec)
            wr32(pb + UInt32(IOParam_ioReqCount_off), 70)
            _ = tb_PBWrite(pb, true)
            machine_skip_time(1_000_000_000)              // the sound plays out
            let sr = g_cpu!.pointee.sr
            g_cpu!.pointee.sr = sr | 0x0100               // interrupts masked: its completion waits
            sound_pump()
            g_cpu!.pointee.sr = sr
            #expect(rd16(flag) == 0)
            let kill = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(kill + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            _ = tb_PBKillIO(kill, false)
            #expect(rd16(flag) == 1)                     // ran inside KillIO
        }

        /// A write a completion routine makes while KillIO runs is killed
        /// too, as KillIO went on until the driver's queue was empty: Down
        /// Hill Racer queues the next piece of a sound from its completion
        /// and frees the pieces as soon as KillIO returns.
        @Test func killIOKillsWritesItsCompletionsMake() {
            launchTestApp()
            let count = tb_NewPtr(2, false, true)
            let hi = UInt16(count >> 16), lo = UInt16(count & 0xFFFF)
            let words: [UInt16] = [0x5279, hi, lo,           // ADDQ.W #1,count
                                   0x0C79, 0x0003, hi, lo,   // CMPI.W #3,count
                                   0x6C02,                   // BGE.S done
                                   0xA403,                   // _Write ,ASYNC (A0 the block)
                                   0x4E75]                   // done: RTS
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let rec = tb_NewPtr(6 + 22254, false, true)  // a second of free-form sound
            wr32(rec + 2, 0x0001_0000)
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr32(pb + 12, code)                          // ioCompletion
            wr32(pb + UInt32(IOParam_ioBuffer_off), rec)
            wr32(pb + UInt32(IOParam_ioReqCount_off), 6 + 22254)
            #expect(tb_PBWrite(pb, true) == 1)           // playing
            let kill = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(kill + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            _ = tb_PBKillIO(kill, false)
            #expect(rd16(count) == 3)                    // each write it made was killed in turn
            #expect(Int16(bitPattern: rd16(pb + UInt32(IOParam_ioResult_off))) == -27) // none left playing
            #expect(rd8(0x27E) == 0)                     // SoundActive
        }

        /// The write finished is the one at the head of the driver's queue
        /// (SoundDCE's) when its completion runs, as IODone took it:
        /// StartSound's glue, asked for a sound while one plays, copies the
        /// playing write's block to a larger one, frees the old and puts the
        /// copy in the queue in its place (Continuum, whose old block's
        /// ioCompletion was soon something else's).
        @Test func completionTakesTheBlockAtTheQueueHead() {
            launchTestApp()
            let vars = tb_NewPtr(8, false, true)         // last A0, count, wrong
            let hi = UInt16(vars >> 16), lo = UInt16(vars & 0xFFFF)
            let words: [UInt16] = [0x23C8, hi, lo,           // MOVE.L A0,last
                                   0x5279, hi, lo &+ 4,      // ADDQ.W #1,count
                                   0x4E75]                   // RTS
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let other: [UInt16] = [0x33FC, 0x0001, hi, lo &+ 6, 0x4E75] // MOVE.W #1,wrong; RTS
            let wrong = tb_NewPtr(Int32(other.count * 2), false, false)
            for (i, w) in other.enumerated() { wr16(wrong + UInt32(i * 2), w) }
            let rec = tb_NewPtr(6 + 64, false, true)
            wr32(rec + 2, 0x0001_0000)
            for i in 0..<64 { wr8(rec + 6 + UInt32(i), 128) }
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr32(pb + 12, code)                          // ioCompletion
            wr32(pb + UInt32(IOParam_ioBuffer_off), rec)
            wr32(pb + UInt32(IOParam_ioReqCount_off), 70)
            #expect(tb_PBWrite(pb, true) == 1)
            let dce = rd32(0x27A)                        // SoundDCE
            #expect(dce != 0 && Int16(bitPattern: rd16(dce + 24)) == -4)
            #expect(rd32(dce + 8) == pb)                 // the write waits in its queue
            // The glue's move: the block copied, the old one's memory reused.
            let moved = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            for i in 0..<UInt32(IOParam_SIZEOF) { wr8(moved + i, rd8(pb + i)) }
            wr32(pb + 12, wrong)
            wr32(dce + 8, moved)
            wr32(dce + 12, moved)
            machine_skip_time(1_000_000_000)
            time_pump()
            time_pump()
            #expect(rd16(vars + 4) == 1)
            #expect(rd32(vars) == moved)
            #expect(rd16(vars + 6) == 0)                 // the old block's routine never ran
            #expect(rd16(moved + UInt32(IOParam_ioResult_off)) == 0)
            #expect(rd32(dce + 8) == 0 && rd32(dce + 12) == 0) // and the queue is empty
        }

        /// Writes a completion makes play one after another with no gap,
        /// each finished when its sound has played, however far the clock
        /// moved since the pump last looked: Continuum queues a sound a tick
        /// (each a tick long) through StartSound's glue, which plays them a
        /// write at a time; a driver finishing one a pump, each started
        /// when the pump came, fell behind until the glue's queue overran
        /// and the next sound was copied over the program's code.
        @Test func chainedWritesKeepUpWithTheClock() {
            launchTestApp()
            let count = tb_NewPtr(2, false, true)
            let hi = UInt16(count >> 16), lo = UInt16(count & 0xFFFF)
            let words: [UInt16] = [0x5279, hi, lo,           // ADDQ.W #1,count
                                   0x0C79, 0x00C8, hi, lo,   // CMPI.W #200,count
                                   0x6C02,                   // BGE.S done
                                   0xA403,                   // _Write ,ASYNC (A0 the block)
                                   0x4E75]                   // done: RTS
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let rec = tb_NewPtr(6 + 734, false, true)    // 734 samples at twice 22254.5 Hz: 16.5 ms
            wr32(rec + 2, 0x0002_0000)
            for i in 0..<734 { wr8(rec + 6 + UInt32(i), 128) }
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr32(pb + 12, code)
            wr32(pb + UInt32(IOParam_ioBuffer_off), rec)
            wr32(pb + UInt32(IOParam_ioReqCount_off), 740)
            #expect(tb_PBWrite(pb, true) == 1)
            machine_skip_time(500_000_000)               // half a second: 30 of them
            time_pump()
            let n = rd16(count)
            #expect(n >= 29 && n <= 31)
            machine_skip_time(500_000_000)
            time_pump()
            #expect(rd16(count) >= 59 && rd16(count) <= 62)
            let kill = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(kill + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr16(count, 199)                             // the next completion makes no write
            _ = tb_PBKillIO(kill, false)
        }

        /// A synchronous write's ioCompletion is not called: the Reversi
        /// games' parameter block is on the stack with garbage there.
        @Test func synchronousWritesRunNoCompletion() {
            launchTestApp()
            let flag = tb_NewPtr(2, false, true)
            let words: [UInt16] = [0x33FC, 0x0001, UInt16(flag >> 16), UInt16(flag & 0xFFFF), 0x4E75] // MOVE.W #1,flag; RTS
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let rec = tb_NewPtr(6 + 64, false, true)
            wr32(rec + 2, 0x0001_0000)
            for i in 0..<64 { wr8(rec + 6 + UInt32(i), 128) }
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr32(pb + 12, code)                          // left over in ioCompletion
            wr32(pb + UInt32(IOParam_ioBuffer_off), rec)
            wr32(pb + UInt32(IOParam_ioReqCount_off), 70)
            #expect(tb_PBWrite(pb, false) == 0)
            machine_skip_time(1_000_000_000)
            sound_pump()
            time_pump()
            #expect(rd16(flag) == 0)
        }
    }
}
