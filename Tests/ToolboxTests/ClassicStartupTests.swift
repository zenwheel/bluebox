import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

/// A file with a resource fork and nothing else, as AppleDouble.
func writeResourceFile(_ resources: [TestResource], name: String, in dir: URL) -> String {
    var fork = buildFork(resources)
    var f = mac_file()
    var empty: [UInt8] = []
    var err = [CChar](repeating: 0, count: 256)
    let path = dir.appendingPathComponent(name).path
    empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
    fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
    #expect(appledouble_write(path, &f, &err, err.count))
    return path
}

/// Words of 68k code as the bytes of a resource.
func code68k(_ words: [UInt16]) -> [UInt8] { words.flatMap { be16(Int($0)) } }

extension BlueBox {
    /// System 6's startup pieces: INITs, Chain and a cdev in a window.
    @Suite struct ClassicStartup {
        init() { startup_reset() }

        /// A file's INIT resources run in order of ID, in the system heap,
        /// before the program does.
        @Test func initsRunInOrderOfID() {
            launchTestApp()
            let log = tb_NewPtr(16, false, true)
            func body(_ tag: UInt16) -> [UInt8] {
                // MOVEA.L #log,A0; MOVE.W (A0),D0; LEA 2(A0),A1; ADDA.W D0,A1; ADDA.W D0,A1;
                // MOVE.W #tag,(A1); ADDQ.W #1,(A0); RTS
                code68k([0x207C, UInt16(log >> 16), UInt16(log & 0xFFFF), 0x3010, 0x43E8, 0x0002, 0xD2C0, 0xD2C0,
                         0x32BC, tag, 0x5250, 0x4E75])
            }
            let dir = tempDir()
            let path = writeResourceFile([
                TestResource(type: "INIT", id: 20, data: body(20)),
                TestResource(type: "INIT", id: 3, data: body(3)),
                TestResource(type: "INIT", id: 11, data: body(11)),
            ], name: "Two INITs", in: dir)
            var err = [CChar](repeating: 0, count: 256)
            let before = tb_CurResFile()
            #expect(startup_run_init_file(path, &err, err.count) == 3)
            #expect(rd16(log) == 3)
            #expect([2, 4, 6].map { rd16(log + UInt32($0)) } == [3, 11, 20])
            // and the resource file that was current is again
            #expect(tb_CurResFile() == before)
        }

        /// A file with no INIT runs none.
        @Test func aFileWithoutInitsRunsNone() {
            launchTestApp()
            let path = writeResourceFile([TestResource(type: "STR ", id: 1, data: [1, 65])], name: "Plain", in: tempDir())
            var err = [CChar](repeating: 0, count: 256)
            #expect(startup_run_init_file(path, &err, err.count) == 0)
        }

        nonisolated(unsafe) static var launched: [String] = []

        /// _Chain takes Launch's record and replaces the program.
        @Test func chainLaunchesAnotherProgram() {
            let dir = launchTestApp()
            let other = dir.appendingPathComponent("Other App")
            _ = FileManager.default.createFile(atPath: other.path, contents: Data([0]))
            Self.launched = []
            machine_set_launch_handler({ p, _, _, _ in
                ClassicStartup.launched.append(String(cString: p!))
                return true
            }, nil)
            defer { machine_set_launch_handler(nil, nil) }
            let name = tb_NewPtr(16, false, true)
            guestPString("Other App", at: name)
            let rec = tb_NewPtr(8, false, true)
            wr32(rec, name)
            let reason = run68k([0x207C, UInt16(rec >> 16), UInt16(rec & 0xFFFF), 0xA9F3, 0xA9F4])
            #expect(Self.launched.count == 1 && Self.launched[0].hasSuffix("/Other App"))
            #expect(reason.hasPrefix("ExitToShell"))
        }

