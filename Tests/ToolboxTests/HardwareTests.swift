import CCore
import CPU68K
#if canImport(Darwin)
import Darwin
#endif
import Foundation
import Testing
import Toolbox

/// A classic Mac by name, booted for a test; the default machine again after.
func withMachine(_ name: String, _ body: () -> Void) {
    let depth = machine_screen_depth_setting()
    #expect(hw_select_machine(name))
    defer {
        _ = hw_select_machine("quadra")
        machine_set_screen(1024, 768) // the size the tests boot with
        machine_set_screen_depth(depth)
        machine_set_cpu(68040)
        machine_set_fpu(-1)
        machine_set_addressing(0)
        machine_set_accurate_timing(false)
    }
    body()
}

private func hwRead(_ a: UInt32, _ size: Int32 = 1) -> UInt32 { g_hw_read!(a, size) }
private func hwWrite(_ a: UInt32, _ v: UInt32, _ size: Int32 = 1) { g_hw_write!(a, size, v) }

/// VIA register addresses from the pointer in low memory, as programs form them.
private func via(_ reg: Int) -> UInt32 { rd32(UInt32(LM_VIA)) + UInt32(reg * 512) }
private enum V {
    static let bufB = 0, dirB = 2, dirA = 3, t1c = 4, t1ch = 5, t1l = 6, t1lh = 7, t2c = 8, t2ch = 9
    static let sr = 10, acr = 11, pcr = 12, ifr = 13, ier = 14, bufA = 15
}

/// The chips as a classic Mac's programs reach them.
extension BlueBox {
    @Suite struct Hardware {
        init() { bootMachine() }

        /// The default machine has its chips at a Quadra's addresses, in low
        /// memory's pointers.
        @Test func defaultMachineChipAddresses() {
            #expect(rd32(UInt32(LM_VIA)) == 0x50F0_0000)
            #expect(rd32(UInt32(LM_SCCRd)) == 0x50F0_4000)
            #expect(rd32(UInt32(LM_IWM)) == 0x50F1_6000)
            #expect(rd16(UInt32(LM_ROM85)) == 0x3FFF)
            // ASCBase: the Apple Sound Chip, its mode byte 0 (not playing),
            // which HyperCard 1.0.1 waits on after a beep.
            #expect(rd32(0x0CC0) == 0x50F1_4000)
            #expect(hwRead(0x50F1_4801) == 0)
        }

        /// What the host was given to play: each buffer's frames and its
        /// loudest sample.
        nonisolated(unsafe) static var played: [(frames: Int32, peak: Int32)] = []

        /// The Plus's sound buffer, on a Mac without one: what a program
        /// writes at SoundBase is played, 370 samples a retrace, as the
        /// Sound Manager played it through the Apple Sound Chip; untouched,
        /// or silenced with one value, nothing is heard.
        @Test func soundBufferPlaysOnLaterMacs() {
            Self.played = []
            machine_set_sound_handler({ _, pcm, frames, _, _, _, _ in
                guard let pcm else { return }
                let peak = (0..<Int(frames)).map { abs(Int32(pcm[$0])) }.max() ?? 0
                Hardware.played.append((frames, peak))
            }, nil)
            defer { machine_set_sound_handler(nil, nil) }
            let volume = rd8(UInt32(LM_SdVolume))
            wr8(UInt32(LM_SdVolume), 7)
            defer { wr8(UInt32(LM_SdVolume), volume) }
            func retraces(_ fill: ((Int) -> UInt8)?) -> [(frames: Int32, peak: Int32)] {
                let buf = rd32(UInt32(LM_SoundBase))
                if let fill { for i in 0..<370 { wr8(buf + UInt32(i * 2), fill(i)) } }
                Self.played = []
                machine_skip_time(40_000_000)
                time_pump()
                return Self.played
            }
            #expect(rd32(UInt32(LM_SoundBase)) != 0)
            #expect(retraces(nil).isEmpty)                         // untouched
            #expect(retraces { _ in 0x80 }.allSatisfy { $0.peak == 0 }) // silenced, as the Talking Moose does
            let tone = retraces { $0 & 1 == 0 ? 0xC0 : 0x40 }
            #expect(!tone.isEmpty)
            #expect(tone.allSatisfy { $0.frames == 370 && $0.peak > 0 })
            #expect(retraces { _ in 0x80 }.allSatisfy { $0.peak == 0 }) // back to rest
            #expect(retraces(nil).isEmpty)                         // and then nothing
        }

        /// A 68k program reads and writes the VIA with ordinary instructions.
        @Test func viaFromAProgram() {
            hwWrite(via(V.ier), 0x82)  // enable CA1
            // MOVEA.L LM_VIA,A0; MOVE.B $1C00(A0),D7 (IER); MOVE.B #$FF,$1C00(A0)? no: just read
            let reason = run68k([0x2078, UInt16(LM_VIA), 0x1E28, 0x1C00, 0xA9F4])
            #expect(reason == "ExitToShell")
            #expect(g_cpu!.pointee.d.7 & 0xFF == 0x82)
            hwWrite(via(V.ier), 0x02) // disable again
        }

        /// Timer 2 counts down on the 783,360 Hz clock and raises its flag; a
        /// program polling for it gets there (headless time passes in the poll).
        @Test func timerTwoOneShot() {
            // MOVEA.L LM_VIA,A0; MOVE.B #20,vT2C(A0); CLR.B vT2CH(A0);
            // loop: MOVE.B vIFR(A0),D0; BTST #5,D0; BEQ loop; ExitToShell
            let reason = run68k([0x2078, UInt16(LM_VIA), 0x117C, 20, 0x1000, 0x4228, 0x1200,
                                 0x1028, 0x1A00, 0x0800, 0x0005, 0x67F6, 0xA9F4], max: 5_000_000)
            #expect(reason == "ExitToShell")
            #expect(hwRead(via(V.ifr)) & 0x20 != 0)
            _ = hwRead(via(V.t2c))   // reading the low counter clears it
            #expect(hwRead(via(V.ifr)) & 0x20 == 0)
        }

        /// Timer 1 free-running: the counter moves, the flag comes round again
        /// and clears on a read of the low byte.
        @Test func timerOneFreeRuns() {
            hwWrite(via(V.acr), 0x40)
            hwWrite(via(V.t1c), 0x00)
            hwWrite(via(V.t1ch), 0x10)  // 4096 + 2 clocks a period (about 5 ms)
            machine_skip_time(2_000_000)
            let a = hwRead(via(V.t1ch)) << 8 | hwRead(via(V.t1c))
            #expect(a < 0x1000)
            machine_skip_time(10_000_000)
            #expect(hwRead(via(V.ifr)) & 0x40 != 0)
            _ = hwRead(via(V.t1c))
            #expect(hwRead(via(V.ifr)) & 0x40 == 0)
            #expect(hwRead(via(V.t1l)) == 0 && hwRead(via(V.t1lh)) == 0x10)
            hwWrite(via(V.acr), 0)
        }

