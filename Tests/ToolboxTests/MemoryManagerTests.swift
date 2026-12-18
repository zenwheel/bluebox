import CCore
import Testing
import Toolbox

extension BlueBox {
    @Suite struct MemoryManager {
        let appZone: UInt32
        let sysZone: UInt32

        init() {
            bootMachine()
            appZone = rd32(UInt32(LM_ApplZone))
            sysZone = rd32(UInt32(LM_SysZone))
        }

        /// The application zone grows past the chips' I/O space ($50F00000)
        /// without a block of its own there: those addresses are the VIA,
        /// SCC and IWM, not RAM.
        @Test func zoneGrowsAroundTheIOSpace() {
            #expect(withUnsafeBytes(of: &g_hw_map) { $0[0x50F] } != 0)
            var ptrs: [UInt32] = []
            defer { ptrs.forEach { tb_DisposePtr($0) } }
            while ptrs.count < 40 {
                let p = tb_NewPtr(64 << 20, false, false)
                if p == 0 { break }
                ptrs.append(p)
                if p > 0x5100_0000 { break }
            }
            #expect(ptrs.last ?? 0 > 0x5100_0000)
            #expect(ptrs.allSatisfy { $0 + (64 << 20) <= 0x50F0_0000 || $0 >= 0x5100_0000 })
            #expect(ptrs.allSatisfy { $0 & 15 == 0 })
            #expect(mm_check_zone(appZone))
        }

        /// A block carved by hand may be a whole number of words, not of
        /// longs: UPS Helper's runtime splits a resource into blocks, the
        /// last taking the resource's size correction.  The heap check
        /// takes such a heap as the Memory Manager walks it.
        @Test func blocksCarvedToWordsAreAHeap() {
            #expect(!g_mem_24bit)
            let p = tb_NewPtr(20, false, false) // 48 bytes with its header and 16-byte grace area
            #expect(p != 0 && rd32(p - 8) == 48)
            wr32(p - 8, 16)
            for (at, size) in [(p + 4, UInt32(18)), (p + 22, UInt32(14))] {
                wr32(at, 0x4000_0000) // nonrelocatable, no size correction
                wr32(at + 4, size)
                wr32(at + 8, appZone)
            }
            #expect(mm_check_zone(appZone))
            wr32(p - 8, 48)
            tb_DisposePtr(p)
            #expect(mm_check_zone(appZone))
        }

        /// MaxApplZone grows the zone to the program's partition, not to
        /// all the room it could grow into (a program making its own heap
        /// of three quarters of the zone counted master pointers in a word,
        /// which wrapped); past that the zone still grows on demand.
        @Test func maxApplZoneGrowsToThePartition() {
            defer { mm_set_appl_heap_size(0) }
            mm_set_appl_heap_size(8 << 20)
            tb_MaxApplZone()
            let size = Zone_bkLim(appZone) - appZone
            #expect(size <= 8 << 20 && size > 7 << 20)
            #expect(rd32(UInt32(LM_HeapEnd)) == Zone_bkLim(appZone))
            let p = tb_NewPtr(64 << 20, false, false)
            #expect(p != 0)
            tb_DisposePtr(p)
            #expect(mm_check_zone(appZone))

            mm_set_appl_heap_size(0) // no partition asked for: all the room
            tb_MaxApplZone()
            #expect(Zone_bkLim(appZone) > 0x5100_0000)
            #expect(mm_check_zone(appZone))
        }

        /// A request purging could not make room for grows the zone without
        /// purging: Graphing Calculator fills in its purgeable 'CDEF' stubs
        /// once, and a GWorld bigger than all its purgeable blocks emptied
        /// them.  One purging can make room for still purges.
        @Test func purgingThatCannotMakeTheRoomPurgesNothing() {
            let zone = appZone
            let stub = tb_NewHandle(64, false, false)
            wr32(rd32(stub), 0x4EF9_1234)
            tb_HPurge(stub)
            let room = UInt32(tb_FreeMem(false)) // all the zone could give, growing included
            let free = UInt32(Zone_zcbFree(zone))
            let big = tb_NewHandle(Int32(free + (4 << 20)), false, false)
            #expect(big != 0 && UInt32(free + (4 << 20)) < room)
            #expect(rd32(stub) != 0 && rd32(rd32(stub)) == 0x4EF9_1234) // still there
            #expect(mm_check_zone(zone))
            tb_DisposeHandle(big)
            tb_DisposeHandle(stub)
        }

        /// BLUEBOX_HEAPCHECK: unset or "0" checks nothing (walk-corpus.sh's
        /// HEAPCHECK=0), n every nth call, anything else every call.
        @Test func heapCheckSettingReadsZeroAsNone() {
            #expect(heap_check_setting(nil) == 0)
            #expect(heap_check_setting("0") == 0)
            #expect(heap_check_setting("10") == 10)
            #expect(heap_check_setting("1") == 1)
            #expect(heap_check_setting("") == 1)
            #expect(heap_check_setting("yes") == 1)
        }

        /// The heap checks are kept to a budget of blocks walked, the
        /// instructions run (past a start): a big heap checked after every
        /// cheap call of a busy loop (Control Commander's) spent ten times
        /// the program's own time on them.
        @Test func heapChecksKeepToABudget() {
            var handles: [UInt32] = []
            for _ in 0..<4000 { handles.append(tb_NewHandle(16, false, false)) }
            defer { handles.forEach { tb_DisposeHandle($0) } }
            machine_set_heap_check(1)
            defer { machine_set_heap_check(0) }
            let walked = mm_heap_check_walked(), ran = g_cpu.map { $0.pointee.icount } ?? 0
            for _ in 0..<40000 { _ = mm_debug_after_call("GetHandleSize") }
            // 4000 blocks after 40000 calls would be 160 million.
            #expect(mm_heap_check_walked() - walked < 60_000_000 + (g_cpu.map { $0.pointee.icount } ?? 0) - ran)
            #expect(mm_check_zone(appZone))
        }

        /// The application zone grows by an eighth of itself when that is
        /// more than a megabyte: Grand-Ma told me takes 1000-byte pointers
        /// until there are none, and each growth came after walks of every
        /// one of them.
        @Test func zoneGrowsByAnEighthOfItself() {
            let big = tb_NewPtr(64 << 20, false, false)
            #expect(big != 0)
            let before = Zone_bkLim(appZone)
            var ptrs: [UInt32] = []
            defer { ptrs.forEach { tb_DisposePtr($0) } }
            while Zone_bkLim(appZone) == before && ptrs.count < 100_000 {
                let p = tb_NewPtr(1000, false, false)
                if p == 0 { break }
                ptrs.append(p)
            }
            #expect(Zone_bkLim(appZone) - before >= (before - appZone) / 8)
            #expect(mm_check_zone(appZone))
            tb_DisposePtr(big)
        }