        /// A cdev gets the Control Panel's messages: macDev, initDev and
        /// activDev first, nulDev while it idles, and a click on its button
        /// is hitDev with the item.
        @Test func cdevReceivesTheMessages() {
            // 'mach' $0000FFFF: the cdev is asked (macDev); $FFFF0000: it runs
            // on every machine and isn't.
            for (mach, first) in [(cat(be16(0), be16(0xFFFF)), [8, 0, 5] as [UInt16]), (cat(be16(0xFFFF), be16(0)), [0, 5])] {
                bootMachine()
                let log = tb_NewPtr(256, false, true)
                // pascal long main(message, item, numItems, id, event, value, dialog)
                let main: [UInt16] = [
                    0x302F, 0x0016,                                    // MOVE.W 22(SP),D0   the message
                    0x207C, UInt16(log >> 16), UInt16(log & 0xFFFF),   // MOVEA.L #log,A0
                    0x3210,                                            // MOVE.W (A0),D1     the count
                    0x43E8, 0x0002,                                    // LEA 2(A0),A1
                    0xD2C1, 0xD2C1,                                    // ADDA.W D1,A1 twice
                    0x3280,                                            // MOVE.W D0,(A1)
                    0x5250,                                            // ADDQ.W #1,(A0)
                    0x2F6F, 0x0008, 0x0018,                            // MOVE.L 8(SP),24(SP) the value is the result
                    0x225F, 0xDEFC, 0x0014, 0x4ED1,                    // MOVEA.L (SP)+,A1; ADDA #20,SP; JMP (A1)
                ]
                // DITL: one button "OK" at 10,10,30,80
                let ditl = cat(be16(0), be32(0), be16(10), be16(10), be16(30), be16(80), [4, 2], Array("OK".utf8))
                let path = writeResourceFile([
                    TestResource(type: "cdev", id: -4064, data: code68k(main)),
                    TestResource(type: "DITL", id: -4064, data: ditl),
                    TestResource(type: "mach", id: -4064, data: mach),
                ], name: "Test cdev", in: tempDir())
                var err = [CChar](repeating: 0, count: 256)
                #expect(machine_launch(path, &err, err.count))
                machine_set_instruction_limit(g_cpu!.pointee.icount + 300_000) // the host loop idles to it
                _ = machine_run(400_000)
                machine_set_instruction_limit(0)
                let n = Int(rd16(log))
                let seen = (0..<n).map { rd16(log + 2 + UInt32($0 * 2)) }
                #expect(Array(seen.prefix(first.count)) == first) // macDev when asked, initDev, activDev
                #expect(seen.dropFirst(2).contains(3))  // nulDev
            }
        }

        /// A click in the cdev's item is hitDev with that item, and numItems
        /// is the Control Panel's own items before the cdev's: none, since
        /// the dialog holds the cdev's alone (System 6.0.8's Sound cdev finds
        /// its lists' rectangles at numItems + n, and a click in the window's
        /// content is not its close box).
        @Test func cdevHitsItsItems() {
            bootMachine()
            let log = tb_NewPtr(512, false, true)
            let main: [UInt16] = [
                0x0C6F, 0x0003, 0x0016,                            // CMPI.W #3,22(SP): nulDev, not logged
                0x672C,                                            // BEQ.S to the return
                0x207C, UInt16(log >> 16), UInt16(log & 0xFFFF),   // MOVEA.L #log,A0
                0x3210,                                            // MOVE.W (A0),D1     the count
                0x43E8, 0x0002,                                    // LEA 2(A0),A1
                0xD2C1, 0xD2C1, 0xD2C1, 0xD2C1, 0xD2C1, 0xD2C1,    // ADDA.W D1,A1 six times: 6 bytes an entry
                0x32EF, 0x0016,                                    // MOVE.W 22(SP),(A1)+ the message
                0x32EF, 0x0014,                                    // MOVE.W 20(SP),(A1)+ the item
                0x32EF, 0x0012,                                    // MOVE.W 18(SP),(A1)+ numItems
                0x0C41, 0x0050,                                    // CMPI.W #80,D1
                0x6702,                                            // BEQ.S +2: the log full
                0x5250,                                            // ADDQ.W #1,(A0)
                0x2F6F, 0x0008, 0x0018,                            // MOVE.L 8(SP),24(SP)
                0x225F, 0xDEFC, 0x0014, 0x4ED1,                    // MOVEA.L (SP)+,A1; ADDA #20,SP; JMP (A1)
            ]
            let ditl = cat(be16(0), be32(0), be16(10), be16(10), be16(30), be16(80), [4, 2], Array("OK".utf8))
            let path = writeResourceFile([
                TestResource(type: "cdev", id: -4064, data: code68k(main)),
                TestResource(type: "DITL", id: -4064, data: ditl),
                TestResource(type: "mach", id: -4064, data: cat(be16(0xFFFF), be16(0))),
            ], name: "Hit cdev", in: tempDir())
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(path, &err, err.count))
            // The window at (40, 60), its items 8 in from its corner: a
            // click in the button's middle, waiting for the cdev to start.
            let t = g_cpu!.pointee.icount
            machine_script_add(t + 200_000, 1, 40 + 8 + 35, 60 + 8 + 10, 1)
            machine_script_add(t + 250_000, 1, 40 + 8 + 35, 60 + 8 + 10, 0)
            defer { machine_script_clear() }
            machine_set_instruction_limit(t + 1_000_000)
            _ = machine_run(2_000_000)
            machine_set_instruction_limit(0)
            let n = Int(rd16(log))
            let calls = (0..<n).map { i in (0..<3).map { Int16(bitPattern: rd16(log + 2 + UInt32(i * 6 + $0 * 2))) } }
            #expect(calls.allSatisfy { $0[2] == 0 })            // numItems
            #expect(calls.contains { $0[0] == 1 && $0[1] == 1 }) // hitDev, item 1
            #expect(!String(cString: machine_halt_reason()).contains("ExitToShell")) // not closed
        }

