import CCore
import CPU68K
import CPUPPC
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    /// The Apple Shared Library Manager: a library of 68k code made here (its 'libr', its
    /// jump table and a far-model segment) loaded from beside the program, its functions
    /// bound through the glue's stub records and called; the PowerPC glue's global, the
    /// root's functions and its standard pool.
    @Suite struct ASLM {
        /// The library's one segment, hand-assembled: its entry (selector 1 keeps the
        /// library's record, 3 gives the export list through the manager's NewExportList
        /// and AddExport), the set's initProc (SetExportTable), Double(x) and Add(a, b),
        /// and the export table and the routines' names, whose pointers the segment's own
        /// relocations make.
        static let segment = hexBytes(
            "ffff0000000000000000000100000000000000000000010000000000000001020000000000000000"
                + "202f00046700000e53806700000c55806700001270004e7541fa007620af000870004e7548e70030"
                + "207a0066246800142652487800012f0a206b004c4e90508f487a0052487a00162f002f0a206b0050"
                + "4e904fef00104cdf0c004e75207a00322068001442a7487a00602f2f000c2f082050206800584e90"
                + "4fef00104e75202f0004d0804e75202f0004d0af00084e7500000000000000000000000000000000"
                + "01000100746573742441726974680000446f75626c65004164640000000000b0000000b700000000"
                + "000000bc0000007e0000008600000000000072020402020000")
        /// Where things are in it (from its start).
        static let doubleAt: UInt32 = 0xA6, recordAt: UInt32 = 0xB8

        static func hexBytes(_ s: String) -> [UInt8] {
            var out = [UInt8]()
            var i = s.startIndex
            while i < s.endIndex {
                let j = s.index(i, offsetBy: 2)
                out.append(UInt8(s[i..<j], radix: 16)!)
                i = j
            }
            return out
        }

        func cstr(_ s: String) -> [UInt8] {
            var b = Array(s.utf8) + [0]
            if b.count % 2 == 1 { b.append(0) }
            return b
        }

        /// The library's file, beside the program: 'libr' 1 naming the function set
        /// test$Arith, and its code ('tcod' 0 the jump table, 1 the segment).
        func writeLibrary(in dir: URL) {
            let libr = cat(cstr("test$ArithLib,1.0"), Array("tcod".utf8), be16(0x0110), be16(0x0100), be16(0x8000),
                           be16(1), be32(0), be32(0), be16(0), be16(1),
                           be32(4), be16(0x0100), be16(0x0100), cstr("test$Arith"), be16(0))
            let jt = cat(be16(0), be16(0xFFFF), be32(0), be16(1), be16(0xA9F0), be32(0x28))
            let code0 = cat(be32(0x40), be32(0x100), be32(UInt32(jt.count)), be32(0x20), jt)
            _ = writeResourceFile([
                TestResource(type: "libr", id: 1, data: libr),
                TestResource(type: "tcod", id: 0, data: code0),
                TestResource(type: "tcod", id: 1, data: Self.segment),
            ], name: "Arith Library", in: dir)
        }

        func block(_ n: Int) -> UInt32 { tb_NewPtr(Int32(n), false, true) }

        /// A stub record for a set's function, as the glue lays them out, and its ID record.
        func stubRecord(_ id: String, _ index: Int) -> UInt32 {
            let idrec = block(48), rec = block(16)
            wr32(idrec + 12, 0x0100_0100)
            for (i, b) in id.utf8.enumerated() { wr8(idrec + 16 + UInt32(i), b) }
            wr32(rec + 4, idrec)
            wr16(rec + 12, UInt16(index))
            return rec
        }

        /// Call through a stub record as the glue does (A0 the record, on to the global's
        /// dispatcher at $88 the first time, to what it bound after), the arguments C's.
        func call68(_ rec: UInt32, _ args: [UInt32]) -> UInt32 {
            let c = g_cpu!
            let sp = c.pointee.a.7
            for a in args.reversed() { cpu_push32(c, a) }
            // LEA rec,A0; MOVE.L (A0),D0; BEQ.S +4; MOVEA.L D0,A1; JMP (A1);
            // MOVEA.L $2B6,A1; MOVEA.L $10C(A1),A1; MOVEA.L $88(A1),A1; JMP (A1)
            let words: [UInt16] = [0x41F9, UInt16(rec >> 16), UInt16(rec & 0xFFFF), 0x2010, 0x6704, 0x2240, 0x4ED1,
                                   0x2278, 0x02B6, 0x2269, 0x010C, 0x2269, 0x0088, 0x4ED1]
            let stub = block(words.count * 2)
            for (i, w) in words.enumerated() { wr16(stub + UInt32(i * 2), w) }
            guest_call_regs(stub)
            let r = c.pointee.d.0
            c.pointee.a.7 = sp
            return r
        }

        @Test func a68kLibrarysFunctionsAreBoundAndCalled() {
            let dir = launchTestApp()
            writeLibrary(in: dir)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            ot_68k_prepare()
            let double = stubRecord("test$Arith", 1), add = stubRecord("test$Arith", 2)
            #expect(call68(double, [21]) == 42)
            #expect(rd32(double) != 0) // bound
            #expect(call68(add, [40, 2]) == 42)
            #expect(call68(double, [50]) == 100) // straight to the routine now
            // By name, as Open Transport asks for a module's routines.
            let byName = aslm_function68("test$Arith", "Add")
            #expect(byName == rd32(add))
            var args: [UInt32] = [7, 8]
            #expect(aslm_call68(byName, 2, &args) == 15)
            #expect(aslm_function68("test$Arith", "Subtract") == 0)
            // The library kept its record (entry selector 1), whose object at $14 its code
            // gave its exports to: one of the manager's, not a client's TLibraryManager.
            let fn = aslm_function68("test$Arith", "Double")
            let record = rd32(fn - Self.doubleAt + Self.recordAt)
            let global = rd32(rd32(0x2B6) + 0x10C)
            let side = rd32(record + 0x14)
            #expect(record != 0 && side != 0 && rd32(side) != 0 && rd32(side) != rd32(rd32(global + 0x10)))
            // A set nobody exports: the stub's call answers an error and stays unbound.
            let none = stubRecord("test$Nothing", 1)
            #expect(Int32(bitPattern: call68(none, [1])) == -3120)
            #expect(rd32(none) == 0)
            #expect(!aslm_has_set68("test$Nothing") && aslm_has_set68("test$Arith"))
        }

        /// The root function set's exceptions for 68k code: a TRY's frame pushed, Fail
        /// unwinding to it, the error in the frame and D0 1 where its setjmp went on.
        @Test func failUnwindsToTheTry() {
            launchTestApp()
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            ot_68k_prepare()
            let push = stubRecord("!$fset", 19), fail = stubRecord("!$fset", 21)
            let frame = block(0xA0), landed = block(4)
            // Where the TRY goes on: MOVE.L D0,landed; RTS
            let landing = block(8)
            for (i, w) in [0x23C0, UInt16(landed >> 16), UInt16(landed & 0xFFFF), 0x4E75].enumerated() {
                wr16(landing + UInt32(i * 2), UInt16(w))
            }
            let c = g_cpu!
            let sp = c.pointee.a.7
            _ = call68(push, [frame])
            #expect(rd32(frame) == 0) // nothing below it
            // The frame's registers as the TRY saved them (D2-D7, A1 where to go on, A2-A4,
            // A6, A7): its A7 where Fail's caller's return address is (Fail called with
            // two arguments), so the landing's RTS returns from the call.
            wr32(frame + 8 + 24, landing)
            wr32(frame + 8 + 44, sp - 12)
            _ = call68(fail, [UInt32(bitPattern: -42), 0])
            #expect(c.pointee.a.7 == sp)
            #expect(rd32(landed) == 1)
            #expect(Int16(bitPattern: rd16(frame + 0x94)) == -42)
            // Popped: another Fail has nothing to go to, and returns.
            _ = call68(fail, [UInt32(bitPattern: -43), 0])
            #expect(Int16(bitPattern: rd16(frame + 0x94)) == -42)
        }

        /// The PowerPC glue's global through SLMGlobal's __gSLMGlobal: the root
        /// TLibraryManager's InitLibraryManager (vtable $74) makes the client's, and a
        /// function stub through the dispatcher at $88 binds the root's GetCurrentA5.
        @Test func powerPCGlueFindsTheManager() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let variable = ppc_data_export("__gSLMGlobal")
            #expect(variable != 0)
            let global = rd32(variable)
            let root = rd32(global + 0x10), vtable = rd32(root)
            #expect(root != 0 && vtable != 0)
            #expect([0x78, 0x7C, 0x80, 0x88].allSatisfy { rd32(global + UInt32($0)) != 0 })
            let lmVar = block(4), frame = block(0x90)
            var args: [UInt32] = [root, lmVar, frame, 0, 0, 0, 0]
            #expect(ppc_call(rd32(vtable + 0x74), &args, 7) == 0)
            let lm = rd32(lmVar)
            #expect(lm != 0 && rd32(lm) == vtable)
            // A stub's call: the first argument where the stub stores it, r12 the record,
            // on through the dispatcher's transition vector.
            let rec = stubRecord("!$fset", 49)
            let disp = rd32(global + 0x88)
            let words: [UInt32] = [0x9061_0018, 0x3D80_0000 | (rec >> 16), 0x618C_0000 | (rec & 0xFFFF),
                                   0x3D60_0000 | (disp >> 16), 0x616B_0000 | (disp & 0xFFFF), 0x800B_0000,
                                   0x7C09_03A6, 0x4E80_0420]
            let code = block(words.count * 4), tv = block(8)
            for (i, w) in words.enumerated() { wr32(code + UInt32(i * 4), w) }
            wr32(tv, code)
            var none: [UInt32] = [0]
            g_cpu!.pointee.a.5 = 0x0012_3450
            #expect(ppc_call(tv, &none, 1) == 0x0012_3450)
            #expect(rd32(rec) != 0) // bound to the root's routine
        }

        /// TStandardPool as RealPlayer's installer makes it: NewPoolMemory, the
        /// constructor, then blocks from its vtable's Allocate (slot 9) that the glue's
        /// operator delete can free (the pool at -4 of each).
        @Test func aStandardPoolGivesBlocks() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            _ = ppc_data_export("__gSLMGlobal")
            var args: [UInt32] = [0x78, 0x100000, 5, 1]
            let newMem = aslm_root_routine_ppc("!$fset", 12)
            let pool = ppc_call(newMem, &args, 4)
            #expect(pool != 0)
            var p: [UInt32] = [pool]
            _ = ppc_call(aslm_root_routine_ppc("!$stdp", 1), &p, 1)
            let vtable = rd32(pool)
            #expect(vtable != 0)
            var a: [UInt32] = [pool, 100]
            let blk = ppc_call(rd32(vtable + 9 * 4), &a, 2)
            #expect(blk != 0 && (rd32(blk - 4) & ~0xF) == (pool & ~0xF))
            for i in 0..<100 { wr8(blk + UInt32(i), UInt8(i)) }
            var f: [UInt32] = [pool, blk]
            _ = ppc_call(rd32(vtable + 11 * 4), &f, 2)
            #expect(rd32(blk - 4) == 0) // freed
            // Its destructor (slot 1, as a program's delete calls it) frees what is left,
            // and every slot answers (none is a nil routine).
            #expect((1..<32).allSatisfy { rd32(vtable + UInt32($0 * 4)) != 0 })
            var b: [UInt32] = [pool, 50]
            let left = ppc_call(rd32(vtable + 9 * 4), &b, 2)
            #expect(left != 0 && rd32(pool + 0x30) == 1)
            var d: [UInt32] = [pool, 0]
            _ = ppc_call(rd32(vtable + 4), &d, 2)
            #expect(rd32(pool + 0x30) == 0 && rd32(left - 4) == 0)
        }
    }
}