        /// The vertical retrace and the one-second interrupt set their flags
        /// as time goes by and clear when written.
        @Test func retraceAndSecondFlags() {
            hwWrite(via(V.ifr), 0x7F)
            #expect(hwRead(via(V.ifr)) & 0x03 == 0)
            machine_skip_time(20_000_000)
            #expect(hwRead(via(V.ifr)) & 0x02 != 0) // CA1: retrace
            hwWrite(via(V.ifr), 0x02)
            #expect(hwRead(via(V.ifr)) & 0x02 == 0)
            machine_skip_time(1_100_000_000)
            #expect(hwRead(via(V.ifr)) & 0x01 != 0) // CA2: one second
            hwWrite(via(V.ifr), 0x7F)
        }

        /// IFR's top bit says an enabled interrupt is pending.
        @Test func interruptSummaryBit() {
            hwWrite(via(V.ifr), 0x7F)
            hwWrite(via(V.ier), 0x7F)  // clear all
            machine_skip_time(20_000_000)
            #expect(hwRead(via(V.ifr)) & 0x80 == 0)
            hwWrite(via(V.ier), 0x82)
            #expect(hwRead(via(V.ifr)) & 0x80 != 0)
            hwWrite(via(V.ier), 0x7F)
            hwWrite(via(V.ifr), 0x7F)
        }

        /// A handler in Lvl1DT (the retrace's entry) runs at interrupt time
        /// when its interrupt is enabled.
        @Test func level1DispatchTableHandler() {
            launchTestApp()
            let flag = tb_NewPtr(2, false, true)
            // MOVEA.L LM_VIA,A0; MOVE.B #2,vIFR(A0); MOVE.W #1,flag; RTS
            let words: [UInt16] = [0x2078, UInt16(LM_VIA), 0x117C, 2, 0x1A00,
                                   0x33FC, 1, UInt16(flag >> 16), UInt16(flag & 0xFFFF), 0x4E75]
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            wr32(UInt32(LM_Lvl1DT) + 4, code)
            hwWrite(via(V.ier), 0x82)
            machine_skip_time(20_000_000)
            time_pump()
            #expect(rd16(flag) == 1)
            hwWrite(via(V.ier), 0x7F)
            wr32(UInt32(LM_Lvl1DT) + 4, 0)
        }

        /// A program that took the level 1 vector itself gets the interrupt,
        /// its RTE returning into the interrupted code.
        @Test func level1VectorHandler() {
            launchTestApp()
            let flag = tb_NewPtr(2, false, true)
            let words: [UInt16] = [0x2078, UInt16(LM_VIA), 0x117C, 2, 0x1A00,
                                   0x33FC, 7, UInt16(flag >> 16), UInt16(flag & 0xFFFF), 0x4E73] // ...; RTE
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let saved = rd32(0x64)
            wr32(0x64, code)
            hwWrite(via(V.ier), 0x82)
            machine_skip_time(20_000_000)
            let sp = g_cpu!.pointee.a.7
            time_pump()
            #expect(rd16(flag) == 7)
            #expect(g_cpu!.pointee.a.7 == sp)
            hwWrite(via(V.ier), 0x7F)
            wr32(0x64, saved)
        }

        /// The SCC's register-pointer protocol: write the pointer, then the
        /// register; reads and writes of a register count back.
        @Test func sccRegisterPointer() {
            let ctlA = rd32(UInt32(LM_SCCWr)) + 2, rdA = rd32(UInt32(LM_SCCRd)) + 2
            hwWrite(ctlA, 12)     // point at WR12
            hwWrite(ctlA, 10)     // the baud rate's low time constant
            hwWrite(ctlA, 13)
            hwWrite(ctlA, 0)
            hwWrite(ctlA, 12)
            #expect(hwRead(rdA) == 10)  // RR12 reads WR12 back
            hwWrite(ctlA, 13)
            #expect(hwRead(rdA) == 0)
            let rr0 = hwRead(rdA)       // the pointer is back at 0
            #expect(rr0 & 0x04 != 0)    // transmit buffer empty
            #expect(rr0 & 0x01 == 0)    // nothing received
        }

        /// A program sending through the SCC's data register reaches the
        /// serial port; what arrives there is read from the receive register.
        /// The SCC's interrupts: a character arriving on the modem port
        /// calls the program's receive handler in Lvl2DT (A0 the channel's
        /// control read address), and a character sent its transmit
        /// handler until it resets the pending interrupt; RR3 says which.
        @Test func sccInterruptsReachLevel2Handlers() {
            #expect(machine_set_serial(0, "pty"))
            defer { _ = machine_set_serial(0, "none") }
            launchTestApp()
            let ctl = rd32(UInt32(LM_SCCWr)) + 2, data = rd32(UInt32(LM_SCCWr)) + 6
            let rctl = rd32(UInt32(LM_SCCRd)) + 2
            func wr(_ reg: UInt32, _ v: UInt32) { hwWrite(ctl, reg); hwWrite(ctl, v) }
            wr(9, 0xC0); wr(4, 0x44); wr(12, 10); wr(13, 0); wr(14, 1); wr(3, 0xC1); wr(5, 0xEA)
            let got = tb_NewPtr(4, false, true)
            // receive: MOVE.B 4(A0),D0; MOVE.B D0,got; ADDQ.B #1,got+1; RTS
            let rx: [UInt16] = [0x1028, 4, 0x13C0, UInt16(got >> 16), UInt16(got & 0xFFFF),
                                0x5239, UInt16((got + 1) >> 16), UInt16((got + 1) & 0xFFFF), 0x4E75]
            // transmit: MOVE.B #$28,(A1) (Reset Tx Int Pending); ADDQ.B #1,got+2; RTS
            let tx: [UInt16] = [0x12BC, 0x28, 0x5239, UInt16((got + 2) >> 16), UInt16((got + 2) & 0xFFFF), 0x4E75]
            func code(_ w: [UInt16]) -> UInt32 {
                let p = tb_NewPtr(Int32(w.count * 2), false, false)
                for (i, x) in w.enumerated() { wr16(p + UInt32(i * 2), x) }
                return p
            }
            let saved = (0..<8).map { rd32(UInt32(LM_Lvl2DT) + UInt32($0 * 4)) }
            defer { for (i, v) in saved.enumerated() { wr32(UInt32(LM_Lvl2DT) + UInt32(i * 4), v) } }
            wr32(UInt32(LM_Lvl2DT) + 6 * 4, code(rx)) // channel A receive
            wr32(UInt32(LM_Lvl2DT) + 4 * 4, code(tx)) // channel A transmit
            wr(1, 0x12)      // receive interrupts on every character, transmit interrupts
            wr(9, 0x08)      // master interrupt enable
            let master = serial_port_fd(0)
            let fd = open(ptsname(master), O_RDWR | O_NOCTTY | O_NONBLOCK)
            #expect(fd >= 0)
            defer { close(fd) }
            var raw = termios()
            tcgetattr(fd, &raw)
            cfmakeraw(&raw)
            tcsetattr(fd, TCSANOW, &raw)
            var c: UInt8 = 0x33
            #expect(write(fd, &c, 1) == 1)
            var pending: UInt32 = 0
            for _ in 0..<200 where pending & 0x20 == 0 {
                serial_poll()
                hwWrite(ctl, 3)
                pending = hwRead(rctl)
                if pending & 0x20 == 0 { usleep(5000) }
            }
            #expect(pending & 0x20 != 0) // channel A receive pending
            hw_pump()
            #expect(rd8(got) == 0x33 && rd8(got + 1) == 1)
            hw_pump()
            #expect(rd8(got + 1) == 1) // read: no longer pending
            hwWrite(data, 0x41)
            hw_pump()
            #expect(rd8(got + 2) == 1)
            hw_pump()
            #expect(rd8(got + 2) == 1) // reset by its handler
            wr(9, 0)
            wr(1, 0)
        }