        /// A 'mach' whose masks the machine doesn't meet: the cdev isn't run.
        @Test func cdevForAnotherMachineIsNot() {
            withMachine("plus") {
                bootMachine()
                // softMask $3FFF: ROM85's bit 14 must be clear (Color QuickDraw), which a Plus's isn't
                let path = writeResourceFile([
                    TestResource(type: "cdev", id: -4064, data: code68k([0x4E75])),
                    TestResource(type: "DITL", id: -4064, data: cat(be16(0), be32(0), be16(10), be16(10), be16(30), be16(80), [4, 2], Array("OK".utf8))),
                    TestResource(type: "mach", id: -4064, data: cat(be16(0x3FFF), be16(0))),
                ], name: "Color cdev", in: tempDir())
                var err = [CChar](repeating: 0, count: 256)
                #expect(machine_launch(path, &err, err.count))
                machine_set_instruction_limit(g_cpu!.pointee.icount + 300_000)
                _ = machine_run(400_000)
                machine_set_instruction_limit(0)
                #expect(String(cString: machine_halt_reason()).contains("does not run on this Macintosh"))
            }
        }
    }
}

extension BlueBox {
    /// A key disk: a floppy image the program's own copy protection reads
    /// through the Sony driver.
    @Suite struct KeyDisk {
        init() { sony_reset() }

        /// 400K of sectors, each filled with its own number, in a file.
        func sectorImage(sectors: Int = 800, name: String = "key.img") -> String {
            var d = [UInt8]()
            for s in 0..<sectors { d += [UInt8](repeating: UInt8(s & 0xFF), count: 512) }
            let url = tempDir().appendingPathComponent(name)
            try! Data(d).write(to: url)
            return url.path
        }

