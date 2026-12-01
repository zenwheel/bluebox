import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Grace areas: the hidden bytes after every block's data, so a small
    /// overrun leaves the next block's header whole.
    @Suite struct GraceAreas {
        var appZone: UInt32 { rd32(UInt32(LM_ApplZone)) }

        /// What was asked for is what the block says it holds; the grace
        /// area comes after, filled, and the next header after that.
        @Test func blocksKeepTheirSizesWithRoomAfter() {
            launchTestApp()
            for size: Int32 in [0, 1, 4, 20, 100, 1000] {
                let p = tb_NewPtr(size, false, false)
                #expect(tb_GetPtrSize(p) == size)
                #expect(mm_block_end(p) - (p + UInt32(size)) >= 16, "size \(size)")
                #expect(rd8(p + UInt32(size)) == 0xA5)
                let h = tb_NewHandle(size, false, false)
                #expect(tb_GetHandleSize(h) == size)
                #expect(mm_block_end(rd32(h)) - (rd32(h) + UInt32(size)) >= 16)
            }
            #expect(mm_check_zone(appZone))
        }

        /// A program writing a few bytes past its block leaves the heap
        /// whole; disposing of the block says so in the log.
        @Test func aSmallOverrunLeavesTheHeapWhole() {
            launchTestApp()
            let p = tb_NewPtr(20, false, true)
            let q = tb_NewPtr(20, false, true)
            for i in 0..<12 { wr8(p + 20 + UInt32(i), 0) } // a string's zero and a rectangle too many
            #expect(mm_check_zone(appZone))
            #expect(tb_GetPtrSize(q) == 20)
            tb_DisposePtr(p)
            #expect(mm_check_zone(appZone))
        }

        /// Resizing keeps the sizes asked for, and the grace area moves to
        /// the new end.
        @Test func resizingMovesTheGraceArea() {
            launchTestApp()
            let h = tb_NewHandle(10, false, true)
            tb_SetHandleSize(h, 300)
            #expect(tb_GetHandleSize(h) == 300 && rd8(rd32(h) + 300) == 0xA5)
            tb_SetHandleSize(h, 7)
            #expect(tb_GetHandleSize(h) == 7 && rd8(rd32(h) + 7) == 0xA5)
            let p = tb_NewPtr(40, false, true)
            tb_SetPtrSize(p, 33)
            #expect(tb_GetPtrSize(p) == 33 && rd8(p + 33) == 0xA5)
            #expect(mm_check_zone(appZone))
        }

        /// A block grown over its grace area, and memory that held a freed
        /// block's, read as zeros there, not as the fill (IPNetMonitor grew
        /// a preference over it and showed 0xA5A5A5A5 as a date).
        @Test func theFillDoesNotOutliveTheGraceArea() {
            launchTestApp()
            let p = tb_NewPtr(10, false, false)
            tb_SetPtrSize(p, 24)
            #expect(tb_GetPtrSize(p) == 24 && rd8(p + 24) == 0xA5)
            #expect((10..<24).allSatisfy { rd8(p + UInt32($0)) == 0 })
            let q = tb_NewPtr(20, false, false)
            let end = mm_block_end(q)
            tb_DisposePtr(q)
            #expect((20..<(end - q)).allSatisfy { rd8(q + $0) != 0xA5 })
            #expect(mm_check_zone(appZone))
        }

        /// MaxBlock's answer can be had: the header and the grace area are
        /// not counted in it.
        @Test func maxBlockCanBeHad() {
            launchTestApp()
            tb_SetApplLimit(rd32(UInt32(LM_HeapEnd)) + 0x4_0000)
            let most = tb_MaxBlock(false)
            let p = tb_NewPtr(most, false, false)
            #expect(p != 0 && memErr() == 0)
            #expect(mm_check_zone(appZone))
        }

        /// None, when a program's setting says so: blocks as they were.
        @Test func noGraceAreaWhenSetToNone() {
            machine_set_heap_grace(0, true)
            defer { machine_set_heap_grace(-1, false) }
            launchTestApp()
            let p = tb_NewPtr(20, false, false)
            #expect(mm_block_end(p) - p == 20)
        }

        /// A 24-bit header's size correction holds 15 at most: blocks made
        /// and resized there split off what it can't say, and stay whole.
        @Test func twentyFourBitBlocksStayWhole() {
            boot24 {
                let z = rd32(UInt32(LM_ApplZone))
                var hs: [UInt32] = []
                for i in 0..<64 { hs.append(tb_NewHandle(Int32(i * 3 + 1), false, false)) }
                for (i, h) in hs.enumerated() where i % 2 == 0 { tb_DisposeHandle(h) }
                for (i, h) in hs.enumerated() where i % 2 == 1 {
                    tb_SetHandleSize(h, Int32(i * 3 + 1) - 3 > 0 ? Int32(i * 3 + 1) - 3 : 0)
                    #expect(memErr() == 0)
                }
                for i in 0..<64 { _ = tb_NewPtr(Int32(i * 5 + 2), false, false) }
                #expect(mm_check_zone(z))
            }
        }
    }
}