        @Test func sccPolledSerialLoopback() {
            #expect(machine_set_serial(0, "pty"))
            defer { _ = machine_set_serial(0, "none") }
            launchTestApp()
            let ctl = rd32(UInt32(LM_SCCWr)) + 2, data = rd32(UInt32(LM_SCCWr)) + 6
            let rctl = rd32(UInt32(LM_SCCRd)) + 2, rdata = rd32(UInt32(LM_SCCRd)) + 6
            func wr(_ reg: UInt32, _ v: UInt32) { hwWrite(ctl, reg); hwWrite(ctl, v) }
            wr(9, 0xC0)      // hardware reset
            wr(4, 0x44)      // x16 clock, 1 stop bit
            wr(12, 10)       // 9600 baud
            wr(13, 0)
            wr(14, 1)        // baud generator on
            wr(3, 0xC1)      // 8 bits, receiver on
            wr(5, 0xEA)      // 8 bits, transmitter on, DTR, RTS
            let master = serial_port_fd(0)
            #expect(master >= 0)
            // the other end of the pty, as a terminal program would hold it
            let fd = open(ptsname(master), O_RDWR | O_NOCTTY | O_NONBLOCK)
            #expect(fd >= 0)
            defer { close(fd) }
            var raw = termios()
            tcgetattr(fd, &raw)
            cfmakeraw(&raw)
            tcsetattr(fd, TCSANOW, &raw)
            hwWrite(data, 0x41)
            hwWrite(data, 0x42)
            var got = [UInt8](repeating: 0, count: 2)
            var n = 0
            for _ in 0..<200 where n < 2 {
                let r = read(fd, &got[n], 2 - n)
                if r > 0 { n += r } else { usleep(5000) }
            }
            #expect(got == [0x41, 0x42])
            var c: UInt8 = 0x5A
            #expect(write(fd, &c, 1) == 1)
            var seen = false
            for _ in 0..<200 where !seen {
                serial_poll()
                if hwRead(rctl) & 1 != 0 { seen = true } else { usleep(5000) }
            }
            #expect(seen)
            #expect(hwRead(rdata) == 0x5A)
            #expect(hwRead(rctl) & 1 == 0)
        }

        /// The IWM's status register: with no drive enabled the sense line
        /// reads high; the internal drive, enabled, says it is there with
        /// no disk in it, and drive 2 is not there.
        /// The floppy's tracks through the IWM: with a disk in the drive and
        /// its motor on, the data register gives the GCR nibbles passing
        /// under the head at the disk's speed: the address fields of track
        /// 0's twelve sectors in their 2:1 interleave, and each sector's
        /// data field, which decodes (the Sony driver's 3-to-4 encoding and
        /// checksums) to its tag and data bytes.  The tachometer pulses.
        @Test func iwmReadsTheDiskAsGCR() {
            var d = [UInt8]()
            for s in 0..<800 { d += (0..<512).map { UInt8((s * 7 + $0) & 0xFF) } }
            let url = tempDir().appendingPathComponent("gcr.img")
            try! Data(d).write(to: url)
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_set_floppy(url.path, &err, err.count))
            launchTestApp()
            defer { sony_reset() }
            let base = rd32(UInt32(LM_IWM))
            func sw(_ n: Int) { _ = hwRead(base + UInt32(n * 512)) }
            sw(9); sw(10)                            // drive 1 enabled
            hwWrite(via(V.dirA), hwRead(via(V.dirA)) | 0x20)
            hwWrite(via(V.bufA), hwRead(via(V.bufA)) & ~0x20) // SEL low: side 0
            for n in [0, 2, 4, 6] { sw(n) }
            sw(3); sw(7); sw(6)                      // CA1 high, CA2 low: motor on, strobed
            sw(12); sw(14)                           // Q6, Q7 low: read data
            // a revolution and a bit, a nibble each 16 us
            var nib = [UInt8]()
            for _ in 0..<12000 {
                machine_skip_time(16000)
                let v = UInt8(hwRead(base + 12 * 512))
                #expect(v & 0x80 != 0)
                nib.append(v)
                if nib.count > 1 { _ = hwRead(base + 12 * 512) } // read again at once: not ready
            }
            let gcr: [UInt8] = [0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
                                0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
                                0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
                                0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF]
            func six(_ b: UInt8) -> Int { gcr.firstIndex(of: b) ?? -1 }
            var order = [Int](), decoded = 0
            var i = 0
            while i + 720 < nib.count && order.count < 12 {
                guard nib[i] == 0xD5, nib[i + 1] == 0xAA, nib[i + 2] == 0x96 else { i += 1; continue }
                let t = six(nib[i + 3]), s = six(nib[i + 4]), side = six(nib[i + 5]), f = six(nib[i + 6])
                #expect(t == 0 && side == 0 && f == 2 && six(nib[i + 7]) == (t ^ s ^ side ^ f))
                #expect(nib[i + 8] == 0xDE && nib[i + 9] == 0xAA)
                if order.contains(s) { break }
                order.append(s)
                // its data field
                var j = i + 10
                while !(nib[j] == 0xD5 && nib[j + 1] == 0xAA && nib[j + 2] == 0xAD) { j += 1 }
                #expect(six(nib[j + 3]) == s)
                let w = (0..<699).map { UInt8(six(nib[j + 4 + $0])) }
                var b1 = [UInt8](repeating: 0, count: 175), b2 = b1, b3 = b1
                var k = 0
                for g in 0..<175 {
                    let w4 = w[k], w1 = w[k + 1], w2 = w[k + 2]
                    let w3: UInt8 = g != 174 ? w[k + 3] : 0
                    k += g != 174 ? 4 : 3
                    b1[g] = (w1 & 0x3F) | ((w4 << 2) & 0xC0)
                    b2[g] = (w2 & 0x3F) | ((w4 << 4) & 0xC0)
                    b3[g] = (w3 & 0x3F) | ((w4 << 6) & 0xC0)
                }
                var out = [UInt8]()
                var c1 = 0, c2 = 0, c3 = 0, g = 0
                while true {
                    c1 = (c1 & 0xFF) << 1
                    if c1 & 0x100 != 0 { c1 += 1 }
                    var v = Int(b1[g]) ^ (c1 & 0xFF)
                    c3 += v
                    if c1 & 0x100 != 0 { c3 += 1; c1 &= 0xFF }
                    out.append(UInt8(v))
                    v = Int(b2[g]) ^ (c3 & 0xFF)
                    c2 += v
                    if c3 > 0xFF { c2 += 1; c3 &= 0xFF }
                    out.append(UInt8(v))
                    if out.count == 524 { break }
                    v = Int(b3[g]) ^ (c2 & 0xFF)
                    c1 += v
                    if c2 > 0xFF { c1 += 1; c2 &= 0xFF }
                    out.append(UInt8(v))
                    g += 1
                }
                let csum = (0..<4).map { six(nib[j + 4 + 699 + $0]) }
                let c4 = ((c1 & 0xC0) >> 6) | ((c2 & 0xC0) >> 4) | ((c3 & 0xC0) >> 2)
                #expect(csum == [c4 & 0x3F, c3 & 0x3F, c2 & 0x3F, c1 & 0x3F])
                #expect(Array(out[12...]) == Array(d[(s * 512)..<(s * 512 + 512)]))
                decoded += 1
                i = j + 700
            }
            #expect(order == [0, 6, 1, 7, 2, 8, 3, 9, 4, 10, 5, 11].shifted(toStartWith: order.first ?? 0))
            #expect(decoded == 12)
            // the tachometer: register $C toggles as the disk turns
            sw(13)                                   // Q6 high: the status register
            hwWrite(via(V.bufA), hwRead(via(V.bufA)) | 0x20) // SEL high
            sw(0); sw(2); sw(5)                      // CA2 high: reg $C
            var seen = Set<Bool>()
            for _ in 0..<40 {
                machine_skip_time(500_000)
                seen.insert(hwRead(base + 14 * 512) & 0x80 != 0)
            }
            #expect(seen.count == 2)
            sw(8); sw(4); sw(12)
        }