        func readBlocks(drive: Int16, offset: UInt32, count: UInt32, into buf: UInt32) -> Int16 {
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -5))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), UInt16(bitPattern: drive))
            wr32(pb + UInt32(IOParam_ioBuffer_off), buf)
            wr32(pb + UInt32(IOParam_ioReqCount_off), count)
            wr16(pb + UInt32(IOParam_ioPosMode_off), 1) // fsFromStart
            wr32(pb + UInt32(IOParam_ioPosOffset_off), offset)
            return tb_PBRead(pb, false)
        }

        @Test func sectorsReadThroughTheSonyDriver() {
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_set_floppy(sectorImage(), &err, err.count))
            launchTestApp()
            defer { sony_reset() }
            let buf = tb_NewPtr(2048, false, true)
            #expect(readBlocks(drive: 1, offset: 5 * 512, count: 1024, into: buf) == 0)
            #expect(rd8(buf) == 5 && rd8(buf + 511) == 5 && rd8(buf + 512) == 6 && rd8(buf + 1023) == 6)
            // drive 1 is the floppy drive's element, first in the queue, with the disk in place
            let e = rd32(UInt32(LM_DrvQHdr) + 2)
            #expect(rd16(e + UInt32(DrvQEl_dQDrive_off)) == 1 && rd16(e + UInt32(DrvQEl_dQRefNum_off)) == 0xFFFB)
            #expect(rd8(e - 3) == 1 && rd8(e - 2) == 1)
            #expect(rd16(e + UInt32(DrvQEl_dQDrvSz_off)) == 800)
            #expect(readBlocks(drive: 1, offset: 799 * 512, count: 512, into: buf) == 0 && rd8(buf) == UInt8(799 & 0xFF))
            // past the end, and not whole sectors: paramErr
            #expect(readBlocks(drive: 1, offset: 800 * 512, count: 512, into: buf) == -50)
            #expect(readBlocks(drive: 1, offset: 100, count: 512, into: buf) == -50)
        }

        @Test func noDiskMeansTheDriveIsOffline() {
            launchTestApp()
            let buf = tb_NewPtr(512, false, true)
            #expect(readBlocks(drive: 1, offset: 0, count: 512, into: buf) == -65)
        }

        /// Without a disk the internal floppy drive is still there, as on
        /// a Mac: drive 1 in the queue, a SuperDrive with nothing in it, and
        /// no volume on it.  The startup disk's volume is on drive 5.
        @Test func theFloppyDriveIsThereEmpty() {
            launchTestApp()
            let e = rd32(UInt32(LM_DrvQHdr) + 2)
            #expect(rd16(e + UInt32(DrvQEl_dQDrive_off)) == 1 && rd16(e + UInt32(DrvQEl_dQRefNum_off)) == 0xFFFB)
            #expect(rd8(e - 3) == 0 && rd8(e - 2) == 1) // no disk in place; installed
            // its status: installed, empty, two-sided
            let pb = tb_NewPtr(Int32(CntrlParam_SIZEOF) + 22, false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -5))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), 1)
            wr16(pb + UInt32(CntrlParam_csCode_off), 8)
            #expect(tb_PBStatus(pb, false) == 0)
            let st = pb + UInt32(CntrlParam_csParam_off)
            #expect(rd8(st + UInt32(DrvSts_diskInPlace_off)) == 0 && rd8(st + UInt32(DrvSts_installed_off)) == 1)
            #expect(rd8(st + UInt32(DrvSts_sides_off)) == 0xFF && rd16(st + UInt32(DrvSts_dQDrive_off)) == 1)
            // a SuperDrive; its icon; nothing to eject or verify
            wr16(pb + UInt32(CntrlParam_csCode_off), 23)
            #expect(tb_PBControl(pb, false) == 0 && rd32(st) == 4)
            wr16(pb + UInt32(CntrlParam_csCode_off), 21)
            #expect(tb_PBControl(pb, false) == 0 && rd32(st) != 0)
            #expect(rd8(rd32(st) + 256) > 0 && rd8(rd32(st) + 256) < 64) // the where string after it
            wr16(pb + UInt32(CntrlParam_csCode_off), 7)
            #expect(tb_PBControl(pb, false) == -65)
            wr16(pb + UInt32(CntrlParam_csCode_off), 5)
            #expect(tb_PBControl(pb, false) == -65)
            // no drive 2
            wr16(pb + UInt32(IOParam_ioVRefNum_off), 2)
            wr16(pb + UInt32(CntrlParam_csCode_off), 23)
            #expect(tb_PBControl(pb, false) == -56)
            // GetVInfo by drive number: none on drive 1, the startup disk on 5
            let vp = tb_NewPtr(Int32(HVolumeParam_SIZEOF), false, true)
            wr16(vp + UInt32(IOParam_ioVRefNum_off), 1)
            #expect(tb_PBGetVInfo(vp, false) == -35)
            wr16(vp + UInt32(IOParam_ioVRefNum_off), 5)
            #expect(tb_PBHGetVInfo(vp, false) == 0 && rd16(vp + UInt32(HVolumeParam_ioVDrvInfo_off)) == 5)
            #expect(tb_DiskEject(1) == -65)
        }

        /// A Disk Copy 4.2 image has the tag bytes the protection looks at.
        @Test func tagBytesGoToTheTagBuffer() {
            var d = [UInt8](repeating: 0, count: 84)
            d[0] = 4; d.replaceSubrange(1..<5, with: Array("Test".utf8))
            d.replaceSubrange(64..<68, with: be32(409600)) // data size
            d.replaceSubrange(68..<72, with: be32(800 * 12)) // tag size
            d[80] = 0; d[81] = 2; d[82] = 1; d[83] = 0
            for s in 0..<800 { d += [UInt8](repeating: UInt8(s & 0xFF), count: 512) }
            for s in 0..<800 { d += (0..<12).map { UInt8((s + $0) & 0xFF) } }
            let url = tempDir().appendingPathComponent("key.dc42")
            try! Data(d).write(to: url)
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_set_floppy(url.path, &err, err.count))
            launchTestApp()
            defer { sony_reset() }
            #expect(sony_disk_size() == 409600)
            let tags = tb_NewPtr(16, false, true)
            let pb = tb_NewPtr(Int32(CntrlParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -5))
            wr16(pb + UInt32(IOParam_ioVRefNum_off), 1)
            wr16(pb + UInt32(CntrlParam_csCode_off), 8) // SetTagBuffer
            wr32(pb + UInt32(CntrlParam_csParam_off), tags)
            #expect(tb_PBControl(pb, false) == 0)
            let buf = tb_NewPtr(1536, false, true)
            #expect(readBlocks(drive: 1, offset: 7 * 512, count: 512, into: buf) == 0)
            #expect((0..<12).map { rd8(tags + UInt32($0)) } == (0..<12).map { UInt8(7 + $0) })
            // and in low memory at TagData+2 (BufTgFNum, $2FC), where
            // Alternate Reality checks its key disk's sector 19
            #expect((0..<12).map { rd8(UInt32(LM_BufTgFNum) + UInt32($0)) } == (0..<12).map { UInt8(7 + $0) })
            // a read of several sectors: their tags one after another in
            // the buffer, the last one's in low memory
            let many = tb_NewPtr(36, false, true)
            wr32(pb + UInt32(CntrlParam_csParam_off), many)
            #expect(tb_PBControl(pb, false) == 0)
            #expect(readBlocks(drive: 1, offset: 20 * 512, count: 1536, into: buf) == 0)
            let got: [UInt8] = (0..<36).map { (k: Int) -> UInt8 in rd8(many + UInt32(k)) }
            let want: [UInt8] = (0..<36).map { (k: Int) -> UInt8 in UInt8((20 + k / 12 + k % 12) & 0xFF) }
            #expect(got == want)
            #expect(rd8(UInt32(LM_BufTgFNum)) == 22)
            // with no buffer, low memory alone
            wr32(pb + UInt32(CntrlParam_csParam_off), 0)
            #expect(tb_PBControl(pb, false) == 0)
            #expect(readBlocks(drive: 1, offset: 19 * 512, count: 512, into: buf) == 0)
            #expect(rd8(UInt32(LM_BufTgFNum)) == 19 && rd8(many) == 20)
            // the drive's status: a disk in place, installed, two sides
            wr16(pb + UInt32(CntrlParam_csCode_off), 8)
            #expect(tb_PBStatus(pb, false) == 0)
            let st = pb + UInt32(CntrlParam_csParam_off)
            #expect(rd8(st + UInt32(DrvSts_diskInPlace_off)) == 1 && rd8(st + UInt32(DrvSts_installed_off)) == 1)
            // ejected: offline
            wr16(pb + UInt32(CntrlParam_csCode_off), 7)
            #expect(tb_PBControl(pb, false) == 0)
            #expect(readBlocks(drive: 1, offset: 0, count: 512, into: buf) == -65)
        }
    }
}