        /// ReserveMem makes room as low as it can and the next handle goes
        /// there, not at the rover high in the heap (Trilogy's FileMaker
        /// runtime reserves, makes a handle, locks it and grows it).
        @Test func reserveMemPutsTheNextHandleLow() {
            let zone = appZone
            var fill: [UInt32] = []
            for _ in 0..<64 { fill.append(tb_NewHandle(4096, false, false)) }
            let low = fill[4]
            let lowAt = rd32(low)
            tb_DisposeHandle(low) // a hole low down
            fill.remove(at: 4)
            let high = tb_NewHandle(64, false, false) // the rover moves on, past the hole
            for h in fill.suffix(8) { tb_HLock(h) }
            tb_ReserveMem(64, false)
            #expect(memErr() == 0)
            let h = tb_NewHandle(64, false, false)
            #expect(h != 0 && rd32(h) <= lowAt && rd32(h) < rd32(fill.last!))
            #expect(mm_check_zone(zone))
            tb_DisposeHandle(h)
            tb_DisposeHandle(high)
            for h in fill { tb_HUnlock(h); tb_DisposeHandle(h) }
        }

        @Test func handlesAllocateResizeAndKeepContents() {
            let h = tb_NewHandle(100, false, false)
            #expect(h != 0)
            #expect(memErr() == 0)
            #expect(tb_GetHandleSize(h) == 100)
            let p = rd32(h)
            for i in 0..<100 { wr8(p + UInt32(i), UInt8(i)) }
            tb_SetHandleSize(h, 5000)
            #expect(memErr() == 0)
            #expect(tb_GetHandleSize(h) == 5000)
            let q = rd32(h)
            #expect((0..<100).allSatisfy { rd8(q + UInt32($0)) == UInt8($0) })
            tb_SetHandleSize(h, 10)
            #expect(tb_GetHandleSize(h) == 10)
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(h)
            #expect(memErr() == 0)
        }

        /// A bulk copy running past the top of the 32-bit space wraps to
        /// address 0, as the CPUs' addresses do, instead of running off
        /// the end of the host's arena (a size from a program can be
        /// anything).
        @Test func bulkCopiesWrapAtTheTopOfTheSpace() {
            let low = (0..<16).map { rd8(UInt32($0)) }
            defer { for (i, b) in low.enumerated() { wr8(UInt32(i), b) } }
            let src: [UInt8] = (0..<16).map { UInt8($0 + 1) }
            src.withUnsafeBytes { gput(0xFFFF_FFF8, $0.baseAddress, 16) }
            #expect(rd8(0xFFFF_FFF8) == 1 && rd8(0xFFFF_FFFF) == 8 && rd8(0) == 9 && rd8(7) == 16)
            var back = [UInt8](repeating: 0, count: 16)
            back.withUnsafeMutableBytes { gget($0.baseAddress, 0xFFFF_FFF8, 16) }
            #expect(back == src)
            gmemset(0xFFFF_FFFC, 0xAA, 8)
            #expect(rd8(0xFFFF_FFFC) == 0xAA && rd8(3) == 0xAA && rd8(4) == 13)
            // A copy whose source wraps, overlapping its destination.
            gmemcpy(0xFFFF_FFFA, 0xFFFF_FFF8, 12)
            #expect(rd8(0xFFFF_FFFA) == 1 && rd8(0xFFFF_FFFD) == 4 && rd8(0xFFFF_FFFE) == 0xAA && rd8(5) == 0xAA && rd8(6) == 15)
        }

        /// A master pointer the program pointed elsewhere on purpose is
        /// left to it, as the Memory Manager left it: two handles' swapped
        /// (WordHunter swaps its buffers so), one emptied (Plug Master
        /// empties a resource's handle itself), one at another block, one
        /// at a buffer on the stack (Helpdesk Pro writes a resource out of
        /// one so).  Any other value is damage.
        @Test func zoneCheckLetsAProgramRepointAHandle() {
            let a = tb_NewHandle(40, false, false), b = tb_NewHandle(60, false, false)
            let pa = rd32(a), pb = rd32(b), p = tb_NewPtr(30, false, false)
            wr32(a, pb)
            wr32(b, pa)
            #expect(mm_check_zone(appZone))
            wr32(a, 0)
            #expect(mm_check_zone(appZone))
            wr32(a, p)
            #expect(mm_check_zone(appZone))
            wr32(a, pb + 6) // into another block's data
            #expect(mm_check_zone(appZone))
            wr32(a, pa + 6) // into its own: a stray store, unlocked
            #expect(!mm_check_zone(appZone))
            wr32(a, 0x1234) // outside the heaps
            #expect(!mm_check_zone(appZone))
            let base = rd32(UInt32(LM_CurStackBase))
            defer { wr32(UInt32(LM_CurStackBase), base) }
            if base == 0 { wr32(UInt32(LM_CurStackBase), 0x7FEF_F000) }
            let stackBuffer = rd32(UInt32(LM_CurStackBase)) - 0x100
            wr32(a, stackBuffer) // a buffer on the stack
            #expect(mm_check_zone(appZone))
            wr32(a, stackBuffer + 1) // odd: a stray store
            #expect(!mm_check_zone(appZone))
            wr32(a, pa)
            wr32(b, pb)
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(a)
            tb_DisposeHandle(b)
            tb_DisposePtr(p)
        }

        /// PowerPC code gets the Memory Manager's result code in r3 from
        /// its calls with no result, as 68k code gets it in D0
        /// (PowerFantasm's example game takes a nonzero r3 after HLock for
        /// a failure, and drew into address 0).
        @Test func powerPCMemoryCallsLeaveTheResultCodeInR3() {
            let h = tb_NewHandle(32, false, false)
            #expect(svcCall("HLock", h) == 0)
            #expect(svcCall("HUnlock", h) == 0)
            #expect(svcCall("SetHandleSize", h, 64) == 0)
            #expect(svcStatus(svcCall("HLock", 0)) == -109) // nilHandleErr
            #expect(svcCall("DisposeHandle", h) == 0)
        }

        /// A handle the program pointed into another block stays its own
        /// once that block is disposed of, while it holds that value
        /// (MicroWorld's Demo-Viewer points a picture handle into the
        /// file it read, then disposes of the file's block).
        @Test func zoneCheckKeepsARepointedHandleAfterItsTargetGoes() {
            let pic = tb_NewHandle(40, false, false), file = tb_NewHandle(200, false, false)
            let pp = rd32(pic)
            wr32(pic, rd32(file) + 0x22)
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(file)
            #expect(mm_check_zone(appZone))
            wr32(pic, pp)
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(pic)
        }