        /// Writing through the IWM: with the drive turning, Q6 and Q7 high,
        /// each nibble written to the data register goes onto the track at
        /// the drive's speed (the handshake register saying when the next
        /// may come); a data field written after a sector's address field,
        /// the Sony driver's encoding, is that sector in the image when Q7
        /// goes low again, its tags too.  A program too slow for the drive
        /// finds the underrun bit clear.
        @Test func iwmWritesASectorAsGCR() {
            var d = [UInt8]()
            for s in 0..<800 { d += (0..<512).map { UInt8((s * 7 + $0) & 0xFF) } }
            let url = tempDir().appendingPathComponent("gcrw.img")
            try! Data(d).write(to: url)
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_set_floppy(url.path, &err, err.count))
            launchTestApp()
            defer { sony_reset() }
            let base = rd32(UInt32(LM_IWM))
            func sw(_ n: Int) { _ = hwRead(base + UInt32(n * 512)) }
            sw(9); sw(10)
            hwWrite(via(V.dirA), hwRead(via(V.dirA)) | 0x20)
            hwWrite(via(V.bufA), hwRead(via(V.bufA)) & ~0x20)
            for n in [0, 2, 4, 6] { sw(n) }
            sw(3); sw(7); sw(6)                      // motor on
            sw(12); sw(14)                           // read mode
            let gcr: [UInt8] = [0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
                                0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
                                0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
                                0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF]
            // the sector's new contents: 12 tag bytes and 512 of data
            let sector = 4
            let tags: [UInt8] = Array(1...12)
            let data: [UInt8] = (0..<512).map { UInt8(255 - ($0 & 0xFF)) }
            // the Sony driver's encoding: three running checksums, 3 bytes to 4 nibbles
            let inp = tags + data
            var b1 = [UInt8](repeating: 0, count: 175), b2 = b1, b3 = b1
            var c1 = 0, c2 = 0, c3 = 0, i = 0, j = 0
            while true {
                c1 = (c1 & 0xFF) << 1
                if c1 & 0x100 != 0 { c1 += 1 }
                var v = Int(inp[i]); i += 1
                c3 += v
                if c1 & 0x100 != 0 { c3 += 1; c1 &= 0xFF }
                b1[j] = UInt8((v ^ c1) & 0xFF)
                v = Int(inp[i]); i += 1
                c2 += v
                if c3 > 0xFF { c2 += 1; c3 &= 0xFF }
                b2[j] = UInt8((v ^ c3) & 0xFF)
                if i == 524 { break }
                v = Int(inp[i]); i += 1
                c1 += v
                if c2 > 0xFF { c1 += 1; c2 &= 0xFF }
                b3[j] = UInt8((v ^ c2) & 0xFF)
                j += 1
            }
            b3[174] = 0
            var nib = [UInt8]()
            for g in 0..<175 {
                nib.append(((b1[g] & 0xC0) >> 2) | ((b2[g] & 0xC0) >> 4) | ((b3[g] & 0xC0) >> 6))
                nib += [b1[g] & 0x3F, b2[g] & 0x3F]
                if g != 174 { nib.append(b3[g] & 0x3F) }
            }
            let c4 = ((c1 & 0xC0) >> 6) | ((c2 & 0xC0) >> 4) | ((c3 & 0xC0) >> 2)
            let field: [UInt8] = [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xD5, 0xAA, 0xAD, gcr[sector]] + nib.map { gcr[Int($0)] }
                + [c4, c3, c2, c1].map { gcr[$0 & 0x3F] } + [0xDE, 0xAA, 0xFF]
            // wait for the sector's address field to pass under the head
            var last = [UInt8]()
            for _ in 0..<12000 {
                machine_skip_time(16000)
                last.append(UInt8(hwRead(base + 12 * 512)))
                let n = last.count
                if n >= 10 && last[n - 10] == 0xD5 && last[n - 9] == 0xAA && last[n - 8] == 0x96
                    && last[n - 6] == gcr[sector] && last[n - 1] == 0xAA { break }
            }
            #expect(last.count < 12000)
            // write it: Q6 and Q7 high, each nibble when the handshake says
            sw(13); sw(15)
            var underruns = 0
            for b in field {
                machine_skip_time(16000)
                sw(12)                               // Q6 low: the handshake register
                let hs = hwRead(base + 15 * 512)     // read at Q7 high
                if hs & 0x40 == 0 { underruns += 1 }
                #expect(hs & 0x80 != 0)
                hwWrite(base + 13 * 512, UInt32(b))  // Q6 high: the data register
            }
            #expect(underruns == 0)
            machine_skip_time(16000 * 3)
            sw(12)
            #expect(hwRead(base + 15 * 512) & 0x40 == 0) // nothing written for three nibbles: an underrun
            sw(14)                                   // Q7 low: done
            var t = [UInt8](repeating: 0, count: 12)
            let p = sony_sector_data(UInt32(sector), &t)!
            #expect(Array(UnsafeBufferPointer(start: p, count: 512)) == data)
            #expect(t == tags)
            let q = sony_sector_data(UInt32(sector + 1), &t)!   // the next sector as it was
            #expect(Array(UnsafeBufferPointer(start: q, count: 512)) == Array(d[(sector + 1) * 512..<(sector + 2) * 512]))
            sw(12)
            for n in [2] { sw(n) }
            sw(8)
        }

        @Test func iwmSensesTheInternalDrive() {
            let base = rd32(UInt32(LM_IWM))
            func sw(_ n: Int) { _ = hwRead(base + UInt32(n * 512)) }
            func sense() -> Bool { hwRead(base + 14 * 512) & 0x80 != 0 } // Q7 low: the status register
            sw(13)                                   // Q6 high
            for n in [0, 2, 4, 6] { sw(n) }          // CA0-CA2, LSTRB low
            #expect(sense())                         // no drive enabled
            sw(9); sw(10)                            // enable drive 1
            hwWrite(via(V.dirA), hwRead(via(V.dirA)) | 0x20)
            hwWrite(via(V.bufA), hwRead(via(V.bufA)) | 0x20) // SEL high
            #expect(!sense())                        // /DRVIN: installed
            sw(1)
            #expect(sense())                         // /CSTIN: no disk
            sw(0); sw(4); sw(5)
            #expect(sense())                         // reg $C, /TACH: no pulses
            sw(3)
            #expect(!sense())                        // reg $E: GCR, not MFM
            sw(1)
            #expect(sense())                         // reg $F, /READY: not ready
            sw(11)
            sw(0); sw(2); sw(4)
            #expect(sense())                         // drive 2: nothing there
            sw(10); sw(8)                            // drive 1, disabled
        }

        /// The mouse and keys programs read straight from low memory.
        @Test func inputGlobalsStayCurrent() {
            launchTestApp()
            tb_FlushEvents(-1, 0)
            machine_post_mouse(120, 80, 1)
            events_sync_lowmem()
            #expect(rd32(UInt32(LM_MTemp)) == (80 << 16 | 120))
            #expect(rd32(UInt32(LM_MouseLocation)) == (80 << 16 | 120))
            #expect(rd8(UInt32(LM_MBState)) == 0)
            machine_post_key(0x61, 0, 0, 1, 0)
            events_sync_lowmem()
            #expect(rd16(0x0184) != 0)
            machine_post_key(0x61, 0, 0, 0, 0)
            machine_post_mouse(120, 80, 0)
            events_sync_lowmem()
            #expect(rd8(UInt32(LM_MBState)) == 0x80)
            tb_FlushEvents(-1, 0)
        }
    }

    /// The Mac II's video card's own registers in slot 9 (Toby: the TFB
    /// chip, the Bt453 RAMDAC, the VBL), as a program that sets colours
    /// or the depth without the Color Manager pokes them.
    @Suite struct MacIIVideoCard {
        @Test func clutAndModeRegisters() {
            withMachine("macii") {
                machine_set_screen_depth(8)
                launchTestApp()
                #expect(qd_screen_depth() == 8)
                var before = [UInt16](repeating: 0, count: 3)
                qd_screen_get_hw_entry(6, &before)
                // the RAMDAC: address 5, then red, green, blue, all inverted on the bus
                let ramdac: UInt32 = 0x99_0000
                hwWrite(ramdac + 4, ~5 & 0xFF)
                for c: UInt32 in [0xFF, 0x80, 0x00] { hwWrite(ramdac + 8, ~c & 0xFF) }
                var rgb = [UInt16](repeating: 0, count: 3)
                qd_screen_get_hw_entry(5, &rgb)
                #expect(rgb == [0xFFFF, 0x8080, 0])
                // the address moved on: the next colour is entry 6's
                for c: UInt32 in [0x11, 0x22, 0x33] { hwWrite(ramdac + 8, ~c & 0xFF) }
                qd_screen_get_hw_entry(6, &rgb)
                #expect(rgb == [0x1111, 0x2222, 0x3333])
                // read back, as a 68k program's MOVE.B from the top byte
                hwWrite(ramdac + 12, ~5 & 0xFF)
                #expect((0..<3).map { _ in ~hwRead(ramdac + 8) & 0xFF } == [0xFF, 0x80, 0x00])
                // the device's colour table is left alone
                let pm = rd32(rd32(rd32(rd32(UInt32(LM_MainDevice))) + UInt32(GDevice_gdPMap_off)))
                let ctab = rd32(rd32(pm + UInt32(PixMap_pmTable_off)))
                #expect(rd16(ctab + 8 + 6 * 8 + 2) == before[0])
                // MISC2's depth bits: 4 bits a pixel
                run68k([0x23FC, 0xFFFF, 0xFFDF, 0x0098, 0x003C, 0xA9F4]) // MOVE.L #~$20,$98003C
                hw_pump()
                #expect(qd_screen_depth() == 4)
                // the VBL status: 0 in the blank, $FF otherwise
                var seen = Set<UInt32>()
                for _ in 0..<64 {
                    machine_skip_time(1_000_000)
                    seen.insert(hwRead(0x9D_0000))
                }
                #expect(seen == [0, 0xFF])
            }
        }
    }

    /// The Apple Desktop Bus on the VIA's shift register (SE, Mac II).
    @Suite struct DesktopBus {
        /// One transaction as the ROM's ADB Manager drove the transceiver:
        /// the command shifted out in state 0, then each data byte in state
        /// 1 and 2 by turns (shifted in for Talk, out for Listen), idle in
        /// state 3; returns the bytes a Talk gave before /ADB.INT said
        /// there were no more.
        func transaction(_ cmd: UInt8, listen: [UInt8] = []) -> [UInt8] {
            hwWrite(via(V.dirB), hwRead(via(V.dirB)) | 0x30)
            func state(_ s: UInt32) { hwWrite(via(V.bufB), (hwRead(via(V.bufB)) & ~0x30) | s << 4) }
            hwWrite(via(V.acr), 0x1C)                 // shift out under CB1
            state(0)
            hwWrite(via(V.sr), UInt32(cmd))
            #expect(hwRead(via(V.ifr)) & 0x04 != 0)
            var got = [UInt8](), st: UInt32 = 1
            if listen.isEmpty {
                hwWrite(via(V.acr), 0x0C)             // shift in
                for _ in 0..<9 {
                    state(st); st ^= 3
                    #expect(hwRead(via(V.ifr)) & 0x04 != 0)
                    let b = UInt8(hwRead(via(V.sr)))
                    if hwRead(via(V.bufB)) & 0x08 == 0 { // /ADB.INT: the end
                        #expect(b == 0xFF)
                        break
                    }
                    got.append(b)
                }
            } else {
                for b in listen {
                    state(st); st ^= 3
                    hwWrite(via(V.sr), UInt32(b))
                    #expect(hwRead(via(V.ifr)) & 0x04 != 0)
                }
            }
            state(3)
            return got
        }

        @Test func keyboardAndMouseOnTheBus() {
            withMachine("se") {
                launchTestApp()
                for i in 0..<16 { wr8(UInt32(LM_KeyMap) + UInt32(i), 0) }
                machine_post_mouse(100, 100, 0)
                #expect(transaction(0x00).isEmpty)            // SendReset
                #expect(transaction(0x2F) == [0x62, 0x02])    // keyboard: Talk register 3
                #expect(transaction(0x3F) == [0x63, 0x01])    // mouse
                #expect(transaction(0x4F).isEmpty)            // nothing at 4: timed out
                #expect(transaction(0x2C).isEmpty)            // no keys
                #expect(hwRead(via(V.bufB)) & 0x08 != 0)      // idle, no service request
                wr8(UInt32(LM_KeyMap), 0x01)                  // 'a' (0) down
                #expect(hwRead(via(V.bufB)) & 0x08 == 0)      // a service request
                #expect(transaction(0x2C) == [0x00, 0xFF])
                #expect(transaction(0x2C).isEmpty)            // told once
                wr8(UInt32(LM_KeyMap), 0)
                wr8(UInt32(LM_KeyMap) + 6, 0x80)              // 'a' up, Command (0x37) down
                #expect(transaction(0x2C) == [0x80, 0x37])
                #expect(transaction(0x2E) == [0xFE, 0xFF])    // register 2: Command, active low
                wr8(UInt32(LM_KeyMap) + 6, 0)
                _ = transaction(0x2C)
                machine_post_mouse(110, 95, 1)                // 10 right, 5 up, the button down
                #expect(transaction(0x3C) == [0x7B, 0x8A])
                machine_post_mouse(110, 95, 0)
                #expect(transaction(0x3C) == [0x80, 0x80])    // the button up
                #expect(transaction(0x3C).isEmpty)
                // Listen register 3: the mouse to address 5
                #expect(transaction(0x3B, listen: [0x05, 0xFE]).isEmpty)
                #expect(transaction(0x3F).isEmpty)
                #expect(transaction(0x5F) == [0x65, 0x01])
                #expect(transaction(0x00).isEmpty)            // reset: back at 3
                #expect(transaction(0x3F) == [0x63, 0x01])
            }
        }
    }

    /// A Macintosh Plus: the compact Mac's I/O map, screen and sound.
    @Suite struct CompactMac {
        func plus(_ body: () -> Void) {
            withMachine("plus") {
                launchTestApp()
                body()
            }
        }

        @Test func plusAddressesAndIdentity() {
            plus {
                #expect(rd32(UInt32(LM_VIA)) == 0xEFE1FE)
                #expect(rd32(UInt32(LM_SCCRd)) == 0x9FFFF8)
                #expect(rd32(UInt32(LM_SCCWr)) == 0xBFFFF9)
                #expect(rd32(UInt32(LM_IWM)) == 0xDFE1FF)
                #expect(rd16(UInt32(LM_ROM85)) == 0x7FFF)
                #expect(rd32(0x0CC0) == 0) // no Apple Sound Chip
                var v: UInt32 = 0
                #expect(tb_Gestalt(Int32(bitPattern: fourCC("mach")), &v) == 0 && v == 4)
                #expect(tb_Gestalt(Int32(bitPattern: fourCC("proc")), &v) == 0 && v == 1)
                #expect(tb_Gestalt(Int32(bitPattern: fourCC("sysv")), &v) == 0 && v == 0x0608)
                #expect(tb_Gestalt(Int32(bitPattern: fourCC("evnt")), &v) != 0) // no Apple Events in System 6
                var w: Int32 = 0, h: Int32 = 0
                machine_screen_size(&w, &h)
                #expect(w == 512 && h == 342 && machine_screen_depth() == 1)
            }
        }

        /// The VIA at its hard-coded address, in the 24-bit I/O map.
        @Test func viaAtItsFixedAddress() {
            plus {
                hwWrite(0xEFE1FE + 14 * 512, 0xC0)  // enable T1 and T2
                #expect(hwRead(0xEFE1FE + 14 * 512) == 0xC0)
                // as a 68k program writes it: MOVE.B #$40,$EFFFFE (vBufA)
                run68k([0x13FC, 0x0040, 0x00EF, 0xFFFE, 0xA9F4])
                #expect(hw_via_read(15) & 0 == 0)
            }
        }

        /// The Plus's keyboard on the VIA's shift register: a command shifted
        /// out, the answer shifted in, as the ROM's keyboard driver and a
        /// program of its own talked to it.
        @Test func keyboardOnTheShiftRegister() {
            plus {
                func ask(_ cmd: UInt32) -> UInt32 {
                    hwWrite(via(V.acr), 0x1C)       // shift out under CB1
                    hwWrite(via(V.sr), cmd)
                    #expect(hwRead(via(V.ifr)) & 0x04 != 0) // the command gone
                    hwWrite(via(V.acr), 0x0C)       // shift in
                    machine_skip_time(3_000_000)
                    #expect(hwRead(via(V.ifr)) & 0x04 != 0) // the answer in
                    return hwRead(via(V.sr))
                }
                var keys = [UInt8](repeating: 0, count: 16)
                for (i, b) in keys.enumerated() { wr8(UInt32(LM_KeyMap) + UInt32(i), b) }
                #expect(ask(0x16) == 0x0B)          // Model Number: an M0110A
                #expect(ask(0x36) == 0x7D)          // Test: ACK
                #expect(ask(0x14) == 0x7B)          // Instant, no key: null
                keys[0] = 0x01                      // 'a' (key code 0) down
                for (i, b) in keys.enumerated() { wr8(UInt32(LM_KeyMap) + UInt32(i), b) }
                #expect(ask(0x14) == 0x01)
                #expect(ask(0x14) == 0x7B)          // told once
                keys[0] = 0
                keys[0x53 >> 3] = 1 << (0x53 & 7)   // 'a' up, keypad 1 down
                for (i, b) in keys.enumerated() { wr8(UInt32(LM_KeyMap) + UInt32(i), b) }
                #expect(ask(0x10) == 0x81)          // Inquiry: the 'a' going up
                #expect(ask(0x10) == 0x79)          // a keypad key
                #expect(ask(0x14) == (0x53 & 0x3F) << 1 | 1)
                // Inquiry with no key waits a quarter of a second for one
                hwWrite(via(V.acr), 0x1C)
                hwWrite(via(V.sr), 0x10)
                hwWrite(via(V.acr), 0x0C)
                _ = hwRead(via(V.sr))               // (clears the flag)
                machine_skip_time(100_000_000)
                #expect(hwRead(via(V.ifr)) & 0x04 == 0)
                machine_skip_time(200_000_000)
                #expect(hwRead(via(V.ifr)) & 0x04 != 0 && hwRead(via(V.sr)) == 0x7B)
                keys = [UInt8](repeating: 0, count: 16)
                for (i, b) in keys.enumerated() { wr8(UInt32(LM_KeyMap) + UInt32(i), b) }
            }
        }

        /// The alternate screen page: the video circuitry shows the buffer
        /// below the main one when VIA port A's bit 6 is clear.
        @Test func alternateScreenPage() {
            plus {
                var px = [UInt8](repeating: 0, count: 4)
                let main = g_screen_base, alt = main - 0x8000
                gmemset(main, 0, 64 * 342)
                gmemset(alt, 0, 64 * 342)
                wr8(alt, 0x80)   // the alternate's top-left pixel is black
                hwWrite(0xEFE1FE + 3 * 512, 0x40)  // port A bit 6 an output
                hwWrite(0xEFE1FE + 15 * 512, 0x40) // main page
                machine_screen_rgba(0, 0, 1, 1, &px)
                #expect(px[0] == 255)
                hwWrite(0xEFE1FE + 15 * 512, 0x00) // alternate page
                #expect(hw_screen_alternate())
                machine_screen_rgba(0, 0, 1, 1, &px)
                #expect(px[0] == 0)
                hwWrite(0xEFE1FE + 15 * 512, 0x40)
            }
        }

        nonisolated(unsafe) static var played: [(frames: Int32, rate: Double)] = []

        /// The sound buffer: 370 samples a retrace, from the main or the
        /// alternate buffer, played at 22.25 kHz when the sound is on.
        @Test func soundBufferPlays() {
            plus {
                Self.played = []
                machine_set_sound_handler({ _, pcm, frames, _, rate, _, _ in
                    if pcm != nil { CompactMac.played.append((frames, rate)) }
                }, nil)
                defer { machine_set_sound_handler(nil, nil) }
                let buf = hw_sound_buffer(false)
                #expect(rd32(UInt32(LM_SoundBase)) == buf)
                #expect(hw_sound_buffer(true) == buf - 0x5C00)
                for i in 0..<370 { wr8(buf + UInt32(i * 2), UInt8(i & 1 == 0 ? 0xC0 : 0x40)) }
                hwWrite(0xEFE1FE + 2 * 512, 0x80)   // port B bit 7 an output
                hwWrite(0xEFE1FE, 0x80)             // sound off
                hwWrite(0xEFE1FE + 3 * 512, 0x0F)
                hwWrite(0xEFE1FE + 15 * 512, 0x4F)  // main buffer, full volume
                machine_skip_time(40_000_000)
                time_pump()
                #expect(Self.played.isEmpty)
                hwWrite(0xEFE1FE, 0x00)             // sound on
                machine_skip_time(40_000_000)
                time_pump()
                #expect(!Self.played.isEmpty)
                #expect(Self.played.allSatisfy { $0.frames == 370 && abs($0.rate - 22254.5454) < 1 })
            }
        }

        /// SCC read and write halves of the I/O map decode alike.
        @Test func sccCompactAddresses() {
            plus {
                hwWrite(0xBFFFF9 + 2, 12)           // A control: point at WR12
                hwWrite(0xBFFFF9 + 2, 0x33)
                hwWrite(0xBFFFF9 + 2, 12)
                #expect(hwRead(0x9FFFF8 + 2) == 0x33)
            }
        }

        /// The Plus's mouse as its hardware gave it: each step a change of
        /// the SCC's DCD (X1 on channel A, Y1 on B), with X2 and Y2 on VIA
        /// port B saying which way (X2 equal to X1 right, Y2 unlike Y1
        /// down), one a pixel of the mouse's own motion; with WR15's DCD
        /// interrupt enabled, each step calls the program's external/status
        /// handler in Lvl2DT.
        @Test func mouseQuadrature() {
            plus {
                let ctlA = UInt32(0xBFFFF9 + 2), ctlB = UInt32(0xBFFFF9)
                let rdA = UInt32(0x9FFFF8 + 2), rdB = UInt32(0x9FFFF8)
                machine_post_mouse(100, 100, 0)
                _ = hwRead(rdA)                       // the lines start where the mouse is
                var x1 = hwRead(rdA) & 0x08 != 0, y1 = hwRead(rdB) & 0x08 != 0
                machine_post_mouse(105, 97, 0)        // 5 right, 3 up
                var steps = (h: 0, v: 0)
                for _ in 0..<40 {
                    machine_skip_time(50_000)
                    let a = hwRead(rdA) & 0x08 != 0, b = hwRead(rdB) & 0x08 != 0
                    let pb = hwRead(via(V.bufB))
                    let x2 = pb & 0x10 != 0, y2 = pb & 0x20 != 0
                    if a != x1 { steps.h += x2 == a ? 1 : -1; x1 = a }
                    if b != y1 { steps.v += y2 != b ? 1 : -1; y1 = b }
                }
                #expect(steps.h == 5 && steps.v == -3)
                // interrupts: DCD IE in WR15, Ext Int Enable in WR1, MIE
                let n = tb_NewPtr(4, false, true)
                // ADDQ.B #1,n; MOVE.B #$10,(A1) (Reset Ext/Status Interrupts); RTS
                let handler: [UInt16] = [0x5239, UInt16(n >> 16), UInt16(n & 0xFFFF), 0x12BC, 0x10, 0x4E75]
                let code = tb_NewPtr(Int32(handler.count * 2), false, false)
                for (i, w) in handler.enumerated() { wr16(code + UInt32(i * 2), w) }
                let saved = rd32(UInt32(LM_Lvl2DT) + 5 * 4)
                defer { wr32(UInt32(LM_Lvl2DT) + 5 * 4, saved) }
                wr32(UInt32(LM_Lvl2DT) + 5 * 4, code) // channel A external/status
                for (reg, v) in [(15, 0x08), (1, 0x01)] as [(UInt32, UInt32)] { hwWrite(ctlA, reg); hwWrite(ctlA, v) }
                hwWrite(ctlA, 0x10)                   // the changes seen so far reset
                hwWrite(ctlB, 9); hwWrite(ctlB, 0x08)
                machine_post_mouse(112, 97, 0)        // 7 more right
                hw_pump()
                #expect(rd8(n) == 7)
                hwWrite(ctlB, 9); hwWrite(ctlB, 0)
                hwWrite(ctlA, 1); hwWrite(ctlA, 0)
            }
        }

        /// With accurate timing QuickDraw's drawing takes a 68000's cycles,
        /// as ROM QuickDraw's did: Glypha 3.0, paced by nothing but its
        /// drawing, ran hundreds of frames a second in a window.
        @Test func drawingTakesTheCompactMacsTime() {
            machine_set_accurate_timing(true)
            plus {
                _ = initToolbox()
                let r = tb_NewPtr(8, false, true)
                wr16(r, 10); wr16(r + 2, 10); wr16(r + 4, 74); wr16(r + 6, 74) // 64 by 64
                let before = machine_time_ns()
                tb_PaintRect(r)
                let spent = machine_time_ns() - before
                // 4000 cycles of setup and 2 a pixel, at 7.8336 MHz with a quarter of the bus lost
                let cycles: UInt64 = 4000 + 2 * 64 * 64
                let expected: UInt64 = cycles * 4_000_000_000 / (7_833_600 * 3)
                #expect(spent + 1 >= expected && spent <= expected + 1, "spent \(spent) ns")
                tb_DisposePtr(r)
            }
        }

        /// The same on the default machine, a Quadra's 68040: accurate
        /// timing is a compact Mac's speed whatever the processor, and
        /// Pararena 1.3 given `timing accurate` there ran at the host's.
        @Test func drawingTakesTheCompactMacsTimeOnAnyProcessor() {
            machine_set_accurate_timing(true)
            withMachine("quadra") {
                launchTestApp()
                #expect(g_cpu!.pointee.model == 68040)
                _ = initToolbox()
                let r = tb_NewPtr(8, false, true)
                wr16(r, 10); wr16(r + 2, 10); wr16(r + 4, 74); wr16(r + 6, 74) // 64 by 64
                let cycles = g_cpu!.pointee.cycles
                tb_PaintRect(r)
                #expect(g_cpu!.pointee.cycles - cycles == 4000 + 2 * 64 * 64)
                tb_DisposePtr(r)
            }
        }

        /// A transfer on a 68000 takes ROM QuickDraw's time by the scan line:
        /// each row's setup and edge words, then two words a MOVE.L when the
        /// copy is aligned, each word through the shift and masks when not,
        /// and every long of the box through a mask buffer for CopyMask.
        /// Glypha 3.0's sprites, a few words wide, cost several times their
        /// pixels' worth: charged by the pixel it played at about 60 frames
        /// a second where an SE managed about 20.
        @Test func transfersTakeTheCompactMacsTimeByTheRow() {
            machine_set_accurate_timing(true)
            plus {
                _ = initToolbox()
                func bitmap() -> UInt32 {
                    let bm = tb_NewPtr(14, false, true)
                    wr32(bm, tb_NewPtr(8 * 64, false, true)) // 64 by 64, one bit deep
                    wr16(bm + 4, 8)
                    wr16(bm + 6, 0); wr16(bm + 8, 0); wr16(bm + 10, 64); wr16(bm + 12, 64)
                    return bm
                }
                func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
                    let p = tb_NewPtr(8, false, true)
                    wr16(p, UInt16(t)); wr16(p + 2, UInt16(l)); wr16(p + 4, UInt16(b)); wr16(p + 6, UInt16(r))
                    return p
                }
                let src = bitmap(), dst = bitmap(), mask = bitmap()
                for i in UInt32(0)..<(8 * 64) { wr8(rd32(mask) + i, 0xF0) }
                func cycles(_ body: () -> Void) -> UInt64 {
                    let c = g_cpu!.pointee.cycles
                    body()
                    return g_cpu!.pointee.cycles - c
                }
                // 49 rows of 27 pixels from x 16: two words a row
                let r = rect(10, 16, 59, 43), shifted = rect(10, 17, 59, 44)
                let aligned = cycles { tb_CopyBits(src, dst, r, r, 0, 0) }
                #expect(aligned == 5000 + 49 * (250 + 2 * 10), "aligned \(aligned)")
                let other = cycles { tb_CopyBits(src, dst, shifted, r, 0, 0) }
                #expect(other == 5000 + 49 * (250 + 2 * 90), "shifted \(other)")
                let masked = cycles { tb_CopyMask(src, mask, dst, r, r, r) }
                #expect(masked == 5000 + 49 * (300 + 2 * 88), "masked \(masked)")
            }
        }

        /// Fast timing (the default) runs a 68000 at the host's speed: its
        /// drawing is charged as other processors' is (10 ns a pixel), and
        /// its clock follows the instructions, not its cycles.
        @Test func fastTimingLeavesTheCompactMacsSpeed() {
            plus {
                #expect(!machine_accurate_timing())
                _ = initToolbox()
                let r = tb_NewPtr(8, false, true)
                wr16(r, 10); wr16(r + 2, 10); wr16(r + 4, 74); wr16(r + 6, 74) // 64 by 64
                let cycles = g_cpu!.pointee.cycles
                let before = machine_time_ns()
                tb_PaintRect(r)
                let spent = machine_time_ns() - before
                #expect(g_cpu!.pointee.cycles == cycles, "QuickDraw charged the 68000's cycles")
                #expect(spent == 64 * 64 * 10, "spent \(spent) ns")
                tb_DisposePtr(r)
            }
        }
    }
}

extension Array where Element: Equatable {
    /// The same cycle, from the first place it holds `x`.
    func shifted(toStartWith x: Element) -> [Element] {
        guard let i = firstIndex(of: x) else { return self }
        return Array(self[i...] + self[..<i])
    }
}