extension BlueBox {
    /// The pre-Sound Manager Sound Driver and System 6's SysEnvirons.
    @Suite struct SystemSixInterfaces {
        nonisolated(unsafe) static var chunks: [(frames: Int32, rate: Double, volume: Float, pcm: [Int16])] = []

        func capture() {
            Self.chunks = []
            machine_set_sound_handler({ _, pcm, frames, _, rate, volume, _ in
                if let pcm { SystemSixInterfaces.chunks.append((frames, rate, volume, Array(UnsafeBufferPointer(start: pcm, count: Int(frames))))) }
            }, nil)
        }

        func write(_ rec: UInt32, length: UInt32, async: Bool = true) -> (pb: UInt32, err: Int16) {
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            wr32(pb + UInt32(IOParam_ioBuffer_off), rec)
            wr32(pb + UInt32(IOParam_ioReqCount_off), length)
            return (pb, tb_PBWrite(pb, async))
        }

        func crossings(_ pcm: [Int16]) -> Int {
            var n = 0
            for i in 1..<pcm.count where (pcm[i] > 0) != (pcm[i - 1] > 0) { n += 1 }
            return n
        }

        /// The square-wave synthesizer: count 1000 is 783.36 Hz for 6 ticks.
        @Test func squareWaveSynthesizer() {
            launchTestApp()
            capture()
            defer { machine_set_sound_handler(nil, nil) }
            let rec = tb_NewPtr(2 + 6 * 2, false, true)
            wr16(rec, 0xFFFF) // swMode
            wr16(rec + 2, 1000); wr16(rec + 4, 255); wr16(rec + 6, 6)
            wr16(rec + 8, 0) // count 0 ends the list
            let (pb, err) = write(rec, length: 14)
            #expect(err == 1) // in progress
            #expect(rd8(UInt32(LM_SoundActive)) != 0 && rd32(UInt32(LM_SoundPtr)) == rec)
            #expect(Self.chunks.count == 1)
            let c = Self.chunks[0]
            #expect(abs(c.rate - 22254.5454) < 1 && c.frames == Int32(6.0 / 60.0 * 22254.5454))
            let hz = Double(crossings(c.pcm)) / 2 / (Double(c.frames) / c.rate)
            #expect(abs(hz - 783.36) < 25)
            machine_skip_time(1_000_000_000)
            sound_pump()
            time_pump()
            #expect(rd8(UInt32(LM_SoundActive)) == 0 && rd32(UInt32(LM_SoundPtr)) == 0)
            #expect(Int16(bitPattern: rd16(pb + UInt32(IOParam_ioResult_off))) == 0)
        }

