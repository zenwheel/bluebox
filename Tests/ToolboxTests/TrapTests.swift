import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    /// Hand-assembled 68k programs exercising the trap dispatcher.
    @Suite struct TrapDispatch {
        init() { bootMachine() }

        var cpu: UnsafeMutablePointer<cpu68k> { g_cpu! }

        /// Load code into the heap with a fresh stack and run it until it halts.
        func run(_ words: [UInt16], max: UInt64 = 10_000) -> String {
            let code = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            let stack = tb_NewPtr(65536, false, true)
            cpu.pointee.a.7 = stack + 65536 - 16
            cpu.pointee.pc = code
            cpu.pointee.halted = false
            _ = cpu_run(cpu, max)
            return String(cString: machine_halt_reason())
        }

        func hi(_ v: UInt32) -> UInt16 { UInt16(v >> 16) }
        func lo(_ v: UInt32) -> UInt16 { UInt16(v & 0xFFFF) }

        /// A File Manager routine called at its address with its trap word
        /// in D1, not through the trap, sets ioResult as the trap does
        /// (Final Draft 4.1's updater indexes a folder with GetFileInfo so,
        /// until ioResult says fnfErr; with no volume here, nsvErr).
        @Test func fileManagerRoutineCalledAtItsAddressSetsIOResult() {
            let entry = tb_GetTrapAddress(0xA00C, true, false)
            let pb = tb_NewPtr(108, false, true), name = tb_NewPtr(64, false, true)
            wr32(pb + 18, name)
            wr16(pb + 28, 30000) // ioFDirIndex: past the last file of the default volume
            wr16(pb + 16, 0x7777)
            let reason = run([
                0x41F9, hi(pb), lo(pb),         // LEA pb,A0
                0x323C, 0xA00C,                 // MOVE.W #$A00C,D1
                0x4EB9, hi(entry), lo(entry),   // JSR GetFileInfo's address
                0x3E00,                         // MOVE.W D0,D7
                0xA9F4,                         // _ExitToShell
            ])
            #expect(reason == "ExitToShell")
            let ioResult = Int16(bitPattern: rd16(pb + 16)), d0 = Int16(truncatingIfNeeded: cpu.pointee.d.7)
            #expect(ioResult == d0 && d0 < 0, "ioResult \(ioResult), D0 \(d0)") // the error, in ioResult too
            // With D1 naming another trap (a caller that left it as it
            // was: After Dark's installer), its A0 is no parameter block
            // of this routine's, and is left alone.
            wr16(pb + 16, 0x7777)
            _ = run([
                0x41F9, hi(pb), lo(pb),         // LEA pb,A0
                0x323C, 0x0402,                 // MOVE.W #$0402,D1
                0x4EB9, hi(entry), lo(entry),   // JSR GetFileInfo's address
                0xA9F4,                         // _ExitToShell
            ])
            #expect(rd16(pb + 16) == 0x7777)
        }

        @Test func toolboxTrapWithPascalArguments() {
            var fork = buildFork([TestResource(type: "TEST", id: 128, data: [1, 2, 3])])
            #expect(rm_open_host_file(nil, &fork, UInt32(fork.count), true) > 0)
            let t = fourCC("TEST")
            let reason = run([
                0x42A7,                         // CLR.L -(SP)        result space
                0x2F3C, hi(t), lo(t),           // MOVE.L #'TEST',-(SP)
                0x3F3C, 0x0080,                 // MOVE.W #128,-(SP)
                0xA9A0,                         // _GetResource
                0x2E1F,                         // MOVE.L (SP)+,D7
                0xA9F4,                         // _ExitToShell
            ])
            #expect(reason == "ExitToShell")
            let h = cpu.pointee.d.7
            #expect(h != 0)
            #expect(tb_GetHandleSize(h) == 3)
        }

        /// A Toolbox routine leaves its arguments below the stack pointer as
        /// the caller pushed them, not its return address over the last of
        /// them: a program that reads a local it never set (Agean's New)
        /// finds what it last passed there.
        @Test func argumentsStayBelowTheStack() {
            let reason = run([
                0x554F,                         // SUBQ.W #2,SP        result space
                0x2F3C, 0x1234, 0x5678,         // MOVE.L #$12345678,-(SP)
                0xA86A,                         // _HiWord
                0x3E1F,                         // MOVE.W (SP)+,D7
                0x2C2F, 0xFFFA,                 // MOVE.L -6(SP),D6    the argument, popped
                0x3F3C, 0x0011,                 // MOVE.W #17,-(SP)    h
                0x3F3C, 0x0022,                 // MOVE.W #34,-(SP)    v
                0xA893,                         // _MoveTo
                0x2A2F, 0xFFFC,                 // MOVE.L -4(SP),D5
                0xA9F4,                         // _ExitToShell
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.7 & 0xFFFF == 0x1234)
            #expect(cpu.pointee.d.6 == 0x1234_5678)
            #expect(cpu.pointee.d.5 == 0x0022_0011) // v, then h
        }

        /// Jumping to ROMBase+$0A restarted a Mac before the Shutdown
        /// Manager (World Builder's games): the run ends there, as the
        /// program's own quit.
        @Test func jumpToTheROMsStartRestarts() {
            let reason = run([
                0x2078, 0x02AE,                 // MOVEA.L ROMBase,A0
                0xD0FC, 0x000A,                 // ADDA.W #$A,A0
                0x4ED0,                         // JMP (A0)
            ])
            #expect(reason.hasPrefix("ExitToShell (the program restarted the Mac"))
            // Running into the ROM's header from below is no restart.
            let wild = run([
                0x41F9, 0xEFFF, 0xFFF0,         // LEA $EFFFFFF0,A0
                0x4ED0,                         // JMP (A0): zeros up to the ROM
            ])
            #expect(!wild.contains("restarted"))
        }

        /// A program's own A-line handler that passes traps on to the vector
        /// it found there (Lunar Commando's) has them dispatched.
        @Test func aLineHandlerPassesTrapsOn() {
            let reason = run([
                0x7A00,                         // MOVEQ #0,D5
                0x2C38, 0x0028,                 // MOVE.L $28.W,D6     the system's vector
                0x41FA, 0x0012,                 // LEA handler(PC),A0
                0x21C8, 0x0028,                 // MOVE.L A0,$28.W
                0x7064,                         // MOVEQ #100,D0
                0xA11E,                         // _NewPtr
                0x2E08,                         // MOVE.L A0,D7
                0x21C6, 0x0028,                 // MOVE.L D6,$28.W
                0xA9F4,                         // _ExitToShell
                0x5285,                         // handler: ADDQ.L #1,D5
                0x2F06,                         // MOVE.L D6,-(SP)
                0x4E75,                         // RTS: on to the system's
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.5 == 1)
            #expect(cpu.pointee.d.7 != 0 && tb_GetPtrSize(cpu.pointee.d.7) == 100)
        }

        /// 68k code asking Gestalt for Open Transport (in a PowerPC program or
        /// not) is told it is there, and finds the Shared Library Manager its
        /// client glue needs: the Expand Memory record with the manager's global.
        @Test func openTransportIsThereFor68kCode() {
            gestalt_powerpc()
            let otan = fourCC("otan")
            let reason = run([
                0x203C, hi(otan), lo(otan),     // MOVE.L #'otan',D0
                0xA1AD,                         // _Gestalt
                0x2E00,                         // MOVE.L D0,D7
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(Int16(truncatingIfNeeded: cpu.pointee.d.7) == 0)
            let em = rd32(0x2B6)
            #expect(em != 0 && rd32(em + 0x10C) != 0 && rd32(rd32(em + 0x10C) + 0x10) != 0)
            var answer: UInt32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: otan), &answer) == 0 && answer & 1 != 0)
        }

        /// Gestalt 'fs  ' says every _HFSDispatch call is there
        /// (gestaltFullExtFSDispatching) as well as the FSSpec calls: Installer
        /// VISE asks PBHGetVolParms for PBCatSearch only then, and its
        /// installers leave out the search used without CatSearch.
        @Test func fileSystemAttributesHaveFullDispatching() {
            var answer: UInt32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("fs  ")), &answer) == 0)
            #expect(answer & 0x3 == 0x3)
        }

        /// _SleepQInstall ($A28A) queues a procedure and _Sleep ($A08A) asks
        /// and tells it as a portable's Power Manager does; this machine
        /// wakes at once (EZVision installs one, Nisus Writer's Sleep item
        /// calls _Sleep).  _SleepQRemove ($A48A) takes it out again.
        @Test func sleepQueueIsAskedAndTold() {
            let rec = tb_NewPtr(12, false, true)
            let log = tb_NewPtr(16, false, true)
            let proc = tb_NewPtr(32, false, false)
            // The procedure: the messages in turn at log, then D0 = 0.
            let words: [UInt16] = [
                0x43F9, hi(log), lo(log),       // LEA log,A1
                0xD2D1,                         // ADDA.W (A1),A1
                0x5489,                         // ADDQ.L #2,A1
                0x3280,                         // MOVE.W D0,(A1)
                0x43F9, hi(log), lo(log),       // LEA log,A1
                0x5451,                         // ADDQ.W #2,(A1)
                0x7000,                         // MOVEQ #0,D0
                0x4E75,                         // RTS
            ]
            for (i, w) in words.enumerated() { wr16(proc + UInt32(i * 2), w) }
            wr16(rec + 4, 16)                   // sleepQType
            wr32(rec + 6, proc)
            let reason = run([
                0x207C, hi(rec), lo(rec),       // MOVEA.L #rec,A0
                0xA28A,                         // _SleepQInstall
                0x7001,                         // MOVEQ #sleepRequest,D0
                0xA08A,                         // _Sleep
                0x2E00,                         // MOVE.L D0,D7
                0x207C, hi(rec), lo(rec),
                0xA48A,                         // _SleepQRemove
                0x7002,                         // MOVEQ #sleepDemand,D0
                0xA08A,                         // _Sleep: no one to tell
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.7 == 0)
            #expect(rd16(log) == 6)             // request, demand, wake-up
            #expect(rd16(log + 2) == 1 && rd16(log + 4) == 2 && rd16(log + 6) == 3)
        }

        @Test func osTrapPreservesRegistersAndReturnsInA0() {
            let reason = run([
                0x227C, 0x1234, 0x5678,         // MOVEA.L #$12345678,A1
                0x7405,                         // MOVEQ #5,D2
                0x203C, 0x0000, 0x0064,         // MOVE.L #100,D0
                0xA122,                         // _NewHandle
                0x2E08,                         // MOVE.L A0,D7
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.0 == 0)               // noErr in D0
            #expect(cpu.pointee.a.1 == 0x1234_5678)     // A1 preserved
            #expect(cpu.pointee.d.2 == 5)               // D2 preserved
            #expect(tb_GetHandleSize(cpu.pointee.d.7) == 100)
        }

        /// InsTime and InsXTime share a slot, told apart by bit $0400: an
        /// ordinary task stays ordinary (MacMan's frame timer, which went
        /// on from its last wake-up as an extended one would).
        @Test func insTimeAndInsXTimeShareASlot() {
            let tm = tb_NewPtr(Int32(TMTask_SIZEOF), false, true)
            let xtm = tb_NewPtr(Int32(TMTask_SIZEOF), false, true)
            let reason = run([
                0x207C, hi(tm), lo(tm),         // MOVEA.L #tm,A0
                0xA058,                         // _InsTime
                0x207C, hi(xtm), lo(xtm),       // MOVEA.L #xtm,A0
                0xA458,                         // _InsXTime
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(rd16(tm + 4) & 0x4000 == 0)
            #expect(rd16(xtm + 4) & 0x4000 != 0)
            tb_RmvTime(tm)
            tb_RmvTime(xtm)
        }

        @Test func osTrapWithoutA0ResultPreservesA0() {
            let h = tb_NewHandle(77, false, false)
            let reason = run([
                0x207C, hi(h), lo(h),           // MOVEA.L #h,A0
                0xA025,                         // _GetHandleSize
                0x2E00,                         // MOVE.L D0,D7
                0x2C08,                         // MOVE.L A0,D6
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.7 == 77)
            #expect(cpu.pointee.d.6 == h)
        }

        @Test func patchedToolboxTrapRunsGuestCodeThenTheOriginal() {
            let original = tb_GetTrapAddress(0xA975, true, true) // TickCount
            let patch = tb_NewPtr(16, false, false)
            let words: [UInt16] = [0x5286, 0x4EF9, hi(original), lo(original)] // ADDQ.L #1,D6; JMP orig
            for (i, w) in words.enumerated() { wr16(patch + UInt32(i * 2), w) }
            tb_SetTrapAddress(patch, 0xA975, true, true)
            wr32(UInt32(LM_Ticks), 1234)
            let reason = run([
                0x7C00,                         // MOVEQ #0,D6
                0x42A7,                         // CLR.L -(SP)
                0xA975,                         // _TickCount
                0x2E1F,                         // MOVE.L (SP)+,D7
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.6 == 1)
            #expect(cpu.pointee.d.7 == 1234)
        }

        @Test func patchedOSTrapGoesThroughTheDispatcherFrame() {
            let original = tb_GetTrapAddress(0xA025, true, false) // GetHandleSize
            let patch = tb_NewPtr(16, false, false)
            let words: [UInt16] = [0x5286, 0x4EF9, hi(original), lo(original)]
            for (i, w) in words.enumerated() { wr16(patch + UInt32(i * 2), w) }
            tb_SetTrapAddress(patch, 0xA025, true, false)
            let h = tb_NewHandle(9, false, false)
            let reason = run([
                0x7C00,                         // MOVEQ #0,D6
                0x7205,                         // MOVEQ #5,D1
                0x207C, hi(h), lo(h),           // MOVEA.L #h,A0
                0xA025,                         // _GetHandleSize (patched)
                0x2E00,                         // MOVE.L D0,D7
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.6 == 1)
            #expect(cpu.pointee.d.7 == 9)
            #expect(cpu.pointee.d.1 == 5) // restored by the dispatcher epilogue
        }

        /// A patch that unwinds the dispatcher's register-save frame itself
        /// and returns straight to the caller, past the epilogue stub, as the
        /// 1984 Mac XL Migration Tools' GetHandleSize patch does (LisaCalc to
        /// SYLK): it calls the original, then pops the saved A0, A1, D1, D2 and
        /// A2 and the caller's return.  The frame the dispatcher builds must be
        /// laid out exactly so, or the final RTS returns into the weeds.
        @Test func aPatchCanUnwindTheDispatcherFrameAndReturnToTheCaller() {
            let original = tb_GetTrapAddress(0xA025, true, false) // GetHandleSize
            let patch = tb_NewPtr(32, false, false)
            let words: [UInt16] = [
                0x5286,                             // ADDQ.L #1,D6
                0x227C, hi(original), lo(original), // MOVEA.L #orig,A1
                0x4E91,                             // JSR (A1)
                0x584F,                             // ADDQ.W #4,A7   (past the epilogue stub)
                0x4CDF, 0x0300,                     // MOVEM.L (A7)+,A0-A1
                0x4CDF, 0x0406,                     // MOVEM.L (A7)+,D1-D2/A2
                0x584F,                             // ADDQ.W #4,A7   (past the trap word)
                0x4E75,                             // RTS            (to the caller)
            ]
            for (i, w) in words.enumerated() { wr16(patch + UInt32(i * 2), w) }
            tb_SetTrapAddress(patch, 0xA025, true, false)
            let h = tb_NewHandle(13, false, false)
            let reason = run([
                0x7C00,                         // MOVEQ #0,D6
                0x7205,                         // MOVEQ #5,D1
                0x7409,                         // MOVEQ #9,D2
                0x247C, 0x00BE, 0xEF00,         // MOVEA.L #$00BEEF00,A2
                0x207C, hi(h), lo(h),           // MOVEA.L #h,A0
                0xA025,                         // _GetHandleSize (patched)
                0x2E00,                         // MOVE.L D0,D7
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.6 == 1)             // the patch ran
            #expect(cpu.pointee.d.7 == 13)            // GetHandleSize's result
            #expect(cpu.pointee.d.1 == 5)             // D1 restored by the unwind
            #expect(cpu.pointee.d.2 == 9)             // D2 restored
            #expect(cpu.pointee.a.0 == h)             // A0 restored (the trap keeps it)
            #expect(cpu.pointee.a.2 == 0x00BEEF00)    // A2 restored
        }

        @Test func unimplementedTrapsShareTheUnimplementedAddress() {
            let unimplemented = tb_GetTrapAddress(0xA89F, true, true)
            #expect((0xA800...0xAFFF).contains { $0 != 0xA89F && tb_GetTrapAddress(UInt16($0), true, true) == unimplemented })
            #expect(tb_GetTrapAddress(0xA9A0, true, true) != unimplemented) // GetResource
            // Old-style numbering: 0x46 is the OS trap GetTrapAddress itself.
            #expect(tb_GetTrapAddress(0x46, false, false) != unimplemented)
        }

        /// A package with no native code runs from the program's PACK
        /// resource (ResEdit's PACK 1), auto-pop or not; the System's
        /// PACK 0 is there for programs that load it, and runs the List
        /// Manager.
        @Test func packagesComeFromPACKResources() {
            var fork = buildFork([TestResource(type: "PACK", id: 1, data: [
                0x30, 0x3C, 0x00, 0x2A, // MOVE.W #42,D0
                0x4E, 0x75,             // RTS
            ])])
            #expect(rm_open_host_file(nil, &fork, UInt32(fork.count), true) > 0)
            let reason = run([
                0x7000,         // MOVEQ #0,D0
                0xA9E8,         // _Pack1
                0x3E00,         // MOVE.W D0,D7
                0x4EBA, 0x0004, // JSR glue
                0xA9F4,         // _ExitToShell
                0xADE8,         // glue: _Pack1 with auto-pop, returning to the JSR's caller
            ])
            #expect(reason == "ExitToShell")
            #expect(cpu.pointee.d.7 & 0xFFFF == 42 && cpu.pointee.d.0 & 0xFFFF == 42)
            let pack0 = tb_GetResource(Int32(bitPattern: fourCC("PACK")), 0)
            #expect(pack0 != 0 && rd16(rd32(pack0)) == 0x2F38) // MOVE.L _Pack0's address,-(SP)
        }

        /// MultiFinder's OSDispatch calls (Microsoft Word 5.0 asks for the
        /// switch information at startup) and the PPC Toolbox, which starts
        /// but opens no ports.
        @Test func multiFinderCallsAndThePPCToolbox() {
            let info = tb_NewPtr(20, false, true), pb = tb_NewPtr(64, false, true)
            let reason = run([
                0x2F3C, hi(info), lo(info),     // MOVE.L #info,-(SP)
                0x3F3C, 0x0002,                 // MOVE.W #2,-(SP)    GetSwitchInfo
                0xA88F,                         // _OSDispatch
                0x4267,                         // CLR.W -(SP)        result space
                0x2F3C, hi(info + 8), lo(info + 8),
                0x3F3C, 0x0001,                 // MOVE.W #1,-(SP)    one slot
                0x3F3C, 0x0001,                 // MOVE.W #1,-(SP)    GetActiveTaskInfo
                0xA88F,
                0x3E1F,                         // MOVE.W (SP)+,D7
                0x7000,                         // MOVEQ #0,D0        PPCInit
                0xA0DD,                         // _PPC
                0x3C00,                         // MOVE.W D0,D6
                0x7001,                         // MOVEQ #1,D0        PPCOpen
                0x207C, hi(pb), lo(pb),         // MOVEA.L #pb,A0
                0xA0DD,
                0x3A00,                         // MOVE.W D0,D5
                0xA9F4,
            ])
            #expect(reason == "ExitToShell")
            #expect(rd32(info) == fourCC("TWIT"))
            #expect(cpu.pointee.d.7 & 0xFFFF == 1 && rd16(info + 8) == 1)
            #expect(cpu.pointee.d.6 & 0xFFFF == 0)
            #expect(Int16(bitPattern: UInt16(cpu.pointee.d.5 & 0xFFFF)) == -919) // badPortNameErr: no name
            #expect(Int16(bitPattern: rd16(pb + 16)) == -919)

            // Our high-level event port's name, as the Process Manager gives it.
            let psn = tb_NewPtr(8, false, true), port = tb_NewPtr(Int32(PPCPortRec_SIZEOF), false, true)
            wr32(psn + 4, 2) // kCurrentProcess
            #expect(tb_GetPortNameFromProcessSerialNumber(port, psn) == 0)
            #expect(rd16(port + UInt32(PPCPortRec_portKindsSelector_off)) == 1) // ppcByCreatorAndType
            #expect(rd32(port + UInt32(PPCPortRec_u_port_type_off)) == fourCC("ep01"))
        }

        @Test func unimplementedTrapHaltsWithItsName() {
            // a trap nothing implements: the first Toolbox trap at the Unimplemented address
            let unimplemented = tb_GetTrapAddress(0xA89F, true, true)
            let trap = (0xA800...0xAFFF).first { $0 != 0xA89F && tb_GetTrapAddress(UInt16($0), true, true) == unimplemented } ?? 0xA9E8
            let reason = run([UInt16(trap)])
            #expect(reason.contains(String(trap, radix: 16, uppercase: true)))
        }
    }

    @Suite struct Launch {
        @Test func synthesizedApplicationRunsThroughTheJumpTable() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(8), be16(0x3F3C), be16(1), be16(0xA9F0))     // entry 1: seg 1, offset 8
            let code0 = cat(be32(48), be32(256), be32(16), be32(32), jt)
            let code1 = cat(
                be16(0), be16(2),                                 // first entry 0, 2 entries
                be16(0x702A),                                     // MOVEQ #42,D0
                be16(0x4EAD), be16(42),                           // JSR 42(A5): entry 1
                be16(0xA9F4),                                     // _ExitToShell
                be16(0x7207), be16(0x4E75))                       // MOVEQ #7,D1; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Tiny").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.0 == 42)
            #expect(g_cpu!.pointee.d.1 == 7)
            let a5 = rd32(UInt32(LM_CurrentA5))
            #expect(rd16(a5 + 32 + 2) == 0x4EF9) // entry 0 is now a JMP
            #expect(rd16(a5 + 40 + 2) == 0x4EF9) // and so is entry 1
        }

        /// CODE 0 is released once the jump table is set up, as the Segment
        /// Loader did (Style unloads every purgeable CODE resource it finds
        /// in memory, and took CODE 0 for the main segment), and UnloadSeg
        /// still knows the jump table: a routine's entry, as Pascal's @
        /// gives it, unloads its segment.
        @Test func codeZeroIsReleasedAfterTheLaunch() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0x3F3C), be16(2), be16(0xA9F0))     // entry 1: seg 2, offset 0
            let code0 = cat(be32(48), be32(256), be32(16), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),                                 // first entry 0, 1 entry
                be16(0x4EAD), be16(42),                           // JSR 42(A5): entry 1
                be16(0x486D), be16(42),                           // PEA 42(A5): entry 1's JMP
                be16(0xA9F1),                                     // _UnloadSeg
                be16(0xA9F4))                                     // _ExitToShell
            let code2 = cat(be16(8), be16(1), be16(0x7207), be16(0x4E75)) // MOVEQ #7,D1; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Unloader").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.1 == 7)
            let a5 = rd32(UInt32(LM_CurrentA5))
            #expect(rd16(a5 + 32 + 2) == 0x4EF9) // the main segment's entry stays loaded
            #expect(rd16(a5 + 40 + 2) == 0x3F3C && rd16(a5 + 40 + 6) == 0xA9F0) // segment 2's unloaded
            let saved = tb_CurResFile()
            tb_UseResFile(Int16(bitPattern: rd16(UInt32(LM_CurApRefNum))))
            tb_SetResLoad(0)
            let h = tb_Get1Resource(Int32(bitPattern: fourCC("CODE")), 0)
            tb_SetResLoad(1)
            tb_UseResFile(saved)
            #expect(h != 0 && rd32(h) == 0) // not in memory
        }

        /// LoadSeg gets each segment through GetResource, so a patch on it
        /// (self-expanding applications unpack their segments there) is called.
        @Test func loadSegCallsAPatchedGetResource() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0x3F3C), be16(2), be16(0xA9F0))     // entry 1: seg 2, offset 0
            let code0 = cat(be32(48), be32(256), be32(16), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x2B78), be16(0x1480), be16(0xFFF8),         // MOVE.L GetResource,-8(A5)
                be16(0x41FA), be16(16),                           // LEA patch(PC),A0
                be16(0x21C8), be16(0x1480),                       // MOVE.L A0,GetResource
                be16(0x4EAD), be16(42),                           // JSR 42(A5): entry 1, CODE 2
                be16(0x242D), be16(0xFFFC),                       // MOVE.L -4(A5),D2
                be16(0xA9F4),                                     // _ExitToShell
                be16(0x52AD), be16(0xFFFC),                       // patch: ADDQ.L #1,-4(A5)
                be16(0x2F2D), be16(0xFFF8), be16(0x4E75))         // MOVE.L -8(A5),-(SP); RTS
            let code2 = cat(be16(8), be16(1), be16(0x7209), be16(0x4E75)) // MOVEQ #9,D1; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Patcher").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.1 == 9)  // CODE 2 ran
            #expect(g_cpu!.pointee.d.2 == 1)  // through the patch, once
        }

        /// MoveHHi leaves a loaded segment where it is: the Segment Loader had
        /// put it high, so a program's MoveHHi on it did nothing (NetHack
        /// 3.0j calls MoveHHi on each segment it has just loaded, from glue in
        /// that segment); moved, its jump table entries pointed at nothing.
        @Test func moveHHiLeavesALoadedSegment() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0x3F3C), be16(2), be16(0xA9F0))     // entry 1: seg 2, offset 0
            let code0 = cat(be32(48), be32(256), be32(16), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0xA063),                                     // _MaxApplZone
                be16(0x4EAD), be16(42),                           // JSR 42(A5): entry 1, CODE 2
                be16(0xA9F4))                                     // _ExitToShell
            let code2 = cat(be16(0), be16(1), be16(0x4E75))       // RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Glue").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            let seg = tb_GetResource(Int32(bitPattern: fourCC("CODE")), 2)
            let at = rd32(seg)
            tb_HUnlock(seg)
            tb_MoveHHi(seg)
            #expect(seg != 0 && rd32(seg) == at)
            #expect(rd16(0x220) == 0)                             // MemErr: noErr
        }

        /// A segment the application's file lacks is found in a resource file
        /// the program opened itself (FrameMaker keeps most of its code in
        /// "Module A" and "Module B").
        @Test func loadSegFindsASegmentInAnotherOpenResourceFile() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0x3F3C), be16(2), be16(0xA9F0))     // entry 1: seg 2, offset 0
            let code0 = cat(be32(48), be32(256), be32(16), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x554F),                                     // SUBQ.W #2,SP
                be16(0x487A), be16(12),                           // PEA name(PC)
                be16(0xA997),                                     // _OpenResFile
                be16(0x544F),                                     // ADDQ.W #2,SP
                be16(0x4EAD), be16(42),                           // JSR 42(A5): entry 1, CODE 2
                be16(0xA9F4),                                     // _ExitToShell
                [6] + Array("Module".utf8) + [0])
            let code2 = cat(be16(8), be16(1), be16(0x7209), be16(0x4E75)) // MOVEQ #9,D1; RTS
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            func write(_ name: String, _ resources: [TestResource]) {
                var fork = buildFork(resources)
                var f = mac_file()
                var empty: [UInt8] = []
                empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
                fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
                var err = [CChar](repeating: 0, count: 256)
                #expect(appledouble_write(dir.appendingPathComponent(name).path, &f, &err, err.count))
            }
            write("Module", [TestResource(type: "CODE", id: 2, data: code2)])
            write("Main", [TestResource(type: "CODE", id: 0, data: code0), TestResource(type: "CODE", id: 1, data: code1)])

            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(dir.appendingPathComponent("Main").path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.1 == 9)  // CODE 2, from the other file, ran
        }

        /// A segment whose entries in the jump table overlap another
        /// segment's unloaded ones leaves those alone, so they still load
        /// their own segment (a Director projector's player lays its jump
        /// table over the stub's, and XMain calls XInit again after
        /// unloading it through its jump table entry).
        @Test func loadSegLeavesAnotherSegmentsUnloadedEntries() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0x3F3C), be16(2), be16(0xA9F0),     // entry 1: seg 2, offset 0
                be16(0), be16(0x3F3C), be16(3), be16(0xA9F0))     // entry 2: seg 3, offset 0
            let code0 = cat(be32(56), be32(256), be32(24), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x7400),                                     // MOVEQ #0,D2
                be16(0x4EAD), be16(50),                           // JSR 50(A5): entry 2, CODE 3
                be16(0x486D), be16(50),                           // PEA 50(A5): entry 2's JMP
                be16(0xA9F1),                                     // _UnloadSeg
                be16(0x4EAD), be16(42),                           // JSR 42(A5): entry 1, CODE 2
                be16(0x4EAD), be16(50),                           // JSR 50(A5): CODE 3 again
                be16(0xA9F4))                                     // _ExitToShell
            // CODE 2's header claims entries 1 and 2; entry 2 is CODE 3's.
            let code2 = cat(be16(8), be16(2), be16(0x7209), be16(0x4E75)) // MOVEQ #9,D1; RTS
            let code3 = cat(be16(16), be16(1), be16(0x5282), be16(0x4E75)) // ADDQ.L #1,D2; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
                TestResource(type: "CODE", id: 3, data: code3),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Overlap").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.1 == 9)  // CODE 2 ran
            #expect(g_cpu!.pointee.d.2 == 2)  // and CODE 3 twice, loaded again
            let a5 = rd32(UInt32(LM_CurrentA5))
            #expect(rd16(a5 + 48) == 3)       // entry 2 is CODE 3's JMP
        }

        /// UnloadSeg given an address in the code that is running (not a
        /// jump table entry) leaves that segment loaded: PixelPaint
        /// Professional unloads its main segment so while in it.
        @Test func unloadSegLeavesTheRunningSegmentLoaded() throws {
            bootMachine()
            let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0)) // entry 0: seg 1, offset 0
            let code0 = cat(be32(40), be32(256), be32(8), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x487A), be16(0),                            // PEA *(PC)
                be16(0xA9F1),                                     // _UnloadSeg
                be16(0x7207),                                     // MOVEQ #7,D1
                be16(0xA9F4))                                     // _ExitToShell
            var fork = buildFork([TestResource(type: "CODE", id: 0, data: code0),
                                  TestResource(type: "CODE", id: 1, data: code1)])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Self").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))
            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.1 == 7)
            let a5 = rd32(UInt32(LM_CurrentA5))
            #expect(rd16(a5 + 34) == 0x4EF9) // still the loaded JMP
        }

        /// A far-model jump table (MPW's: the second entry's word $FFFF) gets
        /// its entries back in the far unloaded form, seg, _LoadSeg, the
        /// offset in the segment as a long, which the program's own LoadSeg
        /// patch reads (Envoy Viewer's _DataInit unloads a segment so).
        @Test func unloadSegKeepsAFarModelJumpTableFar() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0xFFFF), be32(0),                   // entry 1: the far model's mark
                be16(0), be16(0), be32(0))                        // entry 2: CODE 2's, made below
            let code0 = cat(be32(56), be32(256), be32(24), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x594F),                                     // SUBQ.W #4,SP
                be16(0x2F3C), be16(0x434F), be16(0x4445),         // MOVE.L #'CODE',-(SP)
                be16(0x3F3C), be16(2),                            // MOVE.W #2,-(SP)
                be16(0xA9A0),                                     // _GetResource
                be16(0x205F),                                     // MOVEA.L (SP)+,A0
                be16(0xA029),                                     // _HLock
                be16(0x2250), be16(0x5889),                       // MOVEA.L (A0),A1; ADDQ.L #4,A1
                be16(0x3B7C), be16(2), be16(48),                  // MOVE.W #2,48(A5)
                be16(0x3B7C), be16(0x4EF9), be16(50),             // MOVE.W #$4EF9,50(A5)
                be16(0x2B49), be16(52),                           // MOVE.L A1,52(A5): entry 2 loaded
                be16(0x486D), be16(50),                           // PEA 50(A5)
                be16(0xA9F1),                                     // _UnloadSeg
                be16(0xA9F4))                                     // _ExitToShell
            let code2 = cat(be16(0), be16(1), be16(0x7209), be16(0x4E75)) // MOVEQ #9,D1; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Far").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            let a5 = rd32(UInt32(LM_CurrentA5))
            #expect(rd16(a5 + 48) == 2 && rd16(a5 + 50) == 0xA9F0 && rd32(a5 + 52) == 4)
        }

        /// A jump table past 32K, as MPW's Link -wrap made it, goes on below
        /// A5 in the globals: a segment's entries there are found by a
        /// word's offset from A5 wrapping round, and all filled in when it
        /// loads, not only the one called (StudioPro's LoadSeg patch calls
        /// through its own code, and loaded segment 5 again at every call).
        @Test func loadSegFillsEntriesWrappedBelowA5() throws {
            bootMachine()
            let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0)) // entry 0: seg 1, offset 0
            let code0 = cat(be32(40), be32(0x9000), be32(8), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x41ED), be16(0x8000),                       // LEA -$8000(A5),A0: JT offset $7FE0
                be16(0x20FC), be32(0x0000_3F3C),                  // MOVE.L #...,(A0)+: seg 2, offset 0
                be16(0x20FC), be32(0x0002_A9F0),
                be16(0x20FC), be32(0x0000_3F3C),                  // the next entry: seg 2, offset 0
                be16(0x20FC), be32(0x0002_A9F0),
                be16(0x4EAD), be16(0x800A),                       // JSR -$7FF6(A5): the second entry
                be16(0xA9F4))                                     // _ExitToShell
            let code2 = cat(be16(0x7FE0), be16(2), be16(0x7209), be16(0x4E75)) // MOVEQ #9,D1; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Wrapped").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.1 == 9)  // CODE 2 ran
            let a5 = rd32(UInt32(LM_CurrentA5))
            #expect(rd16(a5 - 0x8000 + 2) == 0x4EF9)  // the entry not called is a JMP too
            #expect(rd16(a5 - 0x8000) == 2)
        }

        /// LoadTrap set, LoadSeg executes a _Debugger before going into the
        /// segment, with the address to go on at on the stack, as the
        /// Segment Loader did (Dr. T's Beyond sets it and catches the
        /// _Debugger in its own A-line handler).
        @Test func loadSegTrapsBeforeLaunchWhenLoadTrapIsSet() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0x3F3C), be16(2), be16(0xA9F0))     // entry 1: seg 2, offset 0
            let code0 = cat(be32(48), be32(256), be32(16), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x41FA), be16(0x0014),                       // LEA handler(PC),A0
                be16(0x2E38), be16(0x0028),                       // MOVE.L ($28).W,D7
                be16(0x21C8), be16(0x0028),                       // MOVE.L A0,($28).W
                be16(0x50F8), be16(0x012D),                       // ST LoadTrap
                be16(0x4EAD), be16(42),                           // JSR 42(A5): entry 1, CODE 2
                be16(0xA9F4),                                     // _ExitToShell
                // handler:
                be16(0x226F), be16(2),                            // MOVEA.L 2(A7),A1: the trap's PC
                be16(0x0C51), be16(0xA9FF),                       // CMPI.W #_Debugger,(A1)
                be16(0x6704),                                     // BEQ.S ours
                be16(0x2F07), be16(0x4E75),                       // another trap: on to the old vector
                be16(0x7601),                                     // ours: MOVEQ #1,D3
                be16(0x21C7), be16(0x0028),                       // MOVE.L D7,($28).W
                be16(0x4238), be16(0x012D),                       // CLR.B LoadTrap
                be16(0x54AF), be16(2),                            // ADDQ.L #2,2(A7): past the trap
                be16(0x4E73))                                     // RTE
            let code2 = cat(be16(8), be16(1), be16(0x7209), be16(0x4E75)) // MOVEQ #9,D1; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("LoadTrap").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.3 == 1)  // the _Debugger was taken
            #expect(g_cpu!.pointee.d.1 == 9)  // and CODE 2 ran after it
        }

        /// UnloadSeg given a jump table entry still in its unloaded form does
        /// nothing: the segment wasn't loaded through it (HyperCard's
        /// standalones unload so segments they never called), and one the
        /// program got and locked itself stays so.
        @Test func unloadSegLeavesASegmentNotLoadedThroughItsEntry() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0x3F3C), be16(2), be16(0xA9F0))     // entry 1: seg 2, offset 0
            let code0 = cat(be32(48), be32(256), be32(16), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x594F),                                     // SUBQ.W #4,SP
                be16(0x2F3C), be16(0x434F), be16(0x4445),         // MOVE.L #'CODE',-(SP)
                be16(0x3F3C), be16(2),                            // MOVE.W #2,-(SP)
                be16(0xA9A0),                                     // _GetResource
                be16(0x205F),                                     // MOVEA.L (SP)+,A0
                be16(0x2608),                                     // MOVE.L A0,D3
                be16(0xA029),                                     // _HLock
                be16(0x486D), be16(42),                           // PEA 42(A5): entry 1
                be16(0xA9F1),                                     // _UnloadSeg
                be16(0xA9F4))                                     // _ExitToShell
            let code2 = cat(be16(8), be16(1), be16(0x7209), be16(0x4E75)) // MOVEQ #9,D1; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Locker").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            let h = g_cpu!.pointee.d.3
            #expect(h != 0)
            #expect(UInt8(bitPattern: tb_HGetState(h)) & 0xC0 == 0x80)  // still locked, not purgeable
        }

        /// A program in a 24-bit partition that sets a segment's master
        /// pointer flags itself (Dungeon of Doom locks it so in its LoadSeg
        /// patch) still has its jump table point at the code.
        @Test func loadSegIgnoresMasterPointerFlagsIn24BitMode() throws {
            bootMachine()
            let jt = cat(
                be16(0), be16(0x3F3C), be16(1), be16(0xA9F0),     // entry 0: seg 1, offset 0
                be16(0), be16(0x3F3C), be16(2), be16(0xA9F0))     // entry 1: seg 2, offset 0
            let code0 = cat(be32(48), be32(256), be32(16), be32(32), jt)
            let code1 = cat(
                be16(0), be16(1),
                be16(0x594F),                                     // SUBQ.W #4,SP
                be16(0x2F3C), be16(0x434F), be16(0x4445),         // MOVE.L #'CODE',-(SP)
                be16(0x3F3C), be16(2),                            // MOVE.W #2,-(SP)
                be16(0xA9A0),                                     // _GetResource
                be16(0x205F),                                     // MOVEA.L (SP)+,A0
                be16(0x08D0), be16(7),                            // BSET #7,(A0): locked
                be16(0x08D0), be16(6),                            // BSET #6,(A0): purgeable
                be16(0x4EAD), be16(42),                           // JSR 42(A5): entry 1, CODE 2
                be16(0xA9F4))                                     // _ExitToShell
            let code2 = cat(be16(8), be16(1), be16(0x7209), be16(0x4E75)) // MOVEQ #9,D1; RTS
            var fork = buildFork([
                TestResource(type: "CODE", id: 0, data: code0),
                TestResource(type: "CODE", id: 1, data: code1),
                TestResource(type: "CODE", id: 2, data: code2),
            ])
            let dir = tempDir()
            defer { try? FileManager.default.removeItem(at: dir) }
            let path = dir.appendingPathComponent("Flags").path
            var f = mac_file()
            var empty: [UInt8] = []
            empty.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_write(path, &f, &err, err.count))

            #expect(machine_launch(path, &err, err.count))
            #expect(rd32(UInt32(LM_CurrentA5)) < 0x0100_0000)  // a 24-bit partition
            #expect(machine_run(10_000) == RUN_HALTED)
            #expect(String(cString: machine_halt_reason()) == "ExitToShell")
            #expect(g_cpu!.pointee.d.1 == 9)  // CODE 2 ran
        }

        /// A program not marked 32-bit compatible gets its stack, A5 world
        /// and heap below 16 MB, as in 24-bit mode (Cribbage 2.5 clears the
        /// top byte of a saved frame pointer); a 32-bit clean one doesn't.
        @Test func partitionBelow16MBUnless32BitCompatible() throws {
            launchTestApp(sizeFlags: 0)
            let a5 = rd32(UInt32(LM_CurrentA5))
            let stackBase = rd32(UInt32(LM_CurStackBase))
            let limit = rd32(UInt32(LM_ApplLimit))
            #expect(a5 < 0x0100_0000)
            #expect(g_cpu!.pointee.a.7 < 0x0100_0000)
            #expect(rd32(UInt32(LM_BufPtr)) <= 0x0100_0000)
            #expect(limit < stackBase && stackBase - limit >= 0x10_0000)
            #expect(limit & 3 == 0) // whole longs, or the zone grows by an odd amount
            tb_MaxApplZone()
            #expect(rd32(UInt32(LM_HeapEnd)) <= limit)
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
            #expect(tb_StackSpace() > 0xF_0000)

            launchTestApp(sizeFlags: 0x0080) // is32BitCompatible
            #expect(rd32(UInt32(LM_CurrentA5)) >= 0x0100_0000)
            #expect(g_cpu!.pointee.a.7 >= 0x0100_0000)
        }

        /// The heap MaxApplZone makes is the SIZE resource's preferred
        /// partition less the stack and the A5 world; a partition smaller
        /// than the zone already is leaves it as it is.
        @Test func maxApplZoneKeepsToThePreferredPartition() throws {
            launchTestApp(sizeFlags: 0x0080) // preferred 512K; A5 world 40 + 256
            #expect(mm_appl_heap_size() == 0x80000 - rd32(UInt32(LM_DefltStack)) - 296)
            let zone = rd32(UInt32(LM_ApplZone))
            let lim = Zone_bkLim(zone)
            tb_MaxApplZone()
            #expect(Zone_bkLim(zone) == lim)
            #expect(mm_check_zone(zone))
        }
    }
}