        /// A locked handle's master pointer stepped into its own block is
        /// the program's business (Bloodsuckers steps it past a length
        /// word); an unlocked one's, or one pointing elsewhere, is damage.
        @Test func zoneCheckLetsALockedHandleBeStepped() {
            let h = tb_NewHandle(64, false, false)
            let p = rd32(h)
            tb_HLock(h)
            wr32(h, p + 4)
            #expect(mm_check_zone(appZone))
            wr32(h, p + 0x10000)
            #expect(!mm_check_zone(appZone))
            wr32(h, p)
            tb_HUnlock(h)
            wr32(h, p + 4)
            #expect(!mm_check_zone(appZone))
            wr32(h, p)
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(h)
        }

        /// A relocatable block whose own 8-byte header is borrowed as a
        /// scratch buffer during a read -- the masterPtr-8 trick the Lisa
        /// Clascal p-code loader (Macintosh Migration Tools) uses: it locks
        /// a handle, reads a segment into masterPtr-8 so the prefix lands on
        /// the header, and restores the relative handle right after -- is
        /// not damage.  The heap check, sampling the zone in that window,
        /// sees the block's recorded back-reference overwritten (no longer
        /// reaching a master pointer) while the real master pointer still
        /// points at the block.  But a master pointer smashed to a wrong
        /// value, the block's back-reference still reaching it, is damage.
        @Test func zoneCheckAllowsABorrowedHeaderButNotASmashedMasterPointer() {
            let h = tb_NewHandle(2000, false, false) // a block well into the zone
            let b = rd32(h) - 12                      // its 12-byte (32-bit) header
            let data = rd32(h)                        // the master pointer, pointing back
            let size = rd32(b + 4), loc = rd32(b + 8)
            tb_HLock(h)                               // the borrow locks the block
            #expect(mm_check_zone(appZone))
            // The read overwrites the header with a segment prefix: the
            // block still reads relocatable (its use bits), but its size is
            // scratch (a small even value clears the walk's size test) and
            // its relative handle is scratch, now reaching the zone header,
            // where no master pointer lives.
            wr32(b + 4, 0x20)
            wr32(b + 8, 0)
            #expect(rd8(b) >> 6 == 2)                 // still a relocatable block
            #expect(mm_check_zone(appZone))           // the borrowed header is not flagged
            // Restored right after the read: the zone is whole again.
            wr32(b + 4, size)
            wr32(b + 8, loc)
            #expect(mm_check_zone(appZone))
            tb_HUnlock(h)
            // A genuine smash: the master pointer holds a wrong value while
            // the block's back-reference still reaches the master pointer.
            wr32(h, 0x1234)                           // outside the heaps
            #expect(!mm_check_zone(appZone))
            wr32(h, data)
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(h)
        }

        /// With every call checked, damage done between two calls is found
        /// on the way into the second, not laid on it.
        @Test func heapCheckLooksBeforeACallToo() {
            machine_set_heap_check(1)
            defer { machine_set_heap_check(0) }
            #expect(mm_debug_after_call("first"))
            let h = tb_NewHandle(64, false, false)
            let p = rd32(h)
            wr32(h, p + 8) // the program's own store, between the calls
            #expect(!mm_debug_before_call("second"))
            wr32(h, p)
            #expect(mm_debug_before_call("second"))
            tb_DisposeHandle(h)
        }

        /// What MaxMem answers can be had, when it takes both the free
        /// block ending the zone and the room the zone can still grow into
        /// (Vampire Castle asks for nearly all of it).
        @Test func maxMemIsAllThere() {
            let limit = rd32(UInt32(LM_HeapEnd)) + 0x8_0000
            tb_SetApplLimit(limit)
            var grow: UInt32 = 0
            let most = tb_MaxMem(&grow, false)
            #expect(most > 0x8_0000)
            let h = tb_NewHandle(most - 64, false, false)
            #expect(h != 0 && memErr() == 0)
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(h)
            tb_SetApplLimit(UInt32(GA_APPLLIMIT))
        }

        /// A master pointer with flags in its top byte, as a program of the
        /// 24-bit days locks with BSET #7, still names its block (RMaker
        /// asks GetHandleSize for its About box's string so).
        @Test func flagsInTheMasterPointerAreLeftOut() {
            let h = tb_NewHandle(126, false, false)
            let p = rd32(h)
            #expect(p < 0x0100_0000)
            wr32(h, p | 0x8000_0000)
            #expect(tb_GetHandleSize(h) == 126 && memErr() == 0)
            wr32(h, p)
            wr32(h, 0x4EF9_0042)  // not a master pointer at all
            #expect(tb_GetHandleSize(h) < 0)
            wr32(h, p)
        }

        /// Blocks are 16-byte aligned, as on a 68040 or PowerPC Mac and on
        /// every Mac from System 7.5: through odd sizes, resizing,
        /// compaction and in a zone made with InitZone at such a boundary
        /// (Escape Velocity's PowerPC blitter finds a sprite's mask bits
        /// from its pixels' address mod 8, and left trails otherwise).
        @Test func blocksAreSixteenByteAligned() {
            var ptrs: [UInt32] = [], handles: [UInt32] = []
            defer {
                ptrs.forEach { tb_DisposePtr($0) }
                handles.forEach { tb_DisposeHandle($0) }
            }
            for n in 0..<64 {
                ptrs.append(tb_NewPtr(Int32(n * 7 + 1), false, false))
                handles.append(tb_NewHandle(Int32(n * 13 + 3), false, false))
                handles.append(tb_NewHandle(Int32(n * 5 + 1), true, false))
            }
            #expect(ptrs.allSatisfy { $0 != 0 && $0 & 15 == 0 })
            #expect(handles.allSatisfy { $0 != 0 && rd32($0) & 15 == 0 })
            for (i, h) in handles.enumerated() where i % 3 == 0 { tb_SetHandleSize(h, Int32(i * 11 + 5)) }
            for (i, p) in ptrs.enumerated() where i % 2 == 0 { tb_SetPtrSize(p, 2) }
            for (i, h) in handles.enumerated() where i % 4 == 1 { tb_DisposeHandle(h); handles[i] = 0 }
            handles.removeAll { $0 == 0 }
            _ = tb_CompactMem(0x7FFF_FFFF, false)
            _ = tb_CompactMem(0x7FFF_FFFF, true)
            #expect(handles.allSatisfy { rd32($0) & 15 == 0 })
            let late = tb_NewHandle(1000, false, false)
            #expect(late != 0 && rd32(late) & 15 == 0)
            tb_DisposeHandle(late)
            #expect(mm_check_zone(appZone) && mm_check_zone(sysZone))

            // A zone of a program's own, at a 16-byte boundary.
            let sub = tb_NewPtr(4096, false, true)
            let args = tb_NewPtr(14, false, true)
            wr32(args, sub)
            wr32(args + 4, sub + 4093)
            wr16(args + 8, 4)
            var c = cpu68k()
            c.a.0 = args
            raw_InitZone(&c, 0xA019)
            let inner = (1..<20).map { tb_NewPtr(Int32($0 * 9), false, false) }
            #expect(inner.allSatisfy { $0 != 0 && $0 & 15 == 0 })
            #expect(mm_check_zone(sub))
            tb_SetZone(appZone)
            tb_DisposePtr(sub)
            tb_DisposePtr(args)
        }