        /// SdVolume (SetSoundVol) is the speaker's level: 0 is silence.
        @Test func soundVolumeScalesTheSynthesizers() {
            launchTestApp()
            capture()
            defer { machine_set_sound_handler(nil, nil); wr8(UInt32(LM_SdVolume), 7) }
            let rec = tb_NewPtr(2 + 6 * 2, false, true)
            wr16(rec, 0xFFFF); wr16(rec + 2, 1000); wr16(rec + 4, 255); wr16(rec + 6, 6); wr16(rec + 8, 0)
            wr8(UInt32(LM_SdVolume), 7)
            _ = write(rec, length: 14)
            let loud = Self.chunks.last!.volume
            machine_skip_time(1_000_000_000); sound_pump(); time_pump()
            wr8(UInt32(LM_SdVolume), 3)
            _ = write(rec, length: 14)
            let soft = Self.chunks.last!.volume
            machine_skip_time(1_000_000_000); sound_pump(); time_pump()
            wr8(UInt32(LM_SdVolume), 0)
            _ = write(rec, length: 14)
            let off = Self.chunks.last!.volume
            #expect(loud > 0 && abs(soft - loud * 3 / 7) < 0.01 && off == 0)
        }

        /// The four-tone synthesizer runs its voices through their wave tables
        /// and counts the duration down in the record the program can change.
        @Test func fourToneSynthesizer() {
            launchTestApp()
            capture()
            defer { machine_set_sound_handler(nil, nil) }
            let wave = tb_NewPtr(256, false, true)
            for i in 0..<256 { wr8(wave + UInt32(i), i < 128 ? 255 : 0) } // a square wave in the table
            let ft = tb_NewPtr(50, false, true)
            wr16(ft, 3)                                 // 3 ticks
            wr32(ft + 2, 0x0004_0000)                   // voice 1: four table entries a sample
            wr32(ft + 34, wave)
            let rec = tb_NewPtr(6, false, true)
            wr16(rec, 1)                                // ftMode
            wr32(rec + 2, ft)
            _ = write(rec, length: 6)
            machine_skip_time(300_000_000)
            sound_pump()
            #expect(Self.chunks.count >= 2)
            #expect(Self.chunks.allSatisfy { $0.frames == Int32(22254.5454 / 60.0) })
            #expect(Self.chunks.contains { crossings($0.pcm) > 10 })
            #expect(rd32(ft + 6) != 0)                  // the phase moved
            #expect(Int16(bitPattern: rd16(ft)) <= 0)   // the duration ran out
            machine_skip_time(1_000_000_000); sound_pump(); time_pump()
        }

        /// StopSound is KillIO on the driver: the write ends with abortErr.
        @Test func killStopsTheSound() {
            launchTestApp()
            capture()
            defer { machine_set_sound_handler(nil, nil) }
            let rec = tb_NewPtr(14, false, true)
            wr16(rec, 0xFFFF); wr16(rec + 2, 1000); wr16(rec + 4, 255); wr16(rec + 6, 600); wr16(rec + 8, 0)
            let (pb, _) = write(rec, length: 14)
            let kill = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            wr16(kill + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -4))
            #expect(tb_PBKillIO(kill, false) == 0)
            #expect(Int16(bitPattern: rd16(pb + UInt32(IOParam_ioResult_off))) == -27)
            #expect(rd8(UInt32(LM_SoundActive)) == 0)
        }

