import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    /// A program waiting by spinning lets the host sleep (idle.c): on the
    /// wall clock, a loop of polls doing nothing, or a loop of its own
    /// reading Ticks, finds the emulator thread asleep most of the time; a
    /// loop that counts, draws or calls the Toolbox for work never does.
    @Suite struct IdleSleep {
        /// Launch a one-segment application whose code is `body` (words),
        /// on the wall clock; run it for `seconds` (onMachineThread), and on
        /// (up to five seconds more) until it has let the host sleep `want`
        /// times; the sleeps it let the host take, the time they took and
        /// the time they were asked to take, and the time the thread ran
        /// (its CPU clock's: the host may keep it waiting for a core).
        /// With `host`, a host is attached (a window, not --realtime): the
        /// instructions don't move on while the thread sleeps.  `chunk` is
        /// how many instructions each machine_run call is given.  Frame
        /// pacing (pace.c, FramePace's tests), which also lets the host
        /// sleep while a loop draws on the screen, is off: these find
        /// idle.c's waits alone.  With nothing to serve the host sleeps to
        /// the next tick, some 18 times in 0.3 s.
        func run(_ body: [Int], seconds: Double = 0.3, depth: Int32 = 1, host: Bool = false, chunk: UInt64 = 200,
                 sleeps want: UInt64 = 0, setup: () -> Void = {}) throws
            -> (sleeps: UInt64, slept: Double, halted: Bool, wall: Double, cpu: Double, asked: Double) {
            machine_set_screen_depth(depth)
            defer { machine_set_screen_depth(1) }
            bootMachine()
            let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0)) // entry 0: seg 1, offset 0
            let code0 = cat(be32(48), be32(256), be32(8), be32(32), jt)
            let code1 = cat(be16(0), be16(1), body.flatMap { be16($0) })
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Spinner").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))
            #expect(machine_launch(path, &err, err.count))
            machine_set_realtime(true)
            defer { machine_set_realtime(false) }
            machine_set_frame_pacing(false)
            defer { machine_set_frame_pacing(true) }
            if host { machine_attach_host(true) }
            defer { if host { machine_attach_host(false) } }
            setup()
            var ns0: UInt64 = 0, ns1: UInt64 = 0
            let sleeps0 = machine_idle_sleeps(&ns0), asked0 = machine_idle_asked_ns()
            let (halted, wall, cpu) = onMachineThread { () -> (Bool, Double, Double) in
                let start = Date(), cpu0 = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID)
                var halted = false
                while true {
                    let t = Date().timeIntervalSince(start)
                    if t >= seconds && (machine_idle_sleeps(nil) - sleeps0 >= want || t >= seconds + 5) { break }
                    if machine_run(chunk) == RUN_HALTED {
                        halted = true
                        break
                    }
                }
                return (halted, Date().timeIntervalSince(start),
                        Double(clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - cpu0) / 1e9)
            }
            let sleeps = machine_idle_sleeps(&ns1) - sleeps0
            return (sleeps, Double(ns1 - ns0) / 1e9, halted, wall, cpu, Double(machine_idle_asked_ns() - asked0) / 1e9)
        }

        /// BRA.S back to the loop's first word, from after `words` words.
        func back(_ words: Int) -> Int { 0x6000 | ((-(words * 2 + 2)) & 0xFF) }

        // The pieces of the loops.
        let tickCount = [0x42A7, 0xA975, 0x201F]               // CLR.L -(SP); _TickCount; MOVE.L (SP)+,D0
        let button = [0x4267, 0xA974, 0x321F]                  // CLR.W -(SP); _Button; MOVE.W (SP)+,D1
        let eventAvail = [0x4267, 0x3F3C, 0xFFFF, 0x486D, 0xFFE0, 0xA971, 0x301F] // EventAvail(everyEvent, -32(A5))
        let eventAvailLow = [0x4267, 0x3F3C, 0xFFFF, 0x486D, 0xFF00, 0xA971, 0x301F] // EventAvail(everyEvent, -256(A5))

        @Test func aLoopOfPollsLetsTheHostSleep() throws {
            let loop = tickCount + button + eventAvail
            let r = try run(loop + [back(loop.count)], sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
            #expect(r.slept > r.cpu, "asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
        }

        /// A --realtime run's Delay waits on the wall clock, as a window's
        /// does: skipping the clock ahead instead left it ahead of the
        /// host's (Glypha 3.0's idle loop saw some 60 ticks a millisecond).
        @Test func aRealtimeDelayTakesItsTime() {
            launchTestApp()
            machine_set_realtime(true)
            defer { machine_set_realtime(false) }
            let t0 = machine_time_ns(), start = Date()
            var ticks: UInt32 = 0
            tb_Delay(6, &ticks)
            let wall = Date().timeIntervalSince(start), ran = Double(machine_time_ns() - t0) / 1e9
            #expect(wall >= 0.08, "Delay(6) took \(wall) s")
            #expect(ran <= wall + 0.02, "the clock moved \(ran) s in \(wall) s")
        }

        @Test func notWithTheSleepTurnedOff() throws {
            machine_set_idle_sleep(false)
            defer { machine_set_idle_sleep(true) }
            let loop = tickCount + button
            let r = try run(loop + [back(loop.count)], seconds: 0.1)
            #expect(r.sleeps == 0)
        }

        /// A loop of its own reading Ticks in low memory: waiting 30 ticks
        /// takes half a second still, the host asleep for most of it.
        @Test func aLoopReadingTicksLetsTheHostSleepAndTicksGoOn() throws {
            let body = [0x2238, 0x016A,                 // MOVE.L Ticks,D1
                        0x0681, 0x0000, 0x001E,         // ADDI.L #30,D1
                        0xB2B8, 0x016A,                 // loop: CMP.L Ticks,D1
                        0x62FA,                         // BHI.S loop
                        0xA9F4]                         // _ExitToShell
            let r = try run(body, seconds: 3)
            #expect(r.halted)
            #expect(r.wall > 0.4 && r.wall < 1.5, "30 ticks took \(r.wall) s")
            #expect(r.sleeps > 10 && r.slept > r.cpu, "slept \(r.sleeps) times, asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
        }

        /// A count kept in a register: how often the loop goes round shows.
        @Test func aCountInARegisterIsWork() throws {
            let loop = [0x5287] + button                // ADDQ.L #1,D7
            #expect(try run(loop + [back(loop.count)]).sleeps == 0)
        }

        /// ... or in memory.
        @Test func aCountInMemoryIsWork() throws {
            let loop = [0x52AD, 0xFFF8] + button        // ADDQ.L #1,-8(A5)
            #expect(try run(loop + [back(loop.count)]).sleeps == 0)
        }

        /// ... or in memory, with no calls at all (a speed calibration).
        @Test func aCountInMemoryWithNoCallsIsWork() throws {
            let loop = [0x52AD, 0xFFF8]                 // ADDQ.L #1,-8(A5)
            #expect(try run(loop + [back(loop.count)]).sleeps == 0)
        }

        /// A Toolbox call that does something (here OffsetRect, moving a
        /// rect along) between polls.
        @Test func aCallThatDoesSomethingIsWork() throws {
            let offsetRect = [0x486D, 0xFFF0, 0x3F3C, 1, 0x4267, 0xA8A8] // OffsetRect(-16(A5), 1, 0)
            let loop = offsetRect + button
            #expect(try run(loop + [back(loop.count)]).sleeps == 0)
        }

        /// A call whose answer is written into the program's memory, the
        /// same answer each time (a rect set to the same place, a point
        /// converted to the port's coordinates): nothing new (Moon Egg and
        /// the puzzles of Iris Puzzle's kind, at their title screens).
        @Test func aRectSetTheSameAgainLetsTheHostSleep() throws {
            let setRect = [0x486D, 0xFFF0, 0x4267, 0x4267, 0x3F3C, 0x0010, 0x3F3C, 0x0010, 0xA8A7]
            let loop = setRect + button
            let r = try run(loop + [back(loop.count)], sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        @Test func aPointConvertedTheSameAgainLetsTheHostSleep() throws {
            let loop = [0x2B7C, 0x0010, 0x0020, 0xFFF0,       // MOVE.L #$00100020,-16(A5)
                        0x486D, 0xFFF0, 0xA871]               // GlobalToLocal(-16(A5))
                + button
            let r = try run(drawSetup + loop + [back(loop.count)], sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// The poll in a routine the loop calls from two depths of its
        /// stack (Dole15's): each place compared with itself.
        @Test func aPollCalledFromTwoDepthsLetsTheHostSleep() throws {
            let body = [0x6100, 12,                           // loop: BSR.W sub
                        0x2F00,                               // MOVE.L D0,-(SP)
                        0x6100, 6,                            // BSR.W sub
                        0x588F,                               // ADDQ.L #4,SP
                        back(6)]                              // BRA.S loop
                + button + [0x4E75]                           // sub: Button; RTS
            let r = try run(body, sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// GetKeys into -48(A5), then BitTst of its Caps Lock bit (57).
        let keys = [0x486D, 0xFFD0, 0xA976,                         // GetKeys(-48(A5))
                    0x4267, 0x486D, 0xFFD0, 0x2F3C, 0, 57, 0xA85D, 0x341F] // BitTst(-48(A5), 57)

        /// A pause waiting for Caps Lock (Apeiron's, PowerPC or 68k): the
        /// keyboard read and a bit of it tested, which only answers.
        @Test func testingAKeyBitLetsTheHostSleep() throws {
            let loop = keys + button
            let r = try run(loop + [back(loop.count)], sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// BitSet changes the program's memory, which the store watch can't
        /// see (the Toolbox's own writes): work.
        @Test func settingABitIsWork() throws {
            let bitSet = [0x486D, 0xFFC0, 0x2F3C, 0, 3, 0xA85E]     // BitSet(-64(A5), 3)
            let loop = bitSet + button
            #expect(try run(loop + [back(loop.count)]).sleeps == 0)
        }

        // Drawing (QuickDraw on the screen, through a port of the program's
        // own).  Below A5: specs at -256 and -248, rects at -232 and -224,
        // QuickDraw's globals from -206.

        /// InitGraf, OpenPort, the rects (10,10)-(50,50) and (10,60)-(50,100),
        /// the first painted.
        let drawSetup = [0x486D, 0xFFFC, 0xA86E,                 // InitGraf(@thePort)
                         0x706C, 0xA11E, 0x2F08, 0xA86F,         // OpenPort(NewPtr(108))
                         0x486D, 0xFF20, 0x3F3C, 10, 0x3F3C, 10, 0x3F3C, 50, 0x3F3C, 50, 0xA8A7,
                         0x486D, 0xFF18, 0x3F3C, 60, 0x3F3C, 10, 0x3F3C, 100, 0x3F3C, 50, 0xA8A7,
                         0x486D, 0xFF20, 0xA8A2]                 // PaintRect
        let paintRect = [0x486D, 0xFF20, 0xA8A2]
        let invertRect = [0x486D, 0xFF20, 0xA8A4]
        /// CopyBits(thePort^.portBits, thePort^.portBits, first, second, srcCopy, nil)
        let copyBits = [0x206D, 0xFFFC, 0x4868, 0x0002, 0x4868, 0x0002, 0x486D, 0xFF20, 0x486D, 0xFF18,
                        0x4267, 0x42A7, 0xA8EC]

        /// A pause screen drawn again and again, the same each time.
        @Test func drawingTheSameFrameAgainLetsTheHostSleep() throws {
            let loop = paintRect + button
            let r = try run(drawSetup + loop + [back(loop.count)], sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
            #expect(r.slept > r.cpu, "asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
        }

        @Test func copyingTheSameFrameAgainLetsTheHostSleep() throws {
            let loop = copyBits + eventAvailLow
            let r = try run(drawSetup + loop + [back(loop.count)], depth: 8, sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
            #expect(r.slept > r.cpu, "asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
        }

        /// Frames that differ: the rect moving along (its place kept in
        /// memory) ...
        @Test func aMovingRectIsWork() throws {
            let loop = [0x526D, 0xFF22, 0x526D, 0xFF26] + paintRect + button // ADDQ.W #1 to left and right
            #expect(try run(drawSetup + loop + [back(loop.count)]).sleeps == 0)
        }

        /// ... or drawn where the pen has got to, which only the port shows
        /// once the line has left the screen ...
        @Test func aLineGoingOnIsWork() throws {
            let loop = [0x3F3C, 1, 0x4267, 0xA892] + button // Line(1, 0)
            #expect(try run(drawSetup + loop + [back(loop.count)]).sleeps == 0)
        }

        /// ... or two frames in turn, as fast as it goes round (nothing but
        /// the pixels says so).
        @Test func twoFramesInTurnAreWork() throws {
            let loop = invertRect + button
            #expect(try run(drawSetup + loop + [back(loop.count)]).sleeps == 0)
        }

        /// A blinking frame timed by the clock: the same frame drawn over and
        /// over between the changes, the host asleep through it.
        @Test func aFrameBlinkingByTheClockLetsTheHostSleep() throws {
            // TickCount; BTST #3,D0; BEQ.S erase; PaintRect; BRA.S on; erase: EraseRect; on: Button
            let loop = tickCount + [0x0800, 3, 0x6708] + paintRect + [0x6006, 0x486D, 0xFF20, 0xA8A3] + button
            let r = try run(drawSetup + loop + [back(loop.count)], seconds: 0.5, sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
            #expect(r.slept > r.cpu, "asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
        }

        /// The program's own stores into the screen are pixels too: a frame
        /// it draws itself, the same each time, is nothing new; a count it
        /// keeps there is.
        @Test func theSameFrameStoredOnTheScreenLetsTheHostSleep() throws {
            let loop = [0x2078, 0x0824, 0x20BC, 0xFFFF, 0xFFFF, 0x217C, 0x00FF, 0x00FF, 0x0040] + button
            let r = try run(drawSetup + loop + [back(loop.count)], sleeps: 9) // MOVE.L ScrnBase,A0; two longs stored
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        @Test func aCountOnTheScreenIsWork() throws {
            let loop = [0x2078, 0x0824, 0x5290] + button // ADDQ.L #1,(A0)
            #expect(try run(drawSetup + loop + [back(loop.count)]).sleeps == 0)
        }

        /// The screen's colours set again: the same colours each time are
        /// nothing new, though the table's seed moves on, and two colours set
        /// in turn between two polls are a loop going round the same; a
        /// colour fading on is not.
        let specs = [0x2B7C, 0x0005, 0xFFFF, 0xFF00, 0x2B7C, 0x0000, 0x0000, 0xFF04,  // 5: red at -256
                     0x2B7C, 0x0005, 0x0000, 0xFF08, 0x2B7C, 0xFFFF, 0x0000, 0xFF0C]  // 5: green at -248
        func setEntries(_ at: Int) -> [Int] { [0x3F3C, 5, 0x4267, 0x486D, at, 0xAA3F] }

        @Test func theSameColoursSetAgainLetTheHostSleep() throws {
            let loop = setEntries(0xFF00) + button + setEntries(0xFF00) + button
            let r = try run(drawSetup + specs + loop + [back(loop.count)], depth: 8, sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        @Test func twoColoursInTurnLetTheHostSleep() throws {
            let loop = setEntries(0xFF00) + button + setEntries(0xFF08) + button
            let r = try run(drawSetup + specs + loop + [back(loop.count)], depth: 8, sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        @Test func aColourFadingIsWork() throws {
            let loop = [0x046D, 0x0100, 0xFF02] + setEntries(0xFF00) + button // SUBI.W #$100,-254(A5): less red
            #expect(try run(drawSetup + specs + loop + [back(loop.count)], depth: 8).sleeps == 0)
        }

        /// A program at work for a while (a count kept in memory, which the
        /// watch finds again and again and so looks less often), then
        /// waiting: the wait is still found.
        @Test func aWaitAfterWorkIsStillFound() throws {
            let body = [0x3B7C, 3000, 0xFF10] + button + [0x536D, 0xFF10, 0x66F4] // 3000 times: Button, SUBQ.W #1; then
                + button + [back(button.count)]                                      // Button for ever
            let r = try run(body, seconds: 0.5, sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// While the host sleeps through a poll loop, interrupt-time work
        /// goes on at the clock's pace: with a host attached a slice of
        /// polls can take seconds, and a VBL task (S.C.OUT's music, as
        /// "Perfect" waits for a key) ran only at its end.
        @Test func vblTasksGoOnWhileTheHostSleeps() throws {
            var out: UInt32 = 0, ticks0: UInt32 = 0
            let loop = button
            let r = try run(loop + [back(loop.count)], seconds: 0.01, host: true, chunk: 600) {
                out = tb_NewPtr(4, false, true)
                let words: [UInt16] = [0x52B9, UInt16(out >> 16), UInt16(out & 0xFFFF), // ADDQ.L #1,out
                                       0x317C, 1, UInt16(VBLTask_vblCount_off),         // MOVE.W #1,vblCount(A0)
                                       0x4E75]                                          // RTS
                let code = tb_NewPtr(Int32(words.count * 2), false, false)
                for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
                let v = tb_NewPtr(Int32(VBLTask_SIZEOF), false, true)
                wr16(v + 4, 1) // vType
                wr32(v + UInt32(VBLTask_vblAddr_off), code)
                wr16(v + UInt32(VBLTask_vblCount_off), 1)
                #expect(tb_VInstall(v) == 0)
                machine_advance_ticks()
                ticks0 = rd32(UInt32(LM_Ticks))
            }
            let ticks = rd32(UInt32(LM_Ticks)) - ticks0
            #expect(!r.halted)
            #expect(r.sleeps > 8 && ticks > 10, "slept \(r.sleeps) times, \(ticks) ticks")
            #expect(rd32(out) * 2 >= ticks, "the VBL task ran \(rd32(out)) times in \(ticks) ticks")
        }

        /// A handle made for a moment and disposed of at each turn (Director's
        /// projectors): the heap as it was, nothing new; one kept each turn is
        /// the heap growing, work.
        @Test func aHandleMadeAndDisposedOfLetsTheHostSleep() throws {
            let loop = [0x7010, 0xA122, 0xA023] + button // MOVEQ #16,D0; _NewHandle; _DisposeHandle
            let r = try run(loop + [back(loop.count)], sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        @Test func aHandleKeptEachTimeIsWork() throws {
            let loop = [0x7010, 0xA122, 0x91C8] + button  // MOVEQ #16,D0; _NewHandle; SUBA.L A0,A0
            #expect(try run(loop + [back(loop.count)]).sleeps == 0)
        }

        /// A loop working a while between its polls (MegaSeg's), the same
        /// each time: 30000 turns of a count kept in a register, put back
        /// before the poll.
        @Test func aLongIterationTheSameEachTimeLetsTheHostSleep() throws {
            let loop = [0x303C, 29999,                  // MOVE.W #29999,D0
                        0x51C8, 0xFFFE]                 // DBRA D0,*
                + button
            let r = try run(loop + [back(loop.count)], seconds: 0.5, sleeps: 11)
            #expect(r.sleeps > 10, "slept \(r.sleeps) times")
        }

        /// A --realtime run's WaitNextEvent sleeps on the wall clock, as a
        /// window's does, so that it uses the host as a window would.
        @Test func aRealtimeWaitNextEventSleepTakesItsTime() {
            launchTestApp()
            machine_set_realtime(true)
            defer { machine_set_realtime(false) }
            let evt = tb_NewPtr(16, false, true)
            let start = Date()
            _ = tb_WaitNextEvent(0, evt, 6, 0) // no events asked for: the sleep is the wait
            let wall = Date().timeIntervalSince(start)
            #expect(wall >= 0.08 && wall < 1, "WaitNextEvent's 6 ticks took \(wall) s")
        }

        /// Its windows unseen (machine_set_host_visibility), the machine uses
        /// a tenth of the host's time; the clock goes on all the same.  What
        /// it ran is measured against the same loop run seen, just before:
        /// the thread's CPU clock is no measure on a loaded host (in a
        /// virtual machine it counts the time the host took the core away),
        /// and slices short beside the throttle's sixtieth keep its
        /// overshoot (it looks at the end of a slice) small on a slow build.
        @Test func anUnseenMachineIsThrottledAndKeepsTime() throws {
            let loop = [0xD081, 0xE388, 0x5281]         // a computation, never idle
            var n0: UInt64 = 0
            let seen = try run(loop + [back(loop.count)], seconds: 0.3, host: true, chunk: 5000) {
                n0 = machine_instruction_count()
            }
            let seenRate = Double(machine_instruction_count() - n0) / seen.wall
            var ticks0: UInt32 = 0
            let r = try run(loop + [back(loop.count)], seconds: 0.6, host: true, chunk: 5000) {
                machine_set_host_visibility(2)
                machine_advance_ticks()
                ticks0 = rd32(UInt32(LM_Ticks))
                n0 = machine_instruction_count()
            }
            let rate = Double(machine_instruction_count() - n0) / r.wall
            machine_set_host_visibility(0)
            let ticks = rd32(UInt32(LM_Ticks)) - ticks0
            #expect(!seen.halted && !r.halted)
            #expect(rate < seenRate * 0.3, "unseen \(rate) instructions a second, seen \(seenRate); CPU \(r.cpu) s of \(r.wall)")
            #expect(Double(ticks) > r.wall * 60 * 0.8, "\(ticks) ticks in \(r.wall) s")
        }

        // Region math (Sparkle's wait: the gray region copied, unioned and
        // differenced each time round).  Two regions made first, their
        // handles at -64(A5) and -68(A5).
        let twoRegions = [0x42A7, 0xA8D8, 0x2B5F, 0xFFC0,      // CLR.L -(SP); _NewRgn; MOVE.L (SP)+,-64(A5)
                          0x42A7, 0xA8D8, 0x2B5F, 0xFFBC]      // ... -68(A5)
        /// SetRectRgn(first, 0, 0, 20, 10); UnionRgn(first, second, second);
        /// DiffRgn(second, first, second)
        let regionMath = [0x2F2D, 0xFFC0, 0x4267, 0x4267, 0x3F3C, 20, 0x3F3C, 10, 0xA8DE,
                          0x2F2D, 0xFFC0, 0x2F2D, 0xFFBC, 0x2F2D, 0xFFBC, 0xA8E5,
                          0x2F2D, 0xFFBC, 0x2F2D, 0xFFC0, 0x2F2D, 0xFFBC, 0xA8E6]

        /// The same regions worked out again each time: nothing new.
        @Test func regionMathTheSameEachTimeLetsTheHostSleep() throws {
            let loop = regionMath + button
            let r = try run(twoRegions + loop + [back(loop.count)], sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// A region moving along (OffsetRgn), or one kept each time, is not.
        @Test func aRegionMovingIsWork() throws {
            let loop = [0x2F2D, 0xFFBC, 0x3F3C, 1, 0x4267, 0xA8E0] + button // OffsetRgn(second, 1, 0)
            #expect(try run(twoRegions + loop + [back(loop.count)]).sleeps == 0)
        }

        @Test func aRegionKeptEachTimeIsWork() throws {
            let loop = [0x42A7, 0xA8D8, 0x588F] + button // CLR.L -(SP); _NewRgn; ADDQ.L #4,SP
            #expect(try run(loop + [back(loop.count)]).sleeps == 0)
        }

        @Test func aRegionMadeAndDisposedOfLetsTheHostSleep() throws {
            let loop = [0x42A7, 0xA8D8, 0xA8D9] + button // NewRgn; DisposeRgn
            let r = try run(loop + [back(loop.count)], sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// The resource file asked for and used again (Interiors'
        /// CurResFile and UseResFile round each call).
        @Test func theSameResourceFileUsedAgainLetsTheHostSleep() throws {
            let loop = [0x4267, 0xA994, 0xA998] + button // UseResFile(CurResFile())
            let r = try run(loop + [back(loop.count)], sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// The mouse read where it was, and nothing else: a poll (Interiors
        /// watches it for a move between its picks).
        @Test func aMouseThatStaysPutLetsTheHostSleep() throws {
            let loop = [0x486D, 0xFFF0, 0xA972]         // GetMouse(-16(A5))
            let r = try run(drawSetup + loop + [back(loop.count)], sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// A Time Manager task removed, put in and primed again each time
        /// round (Frankenstein's and Massive Projector's timing): nothing
        /// new.  Its routine (an RTS at -112(A5)) never runs.
        @Test func aTaskReprimedEachTimeLetsTheHostSleep() throws {
            let setup = [0x7016, 0xA31E, 0x2B48, 0xFFA0,           // MOVEQ #22,D0; _NewPtrClear; MOVE.L A0,-96(A5)
                         0x43ED, 0xFF90, 0x32BC, 0x4E75,           // LEA -112(A5),A1; MOVE.W #RTS,(A1)
                         0x2149, 0x0006]                           // MOVE.L A1,tmAddr(A0)
            let loop = [0x206D, 0xFFA0, 0xA059, 0xA058,            // MOVEA.L -96(A5),A0; _RmvTime; _InsTime
                        0x203C, 0, 1000, 0xA05A] + button          // MOVE.L #1000,D0; _PrimeTime
            let r = try run(setup + loop + [back(loop.count)], sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// A loop storing the same into more places than the saved state
        /// has room for (Interiors' wait stores to 96), in a block at
        /// -96(A5): still the same.
        let block = [0x203C, 0, 512, 0xA31E, 0x2B48, 0xFFA0]  // MOVE.L #512,D0; _NewPtrClear; MOVE.L A0,-96(A5)
        let manyStores = [0x206D, 0xFFA0,                     // MOVEA.L -96(A5),A0
                          0x323C, 95,                         // MOVE.W #95,D1
                          0x20C2,                             // MOVE.L D2,(A0)+
                          0x51C9, 0xFFFC]                     // DBRA D1,*-2

        @Test func manyStoresTheSameLetTheHostSleep() throws {
            let loop = manyStores + button
            let r = try run(block + loop + [back(loop.count)], sleeps: 9)
            #expect(r.sleeps > 8, "slept \(r.sleeps) times")
        }

        /// ... and a count kept beside them is still work.
        @Test func aCountBesideManyStoresIsWork() throws {
            let loop = manyStores + [0x52AD, 0xFFF8] + button // ADDQ.L #1,-8(A5)
            #expect(try run(block + loop + [back(loop.count)]).sleeps == 0)
        }

        /// A computation going round in a few registers, calling nothing.
        @Test func aComputationIsWork() throws {
            let loop = [0xD081, 0xE388, 0x5281]         // ADD.L D1,D0; LSL.L #1,D0; ADDQ.L #1,D1
            #expect(try run(loop + [back(loop.count)]).sleeps == 0)
        }

        /// An interpreter waiting goes round its script polling from the same
        /// place in many states, more than one place's worth, the time it
        /// read kept in a register (Frankenstein's Director projector): the
        /// states seen again, nothing new.
        @Test func aLoopGoingRoundInManyStatesLetsTheHostSleep() throws {
            let loop = [0x5247, 0x0247, 0x000F] + tickCount + [0x2C00] + button + eventAvail // ADDQ.W #1,D7; ANDI.W #15,D7; ...; MOVE.L D0,D6
            let r = try run(loop + [back(loop.count)], seconds: 0.5, sleeps: 9)
            #expect(!r.halted)
            #expect(r.sleeps > 8 && r.slept > r.cpu, "slept \(r.sleeps) times, asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
        }

        /// ... but two frames drawn in turn by a phase in a register are a
        /// game's animation.
        @Test func twoFramesInTurnByARegisterAreWork() throws {
            // BCHG #0,D7; BNE.S erase; PaintRect; BRA.S on; erase: EraseRect; on: Button
            let loop = [0x0847, 0] + [0x6608] + paintRect + [0x6006, 0x486D, 0xFF20, 0xA8A3] + button
            #expect(try run(drawSetup + loop + [back(loop.count)]).sleeps == 0)
        }

        /// A script of queries running long between two polls (Frankenstein's
        /// runs 33000 instructions and 156 calls): still a wait.
        @Test func aLongStretchOfQueriesBetweenPollsLetsTheHostSleep() throws {
            let queries = [0x323C, 5999,                       // MOVE.W #5999,D1
                           0x42A7, 0xA924, 0x588F,             // CLR.L -(SP); _FrontWindow; ADDQ.L #4,SP
                           0x51C9, 0xFFF8]                     // DBRA D1,*-6
            let loop = queries + button
            let r = try run(loop + [back(loop.count)], seconds: 0.5, sleeps: 9)
            #expect(r.sleeps > 8 && r.slept > r.cpu, "slept \(r.sleeps) times, asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
        }

        /// A place the loop sets one way and puts back as it was before the
        /// next poll, only some ways round: nothing new.
        @Test func aPlacePutBackAsItWasLetsTheHostSleep() throws {
            // TickCount; BTST #0,D0; BEQ.S on; MOVE.W #1,-8(A5); CLR.W -8(A5); on: Button
            let loop = tickCount + [0x0800, 0, 0x670A, 0x3B7C, 1, 0xFFF8, 0x426D, 0xFFF8] + button
            let r = try run(loop + [back(loop.count)], seconds: 0.5, sleeps: 9)
            #expect(r.sleeps > 8 && r.slept > r.cpu, "slept \(r.sleeps) times, asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
        }

        /// With nothing at interrupt time to keep up with, the host sleeps
        /// to the next tick, not 4 ms at a time (MediaPresenter woke 250
        /// times a second at its main screen).
        @Test func aWaitWithNothingToServeSleepsToTheTick() throws {
            let loop = tickCount + button
            let r = try run(loop + [back(loop.count)], seconds: 0.5, sleeps: 9)
            #expect(r.sleeps > 8 && r.slept > r.cpu, "slept \(r.sleeps) times, asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
            #expect(r.slept / Double(max(r.sleeps, 1)) > 0.008, "slept \(r.sleeps) times, \(r.slept) s")
        }

        nonisolated(unsafe) static var played = 0

        /// A double buffer playing while the program waits: the host wakes
        /// every few ms to keep it filled, and the sound plays on with no gap
        /// (as much played as the time passed, its doubleBack refilling each
        /// buffer as it comes back).
        @Test func soundPlayingWhileTheProgramWaitsKeepsUp() throws {
            Self.played = 0
            machine_set_sound_handler({ _, pcm, frames, _, _, _, _ in
                if pcm != nil { IdleSleep.played += Int(frames) }
            }, nil)
            defer { machine_set_sound_handler(nil, nil) }
            var chan: UInt32 = 0, refills: UInt32 = 0
            let loop = tickCount + button
            let r = try run(loop + [back(loop.count)], seconds: 0.6, sleeps: 21) {
                let chanp = tb_NewPtr(4, false, true)
                #expect(tb_SndNewChannel(chanp, 5, 0, 0) == 0)
                chan = rd32(chanp)
                refills = tb_NewPtr(4, false, true)
                // PROCEDURE doubleBack(chan, buffer): the buffer ready again, counted.
                let back: [UInt16] = [0x205F, 0x225F, 0x588F,                // MOVEA.L (SP)+,A0; MOVEA.L (SP)+,A1; ADDQ.L #4,SP
                                      0x00A9, 0, 1, 4,                       // ORI.L #dbBufferReady,dbFlags(A1)
                                      0x52B9, UInt16(refills >> 16), UInt16(refills & 0xFFFF), // ADDQ.L #1,refills
                                      0x4ED0]                                // JMP (A0)
                let code = tb_NewPtr(Int32(back.count * 2), false, false)
                for (i, w) in back.enumerated() { wr16(code + UInt32(i * 2), w) }
                let header = tb_NewPtr(24, false, true)
                wr16(header, 1); wr16(header + 2, 8)
                wr32(header + 8, 0x5622_0000) // 22050 Hz
                for i in 0..<2 {
                    let buf = tb_NewPtr(16 + 441, false, true) // 20 ms each
                    wr32(buf, 441); wr32(buf + 4, 1)
                    for k in 0..<441 { wr8(buf + 16 + UInt32(k), UInt8(128 + (k & 16))) }
                    wr32(header + 12 + UInt32(i * 4), buf)
                }
                wr32(header + 20, code)
                #expect(tb_SndPlayDoubleBuffer(chan, header) == 0)
            }
            defer { _ = tb_SndDisposeChannel(chan, 1) }
            #expect(!r.halted)
            #expect(r.sleeps > 20 && r.slept > r.cpu, "slept \(r.sleeps) times, asleep \(r.slept) s, running \(r.cpu) s of \(r.wall)")
            // What the sleeps asked for: the host wakes a timer's thread
            // later, by half as long again (its leeway) and more while it is
            // busy, which is the host's, not something to keep up with here.
            #expect(r.asked / Double(max(r.sleeps, 1)) < 0.005, "slept \(r.sleeps) times, \(r.asked) s asked for")
            #expect(Double(Self.played) >= 22050 * r.wall, "played \(Self.played) frames in \(r.wall) s")
            #expect(rd32(refills) * 441 + 882 >= UInt32(Self.played), "\(rd32(refills)) refills for \(Self.played) frames")
        }
    }
}