        @Test func clearedAllocationsAreZero() {
            let h = tb_NewHandle(64, false, true)
            #expect((0..<64).allSatisfy { rd8(rd32(h) + UInt32($0)) == 0 })
            let p = tb_NewPtr(64, false, true)
            #expect((0..<64).allSatisfy { rd8(p + UInt32($0)) == 0 })
        }

        @Test func compactionMovesUnlockedBlocksAndUpdatesMasterPointers() {
            // Fill the system zone (fixed size) so a large request needs compaction.
            var handles = [UInt32]()
            while true {
                let h = tb_NewHandle(64 * 1024, true, false)
                if h == 0 { break }
                wr32(rd32(h), h) // tag each block with its own handle
                handles.append(h)
            }
            #expect(memErr() == -108)
            #expect(handles.count > 10)
            // Free every other block: lots of free space, none of it contiguous.
            for (i, h) in handles.enumerated() where i % 2 == 0 { tb_DisposeHandle(h) }
            let survivors = handles.enumerated().filter { $0.offset % 2 == 1 }.map(\.element)
            let locked = survivors[0]
            let lockedAddr = rd32(locked)
            tb_HLock(locked)
            let big = tb_NewHandle(200 * 1024, true, false)
            #expect(big != 0)
            #expect(mm_check_zone(sysZone))
            #expect(rd32(locked) == lockedAddr) // locked blocks do not move
            for h in survivors { #expect(rd32(rd32(h)) == h) } // contents moved with them
        }

        @Test func purgeableBlocksArePurgedUnderPressure() {
            let victim = tb_NewHandle(1024 * 1024, true, false)
            tb_HPurge(victim)
            var others = [UInt32]()
            while true {
                let h = tb_NewHandle(256 * 1024, true, false)
                if h == 0 { break }
                others.append(h)
            }
            #expect(rd32(victim) == 0) // purged: an empty handle
            #expect(tb_GetHandleSize(victim) == -109) // nilHandleErr, as on System 7.1
            tb_ReallocateHandle(victim, 16)
            #expect(memErr() == -108 || rd32(victim) != 0)
        }

        @Test func pointersResizeInPlaceOnly() {
            let p = tb_NewPtr(32, false, false)
            #expect(tb_GetPtrSize(p) == 32)
            tb_SetPtrSize(p, 16)
            #expect(memErr() == 0)
            #expect(tb_GetPtrSize(p) == 16)
            let blocker = tb_NewPtr(16, false, false) // sits right after p
            tb_SetPtrSize(p, 4096)
            if memErr() == 0 {
                #expect(tb_GetPtrSize(p) == 4096)
            } else {
                #expect(memErr() == -108)
                #expect(tb_GetPtrSize(p) == 16)
            }
            tb_DisposePtr(blocker)
            tb_DisposePtr(p)
            #expect(mm_check_zone(appZone))
        }

        @Test func lockedHandleGrowsByMovingTheHandlesAfterIt() {
            // Sirtet Info: its TextEdit text, locked, emptied and filled again.
            let a = tb_NewHandle(16, false, false)
            let follower = tb_NewHandle(64, false, false) // most likely right after a
            for i in 0..<64 { wr8(rd32(follower) + UInt32(i), UInt8(i)) }
            tb_HLock(a)
            let at = rd32(a)
            tb_SetHandleSize(a, 0)
            tb_SetHandleSize(a, 2000)
            #expect(memErr() == 0)
            #expect(tb_GetHandleSize(a) == 2000)
            #expect(rd32(a) == at) // locked: grown where it is
            #expect((0..<64).allSatisfy { rd8(rd32(follower) + UInt32($0)) == UInt8($0) })
            #expect(mm_check_zone(appZone))
            tb_HUnlock(a)
            tb_DisposeHandle(a)
            tb_DisposeHandle(follower)
        }

        /// MoveHHi slides the unlocked handles after a block down and puts
        /// the block above them, so a locked handle below can grow where it
        /// is (SpaceCURVS grows its locked Forth dictionary over the place
        /// its terminal buffer, moved high and locked, was made in; with
        /// MoveHHi doing nothing the dictionary couldn't grow, MacForth
        /// aborted and ran its stack: "F-line (no FPU)").
        @Test func moveHHiLetsALockedHandleBelowGrow() {
            let dict = tb_NewHandle(20000, false, false)
            tb_HLock(dict)
            let at = rd32(dict)
            let buffer = tb_NewHandle(1028, false, false)
            let other = tb_NewHandle(64, false, false)
            for i in 0..<1028 { wr8(rd32(buffer) + UInt32(i), UInt8(truncatingIfNeeded: i * 7)) }
            for i in 0..<64 { wr8(rd32(other) + UInt32(i), UInt8(i)) }
            tb_MoveHHi(buffer)
            #expect(memErr() == 0)
            #expect(rd32(buffer) > rd32(other)) // above the handle after it now
            #expect((0..<1028).allSatisfy { rd8(rd32(buffer) + UInt32($0)) == UInt8(truncatingIfNeeded: $0 * 7) })
            #expect((0..<64).allSatisfy { rd8(rd32(other) + UInt32($0)) == UInt8($0) })
            tb_HLock(buffer)
            tb_MoveHHi(buffer)
            #expect(memErr() == -117) // memLockedErr
            tb_SetHandleSize(dict, 22000)
            #expect(memErr() == 0)
            #expect(rd32(dict) == at)
            #expect(mm_check_zone(appZone))
            #expect(mm_move_handle(buffer, true) == -117)
            tb_HUnlock(buffer)
            #expect(mm_move_handle(buffer, false) == 0) // MoveHLow: down again
            #expect(rd32(buffer) < rd32(other))
            #expect((0..<1028).allSatisfy { rd8(rd32(buffer) + UInt32($0)) == UInt8(truncatingIfNeeded: $0 * 7) })
            #expect(mm_check_zone(appZone))
            tb_HUnlock(dict)
            [dict, buffer, other].forEach { tb_DisposeHandle($0) }
        }

        /// A pointer goes as low in the zone as there is room, not after
        /// the handles the last allocation left the rover at.
        @Test func pointersGoLow() {
            let hole = tb_NewPtr(4096, false, false)
            let big = tb_NewHandle(30000, false, false)
            tb_DisposePtr(hole)
            let after = tb_NewHandle(16, false, false) // the rover is past big
            let p = tb_NewPtr(30, false, false)
            #expect(p != 0 && p < rd32(big))
            #expect(mm_check_zone(appZone))
            tb_DisposePtr(p)
            [big, after].forEach { tb_DisposeHandle($0) }
        }

        /// Every pointer goes as low as there is room, inside a call too, as
        /// the Memory Manager put them; a block Blue Box takes for itself and
        /// gives back within the call comes from its scratch zone instead, and
        /// doesn't take the block the program has just freed (mrc2M disposes
        /// of routine descriptors it still uses).
        @Test func scratchBlocksLeaveFreedBlocksAlone() {
            let hole = tb_NewPtr(32, false, false)
            let big = tb_NewHandle(30000, false, false)
            tb_DisposePtr(hole)
            let call = UnsafeRawPointer(StaticString("AEProcessAppleEvent").utf8Start).assumingMemoryBound(to: CChar.self)
            _ = mm_debug_before_call(call)
            let scratch = mm_scratch_ptr(8, true)
            let own = tb_NewPtr(8, false, false)
            _ = mm_debug_after_call(call)
            #expect(scratch != 0 && !(scratch >= hole && scratch < hole + 32))
            #expect(own != 0 && own <= hole) // as low as there is room
            let zone = mm_scratch_zone()
            #expect(zone != 0 && tb_PtrZone(scratch) == zone)
            #expect(zone > sysZone && zone < Zone_bkLim(sysZone)) // inside a block of the system heap
            #expect(mm_check_zone(zone) && mm_check_zone(appZone) && mm_check_zone(sysZone))
            [scratch, own].forEach { tb_DisposePtr($0) }
            tb_DisposeHandle(big)
        }

        /// The scratch zone's blocks are disposed of in any order, as nested
        /// calls and threads give them back; a handle there resizes in it;
        /// one too big for it comes from the system heap, and so does one
        /// it has no room left for.
        @Test func scratchZoneTakesAnyOrderAndOverflows() {
            let a = mm_scratch_ptr(100, false), b = mm_scratch_ptr(200, true), c = mm_scratch_ptr(300, false)
            let zone = mm_scratch_zone()
            #expect([a, b, c].allSatisfy { $0 != 0 && tb_PtrZone($0) == zone })
            tb_DisposePtr(b)
            let h = mm_scratch_handle(16, true)
            #expect(h != 0 && tb_HandleZone(h) == zone)
            tb_SetHandleSize(h, 4000)
            #expect(memErr() == 0 && tb_GetHandleSize(h) == 4000)
            tb_DisposePtr(a)
            tb_DisposeHandle(h)
            tb_DisposePtr(c)
            let large = mm_scratch_ptr(200_000, false)
            #expect(large != 0 && tb_PtrZone(large) == sysZone)
            tb_DisposePtr(large)
            var held: [UInt32] = []
            while held.count < 64 {
                let p = mm_scratch_ptr(16 << 10, false)
                held.append(p)
                if p == 0 || tb_PtrZone(p) != zone { break }
            }
            #expect(held.last.map { $0 != 0 && tb_PtrZone($0) == sysZone } == true)
            held.forEach { tb_DisposePtr($0) }
            #expect(mm_check_zone(zone) && mm_check_zone(sysZone))
        }

        /// A block of master pointers goes as low as there is room even when
        /// made inside a call (MoreMasters, a NewHandle that runs out of
        /// them), as the Memory Manager put them (Gander Quill's eight
        /// MoreMasters at the rover moved its whole heap up).
        @Test func masterPointersMadeInsideACallGoLow() {
            let hole = tb_NewPtr(256, false, false)
            let big = tb_NewHandle(30000, false, false)
            tb_DisposePtr(hole)
            let call = UnsafeRawPointer(StaticString("MoreMasters").utf8Start).assumingMemoryBound(to: CChar.self)
            let before = Zone_hFstFree(appZone)
            _ = mm_debug_before_call(call)
            tb_MoreMasterPointers(32)
            _ = mm_debug_after_call(call)
            let block = Zone_hFstFree(appZone)
            #expect(block != before && block < rd32(big)) // below what came after the hole
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(big)
        }

        @Test func handleStateAndRecovery() {
            let h = tb_NewHandle(8, false, false)
            #expect(tb_HGetState(h) == 0)
            tb_HLock(h)
            tb_HPurge(h)
            #expect(UInt8(bitPattern: tb_HGetState(h)) == 0xC0)
            tb_HSetState(h, 0x20)
            #expect(tb_HGetState(h) == 0x20)
            #expect(tb_RecoverHandle(rd32(h), false) == h)
            #expect(tb_HandleZone(h) == appZone)
            #expect(tb_PtrZone(tb_NewPtr(4, true, false)) == sysZone)
        }

        @Test func handleUtilities() {
            let p = tb_NewPtr(4, false, false)
            for i in 0..<4 { wr8(p + UInt32(i), UInt8(0x41 + i)) }
            var h: UInt32 = 0
            #expect(tb_PtrToHand(p, &h, 4) == 0)
            #expect(tb_PtrAndHand(p, h, 2) == 0)
            #expect(tb_GetHandleSize(h) == 6)
            var copy = h
            #expect(tb_HandToHand(&copy) == 0)
            #expect(copy != h)
            #expect(tb_HandAndHand(h, copy) == 0)
            #expect(tb_GetHandleSize(copy) == 12)
            let bytes = (0..<12).map { rd8(rd32(copy) + UInt32($0)) }
            #expect(bytes == Array("ABCDABABCDAB".utf8))
        }

        @Test func applicationZoneGrowsOnDemand() {
            let before = rd32(UInt32(LM_HeapEnd))
            let h = tb_NewHandle(64 * 1024 * 1024, false, false)
            #expect(h != 0)
            #expect(rd32(UInt32(LM_HeapEnd)) > before)
            #expect(tb_FreeMem(false) <= Int32(g_mem_report_cap))
            #expect(tb_MaxBlock(false) > 0)
            #expect(mm_check_zone(appZone))
        }

        /// PurgeSpace's total counts the room the zone may grow into, as its
        /// largest block does, so it is never the smaller (Sifter's
        /// was 1.2 MB beside a 128 MB block).
        @Test func purgeSpaceTotalIsAtLeastItsLargestBlock() {
            var total: UInt32 = 0, contig: UInt32 = 0
            tb_PurgeSpace(&total, &contig, false)
            #expect(contig > 0 && total >= contig)
            #expect(Int64(total) >= Int64(tb_FreeMem(false)))
        }

        /// A zone's allocPtr that a program set itself, not at a block's
        /// start (HyperCard's standalones point it 8 bytes before the data
        /// of a handle they have just disposed of), isn't searched from:
        /// read as a header, what is there looked like damage, and every
        /// allocation compacted the heap, moving the unlocked code the
        /// program was about to return into.
        @Test func allocPtrAProgramSetIsNotTrusted() {
            let h = tb_NewHandle(256, false, false)
            let keep = tb_NewHandle(32, false, false)
            let data = rd32(h)
            let where_ = rd32(keep)
            tb_DisposeHandle(h)
            wr32(appZone + UInt32(Zone_allocPtr_off), data - 8)
            let n = tb_NewHandle(10, false, false)
            #expect(n != 0 && memErr() == 0)
            #expect(rd32(keep) == where_)  // no compaction moved it
            #expect(mm_check_zone(appZone))
            tb_DisposeHandle(n)
            tb_DisposeHandle(keep)
        }

        /// A zone made with InitZone inside a block of the application zone
        /// (NCSA Mosaic's text fields): its handles belong to it, and resizing
        /// one leaves the application zone alone.
        @Test func zonesInsideBlocksOwnTheirHandles() {
            let sub = tb_NewPtr(356, false, true)
            let args = tb_NewPtr(14, false, true)
            wr32(args, sub)
            wr32(args + 4, sub + 356)
            wr16(args + 8, 4)
            var c = cpu68k()
            c.a.0 = args
            raw_InitZone(&c, 0xA019)
            #expect(rd32(UInt32(LM_TheZone)) == sub)
            let h = tb_NewHandle(16, false, false)
            #expect(h > sub && h < sub + 356)
            tb_SetZone(appZone)
            #expect(tb_HandleZone(h) == sub)
            let rover = rd32(appZone + UInt32(Zone_allocPtr_off))
            tb_SetHandleSize(h, 20)
            #expect(memErr() == 0 && tb_GetHandleSize(h) == 20)
            #expect(rd32(appZone + UInt32(Zone_allocPtr_off)) == rover)
            #expect(mm_check_zone(sub))
            #expect(mm_check_zone(appZone))
            tb_DisposePtr(sub)
            #expect(mm_check_zone(appZone))
        }

        /// TempNewHandle with a negative size fails as NewHandle does
        /// (memFullErr, in its result too), rather than giving an empty
        /// block the program goes on to fill (Alpha, its path's length read
        /// as a signed byte).
        @Test func tempNewHandleOfANegativeSizeFails() {
            let err = tb_NewPtr(2, false, true)
            #expect(tb_TempNewHandle(-119, err) == 0)
            #expect(memErr() == -108 && Int16(bitPattern: rd16(err)) == -108)
            #expect(tb_TempNewHandle(0, err) != 0 && rd16(err) == 0)
        }

        /// Temporary handles come from the partition's zone even when the
        /// program has pointed ApplZone at a zone of its own (Mac OS 8's
        /// Disk Tools Finder sizes its segment zone to the byte and then
        /// makes temporary handles): none of the zone's room goes to them.
        @Test func tempNewHandleIsNotInTheApplZoneAProgramSet() {
            let size: UInt32 = 4096
            let sub = tb_NewPtr(Int32(size), false, true)
            let args = tb_NewPtr(14, false, true)
            wr32(args, sub)
            wr32(args + 4, sub + size)
            wr16(args + 8, 4)
            var c = cpu68k()
            c.a.0 = args
            raw_InitZone(&c, 0xA019)
            wr32(UInt32(LM_ApplZone), sub)
            let free = rd32(sub + 12) // zcbFree
            let h = tb_TempNewHandle(0, 0)
            wr32(UInt32(LM_ApplZone), appZone)
            tb_SetZone(appZone)
            #expect(h != 0 && tb_HandleZone(h) == appZone)
            #expect(rd32(sub + 12) == free)
            tb_DisposeHandle(h)
            tb_DisposePtr(args)
            tb_DisposePtr(sub)
            #expect(mm_check_zone(appZone))
        }

        /// A pointer disposed of inside such a zone leaves the zone known
        /// (Hornet Logbook, a Director projector, makes its heaps in
        /// temporary memory): its handles still grow in it, not memWZErr
        /// from the zone around it; disposing of the block holding the zone
        /// is what forgets it.
        @Test func disposingInsideAZoneKeepsIt() {
            let size: UInt32 = 16 * 1024
            let holder = tb_TempNewHandle(Int32(size), 0)
            #expect(holder != 0)
            tb_HLock(holder)
            let sub = rd32(holder)
            let args = tb_NewPtr(14, false, true)
            wr32(args, sub)
            wr32(args + 4, sub + size)
            wr16(args + 8, 16)
            var c = cpu68k()
            c.a.0 = args
            raw_InitZone(&c, 0xA019)
            tb_DisposePtr(args)
            #expect(rd32(UInt32(LM_TheZone)) == sub)
            let p = tb_NewPtr(200, false, false)
            let h = tb_NewHandle(50, false, false)
            #expect(p > sub && p < sub + size && rd32(h) > sub && rd32(h) < sub + size)
            tb_DisposePtr(p)
            tb_SetZone(appZone)
            #expect(tb_HandleZone(h) == sub)
            tb_SetHandleSize(h, 96)
            #expect(memErr() == 0 && tb_GetHandleSize(h) == 96)
            #expect(mm_check_zone(sub))
            // An address where the zone was, once its block is disposed of,
            // is the application zone's (a master pointer holding it).
            let mp = tb_NewPtr(4, false, false)
            wr32(mp, sub + 100)
            #expect(tb_HandleZone(mp) == sub)
            tb_DisposeHandle(holder)
            #expect(tb_HandleZone(mp) == appZone)
            tb_DisposePtr(mp)
            #expect(mm_check_zone(appZone))
        }

        /// The free bytes of a zone, block by block (the 32-bit headers).
        func freeBytes(_ z: UInt32) -> UInt32 {
            let lim = rd32(z + UInt32(Zone_bkLim_off))
            var b = z + UInt32(Zone_heapData_off), sum: UInt32 = 0
            while b < lim {
                let size = rd32(b + 4)
                if size < 12 { break }
                if rd8(b) >> 6 == 0 { sum += size }
                b += size
            }
            return sum
        }

        func zcbFree(_ z: UInt32) -> UInt32 { rd32(z + UInt32(Zone_zcbFree_off)) }

        /// A zone's zcbFree follows its blocks: Director 6 projectors make
        /// a heap of their own with InitZone and give it up when zcbFree is
        /// back to what it was made with, so a count that never changed
        /// threw away a heap still in use.
        @Test func zoneFreeBytesFollowItsBlocks() {
            let size: UInt32 = 64 * 1024
            let sub = tb_NewPtr(Int32(size), false, true)
            let args = tb_NewPtr(14, false, true)
            wr32(args, sub)
            wr32(args + 4, sub + size)
            wr16(args + 8, 16)
            var c = cpu68k()
            c.a.0 = args
            raw_InitZone(&c, 0xA019)
            defer {
                tb_SetZone(appZone)
                tb_DisposePtr(sub)
                tb_DisposePtr(args)
            }
            let empty = zcbFree(sub)
            #expect(empty == freeBytes(sub))
            let ptrs = [100, 2000, 37].map { tb_NewPtr($0, false, false) }
            #expect(ptrs.allSatisfy { $0 != 0 })
            #expect(zcbFree(sub) < empty - 2137)
            #expect(zcbFree(sub) == freeBytes(sub))
            tb_SetPtrSize(ptrs[1], 500)
            #expect(zcbFree(sub) == freeBytes(sub))
            tb_SetPtrSize(ptrs[1], 3000)
            #expect(zcbFree(sub) == freeBytes(sub))
            ptrs.forEach { tb_DisposePtr($0) }
            #expect(zcbFree(sub) == empty)

            // Handles: the master pointers stay; the rest comes back.
            let h = tb_NewHandle(300, false, false)
            let withMasters = zcbFree(sub) + 336 // 300 bytes, a header and a grace area, in 16-byte multiples
            let blocker = tb_NewPtr(16, false, false)
            tb_SetHandleSize(h, 5000) // moves past the pointer
            #expect(zcbFree(sub) == freeBytes(sub))
            tb_HPurge(h)
            tb_PurgeMem(Int32(size), false)
            #expect(rd32(h) == 0)
            #expect(zcbFree(sub) == freeBytes(sub))
            tb_ReallocateHandle(h, 40)
            #expect(zcbFree(sub) == freeBytes(sub))
            tb_EmptyHandle(h)
            #expect(zcbFree(sub) == freeBytes(sub))
            tb_DisposeHandle(h)
            tb_DisposePtr(blocker)
            _ = tb_CompactMem(Int32(size), false)
            #expect(zcbFree(sub) == freeBytes(sub))
            #expect(zcbFree(sub) == withMasters)
            #expect(mm_check_zone(sub))

            // The application zone's, growing as well.
            tb_SetZone(appZone)
            let big = tb_NewPtr(8 << 20, false, false)
            #expect(zcbFree(appZone) == freeBytes(appZone))
            tb_DisposePtr(big)
            #expect(zcbFree(appZone) == freeBytes(appZone))
        }

        /// The heap check names the call after which a master pointer stopped
        /// pointing at its block (a Boolean written through a stray pointer).
        @Test func heapCheckFindsABrokenMasterPointer() {
            let h = tb_NewHandle(32, false, true)
            machine_set_heap_check(1)
            defer { machine_set_heap_check(0) }
            #expect(mm_debug_after_call("Fine"))
            wr8(h + 1, rd8(h + 1) ^ 0x01) // as ISpConfigure's "accepted" once did
            #expect(!mm_debug_after_call("Stray"))
            wr8(h + 1, rd8(h + 1) ^ 0x01)
            #expect(mm_debug_after_call("Fine"))
            tb_DisposeHandle(h)
        }

        /// The code check names the call after which loaded code changed
        /// (Greg's Browser's thread stack ran down over its code), once.
        @Test func codeCheckFindsChangedCode() {
            let code = tb_NewPtr(64, false, true)
            machine_set_code_check(1)
            defer { machine_set_code_check(0) }
            code_check_add(code, 64, "test code")
            defer { code_check_remove(code) }
            #expect(code_check_after_call("Fine"))
            wr32(code + 8, 0x26)
            #expect(!code_check_after_call("Stray"))
            #expect(code_check_after_call("Fine"))
            tb_DisposePtr(code)
        }

        @Test func badHandlesSetErrors() {
            tb_HLock(0)
            #expect(memErr() == -109) // nilHandleErr
            let p = tb_NewPtr(16, false, false)
            #expect(tb_GetPtrSize(p) == 16)
            #expect(tb_GetHandleSize(p) < 0 || memErr() != 0)
        }

        /// The handle state calls change the three flags only, leaving the
        /// rest of the byte: DesignerDraw's MDEF "handle" is a master
        /// pointer to its jump table, where the header's flags byte is the
        /// low byte of another entry's address.
        @Test func handleStateLeavesTheOtherBits() {
            let mp: UInt32 = 0x6000_0100, data: UInt32 = 0x6000_0200
            wr32(mp, data)
            wr8(data - 12, 0x80) // a relocatable block's use bits
            wr8(data - 11, 0xA6)
            tb_HLock(mp)
            #expect(rd8(data - 11) == 0xA6)
            tb_HUnlock(mp)
            #expect(rd8(data - 11) == 0x26)
            tb_HSetState(mp, Int8(bitPattern: 0xC0))
            #expect(rd8(data - 11) == 0xC6)
        }

        /// MemoryDispatch: holding and locking memory succeed with nothing
        /// to do (Prince of Persia 2 locks its buffers); others are refused.
        @Test func memoryDispatchHoldsAndLocks() {
            var c = cpu68k()
            for sel: UInt32 in 0...4 {
                c.d.0 = sel
                raw_MemoryDispatch(&c, 0xA05C)
                #expect(c.d.0 == 0)
            }
            c.d.0 = 9
            raw_MemoryDispatch(&c, 0xA05C)
            #expect(Int32(bitPattern: c.d.0) == -50)
        }

        /// A program of the 64K ROM's days grows its zone by hand, with
        /// 24-bit block headers (Sword of Ages): the zone takes it in.
        @Test func zoneGrownByHandWith24BitHeaders() {
            let area = tb_NewPtr(64 * 1024, false, true)
            let z = (area + 15) & ~15
            mm_init_zone(z, z + 16 * 1024, 0)
            let old = rd32(z) // bkLim: the trailer
            let lim = (z + 60 * 1024) & ~3
            wr32(old, lim - old) // a free block reaching the new trailer, tag clear
            wr32(z, lim)
            wr32(lim, 12) // the new trailer, 24-bit style
            #expect(mm_check_zone(z))
            #expect(rd32(old + 4) == lim - old)
        }

        /// DrvrInstall leaves the new entry's handle in A0, where programs
        /// installing drivers of their own take it to fill the entry in.
        @Test func drvrInstallReturnsTheEntryInA0() {
            var c = cpu68k()
            let refnum: Int16 = -40
            c.a.0 = 0
            c.d.0 = UInt32(bitPattern: Int32(refnum))
            raw_DrvrInstall(&c, 0xA13D)
            #expect(c.d.0 == 0)
            let entry = rd32(rd32(UInt32(LM_UTableBase)) + 4 * 39)
            #expect(entry != 0 && c.a.0 == entry)
            #expect(Int16(bitPattern: rd16(rd32(entry) + 24)) == refnum) // dCtlRefNum
            #expect(mm_check_zone(sysZone))
        }

        /// The lowest free block of at least size bytes, walking the zone.
        func lowestFree(_ z: UInt32, _ size: UInt32) -> UInt32? {
            var b: UInt32 = 0
            var blk = mm_block()
            while mm_zone_block(z, &b, &blk) {
                if blk.use == 0 && blk.psize >= size { return blk.addr }
            }
            return nil
        }

        /// NewPtr takes the lowest free block that holds it, however the
        /// blocks below came and went: its search starts above the ones it
        /// knows are taken (Grand-Ma told me's thousands of pointers took
        /// minutes each), and must not skip one freed, merged or moved.
        @Test func newPtrTakesTheLowestFreeBlock() {
            var rng = SystemRandomNumberGenerator()
            var ptrs: [UInt32] = [], handles: [UInt32] = []
            for i in 0..<3000 {
                let r = Int.random(in: 0..<10, using: &rng)
                if r < 5 || ptrs.isEmpty {
                    let size = Int32(i % 7 == 0 ? 2000 : 100 + Int.random(in: 0..<900, using: &rng))
                    let p = tb_NewPtr(size, false, false)
                    #expect(p != 0)
                    let need = (UInt32(size) + 12 + 16 + 15) & ~15 // header and grace area
                    if let w = lowestFree(appZone, need) { #expect(w > p - 12, "pointer \(i) above a free block") }
                    ptrs.append(p)
                } else if r < 7 {
                    tb_DisposePtr(ptrs.remove(at: Int.random(in: 0..<ptrs.count, using: &rng)))
                } else if r < 9 {
                    handles.append(tb_NewHandle(Int32(50 + Int.random(in: 0..<3000, using: &rng)), false, false))
                } else if !handles.isEmpty {
                    let h = handles[Int.random(in: 0..<handles.count, using: &rng)]
                    tb_SetHandleSize(h, Int32(50 + Int.random(in: 0..<6000, using: &rng)))
                    switch Int.random(in: 0..<8, using: &rng) {
                    case 0: tb_MoveHHi(h)
                    case 1: _ = tb_CompactMem(0x7FFF_FFFF, false) // blocks copied down, headers and all
                    default: break
                    }
                }
            }
            #expect(mm_check_zone(appZone))
            ptrs.forEach { tb_DisposePtr($0) }
            handles.forEach { tb_DisposeHandle($0) }
        }

        /// FreeMem keeps its count of a zone's free bytes as blocks come and
        /// go (MandelZot asks it between NewPtrs and NewHandles, and each
        /// walked the whole zone), and the count is what a walk finds: a
        /// zcbFree written by the program has the blocks counted again.
        @Test func freeMemFollowsTheBlocks() {
            var rng = SystemRandomNumberGenerator()
            var ptrs: [UInt32] = [], handles: [UInt32] = []
            let at = appZone + UInt32(Zone_zcbFree_off)
            func walked() -> Int32 {
                let was = rd32(at)
                wr32(at, 0x7FFF_0001) // not the count: the blocks walked
                defer { wr32(at, was) }
                return tb_FreeMem(false)
            }
            for i in 0..<2000 {
                switch Int.random(in: 0..<12, using: &rng) {
                case 0..<4:
                    // (Still the lowest block that holds it after blocks
                    // were copied down by compacting.)
                    let size = UInt32(16 + Int.random(in: 0..<2000, using: &rng))
                    let p = tb_NewPtr(Int32(size), false, false)
                    if let w = lowestFree(appZone, (size + 12 + 16 + 15) & ~15) {
                        #expect(w > p - 12, "pointer \(i) above a free block")
                    }
                    ptrs.append(p)
                case 4..<6 where !ptrs.isEmpty:
                    tb_DisposePtr(ptrs.remove(at: Int.random(in: 0..<ptrs.count, using: &rng)))
                case 6..<8: handles.append(tb_NewHandle(Int32(Int.random(in: 0..<3000, using: &rng)), false, false))
                case 8 where !handles.isEmpty:
                    let h = handles[Int.random(in: 0..<handles.count, using: &rng)]
                    tb_SetHandleSize(h, Int32(Int.random(in: 0..<6000, using: &rng)))
                    if Int.random(in: 0..<3, using: &rng) == 0 { tb_HPurge(h) }
                case 9 where !handles.isEmpty:
                    tb_DisposeHandle(handles.remove(at: Int.random(in: 0..<handles.count, using: &rng)))
                case 10:
                    _ = tb_CompactMem(0x7FFF_FFFF, false)
                    if i % 3 == 0 { tb_PurgeMem(0x7FFF_FFFF, false) }
                default:
                    if let h = handles.randomElement(using: &rng), rd32(h) == 0 { tb_ReallocateHandle(h, 40) }
                }
                #expect(tb_FreeMem(false) == walked(), "after step \(i)")
                if i % 50 == 0 { #expect(mm_check_zone(appZone), "after step \(i)") }
            }
            #expect(rd32(at) == freeBytes(appZone))
            ptrs.forEach { tb_DisposePtr($0) }
            handles.forEach { tb_DisposeHandle($0) }
            #expect(tb_FreeMem(false) == walked())
        }

        /// A PowerPC program's main stack shares the partition with the
        /// heap: raising ApplLimit takes as much from StackSpace (Abalone
        /// gives its heap all but 64K of its stack, a K at a time, and
        /// raised the limit for ever while StackSpace stayed the same).
        @Test func raisingApplLimitShrinksThePowerPCStack() {
            launchTestApp()
            #expect(cfm_ppc_cpu())
            let was = g_ppc_mode
            g_ppc_mode = true
            defer { g_ppc_mode = was }
            let space = tb_StackSpace()
            #expect(space > 0x10000)
            let limit = rd32(UInt32(LM_ApplLimit))
            tb_SetApplLimit(limit + 0x8000)
            #expect(tb_StackSpace() == space - 0x8000)
            tb_SetApplLimit(limit)
            #expect(tb_StackSpace() == space)
        }
    }
}