        func sysEnv(_ vers: Int16) -> (err: Int16, rec: UInt32) {
            let rec = tb_NewPtr(16, false, true)
            gmemset(rec, 0x55, 16)
            return (tb_SysEnvirons(vers, rec), rec)
        }

        /// Each version of SysEnvirons fills the whole record (version 1 has
        /// the AppleTalk driver and the System Folder's volume too, which
        /// Anthem opens its files on); anything above 2 is answered as 2
        /// with envVersTooBig, below 1 envBadVers.
        @Test func sysEnvironsVersions() {
            launchTestApp()
            let v1 = sysEnv(1)
            #expect(v1.err == 0 && rd16(v1.rec) == 1)
            #expect(rd16(v1.rec + 12) == 0 && rd16(v1.rec + 14) != 0x5555)
            #expect(Int16(bitPattern: rd16(v1.rec + 14)) == fm_system_vref())
            let v2 = sysEnv(2)
            #expect(v2.err == 0 && rd16(v2.rec) == 2 && rd16(v2.rec + 12) == 0 && rd16(v2.rec + 14) != 0x5555)
            let v3 = sysEnv(3)
            #expect(v3.err == -5502 && rd16(v3.rec) == 2)
            #expect(sysEnv(0).err == -5501 && sysEnv(-1).err == -5501)
        }

        /// SysEnvirons as a Mac Plus answered it, and a Mac II.
        @Test func sysEnvironsOnTheMachinesPresented() {
            withMachine("plus") {
                launchTestApp()
                let (err, r) = sysEnv(2)
                #expect(err == 0)
                #expect(rd16(r + 2) == 2)                // machineType: envMacPlus
                #expect(rd16(r + 4) == 0x0608)           // System 6.0.8
                #expect(rd16(r + 6) == 1)                // env68000
                #expect(rd8(r + 8) == 0 && rd8(r + 9) == 0) // no FPU, no Color QuickDraw
                #expect(rd16(r + 10) == 3)               // envMacPlusKbd
            }
            withMachine("macii") {
                launchTestApp()
                let (_, r) = sysEnv(2)
                #expect(rd16(r + 2) == 4 && rd16(r + 6) == 3 && rd8(r + 8) != 0 && rd8(r + 9) != 0) // envMacII, 68020, FPU, Color QD
            }
            withMachine("se") {
                launchTestApp()
                #expect(rd16(UInt32(LM_ROM85)) == 0x7FFF && rd16(UInt32(LM_SCSIFlags)) == 0xC400)
                #expect(rd16(g_rom_base + 8) == 0x0276)
            }
        }

        /// Trap numbers the old way: below $50 and $54, $57 are OS traps,
        /// the rest Toolbox ones; a whole trap word names its own table.
        @Test func oldTrapAddressSemantics() {
            launchTestApp()
            let a: UInt32 = 0xF000_1234, b: UInt32 = 0xF000_5678
            let os = tb_GetTrapAddress(0x1E, false, false), tool = tb_GetTrapAddress(0x6E, false, false)
            tb_SetTrapAddress(a, 0x1E, false, false)        // old: an OS trap by its number
            tb_SetTrapAddress(b, 0x6E, false, false)        // old: a Toolbox one
            #expect(tb_GetTrapAddress(0xA01E, false, false) == a) // as a whole trap word, the same slot
            #expect(tb_GetTrapAddress(0xA86E, false, false) == b)
            #expect(tb_GetTrapAddress(0x1E, true, false) == a)    // new: OS table
            #expect(tb_GetTrapAddress(0x6E, true, true) == b)     // new: Toolbox table
            #expect(tb_GetTrapAddress(0x6E, true, false) != b)    // the new way keeps the tables apart
            tb_SetTrapAddress(os, 0x1E, false, false)
            tb_SetTrapAddress(tool, 0x6E, false, false)
            // $54 and $57 are OS traps though above $4F
            tb_SetTrapAddress(a, 0x54, false, false)
            #expect(tb_GetTrapAddress(0x54, true, false) == a)
            #expect(tb_GetTrapAddress(0xA054, false, false) == a)
        }
    }
}
